// SPDX-License-Identifier: Apache-2.0
#include <cell/graph_workers.hpp>
#include <cell/realtime.hpp>
#include <algorithm>
#include <atomic>
#include <bit>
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

unsigned detail::LevelTiming::select(std::uint32_t frames, unsigned limit, double headroomNs) const noexcept {
    if (limit < 2 || costs_[0].count < 3) return 1;
    const auto serialNs = costs_[0].median() * frames;
    // Require at least 20 us of estimated serial work per participant.
    unsigned last = 0;
    while (last < 6 && (1u << last) < limit &&
           serialNs >= 20000. * std::min(2u << last, limit)) ++last;
    if (!last) return 1;
    const auto width = [limit](unsigned i) { return std::min(1u << i, limit); };
    if (headroomNs <= serialNs) {
        // Too little room for a serial refresh or unmeasured trial. Choose
        // the fastest measured path, even for a gain below the usual margin.
        unsigned best = 0;
        for (unsigned i = 1; i <= last; ++i)
            if (costs_[i].count == 3 && costs_[i].median() < costs_[best].median()) best = i;
        return width(best);
    }
    for (unsigned i = 1; i <= last; ++i)
        if (costs_[i].count < 3) return width(i);
    const auto current = std::min(preferred_, last);
    if (consecutive_ < 32) return width(current);
    // Rotate through the other measured widths, including the serial path.
    const auto other = probe_ % last;
    return width(other < current ? other : other + 1);
}

bool detail::LevelTiming::observe(unsigned width, std::uint32_t frames, double ns) noexcept {
    if (!frames || !width || width > 64) return false;
    const unsigned index = std::bit_width(width - 1u);
    auto& sample = costs_[index];
    const bool refresh = sample.count == 3 && consecutive_ >= 32 && index != preferred_;
    sample.width = width;
    sample.push(ns / frames);
    if (costs_[0].count < 3) return false;
    // Among stable estimates, favor smaller teams. Expanding needs a 15%
    // gain. Retaining an already larger team needs only a 5% gain.
    unsigned next = 0;
    for (unsigned i = 1; i < 7; ++i) {
        if (costs_[i].count < 3 || costs_[0].median() * frames < 20000. * costs_[i].width) break;
        const double margin = i <= preferred_ ? 0.95 : 0.85;
        if (costs_[i].median() < costs_[next].median() * margin) next = i;
    }
    const bool changed = next != preferred_;
    if (refresh) ++probe_;
    preferred_ = next;
    if (changed || index != next) consecutive_ = 0;
    else if (consecutive_ < 32) ++consecutive_;
    return changed;
}

struct RenderPool::State {
    static constexpr unsigned stop = ~0u;
    std::atomic_flag busy = ATOMIC_FLAG_INIT;
    std::atomic<unsigned> available{0};
    std::atomic<unsigned> remaining{0};
    // For a reduced team, available counts admission tickets. Only ticket
    // holders and the caller drain jobs. This also bounds late wakeups.
    std::atomic<unsigned> jobs{0};
    bool reduced{};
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
    unsigned drain() noexcept {
        unsigned done = 0;
        auto n = jobs.load(std::memory_order_relaxed);
        while (n) {
            if (jobs.compare_exchange_weak(n, n - 1, std::memory_order_relaxed)) {
                task(context, n);
                ++done;
                --n;
            }
        }
        return done;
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
                if (reduced) drain();
                else task(context, index);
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

bool RenderPool::run(unsigned count, void* context, Task task, RenderStats& stats, unsigned width) noexcept {
    if (!state_ || count < 2 || width < 2) return false;
    auto& s = *state_;
    if (s.busy.test_and_set(std::memory_order_acquire)) {
        ++stats.busyFallbacks;
        return false;
    }
    s.task = task;
    s.context = context;
    s.reduced = width < threads_ && width < count;
    const auto tickets = s.reduced ? width - 1 : count - 1;
    if (s.reduced) s.jobs.store(count - 1, std::memory_order_relaxed);
    s.remaining.store(tickets, std::memory_order_relaxed);
    s.publish(tickets);
    // Reserve node zero for the caller, then take any work still available.
    task(context, 0);
    unsigned local = 0, withdrawn = 0;
    if (s.reduced) {
        local = s.drain();
        withdrawn = s.available.exchange(0, std::memory_order_relaxed);
    } else {
        while (const auto index = s.claim()) {
            task(context, index);
            ++local;
        }
        withdrawn = local;
    }
    // Each admitted helper releases its ticket only after its final node.
    if (withdrawn) s.remaining.fetch_sub(withdrawn, std::memory_order_acquire);
    if (tickets != withdrawn) {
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
    stats.workerNodes += count - 1 - local;
    return true;
}

} // namespace cell::graph
