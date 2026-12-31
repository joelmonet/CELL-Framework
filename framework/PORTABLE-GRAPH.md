# Portable processing graph

A graph document stores stable node IDs, planar audio connections, initial
settings and automation. The same JSON feeds the headless player and an
example standalone process that hosts a Cell Engine and Processor. Both
process local audio files.

```sh
cmake -S framework -B build-graph -DCELL_SDK_EXAMPLES=ON -DCELL_SDK_TESTS=ON
cmake --build build-graph --target cell_graph_demo cell_portable_graph_tests
ctest --test-dir build-graph -R '^cell_portable_graph$' --output-on-failure
build-graph/cell_graph_demo headless examples/portable_graph/example.json input.wav headless.wav
build-graph/cell_graph_demo engine examples/portable_graph/example.json input.wav engine.wav
```

Use a 48 kHz mono or stereo input for the included graph. The automation
changes brightness after half a second and lowers gain after one second.
The demo writes 32-bit float WAV and requires a new destination path.

## Document and playback contract

- Schema `cell.graph.v1` describes one serial audio chain of up to 64 nodes.
  `input` and `output` are reserved endpoints. Node and connection declaration
  order is independent of signal-flow order. Each node preserves the channel
  layout. The player supports up to 64 channels with independent filter memory.
- `gainDb` is a physical level in dB. The low-pass node's normalized
  `brightness` maps exponentially between its explicit `minHz` and `maxHz`.
  The filter uses the SDK's Butterworth low-pass biquad.
- Automation uses absolute integer sample positions from the start of playback
  at the document's sample rate. Events are ordered by sample and applied in
  document order at ties. A change applies to its named sample as a step.
  Block size does not change event timing. Reset returns to sample zero.
- Document parsing, serialization, graph validation and coefficient design
  run off audio. The prepared player processes in place. A sample-rate change
  requires a new session.
- The current schemas omit transport sync,
  automation smoothing and rate conversion. Exact sample comparisons are
  tested within one build. Cross-platform bit identity is unspecified.

## Parallel routing

Use `cell.graph.v2` to split and merge paths. A connection copies planar audio
to its destination. When several routes meet at a node or at `output`, the
player sums them at unity before processing or writing the result. Use gain
nodes to set branch levels. Output is unclipped floating point.

V2 retains the gain, low-pass, and automation definitions from V1. It allows
up to 64 processing nodes and 256 distinct connections. Every processing node
must receive audio from `input` and reach `output`. Feedback cycles and
duplicate links are rejected during parsing. The prepared player allocates
one audio buffer per node and any delay storage off the audio thread, with a
combined 64 MiB sample-storage limit.
Topology and summing order are deterministic across JSON declaration order.

```sh
build-graph/cell_graph_demo headless examples/portable_graph/parallel.json input.wav parallel.wav
```

Routing edits between V2 documents crossfade in `LiveSession`, even if the same
nodes remain in place. Sample positions and automation continue during the
crossfade. Parallel paths share the document's sample rate.

### Fixed latency compensation

A V2 delay node such as `{"id":"lookahead","type":"delay","frames":128}`
adds 128 samples of fixed latency. Valid delay lengths are 1 through 1,048,576
samples per node. The graph aligns every input to the longest incoming path
at each merge, including the final output. Graph latency is available from
`Document::latency()` and `Player::latency()`. Automation positions remain
absolute sample indexes on the running processing clock.

```sh
build-graph/cell_graph_demo headless examples/portable_graph/compensated.json input.wav aligned.wav
```

The demo retains leading latency and flushes it together with the graph's
known finite oversampling tail. Arbitrary DSP tails require separate handling. Live edits must keep the session's output latency. Routing changes
warm the new delay paths under the old output for the graph's latency, then
crossfade. Parameter-only edits retain delay history. Dynamic latency changes
require a new session.

## Live editing

The standalone command-line demo applies a brightness point, changes signal
flow, undoes the graph replacement, and saves the restored document with the
brightness point intact. It renders the transition to a WAV for listening.

```sh
build-graph/cell_graph_demo live examples/portable_graph/example.json input.wav live.wav examples/portable_graph/reordered.json tone saved.json
build-graph/cell_graph_demo headless saved.json input.wav reopened.wav
```

`LiveSession` takes edits from one serialized control producer. The callback
adopts prepared edits at block boundaries. Parameter edits retain filter
memory when node order, IDs and types match. Structural edits crossfade
for 128 samples by default using preallocated scratch audio. Both sides
advance at the same position during the fade, and newer edits wait for
the fade to complete. Retired players are reclaimed on the control thread.

Schedule a brightness point ahead of `nextSample()` to allow time for
preparation and adoption. A late edit catches up to the value on the new
timeline at adoption. The sample clock advances across input loop boundaries.
`document()` returns the latest accepted revision, and `updatePending()`
indicates whether it has been adopted. The last 16 accepted edits can be
undone. Saving the document preserves its timeline. The WAV records the live
transition, which includes filter history and fades from the editing session.


## Inspect controls and write automation

`Document::controls()` returns owning control descriptions keyed by node ID
and parameter name. Gain is measured in dB. Brightness ranges from 0 to 1
and exposes the same exponential cutoff mapping used by playback. Fixed
latency nodes have no automatable control.

```sh
build-graph/cell_graph_demo describe examples/portable_graph/parallel.json
build-graph/cell_graph_demo automate examples/portable_graph/parallel.json edited.json \
  tone brightness 24000 0.65 wet gainDb 24000 -9
build-graph/cell_graph_demo headless edited.json input.wav edited.wav
```

`describe` emits a `cell.graph-controls.v1` JSON report with the graph schema,
sample rate, latency, control ranges and mappings, and existing automation.
For v4 graphs it also reports saved LFOs and modulation routes.
`describe-project` reports the same fields for a saved project.
`automate` takes one or more node, parameter, sample, and value groups. A
single invalid point rejects the whole edit. A successful edit writes a new
graph file using exclusive publication. At equal samples, new points follow
existing points in the order supplied.

Use `Document::withAutomation` for offline edits or
`LiveSession::setAutomation` to queue a batch as one undoable live edit.
Schedule ahead of the session's current sample and allow the prepared edit
to be adopted before its deadline. This interface is available in process
and through the local demo CLI.

## Musical intent controls

V3 keeps the routing and latency rules from V2 and adds an `intents` array.
Each intent has a stable ID, a display name, and bindings to node parameters.
A binding's `atZero` and `atOne` values use the target parameter's units.
They may rise or fall as the normalized control increases. Cell interpolates
linearly between those endpoints by default, then applies the target parameter's usual
DSP mapping. For example, the brightness target still maps exponentially to
cutoff Hz. Azimuth bindings can set `"interpolation": "shortestArc"` to
follow the shorter arc between the endpoints. A binding from +170 to −170
degrees then maps 0.5 to the rear at 180 degrees. For endpoints exactly 180
degrees apart, interpolation follows the sign of `atOne - atZero`.

The included `intent.json` maps **Clarity** to filter brightness and wet gain.
The saved timeline retains intent IDs and normalized values. Cell expands
the bindings during document validation so the audio callback uses the same
prepared events as direct automation. Intent points and direct parameter
points follow document order at equal sample positions. The latest point to
affect a target at that sample takes effect.

```sh
build-graph/cell_graph_demo describe examples/portable_graph/intent.json
build-graph/cell_graph_demo intent examples/portable_graph/intent.json edited.json clarity 48000 0.8
build-graph/cell_graph_demo headless edited.json input.wav edited.wav
```

Use `Document::intents()` to inspect bindings, `Document::withIntent()` to
save a point, or `LiveSession::setIntent()` to schedule one as an undoable
edit. V3 supports up to 32 intents, with up to 64 unique bindings each.
Expanded direct and intent points share the 32,768-event preparation limit.
Existing V1 and V2 documents remain readable.

## Preserve a graph and its source audio

A `.cellgraph` archive carries an editable graph, the original source WAVE,
and optional supporting files. It opens without the original paths, audio
hardware, or a DAW. The renderer uses the archive's sample rate and channel
order. A host can open the same project for editing or playback through
`Cell::AudioFiles` and `Cell::Core`.

Every built-in graph node has a capability identified by its `type` and
integer `capabilityVersion`. An omitted version means **1**, including in
older documents. The archive records the resolved version for every node
ID. Unsupported versions fail during graph parsing. DSP or state changes
that break the meaning of a saved node require a new capability version and
continued support for the old implementation to reopen past projects. The
current v1 contracts cover gain, low-pass, delay, saturation, channel
mapping, stereo pan, azimuth and tremolo. These versions are independent
of the graph document schema. Use `Document::nodeCapabilities()` to
inspect the resolved requirements of an opened graph.

