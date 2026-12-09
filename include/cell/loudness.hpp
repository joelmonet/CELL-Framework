// SPDX-License-Identifier: Apache-2.0
#pragma once
// Loudness and true-peak metering after ITU-R BS.1770-4, EBU R 128,
// EBU Tech 3341 (meters) and EBU Tech 3342 (loudness range).
//
//  - Momentary (400 ms), short-term (3 s) and integrated (gated) loudness
//    in LUFS, loudness range (LRA) in LU, true peak in dBTP and sample peak.
//  - K-weighting is designed for any sample rate from the standard's filter
//    parameters (it reproduces the 48 kHz coefficients BS.1770 lists).
//  - process() is real-time safe: no allocation, no locks. Gating uses
//    fixed histograms (0.01 LU bins), so a meter can run for days.
//  - readings() may be called from any thread; values are published every
//    100 ms of audio through atomics.
#include <cell/audio.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace cell::loudness {

inline constexpr double silence = -std::numeric_limits<double>::infinity();

// BS.1770 channel weights. Surround channels count +1.5 dB; LFE is ignored.
enum class Channel : std::uint8_t { left, right, centre, leftSurround, rightSurround, lfe, other };
inline double channelWeight(Channel c) noexcept {
    switch (c) {
    case Channel::leftSurround: case Channel::rightSurround: return 1.41;
    case Channel::lfe: return 0;
    default: return 1;
    }
}

// The K-weighting filter: a high shelf (the head's acoustic effect) followed
// by the "RLB" high-pass, from the analog parameters given in BS.1770.
struct KWeighting {
    struct Biquad { double b0, b1, b2, a1, a2; };
    Biquad shelf{}, highPass{};
    static KWeighting design(double sampleRate) noexcept {
        KWeighting k;
        constexpr double pi = 3.14159265358979323846;
        {
            constexpr double f0 = 1681.974450955533, gainDb = 3.999843853973347, q = 0.7071752369554196;
            const double K = std::tan(pi * f0 / sampleRate);
            const double vh = std::pow(10., gainDb / 20.), vb = std::pow(vh, 0.4996667741545416);
            const double a0 = 1 + K / q + K * K;
            k.shelf = {(vh + vb * K / q + K * K) / a0, 2 * (K * K - vh) / a0, (vh - vb * K / q + K * K) / a0, 2 * (K * K - 1) / a0,
                       (1 - K / q + K * K) / a0};
        }
        {
            constexpr double f0 = 38.13547087602444, q = 0.5003270373238773;
            const double K = std::tan(pi * f0 / sampleRate);
            const double a0 = 1 + K / q + K * K;
            k.highPass = {1, -2, 1, 2 * (K * K - 1) / a0, (1 - K / q + K * K) / a0};
        }
        return k;
    }
};

