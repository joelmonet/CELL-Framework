// Optional per-node scheduler for graphs inside a plug-in. Audio owner only.
// Use the host's sample clock relative to the block input, never wall time.
#pragma once
#include <cell/parameters.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace cell {
enum class ControlStage { input, output };

// Allocate while preparing a node. One ordered queue per processing stage.
// All time values are samples. No heap, mutex, or host callback is used here.
template<std::size_t Capacity = 512>
class CompensatedAutomation {
    static_assert(Capacity > 0);
    using Sample = std::uint64_t;
    struct Change { Sample due; ParamId id; double value; };
    struct Queue {
        std::array<Change, Capacity> events{};
        std::size_t head{}, size{};
        Change& at(std::size_t n) noexcept { return events[(head + n) % Capacity]; }
        void pop() noexcept { head = (head + 1) % Capacity; --size; }
        bool push(Change e) noexcept {
            if (size == Capacity) return false;
            // Normal append is constant time. A shorter path after a graph
            // swap can put a newer event ahead of a retained one.
            auto n = size++;
            while (n && at(n-1).due > e.due) {
                at(n) = at(n-1);
                --n;
            }
            at(n) = e;
            return true;
        }
    };
    Queue input_, output_;
    Queue* earliest() noexcept {
        if (!input_.size) return output_.size ? &output_ : nullptr;
        if (!output_.size || input_.at(0).due <= output_.at(0).due) return &input_;
        return &output_;
    }
public:
    bool pending() const noexcept { return input_.size || output_.size; }

    // 'at' already includes the event offset. 'lead' is the latency up to
    // this node in its branch. A full queue refuses the event without
    // changing audible parameters. The owner must handle false explicitly.
    [[nodiscard]] bool schedule(Sample at, ParamId id, double plain,
                                Sample lead, Sample own, ControlStage stage) noexcept {
        const bool out = stage == ControlStage::output;
        constexpr auto max = std::numeric_limits<Sample>::max();
        if (lead > max-at || (out && own > max-at-lead)) return false;
        return (out ? output_ : input_).push({at+lead+(out ? own : 0),id,plain});
    }

    // Drain once per node before processing [start, start+frames).
    // Supply a nonthrowing sink with room for up to 2*Capacity events.
    template<class Sink>
    void drain(Sample start, std::uint32_t frames, Sink&& sink) noexcept {
        while (auto* q = earliest()) {
            const auto e = q->at(0);
            const auto offset = e.due > start ? e.due-start : 0;
            if (offset >= frames) break;
            q->pop();
            sink(ParameterEvent{std::uint32_t(offset), e.id, e.value});
        }
    }

    // Only transfer after the graph owner has matched instance, type and
    // parameter schema. For a preset load or removed node, discard instead.
    [[nodiscard]] bool adopt(CompensatedAutomation& old, Sample oldNow, Sample now) noexcept {
        if (this == &old || pending()) return false;
        for (auto* q : {&old.input_, &old.output_}) {
            if (!q->size) continue;
            const auto last=q->at(q->size-1).due;
            if (last>oldNow && last-oldNow>std::numeric_limits<Sample>::max()-now) return false;
        }
        for (auto* q : {&old.input_, &old.output_}) {
            auto& target = q == &old.input_ ? input_ : output_;
            while (q->size) {
                auto change = q->at(0);
                change.due = now + (change.due > oldNow ? change.due-oldNow : 0);
                target.at(target.size++) = change;
                q->pop();
            }
        }
        return true;
    }

    template<class Set>
    void flush(Set&& set) noexcept {
        while (auto* q = earliest()) {
            const auto e = q->at(0);
            q->pop();
            set(e.id,e.value);
        }
    }
};
}
