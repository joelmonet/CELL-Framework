// SDK handoff candidate. Control thread only. Time is monotonic milliseconds.
#pragma once
#include <cstdint>

namespace cell::detail {
class LatencyNotifications {
public:
    enum class Action { none, restart, requestCommit };
    void reset() noexcept { *this = {}; }
    Action observe(std::int64_t request, std::int64_t activation, bool active,
                   std::uint32_t wanted, std::uint32_t actual, bool reaper,
                   std::int64_t now, bool permitFallback) noexcept {
        if (request <= lastRequest_ || activation < activation_) return Action::none;
        lastRequest_ = request;
        if (activation != activation_) {
            activation_ = activation;
            waiting_ = committed_ = false;
        }
        if (!active || wanted == actual) {
            const bool followUp = active && committed_ && target_ == actual;
            waiting_ = committed_ = false;
            return followUp ? Action::restart : Action::none;
        }
        if (!waiting_ || wanted != target_) {
            waiting_ = true;
            committed_ = false;
            target_ = wanted;
            sent_ = now;
            return Action::restart;
        }
        if (now - sent_ < (reaper ? 250 : 500)) return Action::none;
        sent_ = now;
        if (!reaper && permitFallback) {
            committed_ = true;
            return Action::requestCommit;
        }
        return Action::restart;
    }
private:
    std::int64_t lastRequest_ = 0, activation_ = -1, sent_ = 0;
    std::uint32_t target_ = 0;
    bool waiting_ = false, committed_ = false;
};
}