```sh
build-graph/cell_graph_demo headless graph.json input.wav reference.wav
build-graph/cell_graph_demo pack graph.json input.wav song.cellgraph \
  --revision v1.2.3 --asset reference=reference.wav --asset notes=session-notes.txt \
  --tolerance 0.000001 --rms-tolerance 0.0000001
build-graph/cell_graph_demo verify-project song.cellgraph
build-graph/cell_graph_demo manifest song.cellgraph
build-graph/cell_graph_demo render-project song.cellgraph restored.wav
build-graph/cell_graph_demo check-reference song.cellgraph
build-graph/cell_graph_demo extract-graph song.cellgraph editable.json
build-graph/cell_graph_demo extract-wave song.cellgraph original.wav
build-graph/cell_graph_demo extract-asset song.cellgraph SHA256 extracted-file
build-graph/cell_graph_demo replace-graph song.cellgraph edited.json revised.cellgraph
```

Each asset is addressed by the lowercase SHA-256 of its original bytes.
Aliases are case-sensitive logical names. Identical bytes are stored once
per archive, even when several aliases use the asset. The reserved
`source` alias identifies the PCM or float WAVE consumed by the graph. Use
`reference` for a native WAVE with the render's sample rate, channel count,
and frame count. Other aliases preserve arbitrary bytes for future
reconstruction and leave the signal path alone. Keep the source revision
and a copy of that SDK's source with the archive for long-term reconstruction.

`Project::manifest()` exposes the verified manifest. Resolve an alias with
`Project::assetDigest(name)` and open the original bytes with
`Project::openAsset(digest)`. Files are streamed and assets are never
automatically extracted. Keep input files stable during packing and the
archive stable while open. These are control-thread or worker operations.
Save and extraction publish exclusively and discard partial output on
error or cancellation.

`describe-project` still reports the graph's controls and source WAVE
metadata, including the channel mask and Broadcast WAVE time reference.
`replace-graph` and `graph::saveProjectWithGraph` publish a new archive
with the replacement graph, preserving the original source and supporting
assets by digest. An edit detaches the embedded `reference` because it
describes the prior graph. A shared blob survives if another alias uses it.

### File format

The v2 container starts with the eight ASCII bytes `CELLGP02` and three
unsigned 64-bit little-endian lengths. They give the graph JSON size, total
size of the unique asset blobs, and manifest JSON size, in that order.
The payload is UTF-8 graph JSON, UTF-8 manifest JSON, then raw asset blobs
in ascending digest order. The last 32 bytes are the raw SHA-256 of every
preceding byte. To recover the asset table independently, take the keys of
the manifest's `assets` object in lexical order and use their integer values
as the exact byte lengths. Values under `aliases` point into this table.

The canonical `cell.graph-project.v2` manifest records the graph's SHA-256,
node capability versions sorted by ID, the asset table, and the optional
producer revision (empty when omitted). Its `render` object records the recipe,
format, block size, sample rate, channel count and mask, source and output
frame counts, latency, tail, time reference, and peak and RMS limits. It
records the reference SHA-256 when a reference is embedded. Readers verify
every asset digest and check the manifest
against the graph, asset table and source format. The graph limit is 8 MiB,
the manifest limit is 128 KiB, and there are up to 64 aliases in addition to
`source`. An alias is 1–64 ASCII letters, digits, periods, underscores or
hyphens, excluding `.` and `..`.

Older `CELLGP01` files still open. Their eight-byte magic is followed by
two unsigned 64-bit little-endian lengths for the graph JSON and native
WAVE, then those payloads and the same 32-byte checksum. The reader derives
a manifest and source digest for v1 archives. Earlier v2 manifests
without render limits still open and use exact comparison. Saving a graph
replacement writes a v2 manifest with explicit limits.

### Reproduce and compare a saved render

`cell.graph.offline.v1` starts a fresh player at sample zero and uses
512-frame blocks. The last source block ends at the final input frame.
Zero-filled blocks then flush the declared latency and finite tail, and
the output retains leading latency. The DSP uses round-to-nearest and
suppresses denormals on supported processors. Output is a float32 WAVE at
the source sample rate in the source channel order, with its speaker mask
and time reference preserved. An offline render uses the graph's saved
automation and the offline player's tempo behavior, independent of an
active host transport.

```sh
python3 examples/portable_graph/make_archive.py build-graph/cell_graph_demo \
  one-project.cellgraph --revision v1.2.3
build-graph/cell_graph_demo check-reference one-project.cellgraph
build-graph/cell_graph_demo check-reference one-project.cellgraph 0.000001
build-graph/cell_graph_demo check-render one-project.cellgraph external.wav 0.000001
```

Without an override, `check-reference` enforces both archived limits in
linear full-scale amplitude. The peak limit applies to every decoded
sample. The RMS limit applies across all frames and channels and cannot
exceed the peak limit. A peak limit of zero requires bit-exact float32
samples, including the sign of zero. If only `--tolerance` is set during
packing, it supplies both limits. An explicit numeric argument to
`check-reference` or `check-render` applies only that per-sample limit
for the current run.

The JSON result reports both applied limits, maximum and RMS error, and
the first bit difference with zero-based frame and channel indexes.
Sample rate, frame count and channel count must agree. A failed check
returns a nonzero exit status. Math libraries and floating-point
instructions can produce small differences across compiler and CPU
combinations.

SDK clients use `graph::renderProject()`, `graph::compareProjectReference()`
or `graph::compareProjectRender()`.
The Android `GraphRenderer` JNI example calls the same `openProject()` and
`renderProject()` APIs. A headless embedded build can use those APIs or the
same `cell_graph_demo` commands without linking an audio-device backend.

### Verify against a separately retained manifest

Save a trusted copy of the archive's native manifest outside the project.
On recovery, compare it before accepting the embedded reference and its
tolerances.

```sh
build-graph/cell_graph_demo manifest song.cellgraph > trusted.json
build-graph/cell_graph_demo verify-project song.cellgraph --manifest trusted.json
build-graph/cell_graph_demo check-reference song.cellgraph --manifest trusted.json
```

The check compares graph identity, node versions, asset hashes and render
settings, including the saved acceptance limits. It accepts JSON
whitespace and key-order changes. It relies on the external manifest
being retained in a trusted location. SDK clients call
`graph::verifyProjectManifest()` with a verified project and the retained
JSON.

### Cross-target qualification

The `make_archive.py` fixture uses 24,579 stereo source frames, an automated
4× oversampled saturation branch, a latency-aligned dry branch, and an
embedded desktop reference. The archived limits are `1e-6` maximum
absolute error and `1e-7` RMS error. Each tested target reopened the same
archive and rendered 24,675 stereo frames at 48 kHz.

| Runtime | Maximum sample error | RMS error |
| --- | ---: | ---: |
| Native Linux x86-64, GCC 14.2 | 0 | 0 |
| Android 14 x86-64 emulator, NDK r28c CLI | 0 | 0 |
| Android NDK r28c x86-64, static Bionic on the Linux host | 0 | 0 |
| Android NDK r28c ARM64, static Bionic under Cortex-A76 QEMU | 0 | 0 |
| Raspberry Pi 4-class Linux ARM64 under Cortex-A72 QEMU, GCC 13.3 | 0 | 0 |

The table applies to this fixture and the listed environments. It does not
qualify physical phones or Raspberry Pi boards. To reproduce the comparison,
copy the same `one-project.cellgraph` to each system, verify the file's
SHA-256 with the original, and run `cell_graph_demo check-reference
one-project.cellgraph` with that system's build. The CLI needs no audio
hardware. On Android, the matching native executable can run from
`/data/local/tmp` over ADB.

### Opt into multicore playback and rendering

A DAW can create a shared pool while stopped and pass it to a player or a live
session. Existing constructors keep the serial renderer. No pool is created by
default. The project file, parameter IDs, latency and sample clock are unchanged.

```cpp
// A maximum of four threads includes the calling render thread.
auto pool = std::make_shared<cell::graph::RenderPool>(4, 256);
cell::graph::Player player(document, spec, pool);
cell::graph::LiveSession live(document, spec, 128, pool);

// Choose one renderer for the block. Read counters on the processing owner.
const bool accepted = player.process(block, transport);
const auto counts = player.renderStats();
```

The second pool argument is the minimum segment size in frames, default 256.
It applies after automation splits. The example's 128 is the live edit fade
length. Pools accept 1–64 total threads. Use one to force serial execution.
Construct, retire and destroy players and pools off audio. Stop all processing
before destroying a session. One thread owns each player's process and reset
calls. Distinct players may share a pool. A busy pool makes a competing batch
run locally. Replacements and crossfades reuse the session pool.

Preparation groups routed nodes by dependency depth. A node reads only finished
upstream audio. Parallel nodes have disjoint output, delay and control scratch.
They share read-only host input, oscillator and listener curves. The existing
64 MiB graph scratch budget includes concurrent control curves. The output
sum and every intermediate sum retain the serial order. Simple chains, short
segments and non-nearest caller rounding run serially. The processing owner
takes the most expensive estimated node first. Other nodes are claimed in
descending estimated cost. Preparation uses node kind, oversampling, route
count and modulation count as heuristics. No timing probes run per node.
Helpers park while idle. Each barrier finishes before the next level or
automation event.

