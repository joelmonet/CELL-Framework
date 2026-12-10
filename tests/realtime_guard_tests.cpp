// Original Cell Framework implementation; see LICENSE.
// The real-time guard finds unsafe work in a real Engine callback and
// attributes it, and stays silent for a clean processor and off-thread work.
// Linked with the hooks (Cell::RealtimeGuard), like a product's checking build.
#include <cell/plugin.hpp>
#include <cell/audio.hpp>
#include <cell/realtime_guard.hpp>
#include <array>
#include <cstdlib>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <limits>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#if defined(__APPLE__)
#include <pthread.h>
#include <time.h>
#endif

namespace rt = cell::realtime;
namespace {
void check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

constexpr auto gainId = cell::stableId("guard.gain");
const std::array<cell::Parameter, 1> fields{{{gainId, "guard.gain", "Gain", "", 0, 2, 1, 0, 1, true, false}}};

struct Misbehaving final : cell::Processor {
    bool allocate{}, lock{}, sleep{}, allocateOnParameter{}, cAllocate{};
    void* cBuffer{};
    int spinMicroseconds{};           // busy work inside "Misbehaving::filter"
    int spikeEvery{};                 // every Nth callback, spin 10x longer
    int callbacks{};
    bool poisoning{};                 // write `poison` to channel 1, frame 5
    float poison{};
    std::mutex mutex;
    std::vector<float> keep;
    std::vector<float> scratch;
    std::unique_ptr<std::string> filterText;
    std::unique_ptr<int> held;
    void prepare(const cell::ProcessSpec&) override { keep.reserve(1024); }
    void reset() noexcept override {}
    void parameterChanged(cell::ParamId, double) noexcept override {
        // Kept in a member so the compiler cannot elide the allocation.
        if (allocateOnParameter) { auto next = std::make_unique<int>(1); held.swap(next); }
    }
    void process(cell::AudioBlock<float> block, const cell::ParameterBank&, const cell::Transport&, std::span<const cell::MidiEvent>) noexcept override {
        if (allocate) {
            // Keep the allocation observable across callbacks under optimization.
            std::vector<float> next(block.frames);
            next[0] = 1;
            scratch.swap(next);
        }
        if (lock) {
#if defined(__APPLE__)
            // libc++ can make the pthread call inside its own binary.
            pthread_mutex_lock(mutex.native_handle());
#else
            const std::lock_guard guard(mutex);
#endif
            keep.push_back(0);
            keep.pop_back();
#if defined(__APPLE__)
            pthread_mutex_unlock(mutex.native_handle());
#endif
        }
        if (cAllocate) { std::free(cBuffer); cBuffer = std::malloc(256); }  // C code in the plug-in
        if (sleep) {
#if defined(__APPLE__)
            const timespec interval{0, 1000};
            nanosleep(&interval, nullptr);
#else
            std::this_thread::sleep_for(std::chrono::microseconds(1));
#endif
        }
        ++callbacks;
        {
            const rt::Section section("Misbehaving::filter");
            if (allocate) {
                auto next = std::make_unique<std::string>("coefficients recalculated with a heap string");
                filterText.swap(next);
            }
            const int spin = spikeEvery && callbacks % spikeEvery == 0 ? spinMicroseconds * 10 : spinMicroseconds;
            if (spin) {
                const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(spin);
                while (std::chrono::steady_clock::now() < until) {}
            }
        }
        // A flag, not `poison != 0`: with denormals-are-zero on, a denormal compares equal to zero.
        if (poisoning && block.channelCount > 1 && block.frames > 5) block.channel(1)[5] = poison;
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

        // Locks and sleeps: pthread hooks on Linux and macOS, import-table
        // hooks on Windows (Win32, MSVC STL and winpthreads entry points).
        {
        rt::reset();
        processor->lock = true;
        processor->sleep = true;
        for (int i = 0; i < 5; ++i) engine.process(audio.block());
        processor->lock = processor->sleep = false;
        report = rt::report();
        check(find(report, rt::Violation::lock, "processor") && find(report, rt::Violation::lock, "processor")->count == 5, "mutex locks are reported:\n" + report.text());
        check(find(report, rt::Violation::sleep, "processor"), "sleeps are reported:\n" + report.text());
        }
#if defined(__linux__)
        // C allocation from code in the binary (linker --wrap).
        rt::reset();
        processor->cAllocate = true;
        for (int i = 0; i < 4; ++i) engine.process(audio.block());
        processor->cAllocate = false;
        report = rt::report();
        check(find(report, rt::Violation::allocation, "processor") && find(report, rt::Violation::allocation, "processor")->count == 4 &&
              find(report, rt::Violation::allocation, "processor")->bytes == 4 * 256, "C malloc is reported with its size:\n" + report.text());
        check(find(report, rt::Violation::deallocation, "processor") && find(report, rt::Violation::deallocation, "processor")->count == 3,
              "C free is reported (free(nullptr) is not):\n" + report.text());
        std::free(processor->cBuffer);
        processor->cBuffer = nullptr;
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

        // Timing: self time per section, worst-callback breakdown.
        rt::reset();
        rt::enable(rt::checkTiming);
        processor->spinMicroseconds = 100;
        processor->spikeEvery = 10;
        processor->callbacks = 0;
        for (int i = 0; i < 40; ++i) engine.process(audio.block());
        processor->spinMicroseconds = processor->spikeEvery = 0;
        report = rt::report();
        const auto& timing = report.timing;
        check(timing.callbacks == 40, "every callback is timed: " + std::to_string(timing.callbacks));
        check(!timing.sections.empty() && timing.sections[0].section == "Misbehaving::filter", "the busiest section is listed first:\n" + report.text());
        const auto& filter = timing.sections[0];
        check(filter.calls == 40 && filter.maxMicroseconds >= 1000 && filter.totalMicroseconds >= 40 * 100, "section calls, totals and maximum:\n" + report.text());
        double processorSelf = -1;
        for (const auto& s : timing.sections) if (s.section == "processor") processorSelf = s.maxMicroseconds;
        check(processorSelf >= 0 && processorSelf < 500, "nested section time is not counted twice in its parent:\n" + report.text());
        check(timing.worstMicroseconds >= 1000 && !timing.worstBreakdown.empty() && timing.worstBreakdown[0].first == "Misbehaving::filter" &&
              timing.worstBreakdown[0].second >= 0.8 * timing.worstMicroseconds, "the worst callback is explained by its slowest section:\n" + report.text());
        check(report.json().find("\"worst_breakdown\"") != std::string::npos, "timing in JSON");

        // Audio: NaN, infinity and denormals from the processor.
        rt::reset();
        rt::enable(rt::checkAudio);
        for (int i = 0; i < 3; ++i) engine.process(audio.block());
        check(rt::report().audio.empty(), "clean audio reports nothing");
        processor->poisoning = true;
        processor->poison = std::numeric_limits<float>::quiet_NaN();
        engine.process(audio.block());
        processor->poison = 1e-40f;  // denormal; also overwrites the NaN
        engine.process(audio.block());
        engine.process(audio.block());
        processor->poisoning = false;
        report = rt::report();
        check(report.audio.size() == 2, "two kinds of bad audio:\n" + report.text());
        const auto& nan = report.audio[0];
        check(nan.kind == rt::AudioProblem::nan && nan.section == "processor" && nan.firstCallback == 4 && nan.firstChannel == 1 && nan.firstFrame == 5,
              "the first NaN is located exactly:\n" + report.text());
        check(report.audio[1].kind == rt::AudioProblem::denormal && report.audio[1].samples == 2 && report.audio[1].firstCallback == 5,
              "denormals are counted from their first callback:\n" + report.text());
        // Products can check inside their own stages.
        {
            const rt::AudioThreadScope scope;
            const rt::Section stage("Misbehaving::saturator");
            std::array<float, 4> samples{0, std::numeric_limits<float>::infinity(), 0, 0};
            const float* channels[]{samples.data()};
            rt::scanAudio(channels, 1, 4);
        }
        bool infinity = false;
        for (const auto& a : rt::report().audio) infinity = infinity || (a.kind == rt::AudioProblem::infinity && a.section == "Misbehaving::saturator" && a.firstFrame == 1);
        check(infinity, "scanAudio attributes to the product's section");
        rt::enable(0);
        rt::reset();
        processor->poisoning = true;
        processor->poison = std::numeric_limits<float>::quiet_NaN();
        engine.process(audio.block());
        processor->poisoning = false;
        check(rt::report().audio.empty() && rt::report().timing.callbacks == 0, "with checks off nothing is scanned or timed");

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

        std::cout << "PASS real-time guard: unsafe calls, sections, permits, concurrency, section timing with worst-callback breakdown, NaN/infinity/denormal detection\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
