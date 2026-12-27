#!/usr/bin/env python3
"""Native GDB-RSP integration smoke test; pass binary and ROM paths explicitly."""
import argparse
import os
import pathlib
import socket
import subprocess
import tempfile
import time


def packet(payload):
    data = payload.encode('ascii')
    return b'$' + data + f'#{sum(data) & 255:02x}'.encode('ascii')


class Client:
    def __init__(self, sock):
        self.sock = sock
        self.sock.settimeout(3)

    def read_byte(self):
        byte = self.sock.recv(1)
        if not byte:
            raise EOFError('GDB socket closed')
        return byte

    def receive(self, prefix=None):
        assert (prefix if prefix is not None else self.read_byte()) == b'$'
        data = bytearray()
        while (c := self.read_byte()) != b'#':
            data.extend(c)
        checksum = self.read_byte() + self.read_byte()
        assert int(checksum, 16) == sum(data) & 255, (data, checksum)
        self.sock.sendall(b'+')
        return data.decode('ascii')

    def command(self, payload):
        self.sock.sendall(packet(payload))
        assert self.read_byte() == b'+'
        return self.receive()

    def resume(self, payload):
        self.sock.sendall(packet(payload))
        assert self.read_byte() == b'+'
        return self.receive()


def check(port, target):
    with socket.create_connection(('127.0.0.1', port), timeout=3) as sock:
        client = Client(sock)
        assert client.command('?').startswith('T05')
        paused_pc = client.command('p11')
        time.sleep(0.05)
        assert client.command('p11') == paused_pc  # guest CPU stays paused
        assert client.command('qSupported').startswith('PacketSize=')
        # A bad checksum must be rejected, without poisoning the next packet.
        sock.sendall(b'$?#00')
        assert client.read_byte() == b'-'
        assert client.command('?').startswith('T05')
        # Oversized frames must not prevent subsequent valid requests.
        sock.sendall(b'$' + b'a' * 5000 + b'#00')
        assert client.command('?').startswith('T05')
        assert len(client.command('g')) == 18 * 8
        status_before = client.command('p10')
        assert client.command('P10=00002700') == 'OK'
        assert client.command('p10') == '00002700'
        assert client.command(f'P10={status_before}') == 'OK'
        assert client.command('m0,2') != ''  # mapped ROM
        assert client.command('M0,1:5a') == ''  # protected ROM
        assert client.command('m18000,1') == ''  # MMIO, no device reads
        assert client.command('M18000,1:5a') == ''
        address = 0x20000 if target == 'sqlay3' else 0x32000
        before = client.command(f'm{address:x},1')
        assert len(before) == 2
        assert client.command(f'M{address:x},1:5a') == 'OK'
        assert client.command(f'm{address:x},1') == '5a'
        assert client.command(f'M{address:x},1:{before}') == 'OK'
        # Two NOPs followed by a backward branch: deterministic CPU control.
        assert client.command(f'M{address:x},6:4e714e7160fc') == 'OK'
        assert client.command(f'P11={address:08x}') == 'OK'
        assert client.command(f'Z0,{address+2:x},2') == 'OK'
        stop = client.resume('c')
        assert stop.startswith('T05') and f'{address+2:08x}' in stop, stop
        stop = client.resume('s')
        assert stop.startswith('T05') and f'{address+4:08x}' in stop, stop
        stop = client.resume('c')
        assert stop.startswith('T05') and f'{address+2:08x}' in stop, stop
        assert client.command(f'z0,{address+2:x},2') == 'OK'
        if target == 'sq68ux':
            assert client.command('Mfe800000,1:5a') == 'OK'
            assert client.command('mfe800000,1') == '5a'
            assert client.command('mfeffffff,2') == ''  # screen boundary
        else:
            assert client.command('m10000,1') == ''  # unmapped hole
        assert client.command('mffffffff,2') == ''
        # Pipelined requests exercise bounded transmit buffering and partial sends.
        sock.sendall(packet('?') * 300)
        for index in range(300):
            assert client.read_byte() == b'+', index
            prefix = client.read_byte()
            assert prefix == b'$', (index, prefix)
            assert client.receive(prefix).startswith('T05'), index
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
        sock.sendall(packet(f'm{address:x},400') * 24)
        for index in range(24):
            assert client.read_byte() == b'+', index
            assert len(client.receive()) == 2048, index
        assert client.command('D') == 'OK'
    # A clean detach must leave the listener available for another debugger.
    with socket.create_connection(('127.0.0.1', port), timeout=3) as sock:
        assert Client(sock).command('?').startswith('T05')
    # Dropping an attached connection without D must also allow reconnect.
    with socket.create_connection(('127.0.0.1', port), timeout=3) as sock:
        assert Client(sock).command('?').startswith('T05')
        sock.sendall(packet(f'm{address:x},400') * 100)
        # Close with unread output to stress transmit-backpressure cleanup.
    with socket.create_connection(('127.0.0.1', port), timeout=3) as sock:
        assert Client(sock).command('?').startswith('T05')
    print(f'{target}: ROM/RAM/MMIO/boundary/checksum/step/break/reconnect OK')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('binary', type=pathlib.Path)
    parser.add_argument('rom', type=pathlib.Path)
    parser.add_argument('target', choices=['sqlay3', 'sq68ux'])
    options = parser.parse_args()
    assert options.binary.is_file() and options.rom.is_file()
    with tempfile.TemporaryDirectory(prefix='sq68lay-gdb-') as workdir:
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', 0))
            port = probe.getsockname()[1]
        env = os.environ.copy()
        env.update(SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy')
        process = subprocess.Popen([str(options.binary.resolve()), '--gdb-port',
            str(port), '--gdb-wait', '1', '--sysrom', str(options.rom.resolve())],
            cwd=workdir, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 5
            while True:
                if process.poll() is not None:
                    raise RuntimeError(f'Emulator exited: {process.communicate()}')
                try:
                    check(port, options.target)
                    break
                except ConnectionRefusedError:
                    if time.monotonic() >= deadline:
                        raise
                    time.sleep(0.05)
        finally:
            process.terminate()
            try:
                process.communicate(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
                process.communicate()


if __name__ == '__main__':
    main()