Use this for offline rendering first. A descheduled helper holding a node
can delay the block. After a short spin the caller can block on an atomic
wait (sleep briefly on standard libraries without atomic wait) to let that
worker run. There is no hard real-time deadline guarantee. In a plug-in, account for the DAW's own track scheduling before
enabling extra threads. Profile the target machine at its actual buffer size.
For cheap graphs or strict callback deadlines, keep the serial default.

```sh
build-graph/cell_graph_demo render-project song.cellgraph mix.wav --threads 2
build-graph/cell_graph_demo profile-project song.cellgraph --threads 2 128 256 512
python3 examples/portable_graph/benchmark_workers.py build-graph/cell_graph_demo
```

The C++ project APIs accept the pool as the fourth argument after the file
work check, for example `profileProject(project, 512, {}, pool)`. The profile
reports the thread budget, `parallelBatches` submitted, `workerNodes` actually
completed by helpers and `busyFallbacks` run locally due to contention. A
submitted batch can finish entirely on the caller. Player counters accumulate
until reset. The benchmark compares byte-identical WAVE output for one, two
and four threads and prints three wall-time runs per configuration. Review
over-budget block counts alongside median processing time.

### Adaptive scheduling

Use the four-argument constructor to let each player choose how many threads
should process independent nodes. Existing pools use fixed scheduling. Without a pool the
player remains serial. Rebuild C++ clients with the matching headers and library
because the player, pool and statistics structures have grown.

```cpp
using namespace cell::graph;
auto pool = std::make_shared<RenderPool>(4, 256, WorkerPriority::normal,
                                         SchedulingPolicy::adaptive);
Player player(document, spec, pool);
```

During preparation, an adaptive player also tries aligning independent
branches at the output. A reverse walk places each producer in the level
immediately before its earliest consumer. This can put expensive effects
behind unequal chains of cheap nodes in the same batch. The candidate must
use no more parallel batches or control scratch spans. The planner simulates
longest-job-first dispatch at every usable team size from two to the pool
limit, capped at the widest level in either plan. It requires at least 6.25%
lower estimated cost at the widest size and no estimated regression at any
smaller size. Serial execution and fixed pools keep their original order.
Mixing within a destination always uses the original route order.

These estimates use node type, oversampling, routing and modulation. They
do not predict worker wakeups, channel splitting or independent width changes
between levels. Planning finishes before control buffers are assigned and
adds no work to the audio callback. Benchmark on the intended machine.

The unit of measurement is a whole dependency level within one automation
segment. This includes the actual cost of waking and joining workers. Each
player prepares a bounded history per level and per power-of-two size range
during construction. For example, 257 through 512 frames share one history.
Each measured level uses two steady-clock reads and bounded arithmetic
on the caller. If outstanding helpers force the caller past its spin budget,
adaptive mode takes one extra timestamp just before waiting. Nodes are never executed twice. Fixed scheduling without a
cutoff still needs no clock reads. No timings enter the project file.

* The minimum frame threshold, rounding requirements and dispatch cutoff apply
  first. Busy-pool and cutoff fallbacks do not train the policy.
* The first argument is the maximum number of participating threads, including
  the caller. A five-thread pool with eight independent nodes can try 1, 2,
  4 and 5. With three nodes the same pool tries at most 1, 2 and 3. The pool
  creates its helpers once. For a smaller team, each helper must claim an
  admission ticket before taking nodes from a shared queue. A late wakeup
  cannot bypass the limit. The caller can also claim remaining work. When jobs
  outnumber threads, the thread taking the final queued node closes admission
  before processing that node. It retires any unused tickets together with
  its own completion. A helper admitted before closure must still finish,
  even if the queue emptied before it could take work. Each helper reports
  completion once for its entire share. A competing player checking whether
  the pool is busy uses a separate cache line from the ticket counters.
* Collect serial samples and allow at least 20 microseconds of estimated
  serial work per participant before trying a width. For example, a level
  estimated at 65 microseconds can try two threads, or three if the limit is
  three. It cannot try four. The estimate uses the current segment length.
* Use the median of the last three measured costs per frame per width.
  At 512 frames or more, if both initial costs represent at least 200 microseconds
  each at the current segment size and the larger is at most 1.25 times the
  smaller, their average is sufficient to start. A third sample replaces this
  provisional estimate with the median. Disagreeing samples still require three
  observations before trusting that width.
* When the latest serial measurement and three-sample median are both below
  20 microseconds, keep up to 15 more segments local without timing them.
  Recheck on the next segment, or sooner if the last measured rate predicts
  at least 20 microseconds at a larger size. A supplied cutoff is still checked.
  This trades a bounded delay in noticing more expensive DSP for fewer clock reads.
* Starting at one thread, consider successively
  wider teams. Moving above the previous preference requires over 15% less
  time than the best smaller candidate so far. Keeping a width at or below
  that preference requires over 5%. Ties favor fewer threads.
* Back off when a team loses to a smaller calibrated team. Compare elapsed
  cost per frame to the best smaller estimate in this level and size range.
  For a trained team, one batch at least 50% slower triggers an immediate
  reduction. A wait-dominated spike may qualify for the short check below.
  Two successive measurements at the same width at least 15% slower also
  trigger it, even during calibration. A single moderate delay does not
  trigger this rule. Normal median selection can still change the preference.
* Intermittent losses also count. If a trained preferred team runs at least
  15% slower than the best smaller estimate three times in its last eight
  measured uses, apply full backoff. This catches a spike every third use
  even when the median stays fast. A byte per level and frame range tracks
  this history. Probes of other widths do not consume a slot. Changing the
  preference clears the history.
* When a batch runs past the host's dispatch cutoff and a smaller team was
  estimated to fit, back off after that batch. The cutoff governs starting
  work. Crossing it does not imply a device underrun. A periodic probe below a
  faster preferred width cannot impose a cap on that preferred width.
* If helpers finish zero jobs on two consecutive measured dispatches of the
  same width, reduce the team even if the caller completed the work quickly.
  A single empty wake is tolerated during normal operation. The first empty
  retry during recalibration restores the cap immediately.
* For a severe slowdown on a previously faster preferred team, check for a
  temporary stall if helpers did useful work, the cutoff was respected, at
  least half the elapsed time went into the final wait and the elapsed time
  before waiting was below 95% of the smaller team's estimate. A cold team,
  an outstanding retry penalty or a recent recovery excludes this check.
  Preserve the trained costs and run a smaller team for one measured batch.
  Retry the suspect width only with headroom above 125% of estimated
  serial cost. The retry must use a helper, finish before the cutoff and beat the
  smaller estimate by more than 5%. On success keep the history and disable
  this exception for the next 16 measured batches. On failure apply full
  backoff. The check changes future choices only. Every claimed job completes.
* Full backoff drops the affected width and wider estimates. Limit the next eight measured
  batches to smaller teams. A retry at least 15% slower immediately extends
  its width's cooldown to 16, then 32, then at most 64 measured batches.
  Recalibration requires enough headroom and fresh timing samples. The retry
  penalty clears after 16 consecutive measured uses of that preferred width.
  A slowdown on a smaller team can lower the cap again. Each measured batch
  advances all outstanding cooldowns at once. For example, if four threads
  are held for 64 batches and two threads fail on the next batch, the caller
  works alone for eight batches. The two-thread team can then recalibrate,
  but the four-thread team still has 55 batches left to wait. No workers
  are created or destroyed when the cap changes.
* When a cap lifts after at least eight consecutive measured uses of the
  preferred serial path, rebuild the smaller teams' stale estimates starting
  with one helper. For example, after a four-thread failure and eight local
  batches, measure two threads again before retrying four. If a smaller
  team remained active, keep its measurements. The usual cost, cooldown
  and headroom rules still apply.
* After 32 consecutive uses of the preferred width, rotate through eligible
  alternatives one at a time. Skip a periodic refresh if the alternative's
  recent peak, scaled to the current frame count, reaches the remaining
  dispatch time. Try the next measured alternative or keep the preferred
  width if none fit. If the supplied cutoff leaves at most 125%
  of estimated serial time, skip probes. Among calibrated widths whose
  last two or three observations all fit strictly inside the time left,
  choose the fastest median. Scale observations to the current frame count.
  If none fit, fall back to the fastest calibrated median. This compares a
  single level against the remaining time. It cannot guarantee that later
  levels or the entire callback finish on time. Without a trained parallel
  option this stays serial. Warm up with headroom if needed.
* Reset clears history and counters. New players learn independently even
  when they share a pool. A one-thread pool cannot dispatch or collect trials.

For segments of at least 512 frames with three or more participating threads,
a dominant oversampled saturator can run as two jobs over disjoint channel
ranges. This requires at least two channels, 4x oversampling or higher, one
undelayed input, no modulation and at least 1.5 times the estimated cost of
the next node. Each channel retains its own filter history. Mixing and events
still wait for the entire level. This optimization does not apply to serial
or fixed scheduling. The caller always owns the first channel
range. A helper processing the second range counts as one job in `workerNodes`.

