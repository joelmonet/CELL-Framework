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
    if (count == 2) return (b + c) * .5;
    return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

bool detail::LevelTiming::History::ready(std::uint32_t frames) const noexcept {
    // Long buffers yield few samples per second. Use an agreeing pair for
    // expensive work until the third sample supplies the rolling median.
    return count == 3 || (count == 2 && frames >= 512 &&
        std::min(b, c) * frames >= 200000. && std::max(b, c) <= 1.25 * std::min(b, c));
}

bool detail::LevelTiming::skipMeasurement(std::uint32_t frames) noexcept {
    if (!skip_ || costs_[0].c * frames >= 20000.) return false;
    --skip_;
    return true;
}

void detail::LevelTiming::hold(unsigned index, unsigned batches) noexcept {
    holds_[index] = static_cast<std::uint8_t>(batches);
    if (index <= ceiling_) ceiling_ = static_cast<std::uint8_t>(index - 1);
}

void detail::LevelTiming::advanceHolds() noexcept {
    // A measured batch counts against every active hold. Expiring a short
    // hold on a smaller team must not lift a longer one on a wider team.
    const unsigned previous = ceiling_;
    ceiling_ = maxIndex;
    for (unsigned i = maxIndex; i > previous; --i)
        if (holds_[i] && --holds_[i]) ceiling_ = static_cast<std::uint8_t>(i - 1);
}

unsigned detail::LevelTiming::select(std::uint32_t frames, unsigned limit, double headroomNs) const noexcept {
    if (limit < 2 || !costs_[0].ready(frames)) return 1;
    const auto serialNs = costs_[0].median() * frames;
    // Require at least 20 us of estimated serial work per participant.
    unsigned last = 0;
    while (last < ceiling_ && (1u << last) < limit &&
           serialNs >= 20000. * std::min(2u << last, limit)) ++last;
    // The cap also applies to trials and to the tight-headroom path.
    // Keep calibration, refreshes and stall confirmations away from the
    // deadline. The margin matches the spread allowed for a stable pair.
    const bool tight = headroomNs <= serialNs * 1.25;
    // A suspect width must sit out one measured batch. Its old median
    // cannot override the cap or trigger an unsafe trial near a cutoff.
    if (checking_) {
        if (checking_ > ceiling_ || tight)
            last = std::min(last, checking_ - 1);
        else if (checking_ <= last)
            return std::min(1u << checking_, limit);
    }
    if (!last) return 1;
    const auto width = [limit](unsigned i) { return std::min(1u << i, limit); };
    const auto fits = [&](unsigned i) {
        const auto& h = costs_[i];
        return std::max({h.a, h.b, h.c}) * frames < headroomNs;
    };
    if (tight) {
        // Prefer a measured team whose recent worst case still fits. If
        // none fits, the fastest median is our best available estimate.
        unsigned best = 0;
        bool safe = fits(best);
        for (unsigned i = 1; i <= last; ++i) {
            if (!costs_[i].ready(frames)) continue;
            const bool candidate = fits(i);
            if (candidate != safe ? candidate : costs_[i].median() < costs_[best].median()) {
                best = i;
                safe = candidate;
            }
        }
        return width(best);
    }
    for (unsigned i = 1; i <= last; ++i)
        if (!costs_[i].ready(frames)) return width(i);
    const auto current = std::min(preferred_, last);
    if (consecutive_ < 32) return width(current);
    // Rotate through the other measured widths, including the serial path.
    // A low serial median can conceal a recent spike. Skip refreshes
    // that could repeat it, without starving the other measured widths.
    for (unsigned n = 0; n < last; ++n) {
        const auto other = (probe_ + n) % last;
        const auto trial = other < current ? other : other + 1;
        if (fits(trial)) return width(trial);
    }
    return width(current);
}

