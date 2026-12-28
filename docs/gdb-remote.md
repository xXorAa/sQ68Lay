# GDB remote debugging

The native Linux, macOS and Windows `sqlay3` and `sq68ux` executables build a local GDB Remote Serial Protocol endpoint by default (`SQ68LAY_ENABLE_GDB=ON`). The endpoint is still disabled at runtime until a nonzero port is configured:

```sh
cmake -S . -B build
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

To omit debugger support entirely, configure with `-DSQ68LAY_ENABLE_GDB=OFF`.
CMake preserves existing cache choices: an older build directory with this option
cached OFF stays OFF. Pass `-DSQ68LAY_ENABLE_GDB=ON` explicitly or use a fresh
build directory to adopt the new default. Emscripten and unrecognized host systems
default OFF; explicitly enabling GDB on Emscripten is rejected. MCP is a separate,
optional Unix-only feature and remains OFF by default.

Windows uses nonblocking Winsock sockets and links the system `ws2_32` library
for both executables. Each active listener owns a balanced Winsock startup
reference; closing or failing initialization releases it. Unix uses nonblocking
POSIX sockets; macOS suppresses SIGPIPE per socket rather than changing the
process-wide signal handler. The listener remains loopback-only on every host.
For CLANG64 build/runtime dependencies see [the networking build guide](cp2200-network.md#windows-cross-build-quasi-msys2-clang64).

Linux and Windows executables (under Wine, not physical Windows) were checked
with an M68K-capable system GDB: connect, register/ROM reads, instruction step and
detach, plus RSP checksum, memory, breakpoint, buffering and reconnect checks on
both targets. macOS compatibility received source/platform review only; no native
macOS build or runtime test was available.

Source-level symbols, QDOS job/thread awareness, watchpoints and multi-connection
debugging are not provided.
