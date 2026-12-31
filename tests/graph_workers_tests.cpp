// SPDX-License-Identifier: Apache-2.0
#include <cell/portable_graph.hpp>
#include "allocation_watch.hpp"
#include <atomic>
#include <bit>
#include <cfenv>
#include <cstring>
#include <iostream>
#include <numeric>
#include <thread>

namespace {
using namespace cell;
using namespace cell::graph;
constexpr ProcessSpec spec{48000, 512, 4};

// Multiple simultaneous readers of the same node. Unequal arrival times,
// serial islands and two independent destinations feeding the final mix.
constexpr auto routed = R"({
 "schema":"cell.graph.v4","sampleRate":48000,
 "nodes":[{"id":"source","type":"gain","gainDb":-8},
          {"id":"a","type":"saturator","driveDb":3,"oversampling":4},
          {"id":"b","type":"saturator","driveDb":5,"oversampling":4},
          {"id":"c","type":"delay","frames":7},
          {"id":"left","type":"lowpass","brightness":0.6,"minHz":200,"maxHz":8000},
          {"id":"right","type":"gain","gainDb":-9}],
 "connections":[{"from":"input","to":"source"},
   {"from":"source","to":"a"},{"from":"source","to":"b"},{"from":"source","to":"c"},
   {"from":"a","to":"left"},{"from":"b","to":"left"},{"from":"c","to":"left"},
   {"from":"b","to":"right"},{"from":"c","to":"right"},
   {"from":"right","to":"output"},{"from":"left","to":"output"}],
 "intents":[],"automation":[{"sample":37,"node":"a","parameter":"driveDb","value":7},
   {"sample":37,"node":"b","parameter":"driveDb","value":8},
   {"sample":512,"node":"right","parameter":"gainDb","value":-2}],
 "tempoMap":[{"sample":0,"bpm":120}],
 "lfos":[{"id":"x","beatsPerCycle":0.25,"clock":"host"}],
 "modulation":[{"source":"x","node":"a","parameter":"driveDb","depth":2},
               {"source":"x","node":"b","parameter":"driveDb","depth":-3}]
})";
constexpr auto spatial = R"({
 "schema":"cell.graph.v4","sampleRate":48000,"listenerYaw":15,
 "listenerYawCurve":"shortestArc","speakerLayout":[0,90,180,-90],
 "nodes":[
  {"id":"a","type":"azimuth","source":0,"azimuth":-45,"azimuthCurve":"shortestArc","distanceMeters":1,"distanceCurve":"linear"},
  {"id":"b","type":"azimuth","source":1,"azimuth":90,"azimuthCurve":"shortestArc","distanceMeters":2,"distanceCurve":"linear"}],
 "connections":[{"from":"input","to":"a"},{"from":"input","to":"b"},
  {"from":"a","to":"output"},{"from":"b","to":"output"}],
 "intents":[],"automation":[{"sample":101,"listenerYaw":-30},
  {"sample":521,"node":"a","parameter":"distanceMeters","value":4},
  {"sample":840,"node":"b","parameter":"azimuth","value":-80}],
 "lfos":[{"id":"x","rateHz":5}],
 "modulation":[{"source":"x","node":"a","parameter":"azimuth","depth":28},
               {"source":"x","node":"b","parameter":"azimuth","depth":-45}]
})";

void check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

template<class Renderer>
void parity(Renderer& serial, Renderer& parallel, unsigned blocks,
            DispatchCutoff cutoff = DispatchCutoff::max()) {
    AudioBuffer<float> x(4, 520), y(4, 520);
    Transport host;
    host.playing = host.beatPositionValid = true;
    host.tempoIncrement = .002;
    constexpr unsigned sizes[]{512, 1, 7, 63, 128, 257, 511, 0};
    for (unsigned n = 0; n < blocks; ++n) {
        host.beatPosition = double(n % 13) / 12;
        for (unsigned c = 0; c < 4; ++c)
            for (unsigned i = 0; i < 520; ++i)
                x.block().channel(c)[i] = y.block().channel(c)[i] =
                    float(int((i * 19 + n * 3 + c) % 97) - 48) / 256;
        const auto count = sizes[n % std::size(sizes)];
        check(serial.process(x.block().slice(3, count), host), "serial render");
        cell_test::allocations = cell_test::deletions = 0;
        cell_test::audio = true;
        const bool ok = parallel.process(y.block().slice(3, count), host, cutoff);
        cell_test::audio = false;
        check(ok && !cell_test::allocations && !cell_test::deletions, "caller heap activity or failed render");
        for (unsigned c = 0; c < 4; ++c)
            check(!std::memcmp(x.block().channel(c), y.block().channel(c), 520 * sizeof(float)),
                  "sample or guard mismatch");
    }
}