The profiler records `joinWaitNanoseconds` from just before the caller parks
through the return from the pool, summed across measured levels. This includes
wake-up and final bookkeeping. A long wait can result from a descheduled worker,
uneven work, or both. It cannot establish the operating system's cause.
`joinStallChecks` counts one-batch holds. `joinStallRecoveries` counts
successful confirmations and `joinStallBackoffs` counts rejected checks.
A check can remain pending at the end of a render. Fixed pools collect no
wait timings. Total DSP time and budget misses still include every stall.

In the profiler, `adaptive` indicates the requested policy. `adaptiveSerial`
counts eligible levels deliberately kept local, including calibration.
`adaptiveSwitches` counts changes in preference. `adaptiveBackoffs` counts
full backoffs and failed retries. `unassistedBackoffs` is the subset triggered
by empty wakes. `recurringBackoffs` counts backoffs meeting the three-in-eight
criterion. Reasons can overlap. `cooldownBatches` counts measured decisions
made under a cap, including a one-batch hold. An untimed cheap segment or a busy-pool or expired-cutoff
fallback does not consume a cooldown slot. `parallelBatches` includes
trial submissions. `skippedMeasurements` counts untimed local decisions and
`splitBatches` counts successful batches with channel splitting. The JSON object `widthBatches` lists counts keyed by
requested total threads. For example, `{"1":8,"2":29,"4":3}` reports eight
local and 32 parallel decisions. The C++ equivalent is
`renderStats().widthBatches[width]`. A helper may wake too late to claim work.
Use `workerNodes` to check actual helper activity. Busy and cutoff fallbacks,
below-threshold segments, fixed scheduling and single-node levels contribute
no width samples. The pool capacity stays fixed. Trials can be slower than the current
preference, and a worker holding a node can still delay the render. Start
with offline sessions and check tail latency on the actual recording system.

```sh
build-graph/cell_graph_demo render-project song.cellgraph mix.wav --threads 4 --adaptive
build-graph/cell_graph_demo profile-project song.cellgraph --threads 4 --adaptive --min-frames 64 64 128 256 512
python3 examples/portable_graph/benchmark_workers.py build-graph/cell_graph_demo --adaptive --uneven
```

The benchmark compares fixed (`candidate`) and adaptive passes in alternating
order and checks WAVE hashes across modes and thread counts before profiling.
Omit `--uneven` for equal-cost branches or use `--cheap` for gain-only branches.
Use `--staggered` for four 16x saturators following zero to three unity gain
stages. Use `--reverse` to place the saturators first as a control. Both
graphs automate drive at the same offsets.
Use `--layered` for four parallel chains of three 8x saturators, with
three successive synchronization points and no automation.
Use `--previous-adaptive path/to/older/cell_graph_demo` to compare two
adaptive implementations. The older executable must support `--adaptive`.
Add `--large --trials 5` to compare 256, 512, 1024 and 2048 frames over
five interleaved passes. The default remains three passes at 64 through 512.
Use `--seconds 4` for four seconds of audio per pass (default 1, maximum 60).
Use `--reserve-us 0` to supply the block deadline, or a positive microsecond
value to leave extra time for other work. Omit it for no cutoff. The summary
reports the median of per-pass p99.9 estimates in `medianP999Ms`, and the
maximum observed block time across all passes in `worstMs`. On short runs
the p99.9 estimate can reflect a single slow block.
The benchmark's optional `--min-frames` changes the profiler threshold only.
Each profile starts with cold history. Compare budget misses and individual
trials alongside median DSP totals. The summary includes counts of over-budget
blocks without parallel dispatch, with slow joins and with busy-pool fallbacks.
These categories can overlap. A null count means the older executable did
not report that field.

### Recording and host scheduling

The existing two-argument pool constructor leaves helper scheduling to the
operating system. When the host owns its audio scheduling policy it can opt
in to a native scheduling request. Create the pool off audio, before starting
playback. Registration completes before construction returns.

```cpp
using namespace std::chrono_literals;
auto pool = std::make_shared<cell::graph::RenderPool>(
    2, 256, cell::graph::WorkerPriority::audio);
const auto elevated = pool->elevatedWorkers(); // inspect on the control thread
cell::graph::LiveSession session(document, spec, 128, pool);

// Inside the callback, using an absolute steady_clock deadline from the host.
// Choose a margin using device measurements. 150 us is illustrative.
const auto cutoff = hostDeadline - 150us;
const bool accepted = session.process(block, transport, cutoff);
```

Windows requests MMCSS Pro Audio, macOS requests user-interactive QoS when
the target SDK exposes it, and Linux requests the lowest round-robin real-time
priority on the helper thread. The macOS request does not join an audio workgroup.
An unsupported or denied request leaves the helper at its existing priority.
The reported count covers successful requests only. The pool never elevates
the caller or changes system-wide scheduling policy. Keep OS priority requests
off in plug-ins unless the host supports that arrangement.

The third process argument is the last time to **start** a parallel batch.
It applies to both Player and LiveSession, across event splits and both sides
of a graph transition. On reaching the cutoff, remaining levels run on the
caller in prepared order. The player stops reading the clock for the rest of
that segment and counts each remaining parallel level as a fallback.
The scheduler always finishes work already claimed. It cannot recover
time lost in an earlier level or guarantee completion by the buffer deadline.
The return value still means the block was accepted. The original overloads
skip the clock check.

```sh
build-graph/cell_graph_demo profile-project song.cellgraph --threads 2 --min-frames 64 --reserve-us 150 --audio-priority 64 128 256 512
python3 examples/portable_graph/benchmark_workers.py build-graph/cell_graph_demo --uneven --baseline previous/cell_graph_demo
```

Set profile options before the block sizes. A reserve of 0–1,000,000 microseconds
simulates a cutoff relative to each block's own audio budget. Omit the option
to disable it. A reserve at least as large as the budget makes the cutoff
immediate. The report includes requested and granted scheduling policy,
`deadlineFallbacks` for levels kept local by the cutoff and `slowJoins` for
batches that exceeded the spin budget. Neither counter indicates an underrun.
The benchmark checks identical audio for every build and thread count before
timing, and interleaves the optional previous build with the current one.

### Profile DSP by block size

```sh
build-graph/cell_graph_demo profile-project song.cellgraph 64 128 512
```

With no block sizes supplied, the profiler runs at 512 frames. It makes one
pass through the project for each size and emits a JSON report with total DSP
time, slowest block location, average and peak percentages of the audio time
budget, and the count of blocks above budget. The p99 and p99.9 timings
are nearest-rank upper estimates in nanoseconds from a fixed-size histogram
with 32 bins per power of two above 64 ns. Bins round up by less than 3.125%
plus nanosecond quantization, capped at the measured peak. Fewer than 1,000
blocks make p99.9 equal the peak. The budget for each block is
its actual frame count divided by the sample rate. Partial final blocks and
the declared latency flush are included. Supported block sizes range from
1 to 1,048,576 frames, subject to the graph's prepared-storage limit.

The `slowestBlock` object includes per-block values for `parallelBatches`,
`workerNodes`, `slowJoins`, `joinWaitNanoseconds`, `busyFallbacks` and
`deadlineFallbacks`. The same fields at the top of a run are cumulative.
Only adaptive mode times the wait after the spin budget expires. A zero
wait value in fixed mode gives no evidence about time spent waiting.

`overBudgetWithSlowJoins` and `overBudgetWithBusyFallbacks` count over-budget
blocks with at least one such event. `overBudgetWithoutDispatch` counts
over-budget blocks that submitted no parallel batches. These counts can
overlap. A slow join in a missed block does not establish the cause.
The profiler samples counters after stopping its block timer. Rebuild
clients with matching headers and library for the expanded profile structs.

The timer measures elapsed wall time inside `Player::process`. Preparation,
archive verification, file reads, and report generation are outside the timed
region. Scheduler preemption can still affect the result. This is an offline
profile for comparing graph configurations and block sizes. Measurements of
a DAW callback or physical device need their own run.

SDK clients can call `graph::profileProject()` from
`<cell/graph_project.hpp>`.

### Measuring late starts and missed deadlines

```sh
build-graph/cell_graph_demo profile-project song.cellgraph --paced --serial-cpu --adaptive --threads 4 --reserve-us 150 256
python3 examples/portable_graph/benchmark_workers.py build-graph/cell_graph_demo --reverse --paced --large --trials 1 --adaptive
```

By default the profiler runs as quickly as it can. With `--paced` the offline
driver waits until each block's scheduled start before calling the player.
Frame zero starts the clock after the first read. Frame N is due to start
N / sample rate seconds later, including after a missed deadline. The driver
processes all frames in order to catch up. A partial input block and the
tail flush each get their actual frame budget. Each size and trial takes
roughly the source duration plus the tail, or longer under overload.