detail::LevelTiming::Update detail::LevelTiming::observe(
        unsigned width, std::uint32_t frames, double ns, double headroomNs, bool helperWorked, double joinNs) noexcept {
    if (!frames || !width || width > 64) return {};
    const unsigned index = std::bit_width(width - 1u);
    auto& sample = costs_[index];
    const bool trained = sample.ready(frames);
    const bool refresh = trained && consecutive_ >= 32 && index != preferred_;
    const bool guarded = coolingDown() || stallGuard_;
    if (coolingDown()) {
        const unsigned oldCap = ceiling_;
        advanceHolds();
        // If the caller took the last eight batches alone, the smaller
        // teams' old estimates no longer establish that helpers are ready.
        // Recalibrate up from one helper instead of retrying the wide team
        // immediately. A team still doing useful work keeps its history.
        if (oldCap && ceiling_ > oldCap && !index && !preferred_ && consecutive_ >= 7)
            for (unsigned i = 1; i <= oldCap; ++i) costs_[i] = {};
    }
    if (stallGuard_) --stallGuard_;
    const bool confirming = checking_ && index == checking_;
    auto stall = Stall::none;

    // Compare actual elapsed time with the fastest calibrated smaller team.
    // A refresh of a smaller team must not evict a proven faster, wider one.
    bool backedOff = false, unassisted = false, recurring = false;
    const auto previousUnassisted = unassistedIndex_;
    unassistedIndex_ = helperWorked ? 0 : index;
    if (index && (index >= preferred_ || checking_) && costs_[0].ready(frames)) {
        auto smaller = costs_[0].median();
        for (unsigned i = 1; i < index; ++i)
            if (costs_[i].ready(frames)) smaller = std::min(smaller, costs_[i].median());
        const double reference = smaller * frames;
        const bool severe = trained && ns >= reference * 1.50;
        const bool late = ns >= headroomNs && reference < headroomNs;
        const bool repeated = sample.count && sample.c >= smaller * 1.15;
        const bool losing = ns >= reference * 1.15;
        // Spikes spaced three calls apart never move a three-sample median.
        // Only count uses of this preference, excluding probes of other teams.
        if (trained && index == preferred_) {
            losses_ = static_cast<std::uint8_t>((losses_ << 1) | unsigned(losing));
            recurring = losing && std::popcount(losses_) >= 3;
        }
        const bool retry = !trained && retryDelay_[index];
        // A fast caller draining the entire batch is not evidence that
        // waking helpers provided a speedup. Allow one isolated empty wake.
        unassisted = !helperWorked && (previousUnassisted == index || retry);
        // A long join can mean a descheduled helper or uneven DSP. Only
        // consider it transient after a fresh, successful confirmation.
        // Never forgive a missed cutoff, cold trial, or recurring stall.
        if (severe && !recurring && !checking_ && !guarded &&
            index == preferred_ && !retryDelay_[index] && helperWorked &&
            sample.median() * frames < .95 * reference && sample.c < smaller &&
            ns < headroomNs && joinNs >= ns * .5 && joinNs <= ns &&
            ns - joinNs < .95 * reference) {
            checking_ = index;
            hold(index, 1);
            consecutive_ = 0;
            return {false, false, false, Stall::checking};
        }
        const bool failedCheck = confirming &&
            (!helperWorked || ns >= headroomNs || ns >= .95 * reference);
        if (severe || recurring || late || unassisted || failedCheck || (losing && (repeated || retry))) {
            if (checking_) stall = Stall::rejected;
            checking_ = 0;
            backedOff = true;
            auto& delay = retryDelay_[index];
            delay = delay ? std::min(64u, 2u * delay) : 8u;
            hold(index, delay);
            // Never promote a stale pre-stall median when the cap expires.
            // The next probe has to establish fresh costs with headroom.
            for (unsigned i = index; i < 7; ++i) costs_[i] = {};
        } else if (confirming) {
            stall = Stall::recovered;
            checking_ = 0;
            stallGuard_ = 16;
        }
    }
    if (!backedOff) {
        sample.width = width;
        sample.push(ns / frames);
    }
    if (width == 1) {
        skip_ = sample.count == 3 && ns < 20000. && sample.median() * frames < 20000. ? 15 : 0;
    }
    if (!costs_[0].ready(frames)) return {};
    // Among stable estimates, favor smaller teams. Expanding needs a 15%
    // gain. Retaining an already larger team needs only a 5% gain.
    unsigned next = 0;
    for (unsigned i = 1; i < 7; ++i) {
        if (!costs_[i].ready(frames) || costs_[0].median() * frames < 20000. * costs_[i].width) break;
        const double margin = i <= preferred_ ? 0.95 : 0.85;
        if (costs_[i].median() < costs_[next].median() * margin) next = i;
    }
    const bool changed = next != preferred_;
    if (changed) losses_ = 0;
    if (refresh) ++probe_;
    preferred_ = next;
    if (changed || index != next) consecutive_ = 0;
    else if (consecutive_ < 32) ++consecutive_;
    // A couple of good calibration samples must not erase the penalty
    // during recurring contention. Only a sustained preference clears it.
    if (consecutive_ >= 16) retryDelay_[index] = 0;
    return {changed, backedOff, unassisted, stall, recurring};
}

