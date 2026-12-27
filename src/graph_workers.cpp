// SPDX-License-Identifier: Apache-2.0
#include <cell/graph_workers.hpp>
#include <cell/realtime.hpp>
#include <atomic>
#include <cfenv>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <vector>

namespace cell::graph {

struct RenderPool::State {
    static constexpr unsigned stop = ~0u;
    std::atomic_flag busy = ATOMIC_FLAG_INIT;
    std::atomic<unsigned> available{0};
    std::atomic<unsigned> completed{0};
    Task task{};
    void* context{};
    std::vector<std::thread> workers;

    // Only a successful claim grants access to the task and its stack context.
    // Even if the same count recurs, the acquire sees the current publication.
    unsigned claim() noexcept {
        auto n = available.load(std::memory_order_relaxed);
        while (n && n != stop && !available.compare_exchange_weak(
                   n, n - 1, std::memory_order_acquire, std::memory_order_relaxed)) {}
        return n;
    }
    void publish(unsigned count) noexcept {
        available.store(count, std::memory_order_release);
#if defined(__cpp_lib_atomic_wait)
        if (count == 1) available.notify_one();
        else available.notify_all();
#endif
    }
    void work() noexcept {
        std::fesetround(FE_TONEAREST);
        ScopedNoDenormals denormals;
        for (;;) {
            const auto index = claim();
            if (index == stop) return;
            if (index) {
                task(context, index);
                completed.fetch_add(1, std::memory_order_release);
            } else {
#if defined(__cpp_lib_atomic_wait)
                available.wait(0, std::memory_order_relaxed);
#else
                // Older standard libraries without atomic wait. Only helpers sleep.
                std::this_thread::sleep_for(std::chrono::microseconds(50));
#endif
            }
        }
    }
    ~State() {
        publish(stop);
        for (auto& worker : workers) worker.join();
    }
};

RenderPool::RenderPool(unsigned threads, std::uint32_t minimumFrames)
    : threads_(threads), minimumFrames_(minimumFrames) {
    if (!threads || threads > 64 || !minimumFrames)
        throw std::invalid_argument("Graph pool needs 1 to 64 threads and a positive frame threshold");
    if (threads == 1) return;
    state_ = std::make_unique<State>();
    state_->workers.reserve(threads - 1);
    for (unsigned i = 1; i < threads; ++i)
        state_->workers.emplace_back(&State::work, state_.get());
}

RenderPool::~RenderPool() = default;

bool RenderPool::run(unsigned count, void* context, Task task, RenderStats& stats) noexcept {
    if (!state_ || count < 2) return false;
    auto& s = *state_;
    if (s.busy.test_and_set(std::memory_order_acquire)) {
        ++stats.busyFallbacks;
        return false;
    }
    s.task = task;
    s.context = context;
    s.completed.store(0, std::memory_order_relaxed);
    s.publish(count - 1);
    // Reserve the first node for the caller, then steal anything still unclaimed.
    task(context, 0);
    unsigned helpers = count - 1;
    while (const auto index = s.claim()) {
        task(context, index);
        --helpers;
    }
    // All helpers publish through one release sequence. Never abandon a node
    // or reuse its buffers while an older callback can still be writing them.
    if (helpers) {
        unsigned spins = 0;
        while (s.completed.load(std::memory_order_acquire) != helpers) {
            if (++spins == 256) {
                std::this_thread::yield();
                spins = 0;
            }
        }
    }
    s.busy.clear(std::memory_order_release);
    ++stats.parallelBatches;
    stats.workerNodes += helpers;
    return true;
}

} // namespace cell::graph