void testTiming() {
    // Synthetic costs make the policy deterministic even on a single core.
    cell::graph::detail::LevelTiming timing;
    constexpr unsigned frames = 256;
    constexpr double ample = 1e9;
    for (unsigned i = 0; i < 48; ++i) {
        check(timing.select(frames, 2, ample) == 1, "cheap work woke helpers");
        timing.observe(1, frames, 12000);
    }
    for (unsigned i = 0; i < 2; ++i)
        timing.observe(1, frames, 100000);
    check(timing.select(64, 2, ample) == 1, "ignored actual segment duration");
    for (auto cost : {60000., 800000., 60000.}) {
        check(timing.select(frames, 2, ample) == 2, "missing parallel trial");
        timing.observe(2, frames, cost);
    }
    check(timing.select(frames, 2, ample) == 2, "one outlier reversed preference");
    for (unsigned i = 0; i < 3; ++i)
        timing.observe(2, frames, 90000);
    check(timing.select(frames, 2, ample) == 2, "missing hysteresis");
    for (unsigned i = 0; i < 2; ++i)
        timing.observe(2, frames, 110000);
    check(timing.select(frames, 2, ample) == 1, "slow pool retained");
    unsigned trials = 0;
    for (unsigned i = 0; i < 66; ++i) {
        const auto width = timing.select(frames, 2, ample);
        trials += width == 2;
        timing.observe(width, frames, width == 2 ? 50000 : 100000);
    }
    check(trials == 2 && timing.select(frames, 2, ample) == 2, "workers failed to recover");
    for (unsigned i = 0; i < 32; ++i) {
        check(timing.select(frames, 2, ample) == 2, "unexpected serial probe");
        timing.observe(2, frames, 50000);
    }
    check(timing.select(frames, 2, ample) == 1, "stale serial estimate");
    check(timing.select(frames, 2, 1000) == 2, "unsafe serial probe near cutoff");

    cell::graph::detail::LevelTiming fast, noisy, cheap;
    for (unsigned width : {1u, 2u, 4u}) {
        for (int i = 0; i < 2; ++i) {
            check(fast.select(2048, 4, ample) == width, "long block calibration");
            fast.observe(width, 2048, 1600000. / width);
        }
    }
    check(fast.select(2048, 4, ample) == 4, "stable pairs ignored");
    noisy.observe(1, 1024, 400000);
    noisy.observe(1, 1024, 800000);
    check(noisy.select(1024, 4, ample) == 1, "unreliable pair accepted");
    noisy.observe(1, 1024, 410000);
    check(noisy.select(1024, 4, ample) == 2, "median ignored");
    for (int i = 0; i < 3; ++i) cheap.observe(1, 1024, 12000);
    for (int i = 0; i < 15; ++i)
        check(cheap.skipMeasurement(1024), "missing low-cost fast path");
    check(!cheap.skipMeasurement(1024), "skipped periodic sample");
    cheap.observe(1, 1024, 220000);
    check(!cheap.skipMeasurement(1024), "failed to leave low-cost path");

    // All pool limits including odd sizes, with a clear speedup per step.
    for (unsigned limit = 2; limit <= 64; ++limit) {
        cell::graph::detail::LevelTiming sizes;
        unsigned expected = 1;
        for (;;) {
            for (int i = 0; i < 3; ++i) {
                check(sizes.select(frames, limit, ample) == expected, "trial width out of order");
                sizes.observe(expected, frames, 2000000. / expected);
            }
            if (expected == limit) break;
            expected = std::min(limit, expected * 2);
        }
        check(sizes.select(frames, limit, 1) == limit, "ignored fastest measured size");
        for (int i = 0; i < 300; ++i) {
            const auto width = sizes.select(frames, limit, ample);
            check(width >= 1 && width <= limit, "trial above cap");
            sizes.observe(width, frames, width == 2 ? 50000. : 2000000.);
        }
        check(sizes.select(frames, limit, 1) == 2, "failed to shrink to two threads");
    }

    cell::graph::detail::LevelTiming skew;
    for (unsigned width : {1u, 2u, 4u, 8u}) {
        for (int i = 0; i < 3; ++i) {
            check(skew.select(frames, 8, ample) == width, "skew calibration");
            skew.observe(width, frames, width == 1 ? 400000 : width == 2 ? 200000 : 190000);
        }
    }
    check(skew.select(frames, 8, ample) == 2, "unnecessary wide dispatch");
    check(skew.select(frames, 8, 150000) == 4, "tight headroom ignored");
    for (int i = 0; i < 3; ++i) skew.observe(1, frames, 50000);
    check(skew.select(frames, 8, ample) <= 2, "ignored falling workload");
}

