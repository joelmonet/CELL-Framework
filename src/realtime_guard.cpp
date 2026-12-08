// Original Cell Framework implementation; see LICENSE.
#include <cell/realtime_guard.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <limits>
#if defined(_WIN32)
#include <intrin.h>
#endif

namespace cell::realtime {
namespace {
using Clock = std::chrono::steady_clock;
constexpr const char* engineSection = "engine";
constexpr const char* unsectioned = "(unsectioned)";
constexpr std::size_t audioKinds = 3;

std::atomic<bool> installed{}, trapping{}, disabled{};
std::atomic<unsigned> checks{};
std::atomic<std::uint64_t> callbackCounter{};

// Fixed open-addressed table keyed by section name pointer. Recording only
// uses atomics: no allocation, no lock, bounded work.
struct Slot {
    std::atomic<const char*> name{};
    std::array<std::atomic<std::uint64_t>, violationKinds> counts{}, bytes{};
    // Timing: self nanoseconds.
    std::atomic<std::uint64_t> calls{}, totalNs{}, maxNs{};
    // Audio: bad sample counts, and the first occurrence of each kind.
    std::array<std::atomic<std::uint64_t>, audioKinds> badSamples{}, firstCallback{};
    std::array<std::atomic<std::uint32_t>, audioKinds> firstChannel{}, firstFrame{};
};
constexpr std::size_t slotCount = 128;
std::array<Slot, slotCount> slots;
std::atomic<std::uint64_t> overflow{};

Slot* slotFor(const char* name) noexcept {
    const auto hash = (reinterpret_cast<std::uintptr_t>(name) >> 4) * 0x9e3779b97f4a7c15ull;
    for (std::size_t probe = 0; probe < slotCount; ++probe) {
        auto& slot = slots[(hash + probe) % slotCount];
        const char* current = slot.name.load(std::memory_order_acquire);
        if (current == name) return &slot;
        if (!current) {
            const char* expected = nullptr;
            if (slot.name.compare_exchange_strong(expected, name, std::memory_order_acq_rel) || expected == name) return &slot;
        }
    }
    return nullptr;
}
void raiseMaximum(std::atomic<std::uint64_t>& target, std::uint64_t value) noexcept {
    auto current = target.load(std::memory_order_relaxed);
    while (value > current && !target.compare_exchange_weak(current, value, std::memory_order_relaxed)) {}
}

// Per-thread state of the callback in progress.
struct Frame { const char* name; Clock::time_point start; std::uint64_t childNs; };
constexpr std::size_t maxFrames = 16, maxBreakdown = 32;
struct ThreadState {
    unsigned depth{}, permits{}, recording{};
    const char* section{};
    bool timing{}, audio{};
    std::uint64_t callback{};
    std::array<Frame, maxFrames> frames{};
    std::size_t frameCount{};
    std::array<std::pair<const char*, std::uint64_t>, maxBreakdown> breakdown{};
    std::size_t breakdownCount{};
};
thread_local ThreadState state;

void addBreakdown(const char* name, std::uint64_t ns) noexcept {
    for (std::size_t i = 0; i < state.breakdownCount; ++i)
        if (state.breakdown[i].first == name) { state.breakdown[i].second += ns; return; }
    if (state.breakdownCount < maxBreakdown) state.breakdown[state.breakdownCount++] = {name, ns};
}
void recordTime(const char* name, std::uint64_t selfNs) noexcept {
    if (auto* slot = slotFor(name)) {
        slot->calls.fetch_add(1, std::memory_order_relaxed);
        slot->totalNs.fetch_add(selfNs, std::memory_order_relaxed);
        raiseMaximum(slot->maxNs, selfNs);
    }
    addBreakdown(name, selfNs);
}

// Worst callback, published with a try-lock: the audio thread never waits.
std::atomic_flag worstBusy = ATOMIC_FLAG_INIT;
std::atomic<std::uint64_t> worstNs{}, totalCallbackNs{}, timedCallbacks{};
std::array<std::pair<const char*, std::uint64_t>, maxBreakdown> worstBreakdown{};
std::size_t worstCount{};

[[maybe_unused]] void stop() noexcept {
#if defined(_MSC_VER)
    __debugbreak();
#elif defined(_WIN32)
    __builtin_trap();
#else
    std::raise(SIGTRAP);
#endif
}
double micro(std::uint64_t ns) noexcept { return double(ns) / 1000.0; }
} // namespace

const char* violationName(Violation kind) noexcept {
    switch (kind) {
    case Violation::allocation: return "allocation";
    case Violation::deallocation: return "deallocation";
    case Violation::lock: return "lock";
    case Violation::wait: return "wait";
    case Violation::sleep: return "sleep";
    }
    return "unknown";
}
const char* audioProblemName(AudioProblem kind) noexcept {
    switch (kind) {
    case AudioProblem::nan: return "nan";
    case AudioProblem::infinity: return "infinity";
    case AudioProblem::denormal: return "denormal";
    }
    return "unknown";
}

void enable(unsigned value) noexcept { checks.store(value & (checkTiming | checkAudio), std::memory_order_relaxed); }
unsigned enabledChecks() noexcept { return checks.load(std::memory_order_relaxed); }

AudioThreadScope::AudioThreadScope() noexcept {
    outermost_ = state.depth++ == 0;
    if (!outermost_) return;
    const unsigned active = checks.load(std::memory_order_relaxed);
    state.timing = active & checkTiming;
    state.audio = active & checkAudio;
    state.frameCount = state.breakdownCount = 0;
    if (state.timing || state.audio) state.callback = callbackCounter.fetch_add(1, std::memory_order_relaxed) + 1;
    if (state.timing) state.frames[state.frameCount++] = {nullptr, Clock::now(), 0};
}
AudioThreadScope::~AudioThreadScope() {
    if (outermost_ && state.timing && state.frameCount) {
        const auto& root = state.frames[0];
        const auto total = std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - root.start).count());
        if (total > root.childNs) recordTime(unsectioned, total - root.childNs);
        timedCallbacks.fetch_add(1, std::memory_order_relaxed);
        totalCallbackNs.fetch_add(total, std::memory_order_relaxed);
        if (total > worstNs.load(std::memory_order_relaxed) && !worstBusy.test_and_set(std::memory_order_acquire)) {
            if (total > worstNs.load(std::memory_order_relaxed)) {
                std::copy_n(state.breakdown.begin(), state.breakdownCount, worstBreakdown.begin());
                worstCount = state.breakdownCount;
                worstNs.store(total, std::memory_order_relaxed);
            }
            worstBusy.clear(std::memory_order_release);
        }
        state.frameCount = 0;
        state.timing = false;
    }
    if (outermost_) state.audio = false;
    --state.depth;
}

