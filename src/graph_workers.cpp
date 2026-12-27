// SPDX-License-Identifier: Apache-2.0
#include <cell/graph_workers.hpp>
#include <cell/realtime.hpp>
#include <algorithm>
#include <atomic>
#include <cfenv>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__) && __has_include(<pthread/qos.h>)
#include <pthread/qos.h>
#define CELL_GRAPH_DARWIN_QOS 1
#elif defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace cell::graph {

namespace {
// Only runs during worker startup and teardown. No scheduling changes on
// the host thread. Thread-local POSIX policies end with the helper.
struct AudioPriority {
#if defined(_WIN32)
    HMODULE module{};
    HANDLE task{};
    using Revert = BOOL (WINAPI*)(HANDLE);
    Revert revert{};
    ~AudioPriority() {
        if (task) revert(task);
        if (module) FreeLibrary(module);
    }
#endif
    bool request() noexcept {
#if defined(_WIN32)
        module = LoadLibraryExW(L"avrt.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return false;
        using Join = HANDLE (WINAPI*)(LPCWSTR, LPDWORD);
        const auto join = reinterpret_cast<Join>(GetProcAddress(module, "AvSetMmThreadCharacteristicsW"));
        revert = reinterpret_cast<Revert>(GetProcAddress(module, "AvRevertMmThreadCharacteristics"));
        DWORD index = 0;
        if (join && revert) task = join(L"Pro Audio", &index);
        return task != nullptr;
#elif defined(CELL_GRAPH_DARWIN_QOS)
        return pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) == 0;
#elif defined(__linux__)
        sched_param parameters{};
        parameters.sched_priority = sched_get_priority_min(SCHED_RR);
        return parameters.sched_priority > 0 &&
            pthread_setschedparam(pthread_self(), SCHED_RR, &parameters) == 0;
#else
        return false;
#endif
    }
};
} // namespace

void detail::LevelTiming::History::push(double cost) noexcept {
    a = b;
    b = c;
    c = cost;
    if (count < 3) ++count;
}

double detail::LevelTiming::History::median() const noexcept {
    return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

bool detail::LevelTiming::dispatch(std::uint32_t frames) const noexcept {
    // Avoid even a trial wakeup for cheap levels. Compare ns/frame within
    // a size range so short automation segments don't bias the baseline.
    if (serial_.count < 3 || serial_.median() * frames < 40000.) return false;
    if (parallel_.count < 3) return true;
    // Recheck the other path on real work, never replay stateful DSP.
    return consecutive_ >= 32 ? !preferParallel_ : preferParallel_;
}

bool detail::LevelTiming::observe(bool dispatched, std::uint32_t frames, double ns) noexcept {
    if (!frames) return false;
    (dispatched ? parallel_ : serial_).push(ns / frames);
    if (serial_.count < 3 || parallel_.count < 3) return false;
    const auto serial = serial_.median();
    // Require a clear win to enable workers. A smaller margin keeps them on.
    const bool next = serial * frames >= 40000. &&
        parallel_.median() < serial * (preferParallel_ ? 0.95 : 0.85);
    const bool changed = next != preferParallel_;
    preferParallel_ = next;
    if (changed || dispatched != next) consecutive_ = 0;
    else if (consecutive_ < 32) ++consecutive_;
    return changed;
}

struct RenderPool::State {
    static constexpr unsigned stop = ~0u;
    std::atomic_flag busy = ATOMIC_FLAG_INIT;
    std::atomic<unsigned> available{0};
    std::atomic<unsigned> remaining{0};
    std::atomic<unsigned> started{0}, elevated{0};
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
        if (count >= workers.size()) available.notify_all();
        else for (unsigned i = 0; i < count; ++i) available.notify_one();
#endif
    }
    void work(WorkerPriority priority) noexcept {
        AudioPriority policy;
        if (priority == WorkerPriority::audio && policy.request())
            elevated.fetch_add(1, std::memory_order_relaxed);
        std::fesetround(FE_TONEAREST);
        ScopedNoDenormals denormals;
        started.fetch_add(1, std::memory_order_release);
        for (;;) {
            const auto index = claim();
            if (index == stop) return;
            if (index) {
                task(context, index);
                const auto before = remaining.fetch_sub(1, std::memory_order_release);
#if defined(__cpp_lib_atomic_wait)
                if (before == 1) remaining.notify_one();
#else
                (void)before;
#endif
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
    : RenderPool(threads, minimumFrames, WorkerPriority::normal) {}

RenderPool::RenderPool(unsigned threads, std::uint32_t minimumFrames, WorkerPriority priority)
    : RenderPool(threads, minimumFrames, priority, SchedulingPolicy::fixed) {}

RenderPool::RenderPool(unsigned threads, std::uint32_t minimumFrames, WorkerPriority priority,
                       SchedulingPolicy policy)
    : policy_(policy), threads_(threads), minimumFrames_(minimumFrames) {
    if (!threads || threads > 64 || !minimumFrames)
        throw std::invalid_argument("Graph pool needs 1 to 64 threads and a positive frame threshold");
    if (threads == 1) return;
    state_ = std::make_unique<State>();
    state_->workers.reserve(threads - 1);
    for (unsigned i = 1; i < threads; ++i)
        state_->workers.emplace_back(&State::work, state_.get(), priority);
    // Publish a fully started pool. Never wait for thread creation on first use.
    while (state_->started.load(std::memory_order_acquire) != threads - 1)
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    elevated_ = state_->elevated.load(std::memory_order_relaxed);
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
    s.remaining.store(count - 1, std::memory_order_relaxed);
    s.publish(count - 1);
    // Reserve the first node for the caller, then steal anything still unclaimed.
    task(context, 0);
    unsigned helpers = count - 1;
    while (const auto index = s.claim()) {
        task(context, index);
        --helpers;
    }
    // Account for stolen tasks in one operation. The final acquire joins
    // every release in this batch, including helpers that finished early.
    const auto stolen = count - 1 - helpers;
    if (stolen) s.remaining.fetch_sub(stolen, std::memory_order_acquire);
    if (helpers) {
        unsigned spins = 0;
        auto pending = s.remaining.load(std::memory_order_acquire);
        while (pending && spins++ < 256)
            pending = s.remaining.load(std::memory_order_acquire);
        if (pending) {
            ++stats.slowJoins;
            // A higher-priority caller must give a descheduled worker CPU time.
            // Never abandon a claimed node or run mutable DSP twice.
            do {
#if defined(__cpp_lib_atomic_wait)
                s.remaining.wait(pending, std::memory_order_relaxed);
#else
                std::this_thread::sleep_for(std::chrono::microseconds(1));
#endif
                pending = s.remaining.load(std::memory_order_acquire);
            } while (pending);
        }
    }
    s.busy.clear(std::memory_order_release);
    ++stats.parallelBatches;
    stats.workerNodes += helpers;
    return true;
}

} // namespace cell::graph
