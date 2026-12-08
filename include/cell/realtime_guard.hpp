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
// Environment (read when the hooks load):
//   CELL_REALTIME_GUARD=trap   stop at the violating call (SIGTRAP or a
//                              debugger break) for a full stack in a debugger
//   CELL_REALTIME_GUARD=off    record nothing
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

struct Finding {
    Violation kind{};
    std::string section;  // "engine" when no section was named
    std::uint64_t count{}, bytes{};
};
struct Report {
    bool hooksInstalled{};
    bool trapping{};
    std::vector<Finding> findings;  // most frequent first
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
void installHooks(bool trap, bool off) noexcept;
}

} // namespace cell::realtime