Section::Section(const char* name) noexcept : previous_(state.section) {
    state.section = name;
    if (state.timing && state.depth && state.frameCount < maxFrames) {
        state.frames[state.frameCount++] = {name, Clock::now(), 0};
        timed_ = true;
    }
}
Section::~Section() {
    if (timed_ && state.frameCount > 1) {
        const auto frame = state.frames[--state.frameCount];
        const auto total = std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - frame.start).count());
        recordTime(frame.name, total > frame.childNs ? total - frame.childNs : 0);
        state.frames[state.frameCount - 1].childNs += total;
    }
    state.section = previous_;
}
Permit::Permit() noexcept { ++state.permits; }
Permit::~Permit() { --state.permits; }

bool checking() noexcept { return state.depth && !state.permits && !state.recording; }

void note(Violation kind, std::size_t size) noexcept {
    if (!checking() || disabled.load(std::memory_order_relaxed)) return;
    ++state.recording;
    if (auto* slot = slotFor(state.section ? state.section : engineSection)) {
        slot->counts[std::size_t(kind)].fetch_add(1, std::memory_order_relaxed);
        slot->bytes[std::size_t(kind)].fetch_add(size, std::memory_order_relaxed);
    } else overflow.fetch_add(1, std::memory_order_relaxed);
    --state.recording;
    if (trapping.load(std::memory_order_relaxed)) stop();
}

