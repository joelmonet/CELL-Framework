# Hosting plug-ins

`Cell::Hosting` (`#include <cell/plugin_host.hpp>`) loads other plug-ins into
a Cell product or app. Use it for effect chains, a plug-in that hosts
others, a test bench, or a standalone app with an insert slot. CLAP is
supported today. The API has no CLAP types in it, so VST3 can be added behind
it.

```cpp
using namespace cell::hosting;

auto found = scan(defaultSearchPaths());              // CLAP_PATH, then system folders
std::string error;
auto plugin = HostedPlugin::load(found[0].file, found[0].id, error);
plugin->activate(48000, 1, 512);

// audio thread
plugin->process(inputs, outputs, frames, midi, &transport);

// main thread, 30-60 times a second
plugin->idle();
for (auto [id, value] : plugin->takeParameterChanges()) showInUi(id, value);
```

## Threads

| Call | Thread |
| --- | --- |
| `process`, `outputMidi` | audio thread only |
| everything else | the thread that called `load` (main) |

- **No allocation or locks in `process`.** Event storage is sized in
  `activate`. Parameter changes cross threads through fixed-size lock-free
  queues.
- **`setValue` while processing:** the change is queued and reaches the
  plug-in at the start of the next `process` call.
- **`setValue` while not processing:** the change is flushed to the plug-in
  at once (`params.flush`).
- **Changes the plug-in makes** (from its editor or its own automation) come
  back through `takeParameterChanges`.
- **What `idle()` runs:**
  - The plug-in's `request_callback`.
  - Its timers (`timer_support`, which CLAP editors on Linux use).
  - Flushes it requested.
  - Parameter rescans.
  - Restarts. A restart waits until the audio thread has stopped processing
    the plug-in.
- **`deactivate()`** is called after the audio thread has stopped. If
  processing had started, `stop_processing` is called there.

## What is covered
- **Scanning:**
  - `describe(file)` lists the plug-ins in one `.clap` without creating any.
  - `scan(folders)` searches folders recursively; macOS bundles are treated
    as files.
- **Modules:** a `.clap` loaded by several instances is initialised once and
  released with the last one.
- **Audio:** main audio input and output ports. A missing input reads
  silence, and inputs and outputs may share buffers.
- **Events:**
  - Parameter values in and out.
  - MIDI in (3-byte messages and SysEx) and MIDI out (3-byte messages).
  - Transport: tempo, beat and seconds timeline, time signature,
    play/record and loop.
- **State:** `saveState` and `loadState`. `takeStateDirty` reports
  `mark_dirty`.
- **Latency and tail:** read through their extensions. A latency or port
  change triggers a restart.
- **Editor:**
  - Embedded with `openEditor(parent, scale)`: X11 on Linux, HWND on
    Windows, NSView on macOS.
  - Resized by the host with `resizeEditor`.
  - Requests from the plug-in come through `takeEditorResize`.
- **Logging:** set `CELL_HOST_LOG=1` to print the plug-in's log messages.

## Not yet
- **VST3 hosting.** It needs the VST3 SDK, which this build environment
  does not have.
- **Ports and events:**
  - Side-chain and auxiliary audio ports.
  - 64-bit processing.
  - Note expressions and CLAP note events. MIDI goes in as MIDI events.
  - Parameter modulation.
- **Editors:** floating editors, and the Linux `posix-fd` extension.
  Cell's own CLAP editors use timers.
- **Crash isolation.** A plug-in that crashes takes the host with it.
  Out-of-process hosting would be a separate project.

## Validation
`cell_plugin_host` builds the gain example as a CLAP plug-in, with its native
editor, and hosts it. The test covers:
- Describe, scan, `CLAP_PATH` order, and refusal of an unknown id.
- Parameter info and value text.
- Processing on a separate audio thread: unity gain, then a -6 dB change
  queued into `process`, which halves the signal. Global `operator new` is
  counted, and the audio thread allocates nothing.
- State save, a flush while inactive, load, and reactivation at another
  rate.
- Two instances sharing one module, with the first destroyed first.
- On X11, the editor embedded in a host window as a child, kept alive by
  `idle()` timers, resized, then closed.
