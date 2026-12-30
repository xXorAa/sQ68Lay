# CP2200 Ethernet / libslirp milestone

Native Linux, macOS and Windows `sq68ux` builds include the Q68 CP2200 Ethernet
controller and libslirp support by default. `sqlay3` has no network feature or
libslirp dependency. Runtime networking remains disabled (`--net none`).

```sh
cmake -S . -B build-net
cmake --build build-net -j
./build-net/sq68ux --net slirp --mac 02:51:68:00:00:01 [normal boot options]
```

Requires pkg-config and libslirp >= 4.9.0 (tested with 4.9.9), in addition to the
normal SDL3 dependencies. `net` and `mac` also work as INI keys. Network support
is ON by default at build time on Linux, macOS and Windows; the default runtime backend is `none`.
`none` retains the device model and its synthetic link partner but sends no host
traffic. `slirp` enables outbound user-mode IPv4 networking, without TAP, root,
bridging, or port forwarding by default. Optional host-loopback port forwards
can expose selected host TCP/UDP ports to guest **10.0.2.15**; guest networking
can also access external hosts. It is not a security sandbox. Guest access to
host services and libslirp's unsafe protocol emulation helpers are disabled.
Do not expose an untrusted guest unnecessarily.

Forwarding binds only to host loopback. For example, expose guest SSH on host
port 2222 with `--hostfwd tcp:2222:22`; UDP uses `udp:host-port:guest-port`.
Repeat `--hostfwd` to add more rules, or use repeated `hostfwd` keys in the INI
file. Both host and guest ports must be 1–65535; the guest destination is
10.0.2.15. A bind conflict or invalid rule prevents startup.

Suggested static guest settings: address **10.0.2.15**, mask **255.255.255.0**,
gateway **10.0.2.2**, DNS **10.0.2.3**. Libslirp also supplies DHCP. A booted
Minerva/QDOS guest with the unmodified QoENET driver has completed DHCP, DNS,
UDP and TCP exchanges; the guest-driver error-latch caveats are detailed below.
MAC addresses must be exactly six colon-separated hexadecimal octets, nonzero
and unicast. The default is locally administered; use distinct MACs for separate
instances. The configured address is stable across resets and appears at flash
locations 0x1ffa–0x1fff; the rest of the 8 KiB flash reads as erased (0xff).

To build without libslirp, pass `-DSQ68LAY_ENABLE_SLIRP=OFF`; to omit GDB too,
add `-DSQ68LAY_ENABLE_GDB=OFF`. These are independent options, not forced values.
Existing CMake cache choices (including old OFF defaults) are preserved: use a
fresh build directory or explicitly pass ON to adopt the new defaults. Emscripten
and unrecognized host systems default both options OFF; explicitly enabling
libslirp on Emscripten is rejected. MCP remains OFF by default and Unix-only.
macOS received source/platform review only, not a native build/runtime test.

## Windows cross-build (quasi-msys2 CLANG64)

Use a CLANG64 quasi-msys2 installation with native Linux Clang/LLD of the same
**major** version as its MSYS2 Clang package; native MinGW GCC is not compatible
with CLANG64. Tested with native Clang/LLD 23.1.7, MSYS2 Clang 23.1.8, SDL3 3.4.22
and libslirp 4.9.9. Install the compiler package as well as the libraries: its
headers, CRT and compiler-rt are required even though compilation runs natively.
Do not mix Linux pkg-config results into this build.

```bash
QUASI=/path/to/quasi-msys2-w64
REPO=/path/to/sQ68Lay
make -C "$QUASI" install mingw-w64-clang-x86_64-clang \
  mingw-w64-clang-x86_64-sdl3 mingw-w64-clang-x86_64-libslirp

# Source once in a fresh bash session for the complete configure/build sequence.
# Initialize without nounset/errexit; optional binfmt setup may fail harmlessly.
set +eu
source "$QUASI/env/all.src"
set -eu
cmake -S "$REPO" -B "$REPO/build-win-net" -G Ninja
cmake --build "$REPO/build-win-net" -j
# Set SQ68LAY_ENABLE_SLIRP=OFF in a separate build directory for a non-network build.
```

`env/all.src` supplies the compiler wrappers, CMake toolchain and Windows
pkg-config paths. Its optional binfmt registration is not needed when invoking
Wine explicitly. GDB is built by default for both Windows executables; MCP
remains optional and Unix-only. Emscripten networking remains unsupported.
Both `sq68ux.exe` and `sqlay3.exe` build; only network-enabled
`sq68ux.exe` has `--net`/`--mac` options or imports libslirp.

The Windows backend uses pointer-sized `SOCKET` fields, `WSAPoll` with timeout
zero (skipped for an empty socket set), and the monotonic `GetTickCount64` clock
converted to nanoseconds. Each opened backend owns one Winsock startup reference,
released after libslirp cleanup or on initialization failure. No worker is added.
Unix continues to use `poll` and `clock_gettime(CLOCK_MONOTONIC)`.
Windows maps ordinary input to `POLLRDNORM` and urgent input to `POLLRDBAND`;
Microsoft's Winsock provider rejects `POLLPRI`, and Windows `POLLIN` combines
ordinary and urgent readiness, unlike Unix. Output/error/hangup mappings are
unchanged.