void scanAudio(const float* const* channels, std::uint32_t channelCount, std::uint32_t frames) noexcept {
    if (!(checks.load(std::memory_order_relaxed) & checkAudio) || !channels) return;
    std::array<std::uint64_t, audioKinds> found{};
    std::array<std::uint32_t, audioKinds> channelAt{}, frameAt{};
    for (std::uint32_t c = 0; c < channelCount; ++c) {
        const float* samples = channels[c];
        if (!samples) continue;
        for (std::uint32_t f = 0; f < frames; ++f) {
            // Classify by bit pattern: under flush-to-zero/denormals-are-zero
            // (Cell sets both for callbacks) float comparisons see a
            // denormal as zero.
            const auto bits = std::bit_cast<std::uint32_t>(samples[f]);
            const auto exponent = bits & 0x7f800000u, mantissa = bits & 0x007fffffu;
            std::size_t kind;
            if (exponent == 0x7f800000u) kind = mantissa ? 0 : 1;
            else if (!exponent && mantissa) kind = 2;
            else continue;
            if (!found[kind]++) { channelAt[kind] = c; frameAt[kind] = f; }
        }
    }
    if (!found[0] && !found[1] && !found[2]) return;
    auto* slot = slotFor(state.section ? state.section : engineSection);
    if (!slot) return;
    const auto callback = state.callback ? state.callback : callbackCounter.load(std::memory_order_relaxed);
    for (std::size_t kind = 0; kind < audioKinds; ++kind) {
        if (!found[kind]) continue;
        if (slot->badSamples[kind].fetch_add(found[kind], std::memory_order_relaxed) == 0) {
            // First occurrence wins; later ones only add to the count.
            std::uint64_t none = 0;
            if (slot->firstCallback[kind].compare_exchange_strong(none, callback ? callback : 1, std::memory_order_relaxed)) {
                slot->firstChannel[kind].store(channelAt[kind], std::memory_order_relaxed);
                slot->firstFrame[kind].store(frameAt[kind], std::memory_order_relaxed);
            }
        }
    }
    if (trapping.load(std::memory_order_relaxed)) stop();
}

std::uint64_t Report::total() const noexcept {
    std::uint64_t sum = 0;
    for (const auto& finding : findings) sum += finding.count;
    return sum;
}

Report report() {
    Report result;
    result.hooksInstalled = installed.load();
    result.trapping = trapping.load();
    result.checks = enabledChecks();
    for (auto& slot : slots) {
        const char* name = slot.name.load(std::memory_order_acquire);
        if (!name) continue;
        for (std::size_t kind = 0; kind < violationKinds; ++kind)
            if (const auto count = slot.counts[kind].load(std::memory_order_relaxed))
                result.findings.push_back({Violation(kind), name, count, slot.bytes[kind].load(std::memory_order_relaxed)});
        if (const auto calls = slot.calls.load(std::memory_order_relaxed))
            result.timing.sections.push_back({name, calls, micro(slot.totalNs.load()), micro(slot.maxNs.load())});
        for (std::size_t kind = 0; kind < audioKinds; ++kind)
            if (const auto samples = slot.badSamples[kind].load(std::memory_order_relaxed))
                result.audio.push_back({AudioProblem(kind), name, samples, slot.firstCallback[kind].load(),
                                        slot.firstChannel[kind].load(), slot.firstFrame[kind].load()});
    }
    if (const auto lost = overflow.load()) result.findings.push_back({Violation::allocation, "(more sections than the table holds)", lost, 0});
    std::ranges::sort(result.findings, [](const Finding& a, const Finding& b) { return a.count > b.count; });
    std::ranges::sort(result.timing.sections, [](const SectionTime& a, const SectionTime& b) { return a.totalMicroseconds > b.totalMicroseconds; });
    std::ranges::sort(result.audio, [](const AudioFinding& a, const AudioFinding& b) { return a.firstCallback < b.firstCallback; });
    result.timing.callbacks = timedCallbacks.load();
    result.timing.totalMicroseconds = micro(totalCallbackNs.load());
    while (worstBusy.test_and_set(std::memory_order_acquire)) {}  // not the audio thread
    result.timing.worstMicroseconds = micro(worstNs.load());
    for (std::size_t i = 0; i < worstCount; ++i) result.timing.worstBreakdown.push_back({worstBreakdown[i].first, micro(worstBreakdown[i].second)});
    worstBusy.clear(std::memory_order_release);
    std::ranges::sort(result.timing.worstBreakdown, [](const auto& a, const auto& b) { return a.second > b.second; });
    return result;
}

