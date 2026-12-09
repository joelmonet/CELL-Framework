# DSP hot reload

Change DSP code, rebuild, and hear the change in the running host. The host
and the plug-in stay loaded, and the editor and parameter values don't move.
This is for development builds only. Ship release builds with the processor
linked in directly.

## Set up

In the DSP sources, export the processor:
```cpp
#include <cell/hot_reload.hpp>
struct MyProcessor final : cell::Processor { /* prepare, reset, process ... */ };
CELL_HOT_RELOAD_EXPORT(MyProcessor)
```

Where the product creates its processor:
```cpp
std::unique_ptr<cell::Processor> cell::plugin::createProcessor() {
#if CELL_HOT_RELOAD
    return std::make_unique<cell::HotReloadProcessor>(CELL_HOT_RELOAD_LIBRARY);
#else
    return std::make_unique<MyProcessor>();
#endif
}
```

In CMake, for development configurations:
```cmake
if(MY_PRODUCT_HOT_RELOAD)
    cell_add_hot_reload(my_processor SOURCES dsp.cpp LINK Cell::DSP)
endif()
```

To pick up a change, rebuild the module target (`cmake --build . --target
my_processor_hot_dsp`). The running plug-in picks it up within a quarter of
a second.

## What happens on a rebuild

1. **Watch.** A watcher thread polls the library file. It loads a change
   only after the file has looked the same for one poll, so a library the
   linker is still writing is never loaded.
2. **Copy.** It copies the library to a new temporary path and loads that
   copy:
   - The dynamic loader would hand back the already-loaded copy for the
     same path.
   - Windows locks a loaded DLL, which would block the next build.
3. **Prepare.** It checks the ABI. The library must be built against the
   same Cell headers; `hotReloadAbi()` covers the sizes of the types that
   cross the boundary. It then creates the processor, attaches the host's
   parameter bank and output, and calls `prepare` with the current sample
   rate and block size. All of this happens off the audio thread.
4. **Swap.** The audio thread switches to the new processor at the start of
   its next block with one atomic exchange. Nothing is allocated or locked
   on the audio thread.
5. **Keep old copies.** Old libraries stay loaded for a few more reloads,
   then their processors are destroyed and their copies deleted. The last
   copies are removed when the processor is destroyed.

## What carries over, and what doesn't
- **Carries over:** parameters (values, automation, the editor), because
  they live in the Engine's bank, not the processor.
- **Starts fresh:** state inside the processor, such as filter memories,
  delay lines and envelopes, as after `reset()`.
- **Refused, with the old DSP left running:** a library that fails to load,
  lacks `CELL_HOT_RELOAD_EXPORT`, has a mismatched ABI, or whose
  constructor or `prepare` throws. `lastError()` says why, and
  `generation()` counts the swaps.
- **Processor interface changes:** if the new code changes `latency()`,
  `tail()` or `routesMidi()`, the host learns about it only on its next
  query. Restart the host after such a change.
- **Interface headers:** changing a header shared by the editor and the
  DSP, or the parameter list, needs a normal rebuild of the plug-in.

## Validation (`cell_hot_reload`)
The test builds one module source three ways: gain 0.5, gain 0.25, and a
wrong ABI. It replaces the file under a running audio thread that processes
through an Engine, and checks:
- The first load happens at construction, and rebuilt libraries are swapped
  in.
- A host parameter (+6 dB trim) still applies after a reload.
- A non-library file and an ABI mismatch are refused, with the running DSP
  untouched.
- A storm of 30 rebuilds 15–45 ms apart settles on the last build.
- The audio thread never allocates.
- Temporary copies are removed.

It passed 8 runs out of 8.