### Windows runtime libraries and local smoke checks

This build links SDL3 statically, but is **not** a self-contained executable.
PE import inspection of the tested CLANG64 packages found these non-system DLLs
for network-enabled `sq68ux.exe` (including transitive dependencies):

* `libslirp-0.dll`
* `libglib-2.0-0.dll`
* `libintl-8.dll`
* `libpcre2-8-0.dll`
* `libiconv-2.dll` (also needed by the non-network executables via static SDL3)

Place matching CLANG64 DLLs alongside the executable or on Windows `PATH`.
Recheck the recursive imports when updating packages; dependency sets can change.
Normal Windows system/UCRT DLLs are required too. Do not bundle ROMs, disks or
user-supplied drivers with build artifacts.

For Wine, use an isolated scratch working directory and prefix, an empty INI,
and an explicit local ROM path; do not run the repository INI against real disks.
For example, from the quasi-msys2 shell, with absolute `BUILD`, `ROM` and `SCRATCH`
paths set (`SCRATCH` should contain an empty `empty.ini`):

```bash
cd "$SCRATCH"
WINEPREFIX="$SCRATCH/wine" WINEPATH="$MSYSTEM_PREFIX/bin" \
  SDL_RENDER_DRIVER=software SDL_AUDIO_DRIVER=dummy \
  /usr/bin/wine "$BUILD/sq68ux.exe" --net slirp \
    --config empty.ini --sysrom "$(WINEPREFIX="$SCRATCH/wine" /usr/bin/winepath -w "$ROM")"
```

Local validation executed real Windows libslirp gateway ARP through the backend
and through CP2200 TX/RX under Wine, checked deferred/bounded delivery, 64-bit
socket preservation, zero-timeout polling/empty sets, monotonic time and balanced
backend-owned Winsock references (including injected startup/slirp-new failures).
The production Windows SDL executable started with `--net slirp` and a local
ROM, showed a window, and exited successfully through a window-close event with
no disk attached. These are backend and startup checks, **not** Windows guest
DHCP/DNS/TCP validation or a test on a physical Windows installation. Existing
full guest-network results below refer to the Unix build.

## Implemented contract

* Direct register `r` is byte lane zero at `0x1d000 + 4*r`. Other lanes read zero
  and ignore writes. The gate byte is at `0x1c040`. NIC longword writes use four
  distinct byte addresses rather than repeatedly writing lane zero. Existing
  non-NIC longword I/O paths were deliberately not changed.
* Independent CP2200 state, 2 KiB TX RAM, 4 KiB circular RX RAM, eight RX packet
  descriptors. RAM random TX access and TXAUTOWR (inclusive TXEND), indirect MAC
  read/write, flash AutoRead, reset, PHY wake/link/auto-negotiation completion,
  interrupt status and masks are modeled.
* Reset and PHY completion are scheduled, not raised during the initiating
  register write. Virtual time advances from executed CPU cycles at 40 MHz,
  only on the emulator thread. Software reset does not generate OSCINT. This
  preserves the driver's initial read-to-clear followed by SELFINT polling.
* Receive gating checks MAC receive enable, PHY enable/link, and RXINH. Unicast
  destination, broadcast disable, multicast disable/hash and MAXLEN are checked.
  The multicast hash follows the polynomial specified by datasheet section 12.4;
  the reset hash admits the PAUSE destination. Libslirp frames have no FCS and
  may omit padding: RX adds minimum padding and a calculated Ethernet FCS,
  reflected in CPLEN. All backend frames are treated as good-CRC/non-runt.
* Current packet metadata, AutoRead/end-of-packet, free-after-read, skip and clear
  are supported. A full FIFO drops new frames rather than corrupting pointers;
  its latched full interrupt must be read/cleared before reception resumes.
  TX completion is immediate and has basic success/abort status, with normal
  MAC padding and oversize rejection. The driver's 65-byte short-frame RMA
  padding is preserved, not trimmed.
* INT0/INT1 reads clear flags; INT0RD/INT1RD do not. Masks affect the modeled
  active-low interrupt assertion, not whether flags are recorded.

## Main thread and debugger

Libslirp uses `slirp_new`, configuration version 6 and the nondeprecated socket
poll API. Each SDL callback performs one zero-timeout host poll, at most 256
socket entries and at most 32 queued receive-frame deliveries. The host queue
contains at most 32 frames of 1514 bytes and drops further arrivals. IPv6 is
explicitly disabled; its RA timers are not used. No worker thread is created.
These caps bound our polling arrays and frame queues, not libslirp's internal
TCP/socket resources or a hard wall-clock deadline inside a library call.

Host networking is serviced after GDB/MCP polling and before the GDB pause
return. While paused it can queue or drop host packets but cannot deliver into
guest RX RAM or advance reset/PHY time. Device time resumes with CPU execution.
The pre-existing hardware timer at 0x1c060 remains the existing host-based timer;
this milestone does not redefine the emulator's global timing model.

## Interrupt research: polling-first, no CPU wiring yet