struct RenderPool::State {
    static constexpr unsigned stop = ~0u;
    std::atomic_flag busy = ATOMIC_FLAG_INIT;
    // Competing players touch only busy. Keep that traffic off the line
    // shared by workers publishing claims and completions.
    alignas(64) std::atomic<unsigned> available{0};
    std::atomic<unsigned> remaining{0};
    // A team smaller than the batch takes one ticket per helper. Isolate
    // the hot claim counter from the read-only task and completion counter.
    alignas(64) std::atomic<unsigned> nextJob{0};
    alignas(64) unsigned jobCount{};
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
    unsigned drain(unsigned& withdrawn) noexcept {
        unsigned done = 0;
        for (;;) {
            const auto slot = nextJob.fetch_add(1, std::memory_order_relaxed);
            if (slot >= jobCount) break;
            // The last claimant can retire all unused helper tickets before
            // starting the final job. Otherwise a late helper can join an
            // empty queue and keep the caller waiting until it runs again.
            if (slot + 1 == jobCount) {
                withdrawn = available.exchange(0, std::memory_order_relaxed);
                task(context, 1);
                return done + 1;
            }
            task(context, jobCount - slot);
            ++done;
        }
        return done;
    }
    void publish(unsigned count) noexcept {
        available.store(count, std::memory_order_release);
#if defined(__cpp_lib_atomic_wait)
        if (count >= workers.size()) available.notify_all();
        else for (unsigned i = 0; i < count; ++i) {
            // A running helper may already have closed the queue.
            if (i && !available.load(std::memory_order_relaxed)) break;
            available.notify_one();
        }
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
                unsigned withdrawn = 0;
                if (jobCount) drain(withdrawn);
                else task(context, index);
                // Complete the helper and its retired tickets together.
                const auto completed = 1 + withdrawn;
                const auto before = remaining.fetch_sub(completed, std::memory_order_release);
#if defined(__cpp_lib_atomic_wait)
                if (before == completed) remaining.notify_one();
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

bool RenderPool::run(unsigned count, void* context, Task task, RenderStats& stats, unsigned width,
                     DispatchCutoff* waitStart) noexcept {
    if (!state_ || count < 2 || width < 2) return false;
    auto& s = *state_;
    if (s.busy.test_and_set(std::memory_order_acquire)) {
        ++stats.busyFallbacks;
        return false;
    }
    s.task = task;
    s.context = context;
    // A helper reports completion once for its entire share, even when all
    // pool threads participate. One job per thread needs no extra queue.
    const auto tickets = std::min(width, count) - 1;
    s.jobCount = width < count ? count : 0;
    if (s.jobCount) s.nextJob.store(1, std::memory_order_relaxed);
    s.remaining.store(tickets, std::memory_order_relaxed);
    s.publish(tickets);
    // Reserve node zero for the caller, then take any work still available.
    task(context, 0);
    unsigned local = 0, withdrawn = 0;
    if (s.jobCount) {
        local = s.drain(withdrawn);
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
            if (waitStart) *waitStart = std::chrono::steady_clock::now();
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
