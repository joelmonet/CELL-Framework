# Parameter presentation and host events

`Processor::initializeParameters(ParameterBank&)` runs once after parameter and output attachment, during Engine construction. Use it to seed a host-facing bank from product defaults. Preparation must not reapply factory values to recalled controls.

`Processor::parameterChanged(ParamId,double) noexcept` receives accepted host events after the bank has been updated and before rendering the following sample segment. Values have been clamped. Invalid IDs, non-finite values and invalid frame ordering do not reach it. GUI gestures remain explicit Engine begin/value/end events. Never allocate, lock, destroy owned objects, load assets or prepare DSP in this callback.

`ParameterPresentationSource` lets a product expose actual titles, physical ranges, units, choices and visibility for a fixed host ID. Its revision changes when assignment metadata changes. The VST3 controller refreshes metadata and tells the host that titles/values have changed. Presentation queries run on the control thread; they may copy owning strings. They must not mutate audio state.

Products must keep IDs fixed and choose normalized storage independently from physical presentation. Restore module settings before seeding the host bank. Assignment must copy values from the receiving module to its host lanes. A stale lane value must never overwrite a receiving module during assignment. Structural changes require prepared-state publication outside audio; routine controls use already bound atomics. Changes arriving while a candidate is prepared must be transferred to the adopted candidate. Queues must retain the latest pending edit under backpressure.

Studio implements its product-specific 16 assignable module banks and 16 EQ band lanes separately from this SDK. The SDK imposes neither bank count nor module catalog. Inactive lanes are hidden. Ordinary module and extra-band controls apply on the sample boundary; structural modes are prepared on a worker. A module's current settings and group identity remain the saved-state authority.

`parameter_hooks_tests.cpp` checks construction order, seeded recall defaults, valid/clamped events at the correct sample boundary, GUI-event separation, repreparation and callback allocation/destruction. Product tests separately cover bank assignment, extra bands, graph handoff and host GUI gestures. Native Windows host qualification remains separate from Windows binaries run through Wine.

Keep the owning snapshot alive while iterating borrowed spans, nodes or string views. In C++20, passing a temporary owner through an accessor does not keep it alive for a later range loop. Tests must retain a named session/document before reading its nested parameter vectors. The Windows EQ menu test explicitly retains its saved-state owner.

## Negotiating a change in plug-in delay

Implement `HostLatencyPreparation` from `<cell/host_latency_preparation.hpp>` to opt in.
Prepare replacements off the audio thread. Keep the running graph, aligned dry history
and `Processor::latency()` consistent. Expose the newest target through
`requestedHostLatency()`. A saved request can differ from the running state.

- CLAP requests a restart for a changed target. Keep the reported delay fixed during
  activation and prepare the latest accepted state on reactivation.
- VST3 uses processor/controller messages and polls on a control timer even with
  the editor closed when the host supplies the required timer support. A latency
  query on the initialization thread outside audio can call `acceptHostLatency(expected)`.
  Recheck the target and publish only an already prepared graph. Reject stale requests
  and backpressure. Swap at the next audio boundary and reclaim retired graphs off audio.
  Timeout-based publication is disabled by default. A host restart request alone
  does not establish that the host has realigned its tracks.

## Timing events within a graph

Use `<cell/compensated_automation.hpp>` only when the graph owner knows the signal
path. Schedule once per event. Leave ordinary host events at their supplied offsets.
For a change at sample 77 with 40 samples of upstream delay and 24 in the current
node, the input control changes at 117 and the output control at 141.

Give each node a prepared `CompensatedAutomation<N>`. Pass the absolute event sample,
including its block offset, to `schedule`. Handle false by retaining the change for
retry or coalescing it. Drain before processing each block into a nonthrowing sink
with space for up to 2*N events. Input wins ties. At a graph swap use `adopt` once
for matching instances and parameter schemas. Define explicit policies for seeks,
stopped flushes and unrelated preset loads. Never run two schedulers on the same edit.

## Mapping editor gestures

Implement `EditorAutomationMapping::hostEditorEdit` to project editor edits onto
stable public lane IDs. Return an empty optional for an internal edit. Keep the
mapping fixed through begin, value and end, even across reassignment. The product
owns physical-unit conversion, value seeding and lane titles. Host playback stays on
the normal parameter path and must not be echoed as an editor gesture.

With `CELL_SDK_TESTS=ON`, run `ctest -R '^cell_daw_latency$'` in the build directory
for the SDK contract. Check the resulting plug-in separately in the intended host
with the editor both open and closed.
