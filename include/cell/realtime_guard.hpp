// Original Cell Framework implementation; see LICENSE.
#pragma once
// Real-time safety guard. Finds work on the audio thread that can make a
// plug-in glitch under load: memory allocation and release, mutex locks,
// condition-variable waits and sleeps.
//
// The API below is always available and costs a thread-local increment per
// scope. Detection needs the hooks, which a product links in for checking
// builds with cell_enable_realtime_guard(<target>) (CMake). Without the
// hooks nothing is intercepted and report() says so.
//
// Engine::process already marks every audio callback, attributed to the
// "parameter events", "processor" and "MIDI input" sections. Products can
// name their own sections inside processing to narrow a finding down.
//
// Two further checks use the same sections and are off unless enabled:
//   timing  self time per section and the worst callback's breakdown
//   audio   NaN, infinity and denormal samples, with the first occurrence
//
// Environment (read when the hooks load):
//   CELL_REALTIME_GUARD=trap   stop at the violating call (SIGTRAP or a
//                              debugger break) for a full stack in a debugger
//   CELL_REALTIME_GUARD=off    record nothing
//   CELL_REALTIME_CHECKS=timing,audio   enable the extra checks
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cell::realtime {

enum class Violation : std::uint8_t { allocation, deallocation, lock, wait, sleep };
inline constexpr std::size_t violationKinds = 5;
const char* violationName(Violation) noexcept;

// Marks the current thread as running real-time audio code while alive.
// Scopes nest; only the outermost one matters.
class AudioThreadScope {
public:
    AudioThreadScope() noexcept;
    ~AudioThreadScope();
    AudioThreadScope(const AudioThreadScope&) = delete;
    AudioThreadScope& operator=(const AudioThreadScope&) = delete;
private:
    bool outermost_{};
};

// Names the work in progress for attribution. `name` must outlive the
// program run, normally a string literal.
class Section {
public:
    explicit Section(const char* name) noexcept;
    ~Section();
    Section(const Section&) = delete;
    Section& operator=(const Section&) = delete;
private:
    const char* previous_;
    bool timed_{};
};

// Temporarily allows work that is known to be safe here, such as a lock
// that is provably uncontended. Use sparingly: it hides findings.
class Permit {
public:
    Permit() noexcept;
    ~Permit();
    Permit(const Permit&) = delete;
    Permit& operator=(const Permit&) = delete;
};

// True on a thread inside an AudioThreadScope and outside any Permit.
bool checking() noexcept;
// Records a violation on the current thread if checking(). Lock-free and
// allocation-free; called by the hooks and usable by custom primitives.
void note(Violation, std::size_t bytes = 0) noexcept;

// Extra checks (bit flags). Any thread; takes effect at the next callback.
inline constexpr unsigned checkTiming = 1, checkAudio = 2;
void enable(unsigned checks) noexcept;
unsigned enabledChecks() noexcept;

// scanAudio: scans audio for NaN, infinity and denormal samples when the audio check
// is on, attributed to the current section. Cell calls this for processor
// output; products can call it inside their own sections to find the stage
// that first produced a bad value.
void scanAudio(const float* const* channels, std::uint32_t channelCount, std::uint32_t frames) noexcept;

struct Finding {
    Violation kind{};
    std::string section;  // "engine" when no section was named
    std::uint64_t count{}, bytes{};
};
struct SectionTime {
    std::string section;            // "(unsectioned)" for time outside sections
    std::uint64_t calls{};
    double totalMicroseconds{}, maxMicroseconds{};  // self time, excluding nested sections
};
struct Timing {
    std::uint64_t callbacks{};
    double totalMicroseconds{}, worstMicroseconds{};
    std::vector<SectionTime> sections;                          // most total time first
    std::vector<std::pair<std::string, double>> worstBreakdown; // section, microseconds
};
enum class AudioProblem : std::uint8_t { nan, infinity, denormal };
const char* audioProblemName(AudioProblem) noexcept;
struct AudioFinding {
    AudioProblem kind{};
    std::string section;
    std::uint64_t samples{};          // bad samples seen
    std::uint64_t firstCallback{};    // 1-based callback of the first occurrence
    std::uint32_t firstChannel{}, firstFrame{};
};
struct Report {
    bool hooksInstalled{};
    bool trapping{};
    unsigned checks{};
    std::vector<Finding> findings;  // most frequent first
    Timing timing;                  // when checkTiming is on
    std::vector<AudioFinding> audio;  // when checkAudio is on
    std::uint64_t total() const noexcept;
    std::string text() const;       // readable summary
    std::string json() const;
};
// Any thread except the audio thread.
Report report();
void reset() noexcept;
bool hooksInstalled() noexcept;

namespace detail {
// Called once by the hooks' static initializer.
void installHooks(bool trap, bool off, unsigned checks = 0) noexcept;
}

} // namespace cell::realtime
