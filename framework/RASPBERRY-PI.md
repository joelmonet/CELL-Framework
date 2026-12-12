# Build Cell on Raspberry Pi

Use 64-bit Raspberry Pi OS with an arm64 compiler and CMake 3.24 or newer.
The SDK builds natively on the Pi. For releases, build on the same OS
version as the target to match its glibc and C++ runtime.

Install the Linux development dependencies and provide miniaudio 0.11.23,
the official CLAP SDK and a recursive checkout of the official VST3 SDK.

```sh
sudo apt install build-essential cmake pkg-config lv2-dev ladspa-sdk dssi-dev libasound2-dev
cmake -S framework -B build-pi -DCMAKE_BUILD_TYPE=Release \
  -DCELL_SDK_EXAMPLES=ON -DCELL_SDK_TESTS=ON -DCELL_SDK_AUDIO_DEVICE=ON \
  -DCELL_MINIAUDIO_INCLUDE_DIR=/path/to/miniaudio \
  -DCELL_GAIN_LV2_SDK=/usr -DCELL_GAIN_LADSPA_INCLUDE_DIR=/usr/include \
  -DCELL_GAIN_DSSI=ON -DCELL_GAIN_CLAP_SDK=/path/to/clap \
  -DCELL_GAIN_VST3_SDK=/path/to/vst3sdk -DSMTG_CREATE_PLUGIN_LINK=OFF
cmake --build build-pi --parallel 2
ctest --test-dir build-pi --output-on-failure
```

Run the standalone gain processor with a stereo input and output device.
Use headphones and start at low gain. For output-only systems, the tone
mode plays a quiet 440 Hz test signal through the same processor.

```sh
build-pi/gain-example/cell_gain_standalone duplex alsa -18 30
build-pi/gain-example/cell_gain_standalone tone alsa -12 5
```

The command accepts `auto`, `alsa`, `pulse`, and `jack` backends.
A capture interface is required for duplex. Ctrl+C stops the audio stream.
The standalone reference is headless.

Install complete LV2 and VST3 bundles, preserving their internal directories.
Put the CLAP binary in a host CLAP search directory. Install LADSPA and
DSSI binaries into the host's corresponding search directories. Each
host and plug-in must use the same architecture. Cell puts Linux arm64 VST3
binaries in `Contents/aarch64-linux`, including when cross-compiling. REAPER's JSFX reference
is a script and can run in an arm64 REAPER build with JSFX support.
See [the legacy effect instructions](LEGACY-EFFECTS.md) for the bundle
and format details.

To build the gain example with its Designer editor, add `-DCELL_SDK_WEBVIEW=ON`
and `-DCELL_GAIN_LV2_EDITOR_DIR=/path/to/designer-exports` to the CMake command.
Run the editor in an X11 desktop session with GTK 3, WebKitGTK 4.1 and an LV2
host that embeds X11 editors. The [LV2 editor instructions](WEBVIEW.md#bundle-a-designer-editor-in-lv2)
cover the export files, host requirements and meter ports.

To start your own project, install the SDK built on the Pi and use
`cell new PiGain --format lv2 --designer-dir /path/to/exports`. The generated
project builds a native `.lv2` bundle and a standalone WAV renderer. Doctor
checks the module and its meter ports locally. [LV2 project generator instructions](PROJECT-GENERATOR.md#build-a-generated-lv2-bundle)

The [Linux arm64 workflow](../.github/workflows/raspberry-pi-sdk.yml) builds
all five native plug-in formats, exercises an ALSA virtual playback endpoint,
and runs the plug-in host contracts on arm64 Linux. Raspberry Pi OS,
physical audio devices, and individual DAWs require their own runtime checks.


## Build and qualify the Raspberry Pi OS package

The **Raspberry Pi OS ARM64 release** workflow builds Cell Gain using the
official 64-bit Bookworm Lite userland. It produces
`CellGain-raspios-bookworm-arm64.tar.gz` and a SHA-256 sidecar. The archive
contains a VST3 bundle, a headless ALSA standalone, licenses and the test
tools. The build uses the Bookworm runtime and an ARM64 compiler.

On the Pi or in the same ARM64 Pi OS userland, the same build is available
from the source package.

```sh
sudo apt install build-essential cmake ninja-build libasound2-dev python3
bash tools/build_raspberry_pi.sh build-pi dist-pi /path/to/vst3sdk /path/to/miniaudio
```

The workflow tests the VST3 in native ARM64 REAPER under Xvfb using REAPER's
dummy audio driver. It verifies the mapped module, checks the processor UID
and gain envelope after two fresh open and quit cycles, and compares the
three-step stereo render. It also runs the bundled standalone against
virtual ALSA duplex PCM. This exercises the Pi OS userland and application
ABI. The physical interface is tested in a separate job.

### Use an ARM64 VM as a runner

Use an ARM64 Linux VM with Docker and sudo access for importing a read-only
root partition from the verified Raspberry Pi OS image. The VM boots its
own Linux kernel and runs the Pi OS userland in Docker. Register the VM's
ARM64 runner in GitHub under **Settings → Actions → Runners** with the
custom label `cell-pi-build`. Turn on `build_vm` when dispatching the release
workflow. The same container recipe runs on either runner.

Give a Raspberry Pi, or an ARM64 Pi OS environment with the physical
interface passed through, the separate `cell-raspberry-pi` runner label.
Install REAPER 7.86 for Linux aarch64 on its PATH and install Python,
`xvfb`, `xauth` and ALSA utilities. The runner user needs permission to open
the interface. The hardware job is selected with `hardware=true` and takes
the ALSA card and PCM device numbers. Register the labels through GitHub's
runner setup and keep its registration token with the operator.

On your Pi, verify the exact archive and run the same qualification
manually. Connect the interface, set its monitoring level low, and use
`aplay -l` and `arecord -l` to choose a stereo duplex card and PCM device.

```sh
sha256sum -c CellGain-raspios-bookworm-arm64.tar.gz.sha256
tar -xzf CellGain-raspios-bookworm-arm64.tar.gz
xvfb-run -a python3 CellGain-raspios-bookworm-arm64/tools/qualify_raspberry_pi.py \
  --reaper /path/to/REAPER/reaper --alsa-card 1 --alsa-device 0 \
  --seconds 30 --output-dir pi-qualification
```

The hardware report records the ALSA driver, USB vendor/product IDs when
available, the capture and playback PCM nodes the process actually opened,
sample rate, period sizes, and callback counts. It requires both PCM
directions and a complete duplex run. This measures audio delivery at
the driver boundary. Analogue signal integrity and round-trip latency
require a physical loopback measurement.

The release run used the May 2025 Raspberry Pi OS Bookworm Lite image and
verified both packaged AArch64 executables. REAPER 7.86 for Linux aarch64
loaded the exact staged VST3, reopened the saved session twice, and rendered
24,000 stereo frames. The 15,360 measured automation frames met the gain
tolerance. The packaged standalone opened the virtual ALSA duplex endpoint.
The physical job requires a runner with the selected interface attached.
[Build and userland results](https://github.com/joelmonet/CELL-Framework/actions/runs/48841220296) ·
[ARM64 package](https://github.com/joelmonet/CELL-Framework/actions/runs/48841220296/artifacts/16553599157)
