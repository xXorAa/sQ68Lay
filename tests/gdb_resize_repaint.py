#!/usr/bin/env python3
"""Assert a paused guest's newly resized native X11 window repaints its last frame."""
import argparse
import ctypes as C
import os
import pathlib
import socket
import subprocess
import tempfile
import time
from gdb_integration import Client

X = C.CDLL('libX11.so.6')
P = C.c_void_p
U = C.c_ulong
X.XOpenDisplay.argtypes = [C.c_char_p]; X.XOpenDisplay.restype = P
X.XDefaultRootWindow.argtypes = [P]; X.XDefaultRootWindow.restype = U
X.XQueryTree.argtypes = [P, U, C.POINTER(U), C.POINTER(U), C.POINTER(C.POINTER(U)), C.POINTER(C.c_uint)]
X.XQueryTree.restype = C.c_int
X.XFetchName.argtypes = [P, U, C.POINTER(P)]; X.XFetchName.restype = C.c_int
X.XFree.argtypes = [P]; X.XFree.restype = C.c_int
X.XFlush.argtypes = [P]; X.XFlush.restype = C.c_int
X.XCloseDisplay.argtypes = [P]
def windows(display, root):
    result = []
    def walk(parent, depth=0):
        if depth > 5: return
        r = U(); p = U(); a = C.POINTER(U)(); n = C.c_uint()
        if not X.XQueryTree(display, parent, C.byref(r), C.byref(p), C.byref(a), C.byref(n)): return
        try:
            for i in range(n.value):
                wid = a[i]; name_ptr = P()
                if X.XFetchName(display, wid, C.byref(name_ptr)) and name_ptr:
                    name = C.string_at(name_ptr).decode(errors='replace'); X.XFree(name_ptr)
                    result.append((wid, name))
                walk(wid, depth + 1)
        finally:
            if a: X.XFree(a)
    walk(root)
    return result

def samples(path):
    return [float(s) for s in path.read_text().splitlines()] if path.exists() else []


X.XResizeWindow.argtypes = [P, U, C.c_uint, C.c_uint]; X.XResizeWindow.restype = C.c_int
X.XGetImage.argtypes = [P, U, C.c_int, C.c_int, C.c_uint, C.c_uint, U, C.c_int]
X.XGetImage.restype = P
X.XGetPixel.argtypes = [P, C.c_int, C.c_int]; X.XGetPixel.restype = U
X.XDestroyImage.argtypes = [P]; X.XDestroyImage.restype = C.c_int

class Attributes(C.Structure):
    _fields_ = [('x', C.c_int), ('y', C.c_int), ('width', C.c_int), ('height', C.c_int),
                ('border_width', C.c_int), ('depth', C.c_int), ('visual', P), ('root', U),
                ('class_', C.c_int), ('bit_gravity', C.c_int), ('win_gravity', C.c_int),
                ('backing_store', C.c_int), ('backing_planes', U), ('backing_pixel', U),
                ('save_under', C.c_int), ('colormap', U), ('map_installed', C.c_int),
                ('map_state', C.c_int), ('all_event_masks', C.c_long),
                ('your_event_mask', C.c_long), ('do_not_propagate_mask', C.c_long),
                ('override_redirect', C.c_int), ('screen', P)]
X.XGetWindowAttributes.argtypes = [P, U, C.POINTER(Attributes)]
X.XGetWindowAttributes.restype = C.c_int