void testBackoff() {
    using cell::graph::detail::LevelTiming;
    constexpr unsigned frames = 512;
    constexpr double ample = 1e9;
    LevelTiming trained;
    for (unsigned w : {1u, 2u, 4u}) {
        for (int n = 0; n < 3; ++n) trained.observe(w, frames, 1200000. / w);
    }
    check(trained.select(frames, 4, ample) == 4, "four-thread baseline");
    auto stall = trained;
    const auto hit = stall.observe(4, frames, 950000);
    check(hit.backedOff && hit.changed && stall.select(frames, 4, ample) == 2,
          "severe loss did not immediately demote");
    check(stall.select(frames, 4, 200000) == 2, "cutoff bypassed backoff");
    check(trained.select(frames, 4, ample) == 4, "unrelated level affected");

    // A losing retry must not trigger repeated or wider probes in the next
    // blocks. On expiry only a fresh measurement with headroom can recover.
    unsigned attempts = 0;
    for (unsigned hold : {8u, 16u, 32u, 64u, 64u}) {
        for (unsigned n = 0; n < hold; ++n) {
            const auto w = stall.select(frames, 4, ample);
            check(stall.coolingDown() && w <= 2, "cooldown ended early");
            stall.observe(w, frames, 1200000. / w);
        }
        check(!stall.coolingDown() && stall.select(frames, 4, 800000) == 2,
              "unsafe recovery probe");
        check(stall.select(frames, 4, ample) == 4, "no recovery trial");
        if (++attempts == 5) {
            check(!stall.observe(4, frames, 300000).backedOff, "successful retry penalized");
            check(stall.select(frames, 4, 800000) == 2, "single good trial promoted");
            stall.observe(4, frames, 300000);
            check(stall.select(frames, 4, 800000) == 4, "fresh samples did not restore width");
            break;
        }
        check(stall.observe(4, frames, 720000).backedOff, "failed retry not suppressed");
    }

    auto empty = trained;
    check(!empty.observe(4, frames, 300000, ample, false).backedOff, "one empty wake penalized");
    empty.observe(4, frames, 300000, ample, true);
    check(!empty.observe(4, frames, 300000, ample, false).backedOff, "empty wake streak not cleared");
    const auto unused = empty.observe(4, frames, 300000, ample, false);
    check(unused.unassisted && unused.backedOff && empty.select(frames, 4, ample) == 2,
          "repeated unused helpers retained");
    for (int n = 0; n < 8; ++n) empty.observe(2, frames, 600000);
    check(empty.observe(4, frames, 300000, ample, false).unassisted, "empty retry retained");

    // A short recovery keeps the previous penalty. A sustained one clears it.
    for (unsigned good : {3u, 20u}) {
        auto intermittent = trained;
        intermittent.observe(4, frames, 1050000);
        for (int n = 0; n < 8; ++n) intermittent.observe(2, frames, 600000);
        for (unsigned n = 0; n < good; ++n) intermittent.observe(4, frames, 300000);
        check(intermittent.observe(4, frames, 1050000).backedOff, "recurring stall ignored");
        for (int n = 0; n < 8; ++n) intermittent.observe(2, frames, 600000);
        check(intermittent.coolingDown() == (good == 3), "penalty reset too soon or too late");
    }

    auto noise = trained;
    check(!noise.observe(4, frames, 730000).backedOff &&
          noise.select(frames, 4, ample) == 4, "one moderate outlier caused backoff");
    noise.observe(4, frames, 300000);
    check(!noise.observe(4, frames, 730000).backedOff, "isolated losses counted as consecutive");
    auto repeat = trained;
    repeat.observe(4, frames, 730000);
    check(repeat.observe(4, frames, 730000).backedOff && repeat.select(frames, 4, ample) == 2,
          "consecutive losses not suppressed");

    auto late = trained;
    check(late.observe(4, frames, 660000, 650000).backedOff &&
          late.select(frames, 4, ample) == 2, "missed cutoff with viable alternative");
    check(!trained.observe(4, frames, 660000, 500000).backedOff,
          "blamed width when no narrower team could fit");
    auto collapse = trained;
    collapse.observe(4, frames, 1000000);
    check(collapse.observe(2, frames, 2100000).backedOff &&
          collapse.select(frames, 4, ample) == 1, "did not fall back to caller");

    LevelTiming cold;
    for (int n = 0; n < 3; ++n) cold.observe(1, frames, 100000);
    check(!cold.observe(2, frames, 250000).backedOff, "single cold outlier caused backoff");
    check(cold.observe(2, frames, 125000).backedOff &&
          cold.select(frames, 8, ample) == 1, "widened after losing calibration");
    cold = {};
    check(!cold.coolingDown() && cold.select(frames, 8, ample) == 1, "reset retained cap");
}