With `--reserve-us` the dispatch cutoff is the scheduled end minus the
reserve. Starting late consumes available headroom. Omit the reserve to
measure deadlines without imposing a cutoff. The reserve never changes
the deadline used for accounting. In C++, pass a non-null `PacedProfile*`
after the optional `SerialBlockProfile*` to request pacing.

The `pacing` object is null by default. When enabled, inspect these fields.

- `deadlineMisses` counts blocks finishing after their scheduled end.
  It equals `overBudgetBlocks` plus `lateStartOnly`. The latter counts
  missed blocks whose processing time alone fit the budget.
- `expiredAtEntry` counts misses where the deadline had already arrived
  before processing started. It can overlap either group.
- `longestMissRun` measures consecutive misses. `maxStartDelayNanoseconds`
  includes late wakeups, read or bookkeeping delays and previous overruns.
- `missesWithoutDispatch` and `missesWithSlowJoins` describe the affected
  blocks. A previous block can cause a later block to start late.
- `worstMiss` is null on a clean pass. Otherwise it records the block that
  finished furthest past its deadline, with the same fields as `slowestBlock`,
  plus `startDelayNanoseconds`, `lateNanoseconds` and, with `--serial-cpu`,
  `callerCpuNanoseconds` even if workers participated. The caller clock
  excludes helper CPU. Join wait is part of elapsed processing time.

The benchmark totals counts across trials and retains the largest start
delay and longest run per configuration. Per-trial reports include the
worst miss. Pacing uses the operating system's sleep timer on the offline
driver. Its resolution and scheduling can dominate short buffers. Confirm
suspected underruns with a host or device trace before tuning the audio path.

### Correlating callbacks with Linux scheduling and server underruns

Build `cell_graph_callback_probe` with the desktop SDK examples. This is a
silent diagnostic. It preloads stereo source samples and the graph flush,
runs the adaptive player in memory and writes zeros to any opened output.
It never requests an input device. The digest covers the processed planar
float samples before silencing. Compare it on the same architecture across
thread counts and callback sizes. The callback only records into prepared
storage. JSON serialization and hashing take place after stop.

```sh
cmake -S framework -B build-trace -DCMAKE_BUILD_TYPE=Release -DCELL_SDK_EXAMPLES=ON
cmake --build build-trace --target cell_graph_callback_probe --config Release
build-trace/cell_graph_callback_probe --paced song.cellgraph 4 256 150 > paced.json
```

Arguments after the mode are the archive, thread count (1–64), requested
frames (16–4096) and optional dispatch reserve in microseconds (0–1000000).
Without a reserve the dispatch cutoff is disabled. The adaptive threshold
defaults to 256 frames. Override it with `--min-frames N` (1–4096).
Limit the fixture to 30 seconds, 4194304 frames including the
flush and 65536 callbacks. Exceeding a limit fails the run. With `--paced`
the driver schedules against frame zero. A final partial block has a full
callback period, as it does during device playback. This differs from
`profile-project`, which budgets the file and flush slices independently.

To exercise the output device, enable `CELL_SDK_AUDIO_DEVICE` and supply
the existing device dependency. For example, on Linux with miniaudio 0.11.23

```sh
cmake -S framework -B build-trace -DCELL_SDK_AUDIO_DEVICE=ON -DCELL_MINIAUDIO_INCLUDE_DIR=/path/to/miniaudio
cmake --build build-trace --target cell_graph_callback_probe --config Release
python3 examples/portable_graph/trace_scheduling.py build-trace/cell_graph_callback_probe --pulse song.cellgraph 4 256 150 > pulse.json
```

Use `--device` for the default backend, `--pulse` for PulseAudio or
`--alsa` for ALSA. An unavailable device or incompatible stereo rate fails
the run. Device callbacks can arrive in bursts. They have no synthesized
release timestamp. A reserve applies to the delivered callback period from
entry, shared by all chunks if the backend supplies a larger block.

The `cell.graph-callback-trace.v1` report records the start and end of
processing in monotonic nanoseconds, callback and processed frame counts,
dispatches, helper waits and deadline fallbacks. Linux adds caller CPU
time and endpoint CPU numbers. Only paced Linux runs sample thread context
switches and page faults. Unavailable values are null. The device's own
`callbackOverruns` counts the whole callback including instrumentation
and silence, and can include extra callbacks around stop. PulseAudio
`serverPlaybackUnderruns` counts server notifications during playback,
separate from startup. Windows around notifications are bounded by polls
on the lifecycle thread. A single server underrun can affect several
blocks, or arrive after the associated block. Other backends report null
for those counters. A virtual sink cannot qualify a physical interface.

The optional Linux Python wrapper accepts the same probe arguments. It
samples /proc/stat and, where accessible at the current cgroup root,
cpu.stat about every 4 ms in another process. The `scheduling` section
retains counter changes, maximum sample window, over-budget counts and
the 16 longest calls among missed blocks. `sameCpuStealWindow` requires
matching CPU numbers at entry and exit and an overlapping interval with
an increase in that virtual CPU's steal ticks. It is null for different
or unobserved CPUs. Matching endpoints cannot exclude a migration away
and back. Throttling is cgroup-wide. Sampling, delayed accounting and
counter resolution can all affect overlap. These are associations only.
Compare with direct runs without the sampler and confirm on hardware.

### Measuring recovery after a spike

Reuse an existing `--paced` trace or create a three-level workload.
The offline analysis needs only Python. It works with raw probe output
and traces from the optional Linux sampler.

```sh
python3 examples/portable_graph/benchmark_workers.py build-trace/cell_graph_demo --layered --seconds 10 --pack-only layered.cellgraph
build-trace/cell_graph_callback_probe --paced layered.cellgraph 4 256 150 > paced.json
python3 examples/portable_graph/trace_scheduling.py --analyze paced.json > recovery.json
```

The `cell.paced-recovery.v1` report preserves the run settings and audio
digest. The Linux sampler also includes the same summary in
`scheduling.recovery` for paced runs. Analysis happens after playback.
Device traces lack scheduled releases. For ALSA traces the same command
reports write error context instead, as described below.

- `deadlineMisses` counts callbacks that finished past their scheduled
  end. `overBudget` counts those whose processing alone took longer than
  a full period. The rest are `lateStartOnly`. A finish exactly at the
  deadline is on time. A partial final block gets a full period.
- Among misses, `expiredAtEntry` counts those that started at or after
  their deadline. `previousCallbackActiveAtRelease` counts those where
  processing of the previous block still occupied the caller at the
  scheduled start. These counters can overlap.
- `missRuns` counts sequences of consecutive misses. `longestMissRun`
  and `unrecoveredMisses` give the longest sequence and the length of any
  sequence still open when the trace ended.
- `worstRuns` retains at most 16 sequences, ranked first by miss count,
  then by maximum lateness and finally by earliest occurrence. Compare
  `first` and `peak` (the longest processing time in that sequence).
  Each includes the original callback counters, processing duration and
  start delay. Check `parallelBatches` and `joinWaitNs` before attributing
  a delay to worker coordination.
- `recoveredAtFrame` identifies the first subsequent on-time callback.
  `timeToOnTimeFinishNs` measures from the scheduled start of the first
  missed callback through that on-time finish. Both are null when the
  recording ends before recovery. This measures paced playback catch-up.
  It does not measure device latency or count audible dropouts.

The default PulseAudio path drains the writable area. To compare an
experimental Linux build, configure a separate build directory with
`-DCELL_SDK_EXPERIMENTAL_PULSE_REMAINDERS=ON` and the same device settings.
The probe records this setting in `device.experimentalPulseRemainders`.
The experiment reduced callback overruns on a virtual sink, but some runs
had **more server underruns**. Check both counters before using it.
For playback-only streams with at least three reported periods, this
build can leave a remainder smaller than one eighth of the smaller of the
requested and negotiated periods writable for the next notification.
It services the first write immediately. This avoids issuing very short
extra callbacks while preserving the DSP sample sequence. Duplex streams
still drain the full writable area to keep capture and playback aligned.

### Checking a specific output and qualifying Linux USB playback

Build the desktop examples with device I/O as above. List playback
endpoints without starting them. Pass an exact ID from the same backend
with `--output`. A missing ID is an error. Omitting the flag retains the
backend's default selection.

```sh
build-trace/cell_graph_callback_probe --list-outputs --device
build-trace/cell_graph_callback_probe --list-outputs --alsa
build-trace/cell_graph_callback_probe --list-outputs --pulse
```

Linux ALSA enumeration preserves the existing `:CARD,DEVICE` IDs and adds
`hw:CARD,DEVICE` for numeric pairs. The shorthand can open a mixer. Select
the direct hardware ID for USB qualification. Direct access may require
closing other clients of the interface. The example below assumes card 2,
device 0. Use the listed card and device numbers for the interface under test.
Confirm its vendor and product ID against the intended unit before starting.
Two units of the same model can share those IDs.

