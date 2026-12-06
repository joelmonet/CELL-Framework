// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>

#if __has_include(<stop_token>)
#include <stop_token>
#endif

namespace cell {

#if defined(__cpp_lib_jthread) && __cpp_lib_jthread >= 201911L && !defined(CELL_FORCE_PORTABLE_JOINING_THREAD)
using StopToken = std::stop_token;
using JoiningThread = std::jthread;
#else

class JoiningThread;

// The portable contract covers cooperative stop queries. Wake any external
// condition variable used by the worker as part of the owner's shutdown.
class StopToken {
public:
    StopToken() noexcept = default;
    bool stop_requested() const noexcept {
        return state_ && state_->load(std::memory_order_acquire) == State::requested;
    }
    bool stop_possible() const noexcept {
        return state_ && state_->load(std::memory_order_acquire) != State::unavailable;
    }

private:
    enum class State { possible, requested, unavailable };
    using SharedState = std::atomic<State>;

    friend class JoiningThread;
    explicit StopToken(std::shared_ptr<SharedState> state) noexcept : state_(std::move(state)) {}

    std::shared_ptr<SharedState> state_;
};

// Starting, joining or replacing a worker belongs on a control thread.
class JoiningThread {
public:
    JoiningThread() noexcept = default;

    template<class Function, class... Args>
        requires (!std::is_same_v<std::remove_cvref_t<Function>, JoiningThread>)
    explicit JoiningThread(Function&& function, Args&&... args)
        : state_(std::make_shared<StopToken::SharedState>(StopToken::State::possible)),
          worker_([state = state_, task = std::decay_t<Function>(std::forward<Function>(function)),
                   arguments = std::tuple<std::decay_t<Args>...>(std::forward<Args>(args)...)]() mutable {
              std::apply([&](auto&&... values) {
                  if constexpr (std::is_invocable_v<decltype(task), StopToken, decltype(values)...>)
                      std::invoke(std::move(task), StopToken(state), std::forward<decltype(values)>(values)...);
                  else
                      std::invoke(std::move(task), std::forward<decltype(values)>(values)...);
              }, std::move(arguments));
          }) {}

    ~JoiningThread() { finish(); }

    JoiningThread(JoiningThread&&) noexcept = default;
    JoiningThread& operator=(JoiningThread&& other) noexcept {
        if (this != &other) {
            finish();
            state_ = std::move(other.state_);
            worker_ = std::move(other.worker_);
        }
        return *this;
    }

    JoiningThread(const JoiningThread&) = delete;
    JoiningThread& operator=(const JoiningThread&) = delete;

    bool joinable() const noexcept { return worker_.joinable(); }
    void join() { worker_.join(); }
    void detach() { worker_.detach(); }
    std::thread::id get_id() const noexcept { return worker_.get_id(); }
    std::thread::native_handle_type native_handle() { return worker_.native_handle(); }

    StopToken get_stop_token() const noexcept { return StopToken(state_); }
    bool request_stop() noexcept {
        auto previous = StopToken::State::possible;
        return state_ && state_->compare_exchange_strong(previous, StopToken::State::requested,
                                                         std::memory_order_acq_rel);
    }

    void swap(JoiningThread& other) noexcept {
        state_.swap(other.state_);
        worker_.swap(other.worker_);
    }
    friend void swap(JoiningThread& a, JoiningThread& b) noexcept { a.swap(b); }

private:
    void finish() {
        if (worker_.joinable()) {
            request_stop();
            worker_.join();
        }
        if (state_) {
            // An explicitly joined or detached worker can leave an unrequested
            // token behind. With the last requester gone, it can no longer stop.
            auto previous = StopToken::State::possible;
            state_->compare_exchange_strong(previous, StopToken::State::unavailable,
                                             std::memory_order_acq_rel);
        }
    }

    std::shared_ptr<StopToken::SharedState> state_;
    std::thread worker_;
};

#endif
} // namespace cell
