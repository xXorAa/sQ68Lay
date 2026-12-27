#!/usr/bin/env python3
"""Check GDB and MCP coexistence while the guest CPU is paused."""
import argparse
import os
import pathlib
import socket
import struct
import subprocess
import tempfile
import time

from gdb_integration import Client


def exact(sock, count):
    data = bytearray()
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise EOFError(f'MCP socket closed at {len(data)} of {count} bytes')
        data.extend(chunk)
    return bytes(data)


def request(sock, op, first=0, second=0):
    sock.sendall(struct.pack('>III', op, first, second) + bytes(64))
    status, length = struct.unpack('>II', exact(sock, 8))
    return status, exact(sock, length)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('binary', type=pathlib.Path)
    parser.add_argument('rom', type=pathlib.Path)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='sq68lay-mcp-gdb-') as workdir:
        host, child = socket.socketpair()
        host.settimeout(8)
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', 0))
            port = probe.getsockname()[1]
        env = os.environ.copy()
        env.update(SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy',
                   SQLUX_MCP_FD=str(child.fileno()))
        process = subprocess.Popen([str(options.binary.resolve()), '--gdb-port',
            str(port), '--gdb-wait', '1', '--sysrom', str(options.rom.resolve())],
            env=env, pass_fds=(child.fileno(),), cwd=workdir,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        child.close()
        try:
            deadline = time.monotonic() + 5
            while True:
                try:
                    debug_socket = socket.create_connection(('127.0.0.1', port), timeout=1)
                    break
                except ConnectionRefusedError:
                    if process.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError('emulator did not start')
                    time.sleep(0.05)
            with debug_socket:
                client = Client(debug_socket)
                pc = client.command('p11')
                assert len(pc) == 8
                status, memory = request(host, 2, 0, 2)
                assert status == 0 and len(memory) == 2
                status, image = request(host, 3)
                assert status == 0 and len(image) >= 8
                width, height = struct.unpack('>II', image[:8])
                assert width > 0 and height > 0
                assert len(image) == 8 + width * height * 4
                assert client.command('p11') == pc, 'guest PC advanced while paused'
                status, payload = request(host, 4)
                assert status == 0 and payload == b''
            assert process.wait(timeout=5) == 0, 'emulator did not exit cleanly'
            print(f'{options.binary.name}: MCP memory/screenshot/quit while GDB paused OK ({width}x{height})')
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            host.close()
            process.communicate()


if __name__ == '__main__':
    main()