// A 4x (or 2x at 88.2-96 kHz, 1x above) polyphase interpolator for true peak.
class TruePeak {
public:
    static constexpr int tapsPerPhase = 48;
    void prepare(double sampleRate) {
        factor_ = sampleRate < 88000 ? 4 : sampleRate < 176000 ? 2 : 1;
        const int n = factor_ * tapsPerPhase;
        std::vector<double> h(static_cast<std::size_t>(n));
        constexpr double pi = 3.14159265358979323846;
        // Windowed sinc, cut off just below the original Nyquist frequency.
        const double cutoff = 0.5 / factor_ * 0.98, beta = 8.0, centre = (n - 1) / 2.0;
        const auto bessel = [](double x) {
            double sum = 1, term = 1;
            for (int k = 1; k < 32; ++k) { term *= (x / (2 * k)) * (x / (2 * k)); sum += term; }
            return sum;
        };
        double total = 0;
        for (int i = 0; i < n; ++i) {
            const double t = i - centre, x = 2 * cutoff * t;
            const double sinc = t == 0 ? 2 * cutoff : std::sin(pi * x) / (pi * t);
            const double r = (i - centre) / centre;
            h[std::size_t(i)] = sinc * bessel(beta * std::sqrt(std::max(0., 1 - r * r))) / bessel(beta);
            total += h[std::size_t(i)];
        }
        for (int phase = 0; phase < factor_; ++phase)
            for (int k = 0; k < tapsPerPhase; ++k) phases_[std::size_t(phase)][std::size_t(k)] = float(h[std::size_t(k * factor_ + phase)] * factor_ / total);
        reset();
    }
    void reset() noexcept { history_.fill(0.f); position_ = 0; }
    // Returns the largest absolute value among the oversampled points
    // between the previous sample and this one.
    float push(float x) noexcept {
        history_[std::size_t(position_)] = history_[std::size_t(position_ + tapsPerPhase)] = x;
        position_ = (position_ + 1) % tapsPerPhase;
        const float* window = history_.data() + position_;  // oldest first
        float peak = 0;
        for (int phase = 0; phase < factor_; ++phase) {
            const auto& coefficients = phases_[std::size_t(phase)];
            float sum = 0;
            for (int k = 0; k < tapsPerPhase; ++k) sum += coefficients[std::size_t(tapsPerPhase - 1 - k)] * window[k];
            peak = std::max(peak, std::abs(sum));
        }
        return peak;
    }
    int factor() const noexcept { return factor_; }
    // Delay of the interpolated signal, in input samples (reported, not compensated).
    double latency() const noexcept { return (tapsPerPhase - 1) / 2.0; }
private:
    int factor_ = 4;
    std::array<std::array<float, tapsPerPhase>, 4> phases_{};
    std::array<float, 2 * tapsPerPhase> history_{};
    int position_{};
};

struct Readings {
    double momentary = silence, shortTerm = silence, integrated = silence;  // LUFS
    double range = 0;                                                         // LRA, LU
    double maxMomentary = silence, maxShortTerm = silence;
    double truePeak = silence, samplePeak = silence;                          // dBTP, dBFS, over all channels
    double seconds = 0;                                                        // audio measured
};

class Meter {
public:
    static constexpr int maxChannels = 16;
    // Main thread. `layout` gives each channel's role (default: stereo L/R,
    // then centre, LFE, Ls, Rs for 5.1 in the common L R C LFE Ls Rs order).
    void prepare(double sampleRate, unsigned channels, std::span<const Channel> layout = {}) {
        rate_ = sampleRate;
        channels_ = std::min<unsigned>(channels, maxChannels);
        static constexpr Channel order[]{Channel::left, Channel::right, Channel::centre, Channel::lfe, Channel::leftSurround, Channel::rightSurround};
        for (unsigned c = 0; c < channels_; ++c)
            weights_[c] = channelWeight(c < layout.size() ? layout[c] : c < 6 ? order[c] : Channel::other);
        if (channels_ == 1 && layout.empty()) weights_[0] = 1;
        filter_ = KWeighting::design(sampleRate);
        for (auto& tp : truePeak_) tp.prepare(sampleRate);
        subBlock_ = std::max<std::uint32_t>(1, std::uint32_t(std::lround(sampleRate * 0.1)));
        reset();
    }
    void reset() noexcept {
        for (auto& s : state_) s = {};
        for (auto& tp : truePeak_) tp.reset();
        ring_.fill(0);
        ringCount_ = ringPosition_ = 0;
        subEnergy_ = 0;
        subFrames_ = 0;
        blocks_.clear();
        shortTerms_.clear();
        maxMomentary_ = maxShortTerm_ = silence;
        truePeakLinear_ = samplePeakLinear_ = 0;
        frames_ = 0;
        publish(silence, silence);
    }
    // Audio thread.
    void process(const float* const* channels, std::uint32_t frames) noexcept {
        for (std::uint32_t i = 0; i < frames; ++i) {
            double energy = 0;
            for (unsigned c = 0; c < channels_; ++c) {
                const float x = channels[c] ? channels[c][i] : 0.f;
                samplePeakLinear_ = std::max(samplePeakLinear_, double(std::abs(x)));
                truePeakLinear_ = std::max(truePeakLinear_, double(truePeak_[c].push(x)));
                if (weights_[c] == 0) continue;
                auto& s = state_[c];
                const double y1 = filter_.shelf.b0 * x + s.z1;
                s.z1 = filter_.shelf.b1 * x - filter_.shelf.a1 * y1 + s.z2;
                s.z2 = filter_.shelf.b2 * x - filter_.shelf.a2 * y1;
                const double y2 = filter_.highPass.b0 * y1 + s.w1;
                s.w1 = filter_.highPass.b1 * y1 - filter_.highPass.a1 * y2 + s.w2;
                s.w2 = filter_.highPass.b2 * y1 - filter_.highPass.a2 * y2;
                energy += weights_[c] * y2 * y2;
            }
            subEnergy_ += energy;
            if (++subFrames_ == subBlock_) endSubBlock();
        }
        frames_ += frames;
    }
    void process(AudioBlock<float> block) noexcept {
        std::array<const float*, maxChannels> pointers{};
        for (unsigned c = 0; c < std::min(block.channelCount, unsigned(maxChannels)); ++c) pointers[c] = block.channel(c);
        process(pointers.data(), block.frames);
    }
    // Any thread.
    Readings readings() const noexcept {
        Readings r;
        r.momentary = momentary_.load(std::memory_order_relaxed);
        r.shortTerm = shortTerm_.load(std::memory_order_relaxed);
        r.integrated = integrated_.load(std::memory_order_relaxed);
        r.range = range_.load(std::memory_order_relaxed);
        r.maxMomentary = maxMomentaryPublished_.load(std::memory_order_relaxed);
        r.maxShortTerm = maxShortTermPublished_.load(std::memory_order_relaxed);
        r.truePeak = truePeak_dB_.load(std::memory_order_relaxed);
        r.samplePeak = samplePeak_dB_.load(std::memory_order_relaxed);
        r.seconds = seconds_.load(std::memory_order_relaxed);
        return r;
    }
    int truePeakOversampling() const noexcept { return truePeak_[0].factor(); }

