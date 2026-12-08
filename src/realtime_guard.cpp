// Original Cell Framework implementation; see LICENSE.
#include <cell/realtime_guard.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <cstdio>
#if defined(_WIN32)
#include <intrin.h>
#endif

namespace cell::realtime {
namespace {
thread_local unsigned depth{};
thread_local unsigned permits{};
thread_local unsigned recording{};  // re-entrancy: note() never re-enters
thread_local const char* section{};

std::atomic<bool> installed{}, trapping{}, disabled{};

// Fixed open-addressed table keyed by section name pointer. Recording only
// uses atomics: no allocation, no lock, bounded work.
struct Slot {
    std::atomic<const char*> name{};
    std::array<std::atomic<std::uint64_t>, violationKinds> counts{}, bytes{};
};
constexpr std::size_t slotCount = 128;
std::array<Slot, slotCount> slots;
std::atomic<std::uint64_t> overflow{};
constexpr const char* engineSection = "engine";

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

[[maybe_unused]] void stop() noexcept {
#if defined(_MSC_VER)
    __debugbreak();
#elif defined(_WIN32)
    __builtin_trap();
#else
    std::raise(SIGTRAP);
#endif
}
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

AudioThreadScope::AudioThreadScope() noexcept { ++depth; }
AudioThreadScope::~AudioThreadScope() { --depth; }
Section::Section(const char* name) noexcept : previous_(section) { section = name; }
Section::~Section() { section = previous_; }
Permit::Permit() noexcept { ++permits; }
Permit::~Permit() { --permits; }

bool checking() noexcept { return depth && !permits && !recording; }

void note(Violation kind, std::size_t size) noexcept {
    if (!checking() || disabled.load(std::memory_order_relaxed)) return;
    ++recording;
    if (auto* slot = slotFor(section ? section : engineSection)) {
        slot->counts[std::size_t(kind)].fetch_add(1, std::memory_order_relaxed);
        slot->bytes[std::size_t(kind)].fetch_add(size, std::memory_order_relaxed);
    } else overflow.fetch_add(1, std::memory_order_relaxed);
    --recording;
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
    for (auto& slot : slots) {
        const char* name = slot.name.load(std::memory_order_acquire);
        if (!name) continue;
        for (std::size_t kind = 0; kind < violationKinds; ++kind)
            if (const auto count = slot.counts[kind].load(std::memory_order_relaxed))
                result.findings.push_back({Violation(kind), name, count, slot.bytes[kind].load(std::memory_order_relaxed)});
    }
    if (const auto lost = overflow.load()) result.findings.push_back({Violation::allocation, "(more sections than the table holds)", lost, 0});
    std::ranges::sort(result.findings, [](const Finding& a, const Finding& b) { return a.count > b.count; });
    return result;
}

void reset() noexcept {
    for (auto& slot : slots)
        for (std::size_t kind = 0; kind < violationKinds; ++kind) {
            slot.counts[kind].store(0, std::memory_order_relaxed);
            slot.bytes[kind].store(0, std::memory_order_relaxed);
        }
    overflow.store(0);
}

bool hooksInstalled() noexcept { return installed.load(); }

std::string Report::text() const {
    if (!hooksInstalled) return "Real-time guard: hooks not linked; nothing was checked (use cell_enable_realtime_guard).\n";
    if (findings.empty()) return "Real-time guard: no allocation, lock, wait or sleep on the audio thread.\n";
    std::string out = "Real-time guard: " + std::to_string(total()) + " unsafe call(s) on the audio thread\n";
    for (const auto& finding : findings) {
        out += "  " + std::to_string(finding.count) + " x " + violationName(finding.kind) + " in \"" + finding.section + "\"";
        if (finding.kind == Violation::allocation && finding.bytes) out += " (" + std::to_string(finding.bytes) + " bytes)";
        out += "\n";
    }
    if (!trapping) out += "  Run with CELL_REALTIME_GUARD=trap under a debugger to stop at each call.\n";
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
    std::string out = "{\"hooks_installed\": ";
    out += hooksInstalled ? "true" : "false";
    out += ", \"total\": " + std::to_string(total()) + ", \"findings\": [";
    for (std::size_t i = 0; i < findings.size(); ++i) {
        const auto& f = findings[i];
        if (i) out += ", ";
        out += "{\"kind\": \"" + std::string(violationName(f.kind)) + "\", \"section\": \"" + escape(f.section) +
               "\", \"count\": " + std::to_string(f.count) + ", \"bytes\": " + std::to_string(f.bytes) + "}";
    }
    return out + "]}";
}

namespace detail {
void installHooks(bool trap, bool off) noexcept {
    trapping.store(trap);
    disabled.store(off);
    installed.store(true);
}
} // namespace detail

} // namespace cell::realtime