void testOverlappingBackoffs() {
    using cell::graph::detail::LevelTiming;
    constexpr unsigned frames = 512;
    constexpr double ample = 1e9;
    for (unsigned limit = 3; limit <= 64; ++limit) {
        const auto narrow = std::bit_floor(limit - 1);
        const auto serial = 600000. * narrow;
        LevelTiming level;
        for (unsigned width = 1; ; width = std::min(limit, width * 2)) {
            // A clamped final width must also beat the promotion margin.
            const auto cost = width == limit ? 300000. : serial / width;
            for (int i = 0; i < 3; ++i) level.observe(width, frames, cost);
            if (width == limit) break;
        }

        // Repeatedly fail the wide team until it earns a 64-batch hold.
        for (unsigned delay : {8u, 16u, 32u, 64u}) {
            check(level.select(frames, limit, ample) == limit, "missing wide retry");
            check(level.observe(limit, frames, 1000000).backedOff, "wide failure ignored");
            if (delay == 64) break;
            for (unsigned n = 0; n < delay; ++n) level.observe(narrow, frames, 600000);
        }
        // The first of those 64 measured batches forces a second, shorter
        // hold. Its eight smaller batches must count towards both timers.
        check(level.observe(narrow, frames, 2000000).backedOff, "narrow failure ignored");
        for (int n = 0; n < 8; ++n) {
            const auto width = level.select(frames, limit, ample);
            check(width < narrow, "narrow hold bypassed");
            level.observe(width, frames, serial / width);
        }
        for (int n = 9; n < 64; ++n) {
            const auto width = level.select(frames, limit, ample);
            check(width <= narrow, "short hold erased long hold");
            if (n == 9) check(width == narrow, "narrow team could not recalibrate");
            level.observe(width, frames, serial / width);
        }
        check(!level.coolingDown() && level.select(frames, limit, 800000) == narrow &&
              level.select(frames, limit, ample) == limit, "wide hold expired incorrectly");
    }
}

void testSerialRecovery() {
    using cell::graph::detail::LevelTiming;
    constexpr unsigned frames = 512;
    constexpr double ample = 1e9;
    for (unsigned limit = 3; limit <= 64; ++limit) {
        LevelTiming level;
        // A wide team wins, but no smaller team pays for itself. After
        // a loss the entire hold runs on the caller, leaving stale helpers.
        for (unsigned w = 1; ; w = std::min(2 * w, limit)) {
            const double cost = w == limit ? 400000 : w == 1 ? 2000000 : 2100000;
            for (int n = 0; n < 3; ++n) level.observe(w, frames, cost);
            if (w == limit) break;
        }
        check(level.select(frames, limit, ample) == limit, "wide team was not preferred");
        check(level.observe(limit, frames, 3400000).backedOff, "missing wide hold");
        for (int n = 0; n < 8; ++n) {
            check(level.select(frames, limit, ample) == 1, "serial hold ended early");
            level.observe(1, frames, 2000000);
        }
        check(level.select(frames, limit, 2200000) == 1, "recalibration near cutoff");
        check(level.select(frames, limit, ample) == 2, "jumped straight to wide retry");
        auto bad = level;
        bad.observe(2, frames, 2600000);
        check(bad.select(frames, limit, ample) == 2, "one cold result granted expansion");
        check(bad.observe(2, frames, 2800000).backedOff &&
              bad.select(frames, limit, ample) == 1, "expanded past a losing recovery team");
        // Restore capacity one measured step at a time, including clamped widths.
        for (unsigned w = 2; w < limit; w *= 2) {
            for (int n = 0; n < 2; ++n) {
                check(level.select(frames, limit, ample) == w, "recovery skipped a team");
                level.observe(w, frames, 600000);
            }
        }
        check(level.select(frames, limit, ample) == limit, "recovery never reached original width");
    }

    // An isolated serial spike leaves the median low. Do not refresh on
    // the caller when the recent peak would miss the supplied cutoff.
    LevelTiming refresh;
    for (double ns : {1000000., 1800000., 1000000.}) refresh.observe(1, frames, ns);
    for (int i = 0; i < 36; ++i) refresh.observe(2, frames, 500000);
    check(refresh.select(frames, 2, 1800000) == 2, "unsafe serial refresh");
    check(refresh.select(frames, 2, 1800001) == 1, "safe serial refresh blocked");
    check(refresh.select(768, 2, 2000000) == 2, "refresh peak did not scale");

    LevelTiming rotate;
    for (double ns : {1000000., 1800000., 1000000.}) rotate.observe(1, frames, ns);
    for (int i = 0; i < 3; ++i) rotate.observe(2, frames, 500000);
    for (int i = 0; i < 36; ++i) rotate.observe(4, frames, 250000);
    check(rotate.select(frames, 4, 1800000) == 2, "safe alternate refresh skipped");
    rotate.observe(2, frames, 1900000);
    for (int i = 0; i < 36; ++i) rotate.observe(4, frames, 250000);
    check(rotate.select(frames, 4, 1800000) == 4, "forced an unsafe refresh");
    check(rotate.select(frames, 4, ample) == 2, "refresh lost once headroom returned");
}