    static double lufs(double meanEnergy) noexcept { return meanEnergy > 0 ? -0.691 + 10 * std::log10(meanEnergy) : silence; }

private:
    // Gating histograms: 0.01 LU bins from -70 to +10 LUFS. Each bin keeps
    // the count and the sum of the exact block energies, so gated means are
    // exact; only which blocks pass a gate is decided at 0.01 LU resolution.
    struct Histogram {
        static constexpr double low = -70, step = 0.01;
        static constexpr std::size_t bins = 8000;
        std::array<std::uint32_t, bins> count{};
        std::array<double, bins> energy{};
        std::uint64_t total{};
        void clear() noexcept { count.fill(0); energy.fill(0); total = 0; }
        static std::size_t bin(double loudness) noexcept {
            return std::size_t(std::clamp((loudness - low) / step, 0., double(bins - 1)));
        }
        void add(double meanEnergy) noexcept {
            const double l = lufs(meanEnergy);
            if (!(l > low)) return;  // absolute gate: -70 LUFS
            const auto b = bin(l);
            ++count[b];
            energy[b] += meanEnergy;
            ++total;
        }
        // Mean energy of the blocks at or above `gate` LUFS.
        double meanAbove(double gate, std::uint64_t* n = nullptr) const noexcept {
            double sum = 0;
            std::uint64_t k = 0;
            for (std::size_t b = gate <= low ? 0 : bin(gate); b < bins; ++b) { sum += energy[b]; k += count[b]; }
            if (n) *n = k;
            return k ? sum / double(k) : 0;
        }
        // Loudness below which `fraction` of the blocks at or above `gate` lie.
        double percentile(double gate, double fraction) const noexcept {
            std::uint64_t n = 0;
            const auto start = gate <= low ? 0 : bin(gate);
            for (std::size_t b = start; b < bins; ++b) n += count[b];
            if (!n) return silence;
            const auto target = std::uint64_t(std::ceil(fraction * double(n)));
            std::uint64_t seen = 0;
            for (std::size_t b = start; b < bins; ++b) {
                seen += count[b];
                if (seen >= std::max<std::uint64_t>(1, target)) return low + (double(b) + .5) * step;
            }
            return low + bins * step;
        }
    };

