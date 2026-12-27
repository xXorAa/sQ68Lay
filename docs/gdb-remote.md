# GDB remote debugging

The native `sqlay3` and `sq68ux` executables can expose a local GDB Remote Serial Protocol endpoint when built with `SQ68LAY_ENABLE_GDB=ON`:

```sh
cmake -S . -B build -DSQ68LAY_ENABLE_GDB=ON
cmake --build build
./build/sqlay3 --gdb-port 1234 --gdb-wait 1
```

`--gdb-port` defaults to `0` (disabled). The listener binds only to `127.0.0.1`. `--gdb-wait 1` holds the guest until a debugger connects; without it, the emulator runs until attach, and attaching pauses execution. Equivalent `gdb-port` and `gdb-wait` entries can be put in the emulator INI file.

Connect with a GDB build that supports M68K:

```gdb
set architecture m68k
set endian big
target remote 127.0.0.1:1234
info registers
x/8i $pc
stepi
continue
```

The endpoint supports the core D0-D7, A0-A7, SR and PC register set, bounded RAM/screen-memory reads and writes where supported by the active emulator, software-style execution breakpoints, single-step, continue and Ctrl-C. Debugger memory access avoids device-register side effects; MMIO is not exposed. ROM write protection is respected.

Builds with the feature disabled do not open a socket. Current implementation is for native Unix hosts; Windows and Emscripten builds are intentionally rejected when the feature is enabled. Source-level symbols, QDOS job/thread awareness, watchpoints and multi-connection debugging are not provided.
