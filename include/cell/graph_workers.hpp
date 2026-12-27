// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <chrono>
#include <cstdint>
#include <memory>

namespace cell::graph {

// Absolute cutoff for starting a new parallel batch. Use the host deadline
// minus a safety margin. The default avoids reading the clock altogether.
using DispatchCutoff = std::chrono::steady_clock::time_point;

enum class WorkerPriority { normal, audio };

struct RenderStats {
    std::uint64_t parallelBatches{};
    std::uint64_t workerNodes{};
    std::uint64_t busyFallbacks{};
    std::uint64_t deadlineFallbacks{};
    std::uint64_t slowJoins{};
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
    ~RenderPool();
    unsigned elevatedWorkers() const noexcept { return elevated_; }
    RenderPool(const RenderPool&) = delete;
    RenderPool& operator=(const RenderPool&) = delete;
    unsigned threads() const noexcept { return threads_; }
    std::uint32_t minimumFrames() const noexcept { return minimumFrames_; }
private:
    friend class Player;
    using Task = void (*)(void*, unsigned) noexcept;
    bool run(unsigned count, void* context, Task, RenderStats&) noexcept;
    struct State;
    std::unique_ptr<State> state_;
    unsigned threads_;
    unsigned elevated_{};
    std::uint32_t minimumFrames_;
};

} // namespace cell::graph