def pixel(display, wid, x, y):
    image = X.XGetImage(display, wid, x, y, 1, 1, 0xffffffff, 2)
    if not image: raise RuntimeError(f'XGetImage failed at ({x}, {y})')
    try: return X.XGetPixel(image, 0, 0)
    finally: X.XDestroyImage(image)

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('binary', type=pathlib.Path)
    parser.add_argument('rom', type=pathlib.Path)
    args = parser.parse_args()
    display = X.XOpenDisplay(None)
    if not display: raise RuntimeError('X11 display unavailable')
    try:
        root = X.XDefaultRootWindow(display)
        with tempfile.TemporaryDirectory(prefix='sq68lay-resize-') as directory:
            log = pathlib.Path(directory) / 'present.log'
            probe_library = pathlib.Path(directory) / 'render_present_probe.so'
            subprocess.run(['cc', '-shared', '-fPIC', '-o', str(probe_library),
                            str(pathlib.Path(__file__).with_name('render_present_probe.c')), '-ldl'],
                           check=True)
            with socket.socket() as probe:
                probe.bind(('127.0.0.1', 0)); port = probe.getsockname()[1]
            env = dict(os.environ, SDL_VIDEODRIVER='x11', SDL_AUDIODRIVER='dummy',
                       LD_PRELOAD=str(probe_library),
                       SQ68LAY_RENDER_PROBE=str(log))
            process = subprocess.Popen([str(args.binary.resolve()), '--gdb-port', str(port),
                                        '--gdb-wait', '1', '--sysrom', str(args.rom.resolve())],
                                       cwd=directory, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + 8
                while True:
                    if process.poll() is not None:
                        raise RuntimeError(f'Emulator exited: {process.communicate()}')
                    try:
                        sock = socket.create_connection(('127.0.0.1', port), timeout=.3); break
                    except (ConnectionRefusedError, TimeoutError):
                        if time.monotonic() > deadline: raise
                        time.sleep(.04)
                with sock:
                    client = Client(sock)
                    found = [(wid, name) for wid, name in windows(display, root)
                             if args.binary.name in name]
                    assert len(found) == 1, found
                    wid, name = found[0]
                    assert client.command('P10=00002700') == 'OK'
                    # Paint guest screen solid white; boot ROM never runs in this test.
                    for address in range(0x20000, 0x28000, 256):
                        assert client.command(f'M{address:x},100:' + 'ff' * 256) == 'OK'
                    # Execute a harmless loop long enough to render one frame.
                    code = 0x30000 if args.binary.name == 'sqlay3' else 0x32000
                    assert client.command(f'M{code:x},4:4e7160fc') == 'OK'
                    assert client.command(f'P11={code:08x}') == 'OK'
                    sock.sendall(b'$c#63'); assert client.read_byte() == b'+'
                    time.sleep(.35)
                    sock.sendall(b'\x03'); assert client.receive().startswith('T05')
                    initial = len(samples(log))
                    assert initial > 1, 'Baseline image never rendered'
                    before = pixel(display, wid, 512, 384)
                    assert before != 0, f'Baseline centre pixel not lit: {before:#x}'
                    assert X.XResizeWindow(display, wid, 1280, 960)
                    X.XFlush(display)
                    deadline = time.monotonic() + 2
                    a = Attributes()
                    while time.monotonic() < deadline:
                        assert X.XGetWindowAttributes(display, wid, C.byref(a))
                        if a.width == 1280 and a.height == 960: break
                        time.sleep(.02)
                    assert (a.width, a.height) == (1280, 960), (a.width, a.height)
                    time.sleep(.25)
                    after = pixel(display, wid, 1100, 400)
                    repaints = len(samples(log)) - initial
                    assert repaints > 0, 'Paused resize did not present a new frame'
                    assert after == before, f'Newly exposed area lost guest image: before={before:#x}, after={after:#x}, presentations={repaints}'
                    print(f'{args.binary.name}: paused resize to 1280x960 repainted; old/new pixel {before:#x}/{after:#x}; presentations={repaints}')
            finally:
                if process.poll() is None:
                    process.terminate()
                    try: process.wait(timeout=3)
                    except subprocess.TimeoutExpired: process.kill(); process.wait()
                out, err = process.communicate()
                if process.returncode not in (0, -15):
                    print('Emulator stderr:', err.decode(errors='replace')[-1500:])
    finally:
        X.XCloseDisplay(display)
if __name__ == '__main__': main()