void testTailRisk() {
    using cell::graph::detail::LevelTiming;
    constexpr unsigned frames = 512;
    constexpr double ample = 1e9;
    LevelTiming trained;
    for (unsigned w : {1u, 2u, 4u})
        for (int n = 0; n < 3; ++n) trained.observe(w, frames, 1200000. / w);

    auto noisy = trained;
    check(!noisy.observe(4, frames, 730000).backedOff, "one jitter sample evicted team");
    check(noisy.select(frames, 4, ample) == 4, "ample headroom lost preference");
    check(noisy.select(frames, 4, 730000) == 2, "unsafe recent peak ignored");
    check(noisy.select(frames, 4, 730001) == 4, "safe recent peak ignored");
    check(noisy.select(frames, 4, 500000) == 4, "no team fits, use fastest median");
    check(noisy.select(768, 4, 1000000) == 2, "peak did not scale with frames");
    for (int i = 0; i < 3; ++i) noisy.observe(4, frames, 300000);
    check(noisy.select(frames, 4, 700000) == 4, "expired peak retained");

    // Neither two consecutive losses nor a majority in the last three.
    auto bursts = trained;
    for (int i = 0; i < 2; ++i) {
        check(!bursts.observe(4, frames, 730000).backedOff, "premature jitter backoff");
        for (int j = 0; j < 2; ++j) bursts.observe(4, frames, 300000);
        check(bursts.select(frames, 4, ample) == 4, "lost stable median");
    }
    auto expired = bursts;
    for (int i = 0; i < 2; ++i) expired.observe(4, frames, 300000);
    check(!expired.observe(4, frames, 730000).backedOff, "counted ninth-oldest observation");
    auto boundary = bursts;
    boundary.observe(4, frames, 300000);
    check(boundary.observe(4, frames, 690000).recurring, "ignored eighth observation");
    // A probe of another width does not erase the evidence.
    bursts.observe(2, frames, 600000);
    const auto hit = bursts.observe(4, frames, 730000);
    check(hit.recurring && hit.backedOff && hit.changed, "periodic losses survived");
    for (int i = 0; i < 8; ++i) {
        check(bursts.select(frames, 4, ample) == 2, "early return after jitter");
        bursts.observe(2, frames, 600000);
    }
    check(bursts.select(frames, 4, 1500000) == 2, "trial inside safety margin");
    check(bursts.select(frames, 4, 1500001) == 4, "recovery probe blocked");
    for (int i = 0; i < 3; ++i) bursts.observe(4, frames, 300000);
    check(!bursts.observe(4, frames, 730000).recurring, "stale losses after retraining");

    LevelTiming cold;
    for (int i = 0; i < 3; ++i) cold.observe(1, frames, 400000);
    check(cold.select(frames, 4, 490000) == 1, "risky cold probe");
    check(cold.select(frames, 4, 510000) == 2, "safe cold probe suppressed");
}

