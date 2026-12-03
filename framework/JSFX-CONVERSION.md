# Build JSFX effects as CELL plug-ins

`cell_add_jsfx_processor` bundles a portable JSFX effect with the CELL C++
processor interface. CELL's format adapters supply host discovery, audio I/O,
parameter automation and saved parameter state. The effect executes in ysfx's
EEL2 engine. The build embeds the main script and its imports in each plug-in.

## Build the example

Build and install the CELL SDK first. Use a complete
[ysfx checkout](https://github.com/jpcima/ysfx) with its dependencies
initialized. The example uses the static runtime and disables ysfx's plug-in
and graphics builds.

```sh
cmake -S /path/to/cell-sdk/share/cell/examples/jsfx_effect -B build-jsfx \
  -DCMAKE_PREFIX_PATH=/path/to/cell-sdk \
  -DCELL_YSFX_SOURCE=/path/to/ysfx -DCMAKE_BUILD_TYPE=Release
cmake --build build-jsfx --config Release
ctest --test-dir build-jsfx -C Release --output-on-failure
```

The default build produces a CLAP effect. The render check covers sparse
slider IDs, a sample-offset edit, named choices, and reopening CELL state at
a different sample rate. The example has these CMake switches.

| Format | Extra settings |
| --- | --- |
| VST3 | `CELL_JSFX_VST3_SDK=/path/to/vst3sdk` |
| VST 2.4 experimental | `CELL_JSFX_VST2=ON` |
| LV2 | `CELL_JSFX_LV2_SDK=/path/to/lv2` |
| LADSPA | `CELL_JSFX_LADSPA_INCLUDE_DIR=/path/to/headers` |
| DSSI | `CELL_JSFX_DSSI=ON` and the LADSPA, DSSI and ALSA headers |
| AU | `CELL_JSFX_AU_SDK=/path/to/AudioUnitSDK` |
| AUv3 extension | `CELL_JSFX_AUV3=ON` |
| AAX | `CELL_JSFX_AAX_SDK=/path/to/aax-sdk` |

## Check a saved REAPER session

The example also builds **Cell JSFX Tempo Delay** for CLAP and, when its
SDK is supplied, VST3. The effect uses two nested imports for its clock
and delay calculations. On Linux, configure the example with
`CELL_JSFX_REAPER_EXECUTABLE=/path/to/REAPER/reaper` to enable a
release test. Run it in a desktop session or under Xvfb with a working
REAPER installation. If your installation needs a prepared profile to
run unattended, pass `CELL_JSFX_REAPER_PROFILE_INI=/path/to/reaper.ini`.
The test copies settings into a temporary profile and uses dummy audio.

```sh
ctest --test-dir build-jsfx -C Release -L jsfx --output-on-failure --no-tests=error
```

The test saves and reopens one project for each format. It uses a
quarter-note delay saved from an eighth-note factory default, a tempo
change from 120 to 90 BPM, and a stepped wet-mix envelope. It also
calibrates the left and right echoes and releases the calibration
control before saving. The echo gains exercise script-owned scalar and
RAM state on reopen. It compares
the rendered stereo impulses with their expected positions and levels,
then compares the plug-in renders with native JSFX. The limits are
`2e-6` peak and `2e-7` RMS sample error. Run
`reaper_tempo_check.py --help` for an option to retain the project files,
renders and logs.

## Use your own effect

Provide a position-independent ysfx CMake target for the destination
platform. By default the helper links `ysfx::ysfx`. Use `YSFX_TARGET` if your
target has a different name. Python 3 is required during configuration.
Pass `YSFX_VALIDATOR /path/to/ysfx_tool` to compile-check EEL2 during
configuration, including when cross-compiling. Use a host executable
built from the same ysfx revision as the linked runtime.

```cmake
find_package(Cell CONFIG REQUIRED COMPONENTS Core Wrappers)
# Define or import the ysfx::ysfx target before calling the helper.
cell_add_jsfx_processor(my_delay SCRIPT "My Delay.jsfx"
    ID com.example.delay NAME "My Delay" VENDOR "Example Audio"
    VERSION 1.0.0 LV2_URI https://example.com/plugins/delay)
cell_add_clap_plugin(MyDelay_CLAP PROCESSOR my_delay
    ID com.example.delay NAME "My Delay")
cell_add_lv2_plugin(MyDelay_LV2 PROCESSOR my_delay
    URI https://example.com/plugins/delay LV2_SDK "${LV2_SDK}")
```

The same `PROCESSOR` target can be used by CELL's VST3, VST 2.4, AU,
AUv3, AAX, LADSPA and DSSI helpers, or linked into a CELL standalone
application. Each target keeps the usual format SDK, architecture, ID
and signing requirements. The example defaults to portable ysfx code
on Apple. Embed an AUv3 extension in a signed containing app before
installing it. Qualify the resulting bundle in the target host before distribution.

LV2 metadata is generated from the pins and sliders when `LV2_URI` is
set. Omit `DESCRIPTION` from `cell_add_lv2_plugin` to use that metadata
with the same URI. Slider numbers 1–64 become CELL parameter IDs and
`sliderN` keys. Preserve the numbers and the destination plug-in's
format IDs once you ship it. CELL projects and presets save slider values
through its standard state codec. REAPER project and preset import is
outside this converter's profile.

During activation, CELL stages the embedded sources in a temporary
directory, compiles the DSP, and deletes the staged files. The audio
callback reuses the compiled processor, applying changed parameters and
the host's tempo, time signature and transport position where supplied.
Updates can split a host block at an automation point. Test effects that
depend on the exact timing of `@block` or the value of `samplesblock`.

## Bundle JSFX imports

Use unquoted relative `import` paths with forward slashes. Each import
searches the importing file's directory first and then the source root.
The root defaults to the directory containing the main script. Set
`IMPORT_ROOT` on `cell_add_jsfx_processor` for a shared source tree
that contains the main script and its libraries.

Configuration follows nested imports and tracks each file as a build
dependency. It reports missing files, cyclic imports, symbolic links,
and paths that leave the source root. The bundle supports up to 64
files, 32 levels of imports, and 1 MiB of total source. Keep the sliders and I/O declarations
in the main effect. The original file names and paths stay in the
source tree. The exported plug-in carries the resolved sources.

## Save private effect state

In `@serialize`, use `file_var(0, value)` for scalar values and
`file_mem(0, address, count)` for EEL2 RAM. The portable profile
permits those calls only on the project-state stream, handle `0`.
The ysfx implementation of `file_avail(0)` reports write mode as
`-1` and read mode as `0`. It provides no remaining-length count.

The plug-in saves this data in a versioned, checksummed CELL state
record alongside the slider values. The payload holds up to 1 MiB.
Older CELL slider-only saves initialize the script's private data with
its defaults. State restores before activation and survives a
sample-rate change. A running restore prepares a replacement before
publishing it. Audio passes through dry if it arrives while the state
is being captured or published. Plug-in authors should retain private
data across their own `@init` calls when it must survive transport
restarts or host resets.

## Use MIDI in a converted effect

Use JSFX's `midirecv` and `midisend` to handle MIDI 1.0 channel
messages on one bus. Call them from the DSP cycle, usually `@block`.
CELL detects those calls in the main script and its imports and exports
the corresponding input and output ports. Scripts send the events they
want to pass through. CELL preserves event offsets across automation
splits and keeps send order for events at the same sample.

CLAP, VST3, and AUv3 provide both directions through their existing
host adapters. AUv3 selects the music-effect type by default for a
converted MIDI effect. AAX and experimental VST 2.4 currently provide
input. The audio-only AUv2, LV2, LADSPA and DSSI adapters require
scripts without MIDI calls. The build reports an unsupported
combination before producing a plug-in with missing ports.

The buffer is preallocated for up to 4096 short events per processing
segment. On an invalid output or overflow, the converted effect
rejects that MIDI batch so the host adapter can clear held notes.
System messages including SysEx, extra buses, MIDI 2.0, and the JSFX
buffer and string MIDI APIs are outside this profile.

The **Cell JSFX MIDI Velocity** example changes note-on velocity
while letting other channel messages through. Its CLAP host check
verifies note releases, program changes, foreign-port filtering, and
sample-offset automation through the plug-in interface.

## Portable DSP profile

The supported profile is a UTF-8 mono or stereo audio
effect with matching input and output counts. It accepts `@init`,
`@slider`, `@block` and `@sample`, plus visible numeric sliders and
integer choices. Plug-ins can use the host's generic controls or a CELL
Designer editor. File-backed sliders, `@gfx`, string serialization,
REAPER shared memory, script-generated host automation,
and delay compensation are excluded. Configuration diagnoses these
constructs and unsupported metadata. Use ysfx's tool and run the
generated plug-in before release to catch EEL2 compilation errors.

Only bundle scripts you own or are authorized to redistribute. Treat
embedded scripts as trusted DSP code. The profile checker provides
portability diagnostics. It does not sandbox EEL2 or guarantee callback
deadlines. Profile the specific effect, especially when it uses EEL2 RAM
or expensive processing. Preserve the notices for the linked runtime
and its dependencies in your distribution.

For a JSFX that needs to stay inside REAPER and exchange control values
with CELL plug-ins, use the [Session Link bridge](JSFX-SESSION-LINK.md).