```sh
cat /proc/asound/card2/usbid
python3 examples/portable_graph/benchmark_workers.py build-trace/cell_graph_demo \
    --reverse --seconds 10 --pack-only stress.cellgraph
build-trace/cell_graph_callback_probe --alsa stress.cellgraph 4 128 150 \
    --output hw:2,0 --periods 2 --exact-period --min-frames 128 \
    --require-usb 1234:abcd > usb-trace.json
python3 examples/portable_graph/qualify_usb.py build-trace/cell_graph_callback_probe \
    stress.cellgraph usb-results --output hw:2,0 --usb-id 1234:abcd \
    --frames 128 --periods 2 --reserve-us 150 --trials 3
```

For the single trace, `--periods` requests a period count. The backend
can negotiate a different count. `--exact-period` fails unless the backend
confirms the requested frames per period. The Linux probe reads both
`observedPeriodFrames` and `observedBufferFrames` directly from the stream.
PulseAudio reports its minimum request and target queue length. Multiplying
the nominal period count by the period size can overestimate that target.
Neither value measures analog latency. ALSA reports its open PCM parameters.

On desktop Linux, call `Device::linuxPlaybackInfo()` from the lifecycle
thread between open and start and again after stop. It returns an empty
optional when unavailable. The probe checks the stream name and buffers
across both observations. It uses the PulseAudio sink name or ALSA PCM
name as `openedEndpoint`. The command also reports the requested ID
and the name found during enumeration. Other platforms retain these
selection fields without claiming an independently observed endpoint.
Unavailable observations in the trace are null.

`--require-usb` requires a direct ALSA hardware handle, matching card and
device coordinates, the expected PCM name and the specified USB vendor and
product ID from the kernel's card entry. A virtual PCM with a hardware-like
name fails. The first ALSA info query enables counting the pinned miniaudio
0.11.23 backend's write-side EPIPE diagnostics. `alsaWriteEpipeEvents` is
the difference between the two snapshots. It counts reported write errors
before recovery, distinct from callback overruns. It cannot detect every
driver or converter glitch. Recheck this diagnostic when updating miniaudio.

The USB runner creates a new directory, stores each raw trace and writes
`summary.json`. It rotates one, two and four requested threads across
trials, checking the PCM coordinates, observed buffer and period sizes,
rate, processed frames and output hash. The minimum dispatch threshold
is the smaller of 256 and the requested block size. A multicore pass
must show actual helper work in `workerNodes`. Select a parallel graph.
The runner also fails on a missing error counter, a write EPIPE event,
a graph budget miss or a whole callback overrun. A failing check exits
nonzero. The report includes project and executable hashes, per-pass
p99.9 and worst graph times, helper work, and the device callback peak.
Use `--sample-os` for separate runs with the Linux scheduler sampler.
Compare the same device and settings with and without sampling. Hardware
qualification still requires running on the actual unit. The probe is
silent and covers playback only. Round-trip timing needs physical loopback.

### Locating ALSA write errors

```sh
python3 examples/portable_graph/trace_scheduling.py --analyze usb-trace.json > write-context.json
```

The `cell.alsa-write-context.v1` output and each USB qualification run
include `writeContext`. The first 128 reported write errors per device open
carry a steady-clock timestamp and a count of completed callbacks. The
total keeps counting after that limit. The `unrecorded` field covers the
excess, or all errors in an older trace that only supplied a count.

Each entry in `errors` shows the previous and next graph callbacks,
including frame positions, processing and caller CPU times, helper jobs,
slow joins, join wait time and deadline fallbacks. `sincePreviousEndNs`
and `untilNextStartNs` refer to the graph processing boundaries. A missing
neighbor is null. Several failed writes can fall between the same two
callbacks. If the device continues with silence after the graph finishes,
errors after those extra callbacks have no neighboring graph records.

The timestamp marks the backend diagnostic before recovery. The actual
buffer depletion can occur earlier. A callback near a write error may
have finished on time. Check the measured durations and gaps before
drawing conclusions about DSP or scheduling. No device deadlines are
synthesized from these timestamps.

For native code, the stopped `linuxPlaybackInfo()` query arms the ALSA
observer and prepares its storage. After `stop()`, call
`Device::alsaWriteEpipeTrace()` on the lifecycle thread to copy the
records. An empty optional means tracing is unavailable. The same open
device accumulates records across starts. Opening a new stream resets
the count. Successful writes and normal callbacks do no extra tracing.

After a stop, the Linux backend checks for a pending ALSA stop signal
before starting playback, capture or duplex again. This handles an
immediate restart where the preceding worker went idle before the stop
signal arrived. The check runs on the lifecycle thread. The Linux
`cell_graph_usb_playback` test runs the restart fixture against isolated
null PCMs. Build `cell_alsa_restart_tests` alongside the demo and callback
probe when building individual targets for that test.

### Comparing USB playback buffer sizes

```sh
python3 examples/portable_graph/qualify_usb.py build-trace/cell_graph_callback_probe \
    stress.cellgraph usb-sweep --output hw:2,0 --usb-id 1234:abcd \
    --sweep 64 128 256 512 --periods 2 --reserve-us 150 --trials 3
```

Replace the hardware IDs as above. Use either `--frames` for a single
period size or `--sweep` for one to eight distinct sizes. The example
requests 36 passes. Each size gets its own subdirectory, such as `128f`,
with the usual traces and summary. An unavailable period or failed trial
still fails the sweep. Check the top-level `summary.json` for valid
comparisons even when the command exits nonzero.

The `cell.usb-playback-sweep.v1` summary lists `cleanConfigurations` in
order of observed buffer frames, then period frames and thread count.
A size must complete its full matrix. A thread count qualifies only if
all its trials pass. `worstTrialP999Ns` is the largest per-trial p99.9,
and `graphWorstNs` is the largest observed graph processing time. A
change of probe, project, PCM coordinates, sample rate, frame total or
render digest invalidates the comparison. Use the observed buffer size
to choose candidates for a longer run and physical loopback measurement.

### Serial CPU diagnostics

```sh
build-graph/cell_graph_demo profile-project song.cellgraph --serial-cpu --threads 4 --adaptive 256 512 1024 2048
```

Use `--serial-cpu` to compare elapsed time with caller thread CPU time.
The offline profiler samples the CPU clock just outside the elapsed timer.
The `serialCpu` summary covers blocks that never dispatched a parallel batch,
including serial calibration and fallback blocks. A partially parallel block
is excluded even when the caller did all the work. A one-thread run measures
every block. The graph player and live audio callback never read this clock.

The optional `serialCpu` object reports block count, elapsed and CPU totals,
and paired CPU and elapsed times for the longest call (`slowestBlock`) and
highest percentage of available time (`peakBudgetBlock`). Both are null
when no block qualified. `overBudgetPartial` counts misses on blocks shorter
than the chosen size, including a short tail flush. `overBudgetOnCpu` counts
serial blocks exceeding their own audio budget on both clocks. Subtract
that count from `overBudgetWithoutDispatch` to find wall-time misses where
the thread used less than or equal to the budget in CPU time. A large gap
can reflect preemption or waiting. It cannot identify a particular cause.
The clocks have different resolution and reading them costs time. CPU time
can exceed elapsed time, particularly on Windows where thread accounting
can be coarse. Compare totals over repeated runs before drawing conclusions.

The C++ overload of `profileProject` takes a `SerialBlockProfile*` after the reserve.
An unavailable thread clock raises an error when requested. Omitting the
option leaves `serialCpu` null and avoids CPU clock reads. The benchmark
script accepts the same flag when both profiled executables support it.

### Oversampled saturation

V2 and V3 accept a `saturator` node with `driveDb` in [0, 36] and a fixed
`oversampling` factor of 1, 2, 4, 8 or 16. The circuit applies input drive
followed by a tanh waveshaper. For factors above 1, Cell uses its linear-phase
half-band FIR oversampling cascade and compensates parallel paths for its
integer group delay. The declared delays are 0, 32, 48, 56 and 60 samples,
respectively. Frequency response and phase around the filter cutoff are
properties of the selected DSP.

The half-band stages mirror the odd-phase input history to avoid wrapping
indices for every filter tap. Decimation keeps just the 16 even samples
needed for the center tap. This costs 384 extra bytes per stage per channel
(1,536 bytes at 16×) with no additional latency or callback allocations.
Rebuild the SDK and all clients that embed the oversampling classes together
because the in-memory filter layout has changed.

Drive supports sample-timed automation and V3 intent bindings. A parameter
edit retains the oversampling filter history. An oversampling factor is a
structural setting. If changing it alters total graph latency, open a new
live session. The offline renderer, reference checker and profiler include
the declared FIR tail after the graph's latency.

```sh
build-graph/cell_graph_demo describe examples/portable_graph/saturation.json
build-graph/cell_graph_demo headless examples/portable_graph/saturation.json input.wav saturated.wav
```

