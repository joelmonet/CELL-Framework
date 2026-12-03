# Original offline pitch shifting

`<cell/pitch_shift.hpp>` provides `cell::pitch::OfflinePitchShift`, an original
Apache-2.0 C++20 implementation. It uses Cell's original FFT and standard C++.
It contains no Signalsmith, JUCE or externally copied pitch-shifting code.

This operation transposes a whole signal by a constant ratio while retaining its
source sample count and origin. It is not individual-note separation, a general
time-stretcher, a vocal pitch detector, or an independently formant-preserving
vocal resynthesizer. Band Aide's monophonic vocal renderer remains a separate
original engine. Spectral-envelope transposition and voice formant preservation
must not be conflated.

```cpp
#include <cell/pitch_shift.hpp>

cell::pitch::ShiftConfig config;
config.sampleRate = sampleRate;
config.ratio = std::exp2(semitones / 12.0);
config.channels = channels;
config.lowestSourceHz = reviewedLowestPitchHz; // 0: unknown
config.workspaceLimitBytes = admittedWorkerBytes; // 0: allocator policy

// Construct on a preparation worker, never in the audio callback.
cell::pitch::OfflinePitchShift engine(config);
bool complete = engine.render(frames,
    [&](std::size_t channel, std::uint64_t frame) {
        return immutableResidentSource[channel][frame];
    },
    [&](std::size_t channel, std::uint64_t frame, float value) {
        privateOutput[channel][frame] = value;
    },
    [&] { return cancelled(); });
if (complete) publishPreparedOutput(); // otherwise discard privateOutput
```

Preparation allocates the transform, spectral/phase state, channel evidence and
overlap rings. `requiredWorkspaceBytes(config)` gives a conservative overflow-
checked capacity account without allocating. A nonzero caller allowance is
enforced before allocation. Workspace depends on the analysis window and
channel count, not the duration of a capture. Output ownership/budgeting belongs
to the caller and is additional to this workspace. There is no track-count,
session-duration or fixed sample-count ceiling. Allocator/addressing and physical
frequency resolution remain real constraints.

Prepared rendering performs no internal heap allocation or deallocation. It is
an offline worker operation, not a live 128-frame pitch effect. Read callbacks
must support repeated random access to immutable resident or prepared cached
audio. Do not perform a host/file read for every sample. The engine checks
cancellation between frames and bounded inner loops; an individual prepared FFT
is not interrupted halfway. Callbacks may throw. A false result or exception can
leave private output partially written, so callers must never publish it.
Instances have one worker owner and reset processing state for each render.

The transform is centered on the source clock. Peaks receive instantaneous-
frequency phase increments, and their spectral neighborhoods share a phase
rotation. Analytic neighborhood phase retains modulation that a single long-
window bin would flatten. Fractional spectral translations use an eight-tap interpolation kernel.
Out-of-band destinations are discarded rather than folded into the audible
band. Joint peak evidence is normalized independently for each input channel,
so a loud channel cannot suppress a quiet independent source. Channels retain
their own complex samples; they are not summed or replaced by a correlation
threshold. Shared rotations preserve local interchannel phase relationships.
This is not a guarantee that a physical microphone delay can be inferred or
maintained for every new frequency without additional recording context.

`protectAperiodic` defaults to true. Aperiodic channels retain their original
spectral phase and source origin instead of inventing tonal grains from noise.
`protectTransients` also defaults to true. Sparse sample impulses are separated
as source-clock residuals using neighboring waveform evidence. Energy onsets
divide analysis spans, so a future pluck is not introduced before its original
onset by a long window. Short holds/blends protect attacks at those divisions.
These are signal-model policies, not universal source separation. Disable them
explicitly for creative full-spectrum transformations and qualify that result.

The physical window retains sixteen cycles of a reviewed lowest input/output
pitch, with a 180 ms minimum; unknown context uses 360 ms. Transform padding
refines translation interpolation, not physical resolution. Low notes, closely
spaced voices, fast glides, dense attacks and very short spans still require
real-audio evaluation. No claim of matching or exceeding Vovious follows from
generated-tone tests or an unchanged source clock.

The SDK contract checks exact unity, deterministic reuse, prepared allocation-
free processing, independent quiet channels, stereo polarity, protected noise,
impulse/mixed-attack sample origin, no output before a source pluck, vibrato depth,
Nyquist downshifts, alias rejection, cancellation,
short clips and a 64-bit virtual capture without allocating the full recording.
Band Aide's whole-chord regression additionally checks 12/44.1/48/96 kHz, chord
voices, low-pitch hints and fixed output length. Comparative quality and timing
receipts accompany the handoff. They are not complete host/device or musical-
quality qualification.
