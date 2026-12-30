// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>

namespace cell::graph {

// Absolute cutoff for starting a new parallel batch. Use the host deadline
// minus a safety margin. The default avoids reading the clock altogether.
using DispatchCutoff = std::chrono::steady_clock::time_point;

enum class WorkerPriority { normal, audio };
enum class SchedulingPolicy { fixed, adaptive };

namespace detail {
// One independent, caller-owned history per parallel level and size range.
// Observe only completed, uncontended choices. No worker accesses this state.
class LevelTiming {
public:
    // Skip both clock reads for a bounded stretch of clearly cheap work.
    bool skipMeasurement(std::uint32_t frames) noexcept;
    // Width includes the caller. limit is constant for this dependency level.
    unsigned select(std::uint32_t frames, unsigned limit, double headroomNs) const noexcept;
    bool coolingDown() const noexcept { return ceiling_ < maxIndex; }
    enum class Stall { none, checking, recovered, rejected };
    struct Update {
        bool changed{}, backedOff{}, unassisted{};
        Stall stall{Stall::none};
        bool recurring{};
    };
    Update observe(unsigned width, std::uint32_t frames, double nanoseconds,
                   double headroomNs = std::numeric_limits<double>::infinity(),
                   bool helperWorked = true, double joinNs = 0) noexcept;
private:
    struct History {
        double a{}, b{}, c{};
        unsigned count{}, width{};
        void push(double cost) noexcept;
        double median() const noexcept;
        bool ready(std::uint32_t frames) const noexcept;
    };
    // Powers of two with the final slot clamped to the exact level limit.
    History costs_[7]{};
    // Each hold excludes its own width and all wider teams. Keep the
    // strictest active cap cached so selection takes a single comparison.
    static constexpr unsigned maxIndex = 6;
    std::uint8_t retryDelay_[7]{};
    std::uint8_t holds_[7]{}, ceiling_{maxIndex};
    void hold(unsigned index, unsigned batches) noexcept;
    void advanceHolds() noexcept;
    std::uint8_t losses_{}; // Last eight measured uses of the preferred team.
    unsigned unassistedIndex_{};
    // Zero is serial and cannot be the subject of a helper stall check.
    unsigned checking_{}, stallGuard_{};
    unsigned preferred_{}, consecutive_{}, probe_{}, skip_{};
};
} // namespace detail

struct RenderStats {
    std::uint64_t parallelBatches{};
    std::uint64_t workerNodes{};
    std::uint64_t busyFallbacks{};
    std::uint64_t deadlineFallbacks{};
    std::uint64_t slowJoins{};
    std::uint64_t adaptiveSerial{};
    std::uint64_t adaptiveSwitches{};
    std::uint64_t skippedMeasurements{}, splitBatches{};
    std::uint64_t adaptiveBackoffs{}, cooldownBatches{}, unassistedBackoffs{};
    std::uint64_t joinStallChecks{}, joinStallRecoveries{}, joinStallBackoffs{};
    double joinWaitNanoseconds{};
    // Successful adaptive decisions by requested total width (1 = caller only).
    std::array<std::uint64_t, 65> widthBatches{};
    std::uint64_t recurringBackoffs{};
};

// Opt-in synchronous graph execution. Construct and destroy off audio.
// The thread count includes the caller. Idle helpers park between batches.
// Players sharing a pool run serially on contention. A claimed node must
// complete before process() returns, so scheduling delays can miss deadlines.
class RenderPool final {
public:
    explicit RenderPool(unsigned threads, std::uint32_t minimumFrames = 256);
    // Optional OS scheduling request applies only to the dedicated helpers.
    RenderPool(unsigned threads, std::uint32_t minimumFrames, WorkerPriority);
    RenderPool(unsigned threads, std::uint32_t minimumFrames, WorkerPriority, SchedulingPolicy);
    SchedulingPolicy policy() const noexcept { return policy_; }
    ~RenderPool();
    unsigned elevatedWorkers() const noexcept { return elevated_; }
    RenderPool(const RenderPool&) = delete;
    RenderPool& operator=(const RenderPool&) = delete;
    unsigned threads() const noexcept { return threads_; }
    std::uint32_t minimumFrames() const noexcept { return minimumFrames_; }
private:
    friend class Player;
    using Task = void (*)(void*, unsigned) noexcept;
    bool run(unsigned count, void* context, Task, RenderStats&, unsigned width,
             DispatchCutoff* waitStart = nullptr) noexcept;
    struct State;
    std::unique_ptr<State> state_;
    SchedulingPolicy policy_;
    unsigned threads_;
    unsigned elevated_{};
    std::uint32_t minimumFrames_;
};

} // namespace cell::graph