The **Heat** control in this example increases drive and lowers the wet
branch. Profile larger factors on the intended hardware when choosing a
processing budget.

### Multichannel routing

V2 and V3 accept a `channelMap` node that declares one source per output
slot. Sources use zero-based channel indexes. A repeated index duplicates
a channel, and `null` writes silence. All maps in a graph use the same
width as the source audio. A graph without a map can process any supported
channel count.

For example, the six-channel map `[1, 0, 2, null, 4, 5]` exchanges the first
two channels and silences the fourth. With the standard WAVE 5.1 channel
order, those slots are front left, front right, and LFE. The graph keeps the
original output slot layout, speaker mask, and time reference. With an
unspecified speaker mask, channels are addressed by index.

```sh
build-graph/cell_graph_demo describe examples/portable_graph/surround.json
build-graph/cell_graph_demo pack examples/portable_graph/surround.json input-5.1.wav surround.cellgraph
build-graph/cell_graph_demo render-project surround.cellgraph routed-5.1.wav
```

`Document::requiredChannels()` reports the required width or zero for a graph
without a fixed width. Map edits crossfade in a live session. Changing the
channel count requires a fresh source and playback configuration.

### Stereo position

V2 and V3 accept a `pan` node that places one selected input channel in a
stereo field. Set `source` to 0 for the left input or 1 for the right input.
`pan` ranges from −1 (left) through 0 (center) to +1 (right).

The node replaces its branch with the panned signal. Use a parallel branch
to mix in another source. The left/right power weights are
`(1 - pan) / 2` and `(1 + pan) / 2`, so the selected signal has constant
total power throughout a move. Automation starts at the requested sample
and smooths over 10 ms. Live updates preserve a move in progress when the
routing and selected channel stay the same.

The stereo width is fixed at two channels. The example uses the left input
as the foreground source and binds the panner to an editable **Stereo position**
intent.

```sh
build-graph/cell_graph_demo headless examples/portable_graph/position.json stereo.wav positioned.wav
```

### Surround position

V2 and V3 accept an `azimuth` node that places one selected input channel in
a horizontal speaker layout. Set `source` to the zero-based input channel
and `speakers` to one entry per output channel, in the same order as the audio
channels. Angles are in degrees from −180 to +180, with 0 facing forward and
positive values toward the right. Use `null` to silence a slot such as LFE
on this branch. Provide at least three distinct directional speakers, with
no gap greater than 180 degrees around the circle.

The node distributes the selected signal across adjacent speakers with
equal-power weights. Azimuth automation starts at the scheduled sample and
smooths over 10 ms along the shortest angular path. A live update preserves
the move in progress when the selected source and speaker layout stay the
same. Use parallel branches to mix in other sources or route LFE separately.

Host tools can call `Document::azimuthLayouts()` to recover each azimuth
node's ID, zero-based input channel, and speaker angles in output channel
order. Angles reflect the rendered layout, with the rear normalized to
+180 degrees. Silent slots are empty. The CLI `describe` report exposes
the same information as `azimuthLayouts` when the graph has azimuth nodes,
with silent slots represented by JSON `null`.

The example uses WAVE 5.1 channel order and moves a source across the rear
from +170 through 180 to −170 degrees using a shortest-arc intent binding.

```sh
build-graph/cell_graph_demo headless examples/portable_graph/surround-position.json input-5.1.wav positioned-5.1.wav
```

### Listener orientation

A V3 document can declare `"listenerYaw": 0` at the root to use scene-relative
azimuths. Positive yaw turns the listener right. Every azimuth node subtracts
the same listener yaw from its source position before mapping to speakers.
For example, a source at 0° moves to the listener's left when the listener
turns +90°. Stereo `pan` controls retain their usual meaning.

Schedule turns with an automation point such as
`{"sample": 24000, "listenerYaw": 90}`. The turn follows the shortest arc
over 10 ms. `Document::withListenerYaw` and `LiveSession::setListenerYaw`
schedule equivalent points from an app. To add the same turn from the CLI:

```sh
build-graph/cell_graph_demo listener-yaw scene.json edited.json 24000 90 48000 0
```

The batch API accepts a span of `ListenerYawPoint` values. Points are sorted
by sample, and the last supplied point at a given sample takes precedence.
Cell validates the full batch before publishing one live edit.

Set `"listenerYawCurve": "shortestArc"` at the root to make these points
keyframes. The initial yaw supplies the sample-zero keyframe, and an
explicit point at sample zero takes precedence. The listener reaches each
keyframe at its exact sample and holds the final heading. Editing the
curve during live playback uses the session's topology crossfade.

The CLI `describe` output includes the initial yaw, optional curve, and
saved automation. This model covers horizontal
orientation.

### Shared speaker layout

A V3 scene can put its speakers at the root with
`"speakerLayout": [-90, 0, 90, 180]`. Azimuth nodes that omit `speakers`
inherit this layout. The angles are in output channel order and use the
same validation and silent slots as per-node speaker lists. Explicit
per-node lists can still be used on branches with the same channel count.

`Document::withSpeakerLayout` retargets the shared layout while preserving
source definitions and automation. Moving to a different channel count
requires matching source audio and a new playback configuration. The CLI
`describe` report includes the shared layout and each node's effective layout.


From the CLI, save the replacement speaker angles as a JSON array in a
separate file. The output is a new graph document.

```sh
build-graph/cell_graph_demo retarget scene.json speakers.json retargeted.json
```

For an existing `.cellgraph` project, use `extract-graph` to obtain the
scene and `replace-graph` to save the retargeted graph with the original
embedded WAVE. The replacement must match the embedded channel count.

### Source distance

V3 azimuth nodes can add `"distanceMeters": 2`. The panner applies
`1 / max(1, distanceMeters)` to the source amplitude before steering it
between speakers. Two meters gives half amplitude. Sources at one meter
or closer use unity gain. The field defaults to one meter and accepts
values from zero through 100,000.

A live edit to distance smooths the gain over 10 ms when the routing and
layout match. Retargeting the speakers preserves source distance. This
model applies attenuation only, with no propagation delay or room model.

Declaring `distanceMeters` also enables a distance automation control on
that source. Use the normal `automate` command or bind a musical intent to
`distanceMeters` with endpoints in meters. A distance event changes the
attenuation over 10 ms from the scheduled sample. Distance and azimuth
have independent ramps, and a single intent can bind both.

### Source azimuth keyframes

A V3 azimuth node can set `"azimuthCurve": "shortestArc"` to treat its
azimuth automation as continuous keyframes. The initial azimuth supplies
sample zero, and the last point at any sample wins. The source reaches
each keyframe at its exact sample and holds its final heading. Listener
yaw is evaluated independently and subtracted before panning. Updating
a source curve in a live session uses the session crossfade.

### Distance keyframes

A V3 azimuth node with `distanceMeters` can set `"distanceCurve": "linear"`.
Its distance points become continuous keyframes, with the initial distance
at sample zero and the last point winning at each sample. Cell interpolates
in meters and applies inverse-distance attenuation to each rendered sample.
The source holds its final distance. Live edits use the session crossfade.

### Tremolo modulation

V2 and V3 support a `tremolo` node. For example,
`{"id":"pulse","type":"tremolo","rateHz":5,"depth":0.6}` applies a
5 Hz sine-shaped gain cycle to all channels on its branch. Rate may range
from 0.01 to 100 Hz. The normalized depth ranges from zero (unity throughout)
to one (unity at the top of the cycle and silence at the bottom). Depth
supports direct automation and musical intent bindings with 10 ms smoothing.

The oscillator starts at unity gain on reset. It advances once per sample,
and live edits with an unchanged topology retain its phase. The node adds
zero latency and has no tail.

Run the 48 kHz example with:

```sh
build-graph/cell_graph_demo headless examples/portable_graph/tremolo.json input.wav pulsed.wav
```

## Shared modulation

`cell.graph.v4` adds `lfos` and `modulation` to the v3 document.
Each LFO has a unique `id` and a `rateHz` from 0.01 to 100 Hz. The optional
`waveform` is `sine`, `triangle` or `square`. The optional `phase` sets
the starting point in cycles from 0 to 1, with 1 equivalent to 0.
Omitting both fields preserves the original zero-phase sine. The triangle
starts by rising from zero, and the square is positive for the first half
of the cycle and negative for the second. All shapes follow the absolute
sample clock.

Each route names its `source` LFO, target `node`, `parameter` and signed
`depth`. A gain node takes `gainDb` modulation in decibels (depth from −72
to +72 dB). A tremolo node takes `depth` modulation in normalized units
(−1 to +1). A stereo pan node takes `pan` modulation with a signed depth
from −2 to +2. The combined pan stays in [−1, +1] and uses the node’s
existing equal-power law on its selected source channel. Multiple LFOs can target a parameter. Their offsets are summed
with its automated base value, then clamped once per sample. The source
wave is shared across destinations and uses prepared scratch storage.

