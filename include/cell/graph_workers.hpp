// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cstdint>
#include <memory>

namespace cell::graph {

struct RenderStats {
    std::uint64_t parallelBatches{};
    std::uint64_t workerNodes{};
    std::uint64_t busyFallbacks{};
};

// Opt-in synchronous graph execution. Construct and destroy off audio.
// The thread count includes the caller. Idle helpers park between batches.
// Players sharing a pool run serially on contention. A claimed node must
// complete before process() returns, so scheduling delays can miss deadlines.
class RenderPool final {
public:
    explicit RenderPool(unsigned threads, std::uint32_t minimumFrames = 256);
    ~RenderPool();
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
    std::uint32_t minimumFrames_;
};

} // namespace cell::graph
