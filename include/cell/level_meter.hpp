// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cell/audio.hpp>
#include <numbers>

namespace cell {

// Audio-thread meter for a mono channel or a whole bus. Stereo and surround
// RMS use mean channel power. An unconnected channel counts as silence.
class LevelMeter {
public:
    struct Reading {
        float peak{}, rms{}, heldPeak{};
        bool clipped{};
        float vu{}; // Rectified response as sine-equivalent RMS amplitude.
    };

    // Prepare before rendering. The default calibration is 48 kHz.
    bool prepare(double sampleRate) noexcept {
        if (!std::isfinite(sampleRate) || sampleRate < 1000 || sampleRate > 768000) return false;
        quantum_ = static_cast<std::uint32_t>(std::round(sampleRate / 100));
        const auto seconds = quantum_ / sampleRate;
        peakFall_ = dbToGain(static_cast<float>(-36 * seconds));
        holdFall_ = dbToGain(static_cast<float>(-24 * seconds));
        vuFilter_ = vuCoefficients(seconds);
        clear();
        return true;
    }

    void process(AudioBlock<float> block) noexcept {
        if (!block.channelCount) return;
        while (block.frames) {
            const auto frames = std::min(block.frames, quantum_ - pendingFrames_);
            const auto window = measure<true>(block.slice(0, frames));
            pendingPeak_ = std::max(pendingPeak_, window.peak);
            pendingEnergy_ += window.energy;
            pendingRectified_ += window.rectified;
            pendingFrames_ += frames;
            if (pendingFrames_ == quantum_) commit();
            block = block.slice(frames, block.frames - frames);
        }
    }

    Reading reading() const noexcept {
        const auto frames = std::min(windowFrames_, completedFrames_ + pendingFrames_);
        const auto trim = completedFrames_ == windowFrames_ ?
            buckets_[next_] * (double(pendingFrames_) / quantum_) : 0.0;
        const auto energy = std::max(0.0, energy_ + pendingEnergy_ - trim);
        return {std::max(peak_, pendingPeak_), frames ? static_cast<float>(std::sqrt(energy / frames)) : 0.f,
                std::max(heldPeak_, pendingPeak_), clipRemaining_ != 0 || pendingPeak_ >= 1.f,
                static_cast<float>(std::clamp(vu_, 0., double(std::numeric_limits<float>::max())))};
    }

    void clear() noexcept {
        buckets_.fill(0.0);
        energy_ = pendingEnergy_ = 0;
        pendingRectified_ = vu_ = velocity_ = 0;
        pendingFrames_ = completedFrames_ = next_ = 0;
        windowFrames_ = rmsBuckets * quantum_;
        peak_ = pendingPeak_ = heldPeak_ = 0;
        holdRemaining_ = clipRemaining_ = 0;
    }

    // Stateless block measurement for hosts that expose fixed scalar ports.
    static Reading instantaneous(AudioBlock<float> block) noexcept {
        const auto result = measure<false>(block);
        return {result.peak, block.frames ? static_cast<float>(std::sqrt(result.energy / block.frames)) : 0.f,
                result.peak, result.peak >= 1.f};
    }

private:
    struct Window { float peak{}; double energy{}, rectified{}; };
    template<bool withVu>
    static Window measure(AudioBlock<float> block) noexcept {
        Window result;
        if (!block.frames || !block.channelCount || !block.channels) return result;
        for (std::uint32_t channel = 0; channel < block.channelCount; ++channel) {
            if (!block.channels[channel]) continue;
            const auto* samples = block.channel(channel);
            for (std::uint32_t frame = 0; frame < block.frames; ++frame) {
                const auto sample = samples[frame];
                if (!std::isfinite(sample)) continue;
                const auto amplitude = std::abs(sample);
                result.peak = std::max(result.peak, amplitude);
                result.energy += double(sample) * sample;
                if constexpr (withVu) result.rectified += amplitude;
            }
        }
        result.energy /= block.channelCount;
        if constexpr (withVu) result.rectified /= block.channelCount;
        return result;
    }

    // Damped second-order needle. The response to a reference tone takes
    // about 300 ms to reach 99% of the final deflection and overshoots ~1.1%.
    static std::array<double, 4> vuCoefficients(double seconds) noexcept {
        constexpr double natural = 13.75, damping = .82;
        const auto decay = damping * natural, frequency = natural * std::sqrt(1 - damping * damping);
        const auto envelope = std::exp(-decay * seconds);
        const auto cosine = envelope * std::cos(frequency * seconds);
        const auto sine = envelope * std::sin(frequency * seconds) / frequency;
        return {cosine + decay * sine, sine, -natural * natural * sine, cosine - decay * sine};
    }

    void commit() noexcept {
        constexpr float floor = 1e-7f;
        const auto falling = [](float value, float gain) { return value < floor ? 0.f : value * gain; };
        peak_ = std::max(pendingPeak_, falling(peak_, peakFall_));
        if (pendingPeak_ > 0 && pendingPeak_ >= heldPeak_) {
            heldPeak_ = pendingPeak_;
            holdRemaining_ = 75;
        } else if (holdRemaining_) {
            --holdRemaining_;
        } else {
            heldPeak_ = std::max(pendingPeak_, falling(heldPeak_, holdFall_));
        }
        if (pendingPeak_ >= 1.f) clipRemaining_ = 150;
        else if (clipRemaining_) --clipRemaining_;
        constexpr auto sineRms = std::numbers::pi / (2 * std::numbers::sqrt2);
        const auto target = pendingRectified_ * sineRms / quantum_;
        const auto error = vu_ - target;
        vu_ = target + vuFilter_[0] * error + vuFilter_[1] * velocity_;
        velocity_ = vuFilter_[2] * error + vuFilter_[3] * velocity_;
        if (target == 0 && std::abs(vu_) < 1e-12 && std::abs(velocity_) < 1e-12)
            vu_ = velocity_ = 0;
        buckets_[next_] = pendingEnergy_;
        next_ = (next_ + 1) % rmsBuckets;
        // Accumulate from the fixed window to discard energy from aged-out
        // overloads even when their magnitude dwarfs the remaining buckets.
        energy_ = 0;
        for (double bucket : buckets_) energy_ += bucket;
        completedFrames_ = std::min(windowFrames_, completedFrames_ + quantum_);
        pendingFrames_ = 0;
        pendingEnergy_ = 0;
        pendingRectified_ = 0;
        pendingPeak_ = 0;
    }

    static constexpr std::uint32_t rmsBuckets = 30;
    std::uint32_t quantum_ = 480, windowFrames_ = rmsBuckets * 480;
    std::uint32_t pendingFrames_{}, completedFrames_{}, next_{};
    std::uint32_t holdRemaining_{}, clipRemaining_{};
    float peak_{}, pendingPeak_{}, heldPeak_{};
    float peakFall_ = dbToGain(-.36f), holdFall_ = dbToGain(-.24f);
    double energy_{}, pendingEnergy_{};
    double pendingRectified_{}, vu_{}, velocity_{};
    std::array<double, 4> vuFilter_ = vuCoefficients(.01);
    std::array<double, rmsBuckets> buckets_{};
};

} // namespace cell
