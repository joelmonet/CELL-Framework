// Original Cell Framework implementation; see LICENSE.
#pragma once

#include <cell/json.hpp>
#include <cell/level_meter.hpp>
#include <cell/plugin.hpp>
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
        std::optional<float> vu{};
        std::optional<float> reduction{};
    };

    // Attach once before exposing the editor. The processor owns the source.
    void setGainReductionSource(const GainReductionSource* source) noexcept { reductionSource_ = source; }

    void setEnabled(bool enabled) noexcept {
        auto state = state_.load(std::memory_order_relaxed);
        while (bool(state & 1) != enabled &&
               !state_.compare_exchange_weak(state, state + 1, std::memory_order_release,
                                             std::memory_order_relaxed)) {}
    }

    void prepare(double sampleRate) noexcept {
        if (meter_.prepare(sampleRate)) publishReading({}, state_.load(std::memory_order_relaxed));
    }

    void publish(AudioBlock<float> audio, bool effectApplied = true) noexcept {
        const auto state = state_.load(std::memory_order_acquire);
        if (!(state & 1) || !audio.frames || !audio.channelCount) return;
        if (state != renderedState_) {
            meter_.clear();
            renderedState_ = state;
        }
        meter_.process(audio);
        const auto reduction = reductionSource_ ? (effectApplied ? reductionSource_->gainReductionDb() : 0.f) : unavailable;
        publishReading(meter_.reading(), state, reduction);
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
            return {0.f, 0.f, 0.f, false, 0.f};
        const auto reduction = reduction_.load(std::memory_order_relaxed);
        return {peak_.load(std::memory_order_relaxed), rms_.load(std::memory_order_relaxed),
                heldPeak_.load(std::memory_order_relaxed), clipped_.load(std::memory_order_relaxed),
                vu_.load(std::memory_order_relaxed),
                std::isfinite(reduction) ? std::optional<float>(std::max(0.f, reduction)) : std::nullopt};
    }

    std::string snapshot() const { return snapshot(levels()); }

    // GUI thread. Quantize values to the same resolution as the meter display.
    static std::string snapshot(Levels values, std::optional<Levels> input = {},
                                std::optional<float> reduction = {}, double vuReferenceDbfs = -18.) {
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
        const auto reference = std::isfinite(vuReferenceDbfs) ? vuReferenceDbfs : -18.;
        const auto vu = [&](const char* key, float amplitude) {
            const double level = std::isfinite(amplitude) && amplitude > 0 ? 20 * std::log10(double(amplitude)) - reference : -20.;
            const auto reading = std::round(std::clamp(level, -20., 3.) * 10) / 10;
            meters.emplace_back(V::Object{{"key", V(key)}, {"minimum", V(-20.)}, {"maximum", V(3.)},
                {"unit", V("VU")}, {"value", V(reading)}});
        };
        if (values.vu) vu("output-vu", *values.vu);
        if (input && input->vu) vu("input-vu", *input->vu);
        if (!reduction) reduction = values.reduction;
        if (reduction && std::isfinite(*reduction)) {
            const double db = std::round(std::clamp(double(*reduction), 0.0, 60.0) * 10) / 10;
            meters.emplace_back(V::Object{{"key", V("gain-reduction")}, {"minimum", V(0.)},
                {"maximum", V(60.)}, {"unit", V("dB")}, {"value", V(db)}});
        }
        return json::write(V(V::Object{{"type", V("meters")}, {"meters", V(std::move(meters))}}));
    }

private:
    static constexpr float unavailable = std::numeric_limits<float>::quiet_NaN();

    void publishReading(LevelMeter::Reading reading, std::uint32_t state, float reduction = unavailable) noexcept {
        peak_.store(reading.peak, std::memory_order_relaxed);
        rms_.store(reading.rms, std::memory_order_relaxed);
        heldPeak_.store(reading.heldPeak, std::memory_order_relaxed);
        clipped_.store(reading.clipped, std::memory_order_relaxed);
        vu_.store(reading.vu, std::memory_order_relaxed);
        reduction_.store(reduction, std::memory_order_relaxed);
        publishedState_.store(state, std::memory_order_release);
    }

    static_assert(std::atomic<float>::is_always_lock_free && std::atomic<bool>::is_always_lock_free &&
                  std::atomic<std::uint32_t>::is_always_lock_free);
    LevelMeter meter_;
    const GainReductionSource* reductionSource_{};
    // The low bit is visibility. Each change also identifies a fresh session.
    std::atomic<std::uint32_t> state_{}, publishedState_{};
    std::uint32_t renderedState_{};
    std::atomic<bool> clipped_{false};
    std::atomic<float> peak_{0}, rms_{0}, heldPeak_{0}, vu_{0}, reduction_{unavailable};
};
} // namespace cell::web