void testJoinStalls() {
    using Timing = cell::graph::detail::LevelTiming;
    using Stall = Timing::Stall;
    constexpr double ample = 1e9;
    constexpr unsigned frames = 512;
    Timing trained;
    for (unsigned width : {1u, 2u, 4u})
        for (unsigned i = 0; i < 3; ++i) trained.observe(width, frames, 1200000. / width);

    // Equal elapsed times, but only the first was dominated by join delay.
    auto stalled = trained;
    const auto event = stalled.observe(4, frames, 1100000, ample, true, 800000);
    check(event.stall == Stall::checking && !event.backedOff && stalled.coolingDown(),
          "isolated join discarded trained costs");
    check(stalled.select(frames, 4, ample) == 2, "missing one-batch hold");
    stalled.observe(2, frames, 600000);
    check(!stalled.coolingDown() && stalled.select(frames, 4, 800000) == 2,
          "unsafe confirmation with tight headroom");
    check(stalled.select(frames, 4, ample) == 4, "failed to probe previous team");
    auto isolated = stalled;
    check(isolated.observe(4, frames, 300000).stall == Stall::recovered &&
          isolated.select(frames, 4, ample) == 4, "failed to recover useful helpers");
    auto work = trained;
    check(work.observe(4, frames, 1100000, ample, true, 100000).backedOff,
          "long DSP treated as wait");
    auto deadline = trained;
    check(deadline.observe(4, frames, 1100000, 1000000, true, 800000).backedOff,
          "missed cutoff was forgiven");
    auto unused = trained;
    check(unused.observe(4, frames, 1100000, ample, false, 800000).backedOff,
          "no useful work on stalled width");

    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        auto failed = stalled;
        const auto update = scenario == 0 ? failed.observe(4, frames, 1100000, ample, true, 800000)
                          : scenario == 1 ? failed.observe(4, frames, 600000)
                                          : failed.observe(4, frames, 300000, ample, false);
        check(update.backedOff && update.stall == Stall::rejected,
              "failed confirmation retained width");
        for (int n = 0; n < 8; ++n) {
            check(failed.coolingDown() && failed.select(frames, 4, ample) == 2, "short backoff");
            failed.observe(2, frames, 600000);
        }
        check(!failed.coolingDown(), "excessive backoff");
    }
    auto again = isolated;
    for (int i = 0; i < 15; ++i) again.observe(4, frames, 300000);
    check(again.observe(4, frames, 1100000, ample, true, 800000).backedOff,
          "recurring wait escaped guard");
    for (int i = 0; i < 16; ++i) isolated.observe(4, frames, 300000);
    check(isolated.observe(4, frames, 1100000, ample, true, 800000).stall == Stall::checking,
          "guard did not expire");
    check(isolated.observe(2, frames, 2000000).backedOff &&
          isolated.select(frames, 4, ample) == 1, "narrow team failure left unsafe probe");
}

void testBranchAlignment() {
    // {a, g}, {b, c} can become {g}, {a, b, c} when the last two jobs
    // share a lane cheaply enough even if the pool backs off to width two.
    const std::string graph = R"({
      "schema":"cell.graph.v4","sampleRate":48000,
      "nodes":[{"id":"a","type":"saturator","driveDb":3,"oversampling":4},
               {"id":"b","type":"saturator","driveDb":4,"oversampling":4},
               {"id":"c","type":"saturator","driveDb":5,"oversampling":2},
               {"id":"g","type":"gain","gainDb":-6}],
      "connections":[{"from":"input","to":"a"},{"from":"input","to":"g"},
        {"from":"g","to":"b"},{"from":"g","to":"c"},{"from":"a","to":"output"},
        {"from":"b","to":"output"},{"from":"c","to":"output"}],
      "intents":[],"automation":[{"sample":271,"node":"a","parameter":"driveDb","value":8}],
      "lfos":[{"id":"x","rateHz":5}],"modulation":[)";
    const auto plain = Document::parse(graph + "]}");
    // Concurrent a and b would double the peak number of control spans.
    const auto modulated = Document::parse(graph + R"(
      {"source":"x","node":"a","parameter":"driveDb","depth":2},
      {"source":"x","node":"b","parameter":"driveDb","depth":-3}]})");
    const auto verify = [&](const Document& doc, unsigned width, SchedulingPolicy policy, unsigned batches) {
        auto pool = std::make_shared<RenderPool>(width, 16, WorkerPriority::normal, policy);
        Player reference(doc, spec), candidate(doc, spec, pool);
        parity(reference, candidate, 1, DispatchCutoff::min());
        check(candidate.renderStats().deadlineFallbacks == 2 * batches, "wrong dependency levels");
        reference.reset();
        candidate.reset();
        parity(reference, candidate, 96);
        const auto history = candidate.renderStats();
        check(history.parallelBatches + history.adaptiveSerial == 61 * batches, "branch batches");
    };
    verify(plain, 3, SchedulingPolicy::adaptive, 1);
    verify(plain, 2, SchedulingPolicy::adaptive, 1);
    // Three equal saturators would win at width three but lose at two.
    auto equal = graph;
    const std::string factor = R"("oversampling":2)";
    equal.replace(equal.find(factor), factor.size(), R"("oversampling":4)");
    verify(Document::parse(equal + "]}"), 3, SchedulingPolicy::adaptive, 2);
    verify(plain, 3, SchedulingPolicy::fixed, 2);
    verify(modulated, 3, SchedulingPolicy::adaptive, 2);
}