void reset() noexcept {
    for (auto& slot : slots) {
        for (std::size_t kind = 0; kind < violationKinds; ++kind) {
            slot.counts[kind].store(0, std::memory_order_relaxed);
            slot.bytes[kind].store(0, std::memory_order_relaxed);
        }
        slot.calls.store(0); slot.totalNs.store(0); slot.maxNs.store(0);
        for (std::size_t kind = 0; kind < audioKinds; ++kind) {
            slot.badSamples[kind].store(0); slot.firstCallback[kind].store(0);
            slot.firstChannel[kind].store(0); slot.firstFrame[kind].store(0);
        }
    }
    overflow.store(0);
    while (worstBusy.test_and_set(std::memory_order_acquire)) {}
    worstNs.store(0); worstCount = 0;
    worstBusy.clear(std::memory_order_release);
    timedCallbacks.store(0); totalCallbackNs.store(0); callbackCounter.store(0);
}

bool hooksInstalled() noexcept { return installed.load(); }

std::string Report::text() const {
    char line[256];
    std::string out;
    if (!hooksInstalled) out += "Real-time guard: hooks not linked; unsafe calls were not checked (use cell_enable_realtime_guard).\n";
    else if (findings.empty()) out += "Real-time guard: no allocation, lock, wait or sleep on the audio thread.\n";
    else {
        out += "Real-time guard: " + std::to_string(total()) + " unsafe call(s) on the audio thread\n";
        for (const auto& finding : findings) {
            out += "  " + std::to_string(finding.count) + " x " + violationName(finding.kind) + " in \"" + finding.section + "\"";
            if (finding.kind == Violation::allocation && finding.bytes) out += " (" + std::to_string(finding.bytes) + " bytes)";
            out += "\n";
        }
        if (!trapping) out += "  Run with CELL_REALTIME_GUARD=trap under a debugger to stop at each call.\n";
    }
    if ((checks & checkAudio) || !audio.empty()) {
        if (audio.empty()) out += "Audio: no NaN, infinity or denormal samples.\n";
        for (const auto& a : audio) {
            std::snprintf(line, sizeof line, "Audio: %llu %s sample(s) from \"%s\", first at callback %llu, channel %u, frame %u\n",
                          static_cast<unsigned long long>(a.samples), audioProblemName(a.kind), a.section.c_str(),
                          static_cast<unsigned long long>(a.firstCallback), a.firstChannel, a.firstFrame);
            out += line;
        }
    }
    if (timing.callbacks) {
        std::snprintf(line, sizeof line, "Timing: %llu callbacks, mean %.1f us, worst %.1f us\n",
                      static_cast<unsigned long long>(timing.callbacks), timing.totalMicroseconds / double(timing.callbacks), timing.worstMicroseconds);
        out += line;
        for (const auto& s : timing.sections) {
            std::snprintf(line, sizeof line, "  %-28s %5.1f%%  mean %.2f us  max %.2f us  (%llu calls)\n", s.section.c_str(),
                          timing.totalMicroseconds > 0 ? 100.0 * s.totalMicroseconds / timing.totalMicroseconds : 0.0,
                          s.totalMicroseconds / double(s.calls), s.maxMicroseconds, static_cast<unsigned long long>(s.calls));
            out += line;
        }
        if (!timing.worstBreakdown.empty()) {
            out += "  Worst callback:";
            for (const auto& [name, us] : timing.worstBreakdown) {
                std::snprintf(line, sizeof line, " %s %.1f us (%.0f%%);", name.c_str(), us, timing.worstMicroseconds > 0 ? 100.0 * us / timing.worstMicroseconds : 0.0);
                out += line;
            }
            out += "\n";
        }
    }
    return out;
}

