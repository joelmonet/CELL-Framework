// Original Cell Framework implementation; see LICENSE.
// The real-time guard finds unsafe work in a real Engine callback and
// attributes it, and stays silent for a clean processor and off-thread work.
// Linked with the hooks (Cell::RealtimeGuard), like a product's checking build.
#include <cell/plugin.hpp>
#include <cell/audio.hpp>
#include <cell/realtime_guard.hpp>
#include <array>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace rt = cell::realtime;
namespace {
void check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

constexpr auto gainId = cell::stableId("guard.gain");
const std::array<cell::Parameter, 1> fields{{{gainId, "guard.gain", "Gain", "", 0, 2, 1, 0, 1, true, false}}};

struct Misbehaving final : cell::Processor {
    bool allocate{}, lock{}, sleep{}, allocateOnParameter{};
    std::mutex mutex;
    std::vector<float> keep;
    std::unique_ptr<int> held;
    void prepare(const cell::ProcessSpec&) override { keep.reserve(1024); }
    void reset() noexcept override {}
    void parameterChanged(cell::ParamId, double) noexcept override {
        // Kept in a member so the compiler cannot elide the allocation.
        if (allocateOnParameter) { auto next = std::make_unique<int>(1); held.swap(next); }
    }
    void process(cell::AudioBlock<float> block, const cell::ParameterBank&, const cell::Transport&, std::span<const cell::MidiEvent>) noexcept override {
        if (allocate) {
            std::vector<float> scratch(block.frames);  // a classic: heap scratch per callback
            scratch[0] = 1;
        }
        if (lock) { std::lock_guard guard(mutex); keep.push_back(0); keep.pop_back(); }
        if (sleep) std::this_thread::sleep_for(std::chrono::microseconds(1));
        {
            const rt::Section section("Misbehaving::filter");
            if (allocate) { auto text = std::make_unique<std::string>("coefficients recalculated with a heap string"); (void)text; }
        }
    }
};

const rt::Finding* find(const rt::Report& report, rt::Violation kind, const std::string& section) {
    for (const auto& finding : report.findings)
        if (finding.kind == kind && finding.section == section) return &finding;
    return nullptr;
}
} // namespace

int main() {
    try {
        check(rt::hooksInstalled(), "the hooks are linked into this test");
        auto owner = std::make_unique<Misbehaving>();
        auto* processor = owner.get();
        cell::PluginDescriptor descriptor{"cell.test.guard", "Guard", "Cell", "1", 2, fields};
        cell::Engine engine(descriptor, std::move(owner));
        engine.prepare(48000, 64, 2);
        cell::AudioBuffer<float> audio(2, 64);

        // A clean processor: nothing reported for any number of callbacks.
        rt::reset();
        for (int i = 0; i < 100; ++i) engine.process(audio.block());
        auto clean = rt::report();
        check(clean.findings.empty(), "a clean processor must report nothing:\n" + clean.text());
        check(clean.text().find("no allocation") != std::string::npos, "the clean summary says so");

        // Work off the audio thread is never reported.
        { std::vector<int> fine(1000); std::mutex m; std::lock_guard g(m); std::this_thread::sleep_for(std::chrono::microseconds(1)); }
        check(rt::report().findings.empty(), "work outside an audio callback is not a finding");

        // Allocation in process: attributed to the processor and the named section.
        processor->allocate = true;
        for (int i = 0; i < 10; ++i) engine.process(audio.block());
        processor->allocate = false;
        auto report = rt::report();
        const auto* scratch = find(report, rt::Violation::allocation, "processor");
        check(scratch && scratch->count == 10 && scratch->bytes == 10 * 64 * sizeof(float), "per-callback scratch allocations are counted with their size:\n" + report.text());
        check(find(report, rt::Violation::deallocation, "processor"), "releases are reported");
        check(find(report, rt::Violation::allocation, "Misbehaving::filter"), "a product's own section narrows the finding");

#if !defined(_WIN32)
        // Locks and sleeps (POSIX hooks).
        rt::reset();
        processor->lock = true;
        processor->sleep = true;
        for (int i = 0; i < 5; ++i) engine.process(audio.block());
        processor->lock = processor->sleep = false;
        report = rt::report();
        check(find(report, rt::Violation::lock, "processor") && find(report, rt::Violation::lock, "processor")->count == 5, "mutex locks are reported:\n" + report.text());
        check(find(report, rt::Violation::sleep, "processor"), "sleeps are reported:\n" + report.text());
#endif

        // Parameter events are attributed separately from processing.
        rt::reset();
        processor->allocateOnParameter = true;
        const std::array<cell::ParameterEvent, 2> events{{{0, gainId, 0.5}, {32, gainId, 0.75}}};
        engine.process(audio.block(), events);
        processor->allocateOnParameter = false;
        report = rt::report();
        check(find(report, rt::Violation::allocation, "parameter events") && find(report, rt::Violation::allocation, "parameter events")->count == 2,
              "parameter-change work is attributed to parameter events:\n" + report.text());

        // A Permit hides deliberate, known-safe work.
        rt::reset();
        {
            const rt::AudioThreadScope scope;
            const rt::Permit permit;
            processor->held = std::make_unique<int>(3);
        }
        check(rt::report().findings.empty(), "work inside a Permit is not reported");

        // Recording never allocates and works from many audio threads.
        rt::reset();
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([] {
                const rt::AudioThreadScope scope;
                for (int i = 0; i < 1000; ++i) rt::note(rt::Violation::wait);
            });
        for (auto& thread : threads) thread.join();
        report = rt::report();
        check(report.total() == 4000 && report.findings.size() == 1, "concurrent findings are counted exactly");
        check(report.json().find("\"kind\": \"wait\"") != std::string::npos && report.json().find("\"count\": 4000") != std::string::npos, "JSON report");

        std::cout << "PASS real-time guard: clean silence, allocation with size, release, locks, sleeps, sections, parameter attribution, permits, concurrency\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
