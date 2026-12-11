# Local macOS CLAP cross-builds

Cell can build and package a headless macOS CLAP on Linux using Zig. The command
also accepts Windows build hosts, pending validation on native Windows. It builds
both architectures by default. REAPER qualification runs independently on a Mac
using the exact archive produced by the developer's machine.

## Build an existing project

Use Python 3.9 or newer, CMake 3.24 or newer, Ninja, and Zig 0.15.2. Use a
Cell SDK source checkout or extracted source package that matches the installed
CLI. A native SDK installation contains libraries for the build host, so the
command compiles target libraries from source for each slice.

```sh
cell doctor --macos-cross
cell new CellGain --template effect --id org.example.cell.gain
cell build-macos CellGain --cell-source /path/to/Cell-Framework --output CellGain-macos.zip
```

If you are using `python3 tools/cell.py` from the source checkout, the command
can infer `--cell-source`. Use `--zig` to select a compiler outside PATH.
Use `--arch arm64` or `--arch x86_64` for a single slice. Pass
`--build-dir` to reuse the per-slice CMake builds. The supported deployment
target for this command is macOS 15.0.

The build selects CLAP and disables the native and Designer editors for this
artifact. Its inputs include the original project processor and stable
`plugin-id.txt`. It leaves project configuration, parameter IDs, and other
platform builds alone. A headless BankedTrim retains its program memory,
automation and SysEx contracts. The project build uses the ordinary
`cell_add_clap_plugin` helper and the target SDK's installed CMake package.

The ZIP contains the `.clap` bundle, Cell, CLAP and compiler runtime notices, and
`cell-macos-build.json` with the plug-in ID, minimum macOS version, Zig version,
and SHA-256 digests for the executable and each slice. Keep the ZIP hash printed
at the end of the build with the file. Cell writes its own universal container,
validates the architecture headers and matching bundle resources, and preserves
the bytes of each slice. ZIP entries use fixed timestamps and permissions.
The toolchain and packager run locally without needing a build service.

## Dependency inventory

| Needed by this build | Source and distribution boundary |
| --- | --- |
| Cell Core, DSP and the CLAP adapter | Cell source under Apache 2.0. The generated project also configures the Cell AudioFiles target for its offline render utility. |
| CLAP ABI | The existing CLAP headers and MIT notice shipped with the SDK. |
| C++20 standard library and ABI | Zig's LLVM libc++, libc++abi, and libunwind. The toolchain supplies headers and runtime code without requiring Xcode. The ZIP carries their notices for linked code. |
| Darwin interfaces | Zig's Darwin libc and Clang headers cover POSIX I/O, threading, dynamic loading and Cell's narrower uses of Mach and TargetConditionals. The toolchain also supplies the system-library link stub, which records symbols and install names. The built Cell Gain slices import the target Mac's `/usr/lib/libSystem.B.dylib`. |
| Build and package | Zig/Clang compiles and links. Cell CMake recipes build the bundle. Original Cell Python code validates the plug-in identity and writes the fat Mach-O file and ZIP. |