    void endSubBlock() noexcept {
        ring_[ringPosition_] = subEnergy_ / double(subFrames_);
        ringPosition_ = (ringPosition_ + 1) % ring_.size();
        ringCount_ = std::min<std::size_t>(ringCount_ + 1, ring_.size());
        subEnergy_ = 0;
        subFrames_ = 0;
        const auto mean = [&](std::size_t n) {
            double sum = 0;
            for (std::size_t k = 1; k <= n; ++k) sum += ring_[(ringPosition_ + ring_.size() - k) % ring_.size()];
            return sum / double(n);
        };
        double momentary = silence, shortTerm = silence;
        if (ringCount_ >= 4) {  // 400 ms gating block, hop 100 ms (75 % overlap)
            const double e = mean(4);
            momentary = lufs(e);
            blocks_.add(e);
            maxMomentary_ = std::max(maxMomentary_, momentary);
        }
        if (ringCount_ >= 30) {  // 3 s
            const double e = mean(30);
            shortTerm = lufs(e);
            shortTerms_.add(e);
            maxShortTerm_ = std::max(maxShortTerm_, shortTerm);
        }
        publish(momentary, shortTerm);
    }
    void publish(double momentary, double shortTerm) noexcept {
        momentary_.store(momentary, std::memory_order_relaxed);
        shortTerm_.store(shortTerm, std::memory_order_relaxed);
        // Integrated: relative gate 10 LU below the absolute-gated mean.
        double integrated = silence;
        if (blocks_.total) integrated = lufs(blocks_.meanAbove(lufs(blocks_.meanAbove(Histogram::low)) - 10));
        integrated_.store(integrated, std::memory_order_relaxed);
        // Loudness range: short-term values gated at -70 LUFS and 20 LU below
        // their mean; the spread between the 10th and 95th percentiles.
        double range = 0;
        if (shortTerms_.total) {
            const double gate = lufs(shortTerms_.meanAbove(Histogram::low)) - 20;
            range = std::max(0., shortTerms_.percentile(gate, .95) - shortTerms_.percentile(gate, .10));
        }
        range_.store(range, std::memory_order_relaxed);
        maxMomentaryPublished_.store(maxMomentary_, std::memory_order_relaxed);
        maxShortTermPublished_.store(maxShortTerm_, std::memory_order_relaxed);
        truePeak_dB_.store(truePeakLinear_ > 0 ? 20 * std::log10(truePeakLinear_) : silence, std::memory_order_relaxed);
        samplePeak_dB_.store(samplePeakLinear_ > 0 ? 20 * std::log10(samplePeakLinear_) : silence, std::memory_order_relaxed);
        seconds_.store(rate_ > 0 ? double(frames_) / rate_ : 0, std::memory_order_relaxed);
    }

    struct FilterState { double z1{}, z2{}, w1{}, w2{}; };
    double rate_ = 48000;
    unsigned channels_ = 2;
    std::array<double, maxChannels> weights_{};
    KWeighting filter_ = KWeighting::design(48000);
    std::array<FilterState, maxChannels> state_{};
    std::array<TruePeak, maxChannels> truePeak_{};
    std::uint32_t subBlock_ = 4800, subFrames_{};
    double subEnergy_{};
    std::array<double, 30> ring_{};
    std::size_t ringCount_{}, ringPosition_{};
    Histogram blocks_, shortTerms_;
    double maxMomentary_ = silence, maxShortTerm_ = silence;
    double truePeakLinear_{}, samplePeakLinear_{};
    std::uint64_t frames_{};
    std::atomic<double> momentary_{silence}, shortTerm_{silence}, integrated_{silence}, range_{0}, maxMomentaryPublished_{silence},
        maxShortTermPublished_{silence}, truePeak_dB_{silence}, samplePeak_dB_{silence}, seconds_{0};
};

} // namespace cell::loudness
