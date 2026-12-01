// Original Cell Framework implementation; see LICENSE.
#pragma once

#include <cell/json.hpp>
#include <cell/level_meter.hpp>
#include <atomic>
#include <cmath>
#include <optional>

namespace cell::web {
// Single audio-thread producer, one or more readers. Preparation and clear
// run on the audio thread or while rendering is stopped.
class OutputMeter {
public:
    struct Levels {
        float peak{}, rms{};
        std::optional<float> heldPeak{};
        bool clipped{};
    };

    void setEnabled(bool enabled) noexcept {
        auto state = state_.load(std::memory_order_relaxed);
        while (bool(state & 1) != enabled &&
               !state_.compare_exchange_weak(state, state + 1, std::memory_order_release,
                                             std::memory_order_relaxed)) {}
    }

    void prepare(double sampleRate) noexcept {
        if (meter_.prepare(sampleRate)) publishReading({}, state_.load(std::memory_order_relaxed));
    }

    void publish(AudioBlock<float> audio) noexcept {
        const auto state = state_.load(std::memory_order_acquire);
        if (!(state & 1) || !audio.frames || !audio.channelCount) return;
        if (state != renderedState_) {
            meter_.clear();
            renderedState_ = state;
        }
        meter_.process(audio);
        publishReading(meter_.reading(), state);
    }

    // Disconnected output channels count as silence.
    static Levels measure(AudioBlock<float> audio) noexcept {
        const auto values = LevelMeter::instantaneous(audio);
        return {values.peak, values.rms};
    }

    void clear() noexcept {
        meter_.clear();
        publishReading({}, state_.load(std::memory_order_relaxed));
    }

    Levels levels() const noexcept {
        if (publishedState_.load(std::memory_order_acquire) != state_.load(std::memory_order_acquire))
            return {0.f, 0.f, 0.f, false};
        return {peak_.load(std::memory_order_relaxed), rms_.load(std::memory_order_relaxed),
                heldPeak_.load(std::memory_order_relaxed), clipped_.load(std::memory_order_relaxed)};
    }

    std::string snapshot() const { return snapshot(levels()); }

    // GUI thread. Quantize values to the same resolution as the meter display.
    static std::string snapshot(Levels values, std::optional<Levels> input = {},
                                std::optional<float> reduction = {}) {
        using V = json::Value;
        auto reading = [](const char* key, float amplitude, const Levels& levels) {
            const auto upper = levels.heldPeak ? 6.0 : 0.0;
            const auto db = [upper](float value) {
                const double safe = std::isfinite(value) ? value : 0.0;
                return std::clamp(std::round(200 * std::log10(std::max(safe, .001))) / 10, -60., upper);
            };
            V::Object result{{"key", V(std::string(key))}, {"minimum", V(-60.0)}, {"maximum", V(upper)},
                {"unit", V(std::string("dBFS"))}, {"value", V(db(amplitude))}};
            if (levels.heldPeak) {
                result.emplace("heldPeak", V(db(*levels.heldPeak)));
                result.emplace("clipped", V(levels.clipped));
            }
            return V(std::move(result));
        };
        V::Array meters{reading("output-peak", values.peak, values), reading("output-rms", values.rms, values)};
        if (input) {
            meters.push_back(reading("input-peak", input->peak, *input));
            meters.push_back(reading("input-rms", input->rms, *input));
        }
        if (reduction && std::isfinite(*reduction)) {
            const double db = std::round(std::clamp(double(*reduction), 0.0, 60.0) * 10) / 10;
            meters.emplace_back(V::Object{{"key", V("gain-reduction")}, {"minimum", V(0.)},
                {"maximum", V(60.)}, {"unit", V("dB")}, {"value", V(db)}});
        }
        return json::write(V(V::Object{{"type", V("meters")}, {"meters", V(std::move(meters))}}));
    }

private:
    void publishReading(LevelMeter::Reading reading, std::uint32_t state) noexcept {
        peak_.store(reading.peak, std::memory_order_relaxed);
        rms_.store(reading.rms, std::memory_order_relaxed);
        heldPeak_.store(reading.heldPeak, std::memory_order_relaxed);
        clipped_.store(reading.clipped, std::memory_order_relaxed);
        publishedState_.store(state, std::memory_order_release);
    }

    static_assert(std::atomic<float>::is_always_lock_free && std::atomic<bool>::is_always_lock_free &&
                  std::atomic<std::uint32_t>::is_always_lock_free);
    LevelMeter meter_;
    // The low bit is visibility. Each change also identifies a fresh session.
    std::atomic<std::uint32_t> state_{}, publishedState_{};
    std::uint32_t renderedState_{};
    std::atomic<bool> clipped_{false};
    std::atomic<float> peak_{0}, rms_{0}, heldPeak_{0};
};
} // namespace cell::web