The [Xcode and Apple SDKs Agreement](https://developer.apple.com/support/terms/#xcode-and-apple-sdks-agreement)
restricts use of the Apple SDK under that agreement. The cross-build uses the
separately distributed [Zig toolchain](https://ziglang.org/download/) and
its [Darwin link stubs](https://github.com/ziglang/zig/tree/0.15.2/lib/libc/darwin).
Zig reports Darwin SDK metadata 15.5 for this release. The toolchain's headers
and stubs have their own provenance and per-file terms. Review those terms if
you plan to distribute a toolchain. Cell's ZIP excludes SDK headers, stubs and
Apple frameworks.

Cell can extend its own project configuration, bundle generation, binary
inspection and distribution without taking on a compiler or system SDK fork.
For future narrow interfaces, start with publicly documented ABI contracts or
appropriately licensed sources, preserve provenance, and compare the output on
the real Mac runtime. Adding unused system declarations would increase the
surface Cell has to maintain. Headless VST3 can reuse the cross-build and
packaging infrastructure once its dependencies and entry point have been
qualified. Cocoa and WebKit editors, Audio Units and AUv3 need separate
platform dependency and host validation.

## Compare Zig and the native Apple SDK

Run the same declaration and link probes with each toolchain. The audit uses
Cell's actual dependencies as a sample. Run the Zig half on the cross-build
machine and the Xcode half on a Mac with the desired Xcode selected. Use the
same architecture in both commands.

```sh
python3 tools/audit_macos_sdk.py --compiler zig --arch arm64 --report zig-arm64.json
python3 tools/audit_macos_sdk.py --compiler xcode --arch arm64 \
  --compare zig-arm64.json --report xcode-arm64.json
```

The report records the provider version, declarations and symbol-link results.
When a header is missing, it separately checks whether the framework itself is
available to the linker. Linking a probe shows build-time availability. The
audit does not launch the resulting programs or test runtime APIs.

Zig 0.15.2 and 0.17.1 linked the same three Darwin probe groups on both
architectures. On real Macs, Xcode 26.6 with macOS SDK 26.5 on Apple Silicon
and Xcode 16.4 with macOS SDK 15.5 on Intel both linked all 11 groups. The
Objective-C and framework groups account for all eight differences.
[Native comparison and logs](https://github.com/joelmonet/CELL-Framework/actions/runs/48688579415)

| Surface | Result |
| --- | --- |
| Darwin C and Mach | `arc4random_buf`, `dlopen`, `dlsym`, `mmap`, `shm_open`, `pthread_self`, Mach memory queries, `sysctlbyname`, `_NSGetExecutablePath` and `uuid_generate` compile and link. |
| Objective-C runtime | `objc_getClass`, `class_addMethod` and `sel_registerName` are declared. Direct linking fails because the compiler distribution lacks a `libobjc` stub. The typed `dlopen`/`dlsym` probe imports only `libSystem` and passed on both native architectures. |
| Apple frameworks | The tested Core Foundation, AudioToolbox, Core Audio, Core MIDI, Cocoa, WebKit and AUv3 probes lack the required headers and fail their framework link checks. |

The Linux-built Objective-C probe found `NSObject`, registered a selector,
and added a method to a disposable subclass on both Macs. The runner checked
the transferred executable's SHA-256, architecture and `libSystem` import
before launching it. The same loader also found `AudioObjectGetPropertyData`,
`AudioComponentFindNext`, `MIDIEventListInit`, `NSView` and `WKWebView`
in Apple's runtime on both Macs.

The same probe tested a narrow original Core Foundation adapter. Xcode
verified all four function signatures. The cross-built executable called
`CFDataCreate`, `CFDataGetLength`, `CFDataGetBytePtr` and `CFRelease` and
round-tripped the exact bytes on both Macs. This is a usable pattern for
small data interfaces such as the binary state data used in Cell's AU adapter.

For Core Audio, Core MIDI, AppKit and WebKit, the probe verifies symbol
lookup. Device I/O, MIDI packet handling, native views, Audio Unit registration
and plug-in lifecycle still need their own tests.

Build the probe on the cross-build machine and run the resulting executable
on a Mac with the same architecture.

```sh
zig c++ -std=c++20 -target aarch64-macos.15.0 -O2 -nostdlib++ -Wl,-S \
  tools/macos_objc_probe.cpp -o objc-loader-arm64
```

For Intel use `x86_64-macos.15.0`. Run the following signature check with
`-arch x86_64` on Intel. On the Mac, `otool -L` can verify the cross-built
binary imports only `libSystem` before you run it.

```sh
xcrun --sdk macosx clang++ -arch arm64 -std=c++20 -mmacosx-version-min=15.0 \
  -DCELL_VERIFY_XCODE_TYPES -fsyntax-only tools/macos_objc_probe.cpp
```

## Standalone Core Audio and Core MIDI

Configure the SDK with `-DCELL_SDK_MACOS_IO=ON`, build it, and install it
for the desired macOS architecture. A standalone consumer can use
`find_package(Cell CONFIG REQUIRED COMPONENTS MacOSIO)` and link
`Cell::MacOSIO`. The public header is `cell/macos_io.hpp`. The existing
`Cell::AudioDevice` component is also available.

`cell::audio::CoreAudioDevice` uses the system HAL for capture and playback.
It accepts a numeric device ID, or zero to select the system endpoint.
`deviceForUid` resolves a device's stable Core Audio UID. It uses the
device's native rate and float32 stream format. Duplex requires a single
device for both directions. The callback uses Cell's existing interleaved
float32 contract. Open prepares channel conversion buffers off the audio
thread and returns the actual sample rate and buffer size. Reopen the
stream after a device format change. Device rates and buffer sizes remain
under the system's control.

`cell::midi::CoreMidiPort` creates a virtual MIDI 2.0 destination and an
output port. The receive callback delivers Cell UMPs with native host
timestamps. Send takes an explicit host timestamp, where zero requests
immediate delivery. Keep audio and MIDI lifecycle calls on a control thread
and hand received events off to the application without blocking.
The endpoint is visible to other Core MIDI applications.

The independent SDK consumer under `tests/macos_io_consumer` builds with
the installed target, tests playback and capture on the current system
defaults, and routes real UMP events through a Core MIDI virtual destination.
With a software or bit-transparent digital loopback endpoint, pass
`--loopback-uid DEVICE_UID` to test an exact stereo waveform through duplex
I/O. The Xcode ABI check compiles `tests/macos_io_consumer/abi.cpp` with
`-std=c++20 -fblocks -Iinclude -fsyntax-only` on the Mac.

On Apple Silicon (macOS 26.7.3) and Intel (macOS 15.7.9), the native check
verified the SDK declarations, the SHA-256 of each Linux-built executable
and its `libSystem` import. Both Macs passed default-device playback and
capture with restart. Both received MIDI 2.0 note-on, per-note pressure and
note-off UMPs with unchanged words and in order. BlackHole 2ch 0.7.1 returned
all 2,048 stereo frames exactly at 48 kHz on both Macs. BlackHole was a
qualification fixture on the runners. Physical audio interfaces, microphones
and MIDI hardware still need device-level qualification.
[Native I/O qualification](https://github.com/joelmonet/CELL-Framework/actions/runs/48695630428)

## Validate the artifact on a Mac

Run from a Terminal in a signed-in macOS desktop session. Use the matching
architecture on both an Apple Silicon Mac and an Intel Mac. The qualification
script stages the packaged plug-in in its own scan path and starts REAPER with
an isolated offline audio profile. To use playback during setup, supply a
working device profile with `--macos-profile /path/to/reaper.ini`.

```sh
python3 tools/qualify_reaper.py \
  --reaper /Applications/REAPER.app/Contents/MacOS/REAPER \
  --macos-package CellGain-macos.zip --sha256 <hash-from-the-build> \
  --automation --output-dir CellGain-reaper-check
```

Use a new output directory on each Mac. The check verifies the archive and
native slice hashes, verifies REAPER mapped the staged CLAP, checks its saved
plug-in ID, and compares the 48 kHz stereo render to the expected gain on both
channels. The example exercises a three-step automation envelope.
Use `--import-run /path/to/reference` to reopen a previously qualified REAPER
session with the candidate. The reference directory includes `clap.rpp`,
`input.wav`, and `report.json`. Include the saved `clap.wav` to compare the
actual renders over the stable gain regions. For BankedTrim,
use the existing native banked CLAP probe against the staged bundle for preset
and real SysEx checks. The `cell-release-clap` host can verify a saved
BankedTrim baseline against that same bundle without rebuilding the candidate.

REAPER 7.86 loaded the exact Linux-built universal `CellGain` and
`BankedTrim` archives on native Apple Silicon and Intel. Cell Gain saved,
reopened and rendered its three-step gain automation. BankedTrim reopened
r39 projects created in Linux REAPER. Playback was sample-identical over
16,800 stereo frames for the saved state and 15,360 for the automation
comparison. The native CLAP harness also verified all 36 factory entries,
preset recall, SysEx and the four r39 state and preset renders on both
architectures. The Intel runner declined REAPER’s optional administrator
request before the DAW tests.
[Apple Silicon DAW and ABI evidence](https://github.com/joelmonet/CELL-Framework/actions/runs/48699401353/job/149694879684)
· [Intel DAW evidence](https://github.com/joelmonet/CELL-Framework/actions/runs/48701993824)
· [Intel ABI evidence](https://github.com/joelmonet/CELL-Framework/actions/runs/48699401353/job/149694880050)

This build route targets artifact qualification. Developer ID signing,
notarization, quarantine behavior, and host acceptance of a distribution-ready
build need their own validation. Signing changes artifact hashes. Record and
qualify the final signed archive separately.