The device assertion and gate are modeled and queryable, but **Ethernet does not
currently call `m68k_set_irq`**. The supplied driver has a polling path as well as
an external interrupt handler. The polling path has been exercised in a booted
Minerva/QDOS guest; this does not validate Ethernet CPU IRQ delivery.

Local SMSQE 3.42 sources establish the intended CPU level:

* `smsq/q68/driver/most.asm:109–112` installs the Q68 handler in `exv_i2`, with an
  explicit level-2 comment.
* `smsq/q68/int.asm:56–75` dispatches the external-interrupt list.
* `keys/q68:141–143` names 0x1c040 as the Ethernet interrupt ON switch and the
  40 MHz timer at 0x1c060.
* `smsq/q68/hwinit.asm:193` disables Ethernet interrupts with a zero byte; the
  supplied Ethernet driver enables them with byte 1.

CP2200 datasheet Rev 1.0, section 8 (page 30), describes /INT as active-low and
held asserted until enabled flags are cleared. The Q68 FPGA's edge/latch behavior,
exact gate bit decoding and readback are not established. For now the internal
gate query uses nonzero as enabled, MMIO gate reads return zero, and neither is
claimed as verified FPGA readback. A future IRQ implementation must arbitrate
shared level 2 with keyboard/frame sources and test acknowledgement/deassertion,
not simply add another unconditional `m68k_set_irq(2)` call.

## Validation and remaining scope

Local scratch harnesses (not part of the source tree/PR) were built test-first
for initialization, TX, RX, MMIO and backend integration. Validation includes:

* Both `sq68ux` and `sqlay3` build with network support ON and OFF, under the
  project's warning-as-error flags. `sqlay3` has no network options/dependency.
* Reset read-clear sequencing, flash MAC, PHY events, indirect MAC read/write,
  RMA TX, AutoWrite, padding, bounds, current RX metadata, FCS delivery, eight-slot
  and 4 KiB limits, filtering/hash, skip/free/clear and masked/gated assertion.
* A real libslirp ARP reply traverses CP2200 TX and RX. Paused host delivery is
  deferred; 1000 paused ARP responses retain only 32 queued frames.
* The user's unmodified QOENET binary's `cp2200_init` and RMA `WritePacket`
  routines execute under the repository's Musashi core. Both return D0=0 and
  the resulting ARP request receives a real libslirp reply. This uses a synthetic
  routine-call environment/timer, not a full QDOS boot or the driver's RX handler.
  Neither driver source nor binary is redistributed.
* The full unmodified receive handler also executes using actual QDOS ROM heap
  routines and handles DHCP, DNS, UDP and TCP replies in the routine harness.
* A complete Minerva/QDOS boot with a disposable SD-image copy loads the exact
  unmodified driver through reserved guest RAM and CALL. Guest DHCP reaches
  BOUND with 10.0.2.15, gateway 10.0.2.2 and DNS 10.0.2.3; DNS resolves
  example.com. Guest OPEN_IN/PRINT/INPUT exchanges UDP and TCP payloads with
  controlled local non-loopback endpoints. The guest display and host payloads
  were checked; the run recorded 14 TX / 11 RX packets and exited cleanly.
* Both diagnostic latches have since been traced to guest-driver behaviour.
  DNS ARP advertises a DNS-specific MAC but the libslirp DNS response uses its
  gateway source MAC; the driver's strict source check sets badmac (3), and TCP
  OPEN inherits that stale latch. The rejection path also leaves a pointer to
  freed guest packet memory, which its retry reads; DNS success is therefore
  not a memory-safe receive-path conformance pass. TCP seqerr (6) is set when
  the driver rejects a valid intermediate ACK between SND.UNA and SND.NXT
  after BASIC PRINT sends data and newline separately; CLOSE also exposes late
  FIN sequence accounting. Backend frames match captured guest packet bytes.
  Deterministic original-binary probes reproduce both causes. No emulator
  packet rewriting, ACK coalescing or error suppression was applied. These
  guest-driver defects remain present in the supplied unmodified driver. A
  separately rebuilt local driver copy fixes peer validation/buffer ownership,
  partial ACK processing and FIN accounting; that copy passed a complete guest
  DHCP/DNS/UDP/TCP/CLOSE run with its error latch zero throughout. Neither driver
  variant is included here, and no emulator packet rewriting was needed. The
  successful boot used Minerva; the SMSQE setup encountered keyboard-mapping
  issues and is not claimed as validated.
* Address/undefined-behavior sanitizer runs cover standalone device/backend
  harnesses. A headless SDL startup with slirp and GDB-wait responds to a live
  remote stop-status query.

This is a functional driver-facing subset, not a silicon-complete emulation.
Unimplemented areas include CPU IRQ wiring, flash programming/erase, general TLB
slot manipulation, bad-FCS/runt injection, raw guest-supplied TX FCS handling,
PAUSE/backpressure/collision/retry behavior and detailed TX status vectors,
physical cable failures, IPv6 and incoming port forwarding. Some unimplemented
registers retain written values without side effects. Maximum backend Ethernet
frame size is 1514 bytes excluding FCS (no jumbo/VLAN-sized extension).
