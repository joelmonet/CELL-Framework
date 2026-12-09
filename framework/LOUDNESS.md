# Loudness and true-peak metering

`#include <cell/loudness.hpp>` (header-only, part of `Cell::DSP`) measures
loudness the way broadcast and streaming delivery specifications do. It
follows these standards:
- ITU-R BS.1770-4: K-weighting, channel weights, gating and true peak.
- EBU R 128, with the EBU Tech 3341 meter definition and the EBU Tech 3342
  loudness range.

```cpp
cell::loudness::Meter meter;          // ~200 KB: keep it on the heap or as a member
meter.prepare(sampleRate, 2);         // main thread

meter.process(channels, frames);      // audio thread: no allocation, no locks

auto r = meter.readings();            // any thread, updated every 100 ms of audio
// r.momentary, r.shortTerm, r.integrated (LUFS), r.range (LU),
// r.maxMomentary, r.maxShortTerm, r.truePeak (dBTP), r.samplePeak (dBFS)
```

## Measurements
| Reading | Definition |
| --- | --- |
| Momentary | 400 ms sliding window, updated every 100 ms |
| Short-term | 3 s sliding window, updated every 100 ms |
| Integrated | 400 ms blocks with 75 % overlap; absolute gate -70 LUFS; relative gate 10 LU below the gated mean |
| Loudness range | short-term values gated at -70 LUFS and 20 LU below their mean; 95th minus 10th percentile |
| True peak | 4x oversampling below 88.2 kHz, 2x up to 176.4 kHz, none above; polyphase windowed-sinc, 48 taps per phase |

- **Channels:** L, R and C have weight 1. Ls and Rs have 1.41 (+1.5 dB).
  LFE is ignored.
  - The default layout follows the usual order: L R, then C LFE Ls Rs for
    5.1. Pass a `Channel` list to `prepare` for any other layout.
  - Mono counts as one channel at weight 1.
- **K-weighting** is designed for the actual sample rate from the analog
  parameters BS.1770 gives. At 48 kHz it reproduces the standard's
  coefficient table to 1e-8.
- **Gating** uses fixed histograms (0.01 LU bins from -70 to +10 LUFS) that
  keep exact block energies. Integrated loudness and range therefore cost
  the same after an hour as after a second, and the meter never allocates.
  A gate threshold is resolved to 0.01 LU.
- **True peak** reports the maximum since `reset()`. The oversampling filter
  delays it by about 24 samples, which is not compensated.

## Validation (`cell_loudness`)
- BS.1770 48 kHz filter coefficients match to 1e-8.
- EBU Tech 3341 cases 1–6, including gating cases 3–5 and the 5.0 surround
  case: integrated loudness is within 0.02 LU of the expected value (the
  tolerance is 0.1). Momentary and short-term readings of a steady tone are
  also correct.
- EBU Tech 3342 loudness-range cases 1–4 read exactly 10, 5, 20 and 15 LU
  (the tolerance is 1).
- Case 1 also holds at 44.1, 96 and 192 kHz.
- True peak was checked on sines from 50 Hz to 20 kHz at random phases, at
  44.1, 48 and 96 kHz. The error is -0.08 to 0 dB; Tech 3341's tolerance is
  +0.2/-0.4 dB.
  - A sine at fs/4 sampled 45° off its peaks reads -3.01 dBFS sample peak
    and -0.17 dBTP true peak. The 4x oversampling grid itself can miss the
    true peak by that much.
- Real time: no allocation during `process`. Stereo at 48 kHz costs about
  0.5 % of one core, mostly the true-peak filters.