std::string Report::json() const {
    const auto escape = [](const std::string& text) {
        std::string out;
        for (char c : text) {
            if (c == '"' || c == '\\') { out += '\\'; out += c; }
            else if (static_cast<unsigned char>(c) < 0x20) { char code[8]; std::snprintf(code, sizeof code, "\\u%04x", c); out += code; }
            else out += c;
        }
        return out;
    };
    const auto number = [](double value) { char text[48]; std::snprintf(text, sizeof text, "%.3f", value); return std::string(text); };
    std::string out = "{\"hooks_installed\": ";
    out += hooksInstalled ? "true" : "false";
    out += ", \"total\": " + std::to_string(total()) + ", \"findings\": [";
    for (std::size_t i = 0; i < findings.size(); ++i) {
        const auto& f = findings[i];
        if (i) out += ", ";
        out += "{\"kind\": \"" + std::string(violationName(f.kind)) + "\", \"section\": \"" + escape(f.section) +
               "\", \"count\": " + std::to_string(f.count) + ", \"bytes\": " + std::to_string(f.bytes) + "}";
    }
    out += "]";
    if ((checks & checkAudio) || !audio.empty()) {
        out += ", \"audio\": [";
        for (std::size_t i = 0; i < audio.size(); ++i) {
            const auto& a = audio[i];
            if (i) out += ", ";
            out += "{\"kind\": \"" + std::string(audioProblemName(a.kind)) + "\", \"section\": \"" + escape(a.section) + "\", \"samples\": " +
                   std::to_string(a.samples) + ", \"first_callback\": " + std::to_string(a.firstCallback) + ", \"first_channel\": " +
                   std::to_string(a.firstChannel) + ", \"first_frame\": " + std::to_string(a.firstFrame) + "}";
        }
        out += "]";
    }
    if ((checks & checkTiming) || timing.callbacks) {
        out += ", \"timing\": {\"callbacks\": " + std::to_string(timing.callbacks) + ", \"total_us\": " + number(timing.totalMicroseconds) +
               ", \"worst_us\": " + number(timing.worstMicroseconds) + ", \"sections\": [";
        for (std::size_t i = 0; i < timing.sections.size(); ++i) {
            const auto& s = timing.sections[i];
            if (i) out += ", ";
            out += "{\"section\": \"" + escape(s.section) + "\", \"calls\": " + std::to_string(s.calls) + ", \"total_us\": " +
                   number(s.totalMicroseconds) + ", \"max_us\": " + number(s.maxMicroseconds) + "}";
        }
        out += "], \"worst_breakdown\": [";
        for (std::size_t i = 0; i < timing.worstBreakdown.size(); ++i) {
            if (i) out += ", ";
            out += "{\"section\": \"" + escape(timing.worstBreakdown[i].first) + "\", \"us\": " + number(timing.worstBreakdown[i].second) + "}";
        }
        out += "]}";
    }
    return out + "}";
}

namespace detail {
void installHooks(bool trap, bool off, unsigned extra) noexcept {
    trapping.store(trap);
    disabled.store(off);
    if (extra) checks.fetch_or(extra & (checkTiming | checkAudio));
    installed.store(true);
}
} // namespace detail

} // namespace cell::realtime
