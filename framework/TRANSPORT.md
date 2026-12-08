# Host transport availability

`Transport::tempoValid` distinguishes a host-supplied positive, finite tempo
from the numerical fallback (`120`). CLAP, VST3, VST2.4, AAX, AUv2 and AUv3
adapters set it from their host's availability flag or callback result. Missing,
nonpositive or nonfinite host values leave `tempoValid=false`. Offline mode and
the other timeline flags are independent.

Legacy C++ producers retain a default of `true`; a producer without a usable
tempo must explicitly set it to `false`. Consumers must not infer availability
from a BPM value alone. A product may resolve a held or manual clock and mark
the resolved transport valid while separately displaying host availability.
Host BPM values retain their fractional precision. Whole-number custom tempo
entry is a product policy, not a limitation of this API.

Rebuild consumers against matching headers and libraries: the transport layout
changed. Parameter-event segmentation and bounded runtime chunks preserve the
flag. The independently installed `tests/sdk_transport_consumer` fixture builds
CLAP/VST3 adapters using separately supplied official SDKs and checks real
exported callbacks, including missing contexts and invalid tempo values. It
does not qualify VST2.4/AAX hosts or a DAW audio device.

On macOS and iOS, AUv3 reads the host's musical context and transport once
per render block. A processor can receive the tempo, time signature,
project beat and sample positions, playback, recording, loop range, and offline
mode. Beat and sample positions can be zero or negative. Unreported positions
remain unavailable. The render timestamp is used for scheduling and the host's
transport callback supplies the project sample position.

The macOS installed SDK fixture also checks that AUv3 passes those values
through to the processor, advances positions at an automation split, and
handles missing or malformed context.

## Using CELL inside a DAW

CLAP transport events can update the transport at any sample inside a block.
The engine applies an update before rendering that sample, including when
parameter and MIDI events share the same frame. Repeated snapshots at one
frame use the final snapshot. CLAP also supplies the tempo ramp, bar anchor
and beat loop range when available.

`Transport::timeSignatureValid` distinguishes reported meter from the
numerical 4/4 fallback. `barStartBeat` and `barNumber` identify the most recent
reported bar when `barPositionValid` is true. A plug-in can use the same
transport fields across formats. Which fields are available and when they
update depends on the host API. CLAP plug-ins need a separate source for
the project key.

## Using CELL to build a DAW

Use an immutable `MusicalTimeline` at the session sample rate to author tempo,
meter and key. `transportAt(sample, playing)` generates a snapshot with the
current BPM and slope, beat position, meter, bar anchor and optional key.
`nextChangeAfter(sample)` finds the earliest subsequent authored change across
the three lanes. Both queries are safe on the audio thread after preparation.

For each render block, pass the snapshot at its first sample. Prepare a
`TransportEvent` for each authored change inside the block and keep events
ordered by their block-relative frame. Pass the span to `Engine::process` or
`wrapper::Block::transportEvents`. A device runtime accepts up to 4096
snapshots per block and validates the full batch before rendering. A host
also supplies a fresh snapshot at a seek or loop wrap and controls how it
publishes edited timelines. The next-change query covers authored lane
points. Use `meterPositionAt` to locate accents and bars between those points.

`advanceTransport` rebases a snapshot within its continuous segment and
integrates linear tempo across the elapsed sample intervals. While stopped,
the beat position holds. The supplied bar, meter, key and loop range stay
anchored until a new snapshot. Host-synchronized graph LFOs use the ramp and
re-anchor when the host changes beat position.
