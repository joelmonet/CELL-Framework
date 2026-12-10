# Real-time guard

The guard finds work on the audio thread that can make a plug-in glitch
under load: memory allocation and release, mutex locks, condition-variable
and semaphore waits, and sleeps. It reports where each one happened, so a
problem that only shows up as an occasional click in a busy session becomes a
line in a report.

## Turn it on for a checking build

```cmake
option(MYPLUGIN_CHECK_REALTIME "Report unsafe work on the audio thread" OFF)
cell_add_clap_plugin(MyPlugin_CLAP PROCESSOR my_processor ...)
if(MYPLUGIN_CHECK_REALTIME)
    cell_enable_realtime_guard(MyPlugin_CLAP)
endif()
```

Generated projects have this already: `-DCELL_PROJECT_REALTIME_GUARD=ON`.
`cell doctor --realtime` turns it on for you when it builds the project.

Leave the guard out of release builds. It costs little, but it replaces
`operator new` in the plug-in binary and is meant for checking.

## Read the findings

**Doctor.** Record a session in a DAW or host, then replay it paced like a
real audio device:

```sh
cell doctor MyPlugin --plugin build/MyPlugin.clap --record trace --record-host /path/to/host
cell doctor MyPlugin --plugin build/MyPlugin.clap --replay trace/instance-1/host.celltrace --realtime
```

The report's `realtime.guard` lists each finding. A clean plug-in shows
`"total": 0`:

```json
"guard": {"hooks_installed": true, "total": 18, "findings": [
  {"kind": "allocation", "section": "processor", "count": 10, "bytes": 376},
  {"kind": "deallocation", "section": "processor", "count": 8, "bytes": 0}]}
```

**In code** (any non-audio thread, for example a test or a debug menu):

```cpp
#include <cell/realtime_guard.hpp>
const auto report = cell::realtime::report();
std::cout << report.text();   // or report.json()
cell::realtime::reset();
```

**In a debugger.** Run with `CELL_REALTIME_GUARD=trap` and the guard stops at
each unsafe call (SIGTRAP, or a debugger break on Windows), with the full
stack. `CELL_REALTIME_GUARD=off` records nothing.

## Timing and bad audio

Two more checks use the same sections. They are off unless enabled, and
`cell doctor --realtime` turns both on:

```sh
CELL_REALTIME_CHECKS=timing,audio ./my-test-host     # or in code:
cell::realtime::enable(cell::realtime::checkTiming | cell::realtime::checkAudio);
```

**Timing** records each section's *self* time (time in nested sections is
counted once, in the innermost), its call count, mean and maximum, and the
section-by-section breakdown of the slowest callback seen:

```
Timing: 40 callbacks, mean 132.4 us, worst 1018.6 us
  Misbehaving::filter           96.2%  mean 127.40 us  max 1001.90 us  (40 calls)
  processor                      1.9%  mean 2.51 us  max 9.84 us  (40 calls)
  Worst callback: Misbehaving::filter 1001.9 us (98%); processor 9.8 us (1%); ...
```

The worst-callback breakdown is the one to read when a host reports an
occasional spike: it says which stage made that particular callback slow.

**Audio** scans processor output for NaN, infinity and denormal samples, and
reports the first occurrence (section, callback, channel, frame) and how many
samples were affected. Products can scan inside their own stages to find the
one that first produced a bad value:

```cpp
{ const cell::realtime::Section s("saturator");
  saturator_.process(block);
  cell::realtime::scanAudio(channelPointers, channels, frames); }
```

Detection uses the sample bits, not float comparisons. Callbacks run with
flush-to-zero and denormals-are-zero, so `x != 0` and `fabs(x) < FLT_MIN`
treat a denormal as zero there. That is worth remembering in product code too.

Both checks cost one relaxed atomic read per section and scan when off.
Timing adds two clock reads per section; the audio scan reads each output
sample once.

## Where findings come from

Cell marks the audio thread for you:

| Section | Covers |
| --- | --- |
| `CLAP adapter`, `VST3 adapter` | the format callback before and after the engine |
| `engine` | Cell's own work in `Engine::process` |
| `MIDI input` | pad and controller input processing |
| `processor` | your `Processor::process`, `processSidechain` and `processMidi` |
| `parameter events` | your `parameterChanged` and `parameterGesture` during playback |

Narrow a finding down with your own sections; the name must be a string
literal or otherwise live for the whole run:

```cpp
void process(...) noexcept override {
    { const cell::realtime::Section s("oversampler"); oversampler_.process(block); }
    { const cell::realtime::Section s("convolution"); convolver_.process(block); }
}
```

Code on other threads (worker threads, a custom device callback) can mark
itself with `cell::realtime::AudioThreadScope`. Known-safe work, such as a
lock that provably never waits, can be excused with `cell::realtime::Permit`,
but every Permit hides a possible problem, so use them sparingly.

## What it sees

| Detected | Linux | macOS | Windows |
| --- | --- | --- | --- |
| `new` / `delete` (every form, including STL containers, `std::function`, strings) | yes | yes | yes |
| C `malloc`, `calloc`, `realloc`, `free`, `posix_memalign`, `aligned_alloc` | yes | no | no |
| mutex and read/write locks (`std::mutex`, `std::shared_mutex`, pthreads; Win32 critical sections and SRW locks) | yes | direct pthread calls | yes |
| condition-variable, semaphore and handle waits | yes | direct POSIX calls | yes |
| sleeps (`sleep`, `usleep`, `nanosleep`, `Sleep`, `std::this_thread::sleep_*`) | yes | direct POSIX calls | yes |

- Only calls made by code built into the checked binary are seen. The host,
  other plug-ins and system libraries are never intercepted, and nothing is
  exported:
  - Linux and macOS lock and sleep hooks have hidden visibility. On macOS
    synchronization and sleep calls made inside the system libc++ binary
    are outside the scope of these hooks.
  - Linux C allocation goes through the linker's `--wrap`, which only
    rewrites references inside the plug-in's own link.
  - Windows patches the plug-in module's own import table at load (Win32,
    MSVC STL `_Mtx_lock`/`_Cnd_wait`/`_Thrd_sleep*`, and winpthreads).
  - On Linux the guard also links the plug-in with `-Bsymbolic-functions`,
    so its own `operator new` reaches the hooks.
- Not detected: C allocation on macOS and Windows, Windows delay-loaded
  imports, and file or network I/O.
- Recording is lock-free and allocation-free (a fixed table of 128
  sections), so the guard never causes the problems it reports.

## Validation

- `cell_realtime_guard` runs a real `Engine` with a processor that
  misbehaves on demand. It checks silence for a clean processor and for
  off-thread work, allocation counts and byte sizes, releases, locks,
  sleeps, product sections, parameter-event attribution, permits and exact
  counts from four concurrent audio threads.
- A generated CLAP plug-in built with the guard and replayed by Doctor
  reported zero findings for Cell's whole CLAP audio path. With a per-callback
  heap allocation planted in its processor, it reported exactly that, in
  `processor`.
- CI (`clap-contracts.yml`) builds the generated banked plug-in with the
  guard and fails if Doctor finds anything.
