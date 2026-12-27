// SPDX-License-Identifier: Apache-2.0
#include <cell/portable_graph.hpp>
#include "allocation_watch.hpp"
#include <atomic>
#include <cfenv>
#include <cstring>
#include <iostream>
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
    constexpr unsigned frames = 512;
    for (unsigned i = 0; i < 48; ++i) {
        check(!timing.dispatch(frames), "cheap work woke helpers");
        timing.observe(false, frames, 12000);
    }
    for (unsigned i = 0; i < 2; ++i)
        timing.observe(false, frames, 100000);
    check(!timing.dispatch(128), "ignored actual segment duration");
    for (auto cost : {60000., 800000., 60000.}) {
        check(timing.dispatch(frames), "missing parallel trial");
        timing.observe(true, frames, cost);
    }
    check(timing.dispatch(frames), "one outlier reversed preference");
    for (unsigned i = 0; i < 3; ++i)
        timing.observe(true, frames, 90000);
    check(timing.dispatch(frames), "missing hysteresis");
    for (unsigned i = 0; i < 2; ++i)
        timing.observe(true, frames, 110000);
    check(!timing.dispatch(frames), "slow pool retained");
    unsigned trials = 0;
    for (unsigned i = 0; i < 66; ++i) {
        const bool trial = timing.dispatch(frames);
        trials += trial;
        timing.observe(trial, frames, trial ? 50000 : 100000);
    }
    check(trials == 2 && timing.dispatch(frames), "workers failed to recover");
    for (unsigned i = 0; i < 32; ++i) {
        check(timing.dispatch(frames), "unexpected serial probe");
        timing.observe(true, frames, 50000);
    }
    check(!timing.dispatch(frames), "stale serial estimate");
}

void test() {
    testTiming();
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