[modulation.json](../examples/portable_graph/modulation.json) routes one LFO
to gain, tremolo depth, and stereo pan with independent amounts and polarity.
Existing v1 through v3 documents retain their previous behavior.

Use `Document::withModulationDepths` or `LiveSession::setModulationDepths`
to change existing routes by source, node and parameter. The entire batch
validates before it is saved or published. A live edit uses the session's
crossfade and can be undone in one step. The CLI writes a new graph file.

```sh
build-graph/cell_graph_demo modulation-depth examples/portable_graph/modulation.json edited.json \
  motion level gainDb 3 motion position pan -0.5
```

An azimuth node also accepts `azimuth` modulation with signed depth
from −360 to +360 degrees. The summed offset follows the source's
automated position and wraps around the circle before listener yaw
and speaker mapping are applied. Distance and speaker layout retain
their existing controls.

[azimuth-modulation.json](../examples/portable_graph/azimuth-modulation.json)
adds a triangle LFO to an animated source in a four-channel speaker
layout. Use a 48 kHz, four-channel input for this example.

A saturator accepts `driveDb` modulation with signed depth from −36 to +36 dB.
The combined automated and modulated drive is clamped to [0, 36] dB.
At 2× through 16× oversampling, each host frame's drive is held across
its oversampled subframes. Latency and tail are unchanged.

### Beat-synced LFOs

Use `beatsPerCycle` in place of `rateHz` to follow the graph's saved
`tempoMap`. A beat means one quarter note. For example, 0.5 beats is an
eighth-note cycle. Values from 0.125 through 128 are supported.

The map starts at sample 0, with up to 1,024 strictly increasing sample
positions and tempos from 1 through 1,000 BPM. Each tempo holds until
the next point. The LFO changes speed at that sample while preserving
its accumulated phase. Free-running LFOs keep their specified Hz rate.
The map is stored in the graph and used in both live and offline playback.

[tempo-modulation.json](../examples/portable_graph/tempo-modulation.json)
includes a tempo change partway through an LFO cycle. Both inspector
commands report the saved map.

### Save tempo, meter, and key together

A v4 graph can carry a `musicalTimeline` object with schema
`cell.musical-timeline.v1`. Use either this object or the original
`tempoMap`. Existing tempo maps keep their step timing and render behavior.
The archive stores the musical timeline inside its hashed graph document.

- **Tempo** starts at sample zero. Each point holds its BPM or uses
  `"curve":"linear"` to ramp to the next point. The last point holds.
  Beat-synced LFOs integrate the ramp without resetting phase.
- **Meter** points give a sample, bar number, numerator and denominator.
  Each point anchors a new bar. Optional `groups` add up to the numerator
  and describe accents such as `[2,2,3]` in 7/8. Use `pickupUnits` to
  start with a short bar measured in units of the denominator.
- **Key** points give a sample, tonic pitch class from 0 (C) to 11 (B),
  and a twelve-bit scale mask relative to the tonic. Bit zero includes the
  tonic. A timeline can omit meter or key, and either lane can begin later.

`MusicalTimeline` prepares on the control thread. It offers allocation-free
sample-to-quarter-note and quarter-note-to-nearest-sample queries, plus
current bar, meter grouping, and key lookup. Pass it to
`midi::Tools::processInKey` to map new MIDI 1 notes by the key at their
sample. Their releases still use the routing stored at note-on. Explicit
host transport continues to control host-following LFOs where available.

Open [the example](../examples/portable_graph/musical-timeline.json) in
the Graph Editor to edit the tempo points and ramp curves. The graph keeps
the meter and key lanes on save. You can also replace the saved timeline
with explicit PPQ MIDI tempo, time-signature, and key-signature events.

```sh
build-graph/cell_graph_demo describe examples/portable_graph/musical-timeline.json
build-graph/cell_graph_demo import-midi-timeline graph.json conductor.mid edited.json
```

The import command writes a new v4 graph and leaves existing sample-based
automation at its original samples. For a type-2 MIDI file, supply the
zero-based sequence number as the final argument.

### Host transport

A beat-synced LFO can set `"clock": "host"`. Pass a `Transport` to
`Player::process` or `LiveSession::process` to follow the host's
quarter-note position, tempo and tempo ramp. Play advances phase, stop
holds the reported beat, and a seek or loop reanchors phase. The graph
uses the saved map when host beat position or tempo is unavailable.
The host clock applies to opted-in LFOs. Graph automation still uses
its own sample timeline.

The graph processor example forwards transport from the SDK engine.
CLAP, VST3, AAX, and VST2 adapters expose beat-position validity when
the host supplies it. Rebuild consumers with the updated `Transport`
header and matching SDK library.

### Graph editor

Open [the Graph Editor](../examples/graph_editor/index.html) in a browser
or open that file locally from the SDK archive. Load a v4 graph or use the
included example. The editor previews the LFO cycle and edits waveform,
phase, and route depths. Save a JSON copy for the graph CLI or replace
a graph in an existing `.cellgraph` project. The editor runs locally.

If your browser restricts local HTML files, serve only the editor directory
with `python3 -m http.server 8765 --bind 127.0.0.1 --directory examples/graph_editor`
and open `http://localhost:8765`.

#### Audition a graph

Build the SDK examples, then start the local editor service:

```sh
python3 examples/graph_editor/serve.py --demo build-graph/cell_graph_demo
```

Open the printed URL, load a graph and choose a WAV at the graph's
sample rate and channel count. **Render preview** runs Cell's offline
renderer on the current graph. The player lets you listen and save the
rendered WAV. Rendering uses the graph's saved tempo map. The server
binds to loopback and removes the temporary render files when the
request ends. Audition accepts WAV files up to 32 MiB.

#### Compare two renders

Render a preview and select **Pin current as A**. Change the graph and
render again to produce B. **Listen A** and **Listen B** switch at the
same playback time and retain the play or pause state. These previews
use the same WAV and graph topology. A new graph or source WAV clears
the comparison. **Save rendered WAV** saves the version currently selected.

#### Edit tempo and LFO clocks

Use the LFO's **Clock** control to switch between a free-running Hz rate,
the saved tempo map, and host transport. The editor converts the starting
rate from the map's first tempo when possible, within the supported rate
ranges. A beat-synced clock creates a 120 BPM map when the graph has none.

Open **Saved tempo map** to edit BPM, insert a point at a sample, or remove
a later point. The first point stays at sample zero. The editor rejects
duplicate sample positions and keeps the points in order. Save a JSON
copy or render a new B preview to compare the edit against a pinned A.

#### Edit modulation routing

**Add LFO** creates a free-running source with a unique ID. Set its clock,
rate, waveform and phase in the source panel. **Add route** lists targets
that support modulation and are available for the selected source. Removing
a source also removes the linked routes shown in the button label.
`Revert edits` restores the graph as loaded.

**Undo** and **Redo** step through the last 32 graph edits. A depth slider
drag counts as one edit. Ctrl/Cmd+Z undoes and Ctrl/Cmd+Shift+Z redoes
when focus is outside a field. Editing after an undo clears the redo
branch. Opening a graph starts a fresh history. A pinned A render
stays available while undo and redo change the current graph.

#### Open and save Cell projects

With the local editor service running, **Open graph or project** accepts
a `.cellgraph` containing a v4 graph. Cell checks the project's digest
and loads the embedded WAV into audition. **Save project** downloads
a new `.cellgraph` with the edited graph and the original WAV bytes,
unless you explicitly choose a replacement WAV. **Save copy** still
downloads just the graph JSON. The editor accepts projects with up to
512 KiB of graph data and 32 MiB of embedded audio.

#### Edit parameter automation

Choose a target in **Parameter automation**, then add a sample position
and a value in that parameter's native units. Edit a point to move it,
change its value, or remove it. Cell applies points in sample order and
retains the order of points that share a sample. Undo and redo include
automation edits. Existing intent and listener-yaw events stay in the
timeline when you edit direct parameter points.

The automation timeline plots saved points for the selected parameter
against its native value range. Choose Fit points for an overview or select
a fixed range from 250 ms to 16 seconds. Enter a Start sample or use Previous
window and Next window to navigate. Click the plot to fill the sample field
for the next point, or enter an exact sample in the numeric field. Dashed
lines connect points in sample order, including when a segment spans the
visible window and both points are offscreen. Audio audition plays Cell’s
rendered automation with interpolation, smoothing, and modulation.
Previous point and Next point move the sample cursor between distinct
point positions for the selected parameter. A jump brings an offscreen
point into the visible window and only changes the view and sample field.
Use Locate on a point’s row to jump directly to its sample on the timeline.
Enable Show points in timeline window to filter the list as you page or zoom.
Previous point and Next point still navigate the full lane.
Use Copy value to fill the Add point form from a saved point. Pick a
destination sample and choose Add point to commit the copy.

Drag a plotted point to change its sample and value. The canvas previews
the move until you release it, then records one undoable edit. A canceled
pointer gesture leaves the point unchanged. The numeric fields remain
available for exact edits, including points that overlap visually.