void test() {
    testBranchAlignment();
    testTiming();
    testBackoff();
    testOverlappingBackoffs();
    testJoinStalls();
    testTailRisk();
    testSerialRecovery();
    for (auto threads : {0u, 65u}) {
        try { RenderPool invalid(threads); throw std::runtime_error("accepted invalid width"); }
        catch (const std::invalid_argument&) {}
    }
    auto pool = std::make_shared<RenderPool>(4, 16);
    const auto doc = Document::parse(routed);
    Player a(doc, spec), b(doc, spec, pool);
    check(a.latency() == b.latency() && a.latency(), "latency changed");
    parity(a, b, 160);
    const auto stats = b.renderStats();
    check(stats.parallelBatches == 202 && !stats.busyFallbacks, "level or event boundaries");
    std::cout << "batches=" << stats.parallelBatches << " workerNodes=" << stats.workerNodes << '\n';
    a.reset(); b.reset();
    check(!b.renderStats().parallelBatches, "reset retained stats");
    parity(a, b, 8, DispatchCutoff::min());
    const auto late = b.renderStats();
    check(late.parallelBatches == 0 && late.deadlineFallbacks == 12 &&
          !late.workerNodes && !late.slowJoins, "expired cutoff dispatched work");
    parity(a, b, 16, std::chrono::steady_clock::now() + std::chrono::minutes(1));
    check(b.renderStats().parallelBatches == 20 && b.renderStats().deadlineFallbacks == 12,
          "eligible work did not resume");
    check(!pool->elevatedWorkers(), "normal pool requested audio priority");
    Player c(doc, spec, std::make_shared<RenderPool>(1));
    Player d(doc, spec, std::make_shared<RenderPool>(2, 513));
    parity(c, d, 8);
    check(!c.renderStats().parallelBatches && !d.renderStats().parallelBatches, "serial fallback");
    // A nonstandard caller rounding mode cannot safely share helper arithmetic.
    const int original = std::fegetround();
    if (original != -1 && std::fesetround(FE_DOWNWARD) == 0) {
        const auto before = b.renderStats().parallelBatches;
        parity(a, b, 8);
        check(b.renderStats().parallelBatches == before, "mismatched worker rounding");
        std::fesetround(original);
    }
    const auto space = Document::parse(spatial);
    Player e(space, spec), f(space, spec, pool);
    parity(e, f, 64);
    LiveSession s(space, spec, 133), t(space, spec, 133, pool);
    parity(s, t, 8);
    const auto gain = Document::parse(R"({"schema":"cell.graph.v1","sampleRate":48000,
        "nodes":[{"id":"g","type":"gain","gainDb":-3}],
        "connections":[{"from":"input","to":"g"},{"from":"g","to":"output"}],"automation":[]})");
    check(s.replace(gain) && t.replace(gain), "swap to serial");
    parity(s, t, 8, DispatchCutoff::min());
    s.reclaim(); t.reclaim();
    check(s.undo() && t.undo(), "undo");
    parity(s, t, 12, DispatchCutoff::min());
    check(s.nextSample() == t.nextSample(), "live clock drift");

    // Cheap nodes at the ends of declaration order must not affect DSP
    // ordering when the expensive branch is dispatched first.
    auto uneven = std::string(routed);
    constexpr std::string_view factor = R"("oversampling":4)";
    uneven.replace(uneven.find(factor), factor.size(), R"("oversampling":1)");
    const auto mixed = Document::parse(uneven);
    Player uniform(mixed, spec), reordered(mixed, spec, pool);
    parity(uniform, reordered, 48);

    auto adaptive = std::make_shared<RenderPool>(3, 16, WorkerPriority::normal,
                                                 SchedulingPolicy::adaptive);
    Player reference(doc, spec), learned(doc, spec, adaptive);
    parity(reference, learned, 8, DispatchCutoff::min());
    check(learned.renderStats().deadlineFallbacks == 12 && !learned.renderStats().adaptiveSerial,
          "expired cutoff entered learning");
    parity(reference, learned, 160);
    const auto history = learned.renderStats();
    check(history.adaptiveSerial >= 6 && history.adaptiveSerial + history.parallelBatches == 200,
          "lost adaptive batch");
    check(history.widthBatches[1] == history.adaptiveSerial &&
          history.widthBatches[2] + history.widthBatches[3] == history.parallelBatches,
          "invalid adaptive counts");
    reference.reset();
    learned.reset();
    parity(reference, learned, 1);
    check(!learned.renderStats().parallelBatches && learned.renderStats().adaptiveSerial == 4 &&
          !learned.renderStats().adaptiveSwitches, "reset retained adaptive history");
    LiveSession base(space, spec, 133), live(space, spec, 133, adaptive);
    parity(base, live, 32);
    check(base.replace(gain) && live.replace(gain), "adaptive swap");
    parity(base, live, 32);
    base.reclaim(); live.reclaim();
    check(base.undo() && live.undo(), "adaptive undo");
    parity(base, live, 32);

    // Eight independent stateful processors exercise ticket-limited batches.
    std::string wide = R"({"schema":"cell.graph.v2","sampleRate":48000,"nodes":[)";
    std::string routes;
    for (unsigned i = 0; i < 8; ++i) {
        const auto id = "fx" + std::to_string(i);
        if (i) { wide += ","; routes += ","; }
        wide += R"({"id":")" + id + R"(","type":"saturator","driveDb":5,"oversampling":4})";
        routes += R"({"from":"input","to":")" + id + R"("},{"from":")" + id + R"(","to":"output"})";
    }
    const auto fan = Document::parse(wide + R"(],"connections":[)" + routes + R"(],"automation":[]})");
    auto bigger = std::make_shared<RenderPool>(5, 256, WorkerPriority::normal, SchedulingPolicy::adaptive);
    Player sequential(fan, spec), team(fan, spec, bigger);
    parity(sequential, team, 128);
    const auto r = team.renderStats();
    check(r.widthBatches[1] == r.adaptiveSerial && !r.widthBatches[3] &&
          r.widthBatches[2] + r.widthBatches[4] + r.widthBatches[5] == r.parallelBatches &&
          std::accumulate(r.widthBatches.begin(), r.widthBatches.end(), 0ull) == 48,
          "invalid five-thread histogram");

    // Alternate queued (8 jobs, 3 threads) and direct (3 jobs, 3 threads)
    // batches on the same pool. A stale ticket or an early return can
    // corrupt a later batch even if the first output happened to match.
    auto alternatingPool = std::make_shared<RenderPool>(3, 16);
    Player fanSerial(fan, spec), fanShared(fan, spec, alternatingPool);
    Player docSerial(doc, spec), docShared(doc, spec, alternatingPool);
    for (int i = 0; i < 32; ++i) {
        parity(fanSerial, fanShared, 8);
        parity(docSerial, docShared, 8);
    }
    const auto queued = fanShared.renderStats();
    check(queued.parallelBatches == 160 && queued.workerNodes <= 7 * queued.parallelBatches &&
          !queued.busyFallbacks, "lost queued jobs or stale pool owner");
    check(docShared.renderStats().parallelBatches == 322, "direct batch after queued work");

    // A dominant unmodulated branch may split into two channel ranges.
    // Compare with serial through long, offset, odd-channel blocks and tails.
    auto dominant = wide;
    dominant.replace(dominant.find(factor), factor.size(), R"("oversampling":16)");
    const auto large = Document::parse(dominant + R"(],"connections":[)" + routes + R"(],"automation":[]})");
    for (const auto channels : {2u, 3u}) {
        ProcessSpec largeSpec{48000, 2048, channels};
        Player baseline(large, largeSpec), tested(large, largeSpec, bigger);
        AudioBuffer<float> left(channels, 2056), right(channels, 2056);
        for (unsigned n = 0; n < 16; ++n) {
            const unsigned frames = n < 12 ? 2048 : (n & 1) ? 512 : 127;
            for (unsigned c = 0; c < channels; ++c)
                for (unsigned f = 0; f < 2056; ++f)
                    left.block().channel(c)[f] = right.block().channel(c)[f] =
                        float(int((c * 7 + f + n) % 49) - 24) / 128;
            check(baseline.process(left.block().slice(3, frames)), "serial large render");
            cell_test::allocations = cell_test::deletions = 0;
            cell_test::audio = true;
            const bool ok = tested.process(right.block().slice(3, frames));
            cell_test::audio = false;
            check(ok && !cell_test::allocations && !cell_test::deletions, "large callback heap activity");
            for (unsigned c = 0; c < channels; ++c)
                check(!std::memcmp(left.block().channel(c), right.block().channel(c), 2056 * sizeof(float)),
                      "split output or guards changed");
        }
        const auto counts = tested.renderStats();
        check(counts.splitBatches == counts.widthBatches[4] + counts.widthBatches[5],
              "split batch count changed");
    }

    // Two audio owners, distinct players, one bounded pool.
    for (auto sharedPool : {pool, adaptive}) {
        std::atomic<bool> passed{true};
        auto run = [&] {
            try {
                Player serial(doc, spec), shared(doc, spec, sharedPool);
                parity(serial, shared, 128);
                const auto r = shared.renderStats();
                check(r.parallelBatches + r.busyFallbacks + r.adaptiveSerial == 162, "lost batch");
            } catch (...) { passed = false; }
        };
        std::thread peer(run);
        run();
        peer.join();
        check(passed, "shared pool render");
    }
}
}

int main() {
    try { test(); }
    catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; return 1; }
}
