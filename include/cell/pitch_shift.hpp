// SPDX-License-Identifier: Apache-2.0
// Original Sound Cell Recording / Cell Framework implementation.
#pragma once

#include <cell/dsp.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace cell::pitch {

// Non-realtime preparation; reusable, fixed-workspace offline processing.
// This shifts a complete signal at constant duration, not separated notes.
struct ShiftConfig {
    double sampleRate = 48000;
    double ratio = 1;
    double lowestSourceHz = 0;
    std::size_t channels = 1;
    // Aperiodic attacks/noise have no stable pitch to transpose. Preserve their
    // original spectral phase and clock rather than inventing pitched grains.
    bool protectAperiodic = true;
    bool protectTransients = true;
    // Zero means allocator/resource-policy admission, not a duration limit.
    std::size_t workspaceLimitBytes = 0;
};

class OfflinePitchShift {
public:
    explicit OfflinePitchShift(ShiftConfig config)
        : config_(checked(config)), windowSize_(windowSize(config_)),
          size_(transformSize(windowSize_)), bins_(size_ / 2 + 1),
          hop_(std::max<std::size_t>(1, windowSize_ / 8)),
          fft_(admitWorkspace(config_, size_)),
          input_(config_.channels, std::vector<std::complex<float>>(size_)),
          output_(config_.channels, std::vector<std::complex<float>>(size_)),
          previousPhase_(config_.channels, std::vector<double>(bins_)),
          power_(bins_), previousPower_(bins_), window_(windowSize_),
          channelMaximum_(config_.channels), channelAperiodic_(config_.channels),
          scanEnvelope_(config_.channels), dryFrame_(config_.channels),
          owners_(bins_), previousOwners_(bins_),
          sums_(config_.channels, std::vector<double>(size_)), weights_(size_) {
        peaks_.reserve(bins_);
        previousPeaks_.reserve(bins_);
        for (std::size_t i = 0; i < windowSize_; ++i) {
            const double x = (double(i) - double(windowSize_ / 2)) / double(windowSize_);
            window_[i] = .5 + .5 * std::cos(2 * pi * x);
        }
    }

    std::size_t workspaceBytes() const noexcept {
        return workspaceEstimate(config_.channels, size_);
    }
    std::size_t windowFrames() const noexcept { return windowSize_; }
    std::size_t transformFrames() const noexcept { return size_; }
    std::size_t hopFrames() const noexcept { return hop_; }
    static std::size_t requiredWorkspaceBytes(ShiftConfig config) {
        config=checked(config);
        return workspaceEstimate(config.channels,transformSize(windowSize(config)));
    }

    // read(channel, sourceFrame) and write(channel, outputFrame, value) use
    // source-origin uint64 clocks. No out-of-range reads or preroll writes.
    // On false/cancellation, discard the private output; never publish a partial
    // render. Callbacks may throw. One prepared instance has one worker owner.
    template<class Read, class Write, class Cancel>
    bool render(std::uint64_t frames, Read read, Write write, Cancel cancel) {
        if (!config_.protectTransients || config_.ratio == 1 || frames == 0)
            return renderSpan(frames, read, write, cancel);
        if (cancel()) return false;
        if (frames > std::uint64_t(std::numeric_limits<std::int64_t>::max()) - size_)
            throw std::length_error("Pitch source clock is not representable");
        // Find attacks without retaining a capture or an ever-growing event
        // list. Finish each preceding span before admitting the attack into a
        // transform. Future energy can therefore never ring before that cut.
        std::fill(scanEnvelope_.begin(), scanEnvelope_.end(), 0.);
        // Remove isolated sample impulses from the transform input, retain them
        // as a source-clock residual, and transpose the surrounding sustain.
        // A smooth/high-frequency waveform is not an impulse: its neighbouring
        // variation participates in the admission test. There is no level floor.
        const auto sustain = [&](std::size_t c,std::uint64_t n) {
            const float value=read(c,n);
            if (n < 2 || frames-n <= 2) return value;
            const double a=read(c,n-2),b=read(c,n-1),d=read(c,n+1),e=read(c,n+2);
            const double predicted=(2./3)*(b+d)-(1./6)*(a+e);
            const double variation=std::max({std::abs(a-b),std::abs(b-d),std::abs(d-e)});
            return std::abs(value-predicted)>8*variation ? float(predicted) : value;
        };
        const double coefficient = -std::expm1(-1/(config_.sampleRate*.012));
        const auto separation = std::max<std::uint64_t>(1, std::uint64_t(config_.sampleRate*.008));
        std::uint64_t begin = 0, lastAttack = 0;
        bool haveAttack = false, protectBegin = false;
        const auto section = [&](std::uint64_t end, bool protectEnd) {
            return renderSpan(end-begin,
                [&](auto c,auto n) { return sustain(c,begin+n); },
                [&](auto c,auto n,float shifted) {
                    const auto smooth = [](double x) {
                        x=std::clamp(x,0.,1.);return x*x*(3-2*x);
                    };
                    double mix = 1;
                    if (protectBegin)
                        mix *= smooth((double(n)/config_.sampleRate-.001)/.003);
                    if (protectEnd)
                        mix *= smooth(double(end-begin-1-n)/(config_.sampleRate*.001));
                    const float original=read(c,begin+n),clean=sustain(c,begin+n);
                    shifted=float(clean+mix*(shifted-clean)+(original-clean));
                    write(c,begin+n,shifted);
                }, cancel);
        };
        for (std::uint64_t n = 0; n < frames; ++n) {
            if ((n & 2047) == 0 && cancel()) return false;
            bool attack = false;
            for (std::size_t c = 0; c < config_.channels; ++c) {
                const double value = sustain(c,n);
                if (!std::isfinite(value)) return false;
                const double power = value*value;
                scanEnvelope_[c] += coefficient*(power-scanEnvelope_[c]);
                attack = attack || (power > 0 && power > 12*scanEnvelope_[c]);
            }
            if (attack && (!haveAttack || n-lastAttack >= separation)) {
                if (n > begin && !section(n,true)) return false;
                begin=n;lastAttack=n;haveAttack=true;protectBegin=true;
            }
        }
        return section(frames,false);
    }

private:
    template<class Read, class Write, class Cancel>
    bool renderSpan(std::uint64_t frames, Read read, Write write, Cancel cancel) {
        if (cancel()) return false;
        if (!frames) return true;
        if (frames > std::uint64_t(std::numeric_limits<std::int64_t>::max()) - size_)
            throw std::length_error("Pitch source clock is not representable");
        reset();
        if (config_.ratio == 1) {
            for (std::uint64_t i = 0; i < frames; ++i) {
                if ((i & 2047) == 0 && cancel()) return false;
                for (std::size_t c = 0; c < config_.channels; ++c) {
                    const float value = read(c, i);
                    if (!std::isfinite(value)) return false;
                    write(c, i, value);
                }
            }
            return !cancel();
        }
        const auto half = std::int64_t(windowSize_ / 2);
        const auto count = std::int64_t(frames);
        std::uint64_t flushed = 0;
        bool previous = false;
        const auto flush = [&](std::uint64_t end) {
            for (; flushed < end; ++flushed) {
                if ((flushed & 2047) == 0 && cancel()) return false;
                const auto slot = std::size_t(flushed % size_);
                for (std::size_t c = 0; c < config_.channels; ++c) {
                    const float value = weights_[slot] > 1e-15
                        ? float(sums_[c][slot] / weights_[slot]) : 0.f;
                    if (!std::isfinite(value)) return false;
                    write(c, flushed, value);
                    sums_[c][slot] = 0;
                }
                weights_[slot] = 0;
            }
            return true;
        };
        for (std::int64_t centre = 0; centre < count + half;
             centre += std::int64_t(hop_)) {
            if (cancel()) return false;
            std::fill(power_.begin(), power_.end(), 0.);
            for (std::size_t c = 0; c < config_.channels; ++c) {
                auto& spectrum = input_[c];
                std::fill(spectrum.begin(), spectrum.end(), std::complex<float>{});
                bool nonzero = false;
                for (std::size_t j = 0; j < windowSize_; ++j) {
                    if ((j & 2047) == 0 && cancel()) return false;
                    const auto relative = std::int64_t(j) - half;
                    const auto at = centre + relative;
                    if (at < 0 || at >= count) continue;
                    const float value = read(c, std::uint64_t(at));
                    if (!std::isfinite(value)) return false;
                    nonzero = nonzero || value != 0;
                    // A zero-centred transform makes spectral translations
                    // preserve the analysis-frame centre without guessed delay.
                    const auto bin = relative >= 0 ? std::size_t(relative)
                                                   : size_ - std::size_t(-relative);
                    spectrum[bin] = float(value * window_[j]);
                }
                if (nonzero) fft_.transform(spectrum);
                double maximum = 0, sum = 0, logSum = 0;
                for (std::size_t k = 0; k < bins_; ++k) {
                    const auto value = energy(spectrum[k]);
                    if (!std::isfinite(value)) return false;
                    maximum = std::max(maximum,value);
                    sum += value;
                }
                channelMaximum_[c] = maximum;
                if (maximum > 0)
                    for (std::size_t k = 0; k < bins_; ++k)
                        logSum += std::log(std::max(energy(spectrum[k])/maximum,1e-30));
                const double flatness = maximum > 0 && sum > 0
                    ? std::exp(logSum/bins_) / (sum/(maximum*bins_)) : 1;
                channelAperiodic_[c] = config_.protectAperiodic && flatness > .45;
            }
            // Union of channel-relative evidence: a loud left channel must not
            // hide a quiet independent note on the right, even at very low PCM.
            double greatest = 0;
            for (std::size_t c = 0; c < config_.channels; ++c)
                if (channelMaximum_[c] > 0 && !channelAperiodic_[c])
                    for (std::size_t k = 0; k < bins_; ++k) {
                        power_[k] = std::max(power_[k],energy(input_[c][k])/channelMaximum_[c]);
                        greatest = std::max(greatest,power_[k]);
                    }
            peaks_.clear();
            if (greatest > 0) {
                if (power_[0] > power_[1]) peaks_.push_back({0, 0, 0});
                for (std::size_t k = 1; k + 1 < bins_; ++k) {
                    if ((k & 2047) == 0 && cancel()) return false;
                    if (power_[k] < greatest * 1e-6 || power_[k] <= power_[k-1] ||
                        power_[k] < power_[k+1]) continue;
                    // Reject a sidelobe when a stronger local maximum is within
                    // one physical-window resolution cell. No note-count cap.
                    const auto resolution = std::max<std::size_t>(2, size_ / windowSize_);
                    bool shadowed = false;
                    const auto end = std::min(bins_, k + resolution + 1);
                    for (auto n = k > resolution ? k-resolution : 0; n < end; ++n)
                        if (power_[n] > power_[k]) { shadowed = true; break; }
                    if (shadowed) continue;
                    std::size_t reference = 0;
                    double strength = -1;
                    for (std::size_t c = 0; c < config_.channels; ++c) {
                        const double value = channelMaximum_[c] > 0 && !channelAperiodic_[c]
                            ? energy(input_[c][k])/channelMaximum_[c] : -1;
                        if (value > strength) { reference = c; strength = value; }
                    }
                    const double floor = channelMaximum_[reference]*1e-30;
                    const double a = .5 * std::log(std::max(energy(input_[reference][k-1]), floor));
                    const double b = .5 * std::log(std::max(energy(input_[reference][k]), floor));
                    const double d = .5 * std::log(std::max(energy(input_[reference][k+1]), floor));
                    const double curvature = a - 2*b + d;
                    double frequency = k + (curvature < -1e-12
                        ? std::clamp(.5*(a-d)/curvature, -.5, .5) : 0.);
                    const double phase = std::arg(input_[reference][k]);
                    double rotation = 0;
                    if (previous && previousPower_[k] > greatest * 1e-10) {
                        const double expected = 2*pi * double(k) * hop_ / size_;
                        frequency = k + std::remainder(phase-previousPhase_[reference][k]-expected,
                                                     2*pi) * size_ / (2*pi*hop_);
                        if (!previousPeaks_.empty())
                            rotation = previousPeaks_[previousOwners_[k]].rotation;
                        rotation = std::remainder(rotation + (config_.ratio-1) *
                            2*pi * frequency * hop_ / size_, 2*pi);
                    }
                    peaks_.push_back({k, frequency, rotation});
                }
                if (power_.back() > power_[bins_-2] && power_.back() >= greatest*1e-6) {
                    double rotation=0;
                    if (previous && !previousPeaks_.empty())
                        rotation=std::remainder(previousPeaks_[previousOwners_.back()].rotation+
                            (config_.ratio-1)*pi*hop_,2*pi);
                    peaks_.push_back({bins_-1,double(bins_-1),rotation});
                }
            }
            // Broad-band aperiodic material retains its attack phase and origin.
            // Stable pitched content takes the frequency-transposition path.
            const bool aperiodic = peaks_.empty();
            for (std::size_t c = 0; c < config_.channels; ++c)
                dryFrame_[c] = aperiodic || channelAperiodic_[c] || channelMaximum_[c] == 0;
            if (aperiodic) {
                // Direct time-domain overlap is exact for an unmodified frame;
                // neither an inverse transform nor a spectrum copy is needed.
            } else {
                for (auto& channel : output_)
                    std::fill(channel.begin(), channel.end(), std::complex<float>{});
                std::size_t owner = 0;
                for (std::size_t k = 0; k < bins_; ++k) {
                    if ((k & 2047) == 0 && cancel()) return false;
                    while (owner + 1 < peaks_.size() &&
                           2*k > peaks_[owner].bin + peaks_[owner+1].bin) ++owner;
                    owners_[k] = owner;
                }
                for (std::size_t p = 0; p < peaks_.size(); ++p) {
                    auto& peak = peaks_[p];
                    const std::size_t first = p ? (peaks_[p-1].bin + peak.bin)/2 + 1 : 0;
                    const std::size_t last = p+1 < peaks_.size()
                        ? (peak.bin + peaks_[p+1].bin)/2 : bins_-1;
                    std::size_t reference = 0;
                    double strongest = -1;
                    for (std::size_t c = 0; c < config_.channels; ++c) {
                        const double value = channelMaximum_[c] > 0 && !channelAperiodic_[c]
                            ? energy(input_[c][peak.bin])/channelMaximum_[c] : -1;
                        if (value > strongest) { strongest=value; reference=c; }
                    }
                    if (previous && !previousPeaks_.empty()) {
                        const auto oldReference=previousPeaks_[previousOwners_[peak.bin]].reference;
                        if (oldReference < config_.channels && channelMaximum_[oldReference]>0 &&
                            !channelAperiodic_[oldReference] &&
                            energy(input_[oldReference][peak.bin])>channelMaximum_[oldReference]*1e-12)
                            reference=oldReference;
                    }
                    // The phase of a single long-window bin suppresses vibrato.
                    // Reconstruct the analytic component at the frame centre
                    // from its complete neighborhood, and use that phase for
                    // temporal advance while retaining spectral resolution.
                    std::complex<double> component{},derivative{};
                    double support = 0;
                    for (std::size_t k=first;k<=last;++k) {
                        const std::complex<double> value(input_[reference][k]);
                        component += value; derivative += double(k)*value;
                        support += std::abs(value);
                    }
                    if (peak.bin && peak.bin+1 < bins_ && std::abs(component) > support*.02 && support > 0) {
                        const double instantaneous=(derivative/component).real();
                        if (std::isfinite(instantaneous) && instantaneous >= first && instantaneous <= last) {
                            peak.frequency=instantaneous;
                            peak.sourcePhase=std::arg(component);
                            peak.reference=reference;
                            if (previous && !previousPeaks_.empty()) {
                                const auto& old=previousPeaks_[previousOwners_[peak.bin]];
                                if (std::isfinite(old.sourcePhase)) {
                                    const double expected=2*pi*.5*(old.frequency+peak.frequency)*hop_/size_;
                                    const double advance=old.reference==reference
                                        ? expected+std::remainder(peak.sourcePhase-old.sourcePhase-expected,2*pi)
                                        : expected;
                                    peak.rotation=std::remainder(old.rotation+(config_.ratio-1)*advance,2*pi);
                                }
                            }
                        }
                    }
                    if (peak.frequency*config_.ratio > bins_-1) continue;
                    const double displacement = (config_.ratio-1) * peak.frequency;
                    if (!std::isfinite(displacement) || displacement <= -double(size_) ||
                        displacement >= double(size_)) continue;
                    const auto base = std::int64_t(std::floor(displacement));
                    const double fraction = displacement - base;
                    std::array<float,8> kernel{};
                    double normalization = 0;
                    for (int tap = 0; tap < 8; ++tap) {
                        const double x = tap - 3 - fraction;
                        const auto sinc = [](double v) {
                            return std::abs(v) < 1e-12 ? 1. : std::sin(pi*v)/(pi*v);
                        };
                        kernel[tap] = float(sinc(x) * sinc(x/4));
                        normalization += kernel[tap];
                    }
                    for (auto& value : kernel) value = float(value/normalization);
                    const auto rotation = std::polar(1.f, float(peak.rotation));
                    const bool nyquist=peak.bin==bins_-1;
                    const auto sourceLast=nyquist?std::min(size_-1,size_-first):last;
                    for (std::size_t c = 0; c < config_.channels; ++c)
                        if (!channelAperiodic_[c])
                            for (std::size_t k = first; k <= sourceLast; ++k) {
                                if ((k & 2047) == 0 && cancel()) return false;
                                const auto value = input_[c][k]*rotation*(nyquist?.5f:1.f);
                                for (int tap = 0; tap < 8; ++tap) {
                                    const auto destination = std::int64_t(k)+base+tap-3;
                                    if (destination >= 0 && destination < std::int64_t(bins_))
                                        output_[c][std::size_t(destination)] += value*kernel[tap];
                                }
                            }
                }
                for (std::size_t c = 0; c < config_.channels; ++c) {
                    auto& channel = output_[c];
                    if (dryFrame_[c]) continue;
                    channel[0] = {channel[0].real(),0};
                    channel[size_/2] = {channel[size_/2].real(),0};
                    for (std::size_t k = 1; k+1 < bins_; ++k)
                        channel[size_-k] = std::conj(channel[k]);
                }
            }
            for (std::size_t c = 0; c < config_.channels; ++c) {
                for (std::size_t k = 0; k < bins_; ++k)
                    previousPhase_[c][k] = std::arg(input_[c][k]);
                if (!dryFrame_[c]) fft_.transform(output_[c], true);
            }
            for (std::size_t j = 0; j < windowSize_; ++j) {
                if ((j & 2047) == 0 && cancel()) return false;
                const auto relative = std::int64_t(j) - half, at = centre + relative;
                if (at < 0 || at >= count) continue;
                const auto index = relative >= 0 ? std::size_t(relative)
                                                 : size_ - std::size_t(-relative);
                const auto slot = std::size_t(std::uint64_t(at) % size_);
                weights_[slot] += window_[j] * window_[j];
                for (std::size_t c = 0; c < config_.channels; ++c)
                    sums_[c][slot] += dryFrame_[c]
                        ? double(read(c,std::uint64_t(at)))*window_[j]*window_[j]
                        : output_[c][index].real()*window_[j];
            }
            previousPower_ = power_;
            if (aperiodic) {
                previous = false;
                previousPeaks_.clear();
            } else {
                peaks_.swap(previousPeaks_);
                owners_.swap(previousOwners_);
                previous = true;
            }
            const auto ready = centre + std::int64_t(hop_) - half;
            if (ready > 0 && !flush(std::uint64_t(std::min(ready, count)))) return false;
        }
        return flush(frames) && !cancel();
    }

    static constexpr double pi = std::numbers::pi;
    static double energy(std::complex<float> x) noexcept {
        return double(x.real())*x.real() + double(x.imag())*x.imag();
    }
    struct Peak {
        std::size_t bin;
        double frequency,rotation;
        double sourcePhase=std::numeric_limits<double>::quiet_NaN();
        std::size_t reference=std::numeric_limits<std::size_t>::max();
    };
    static ShiftConfig checked(ShiftConfig c) {
        if (!std::isfinite(c.sampleRate) || c.sampleRate < 8000 ||
            !std::isfinite(c.ratio) || c.ratio <= 0 || !std::isfinite(1/c.ratio) ||
            !std::isfinite(c.lowestSourceHz) || c.lowestSourceHz < 0 ||
            c.lowestSourceHz > c.sampleRate/2 || !c.channels)
            throw std::invalid_argument("Invalid original pitch-shift configuration");
        return c;
    }
    static std::size_t windowSize(const ShiftConfig& c) {
        const double seconds = c.lowestSourceHz > 0
            ? std::max(.18, 16/(c.lowestSourceHz*std::min(1.,c.ratio))) : .36;
        const double size = std::ceil(c.sampleRate*seconds);
        if (!std::isfinite(size) || size < 2 ||
            size >= double(std::numeric_limits<std::size_t>::max()/4))
            throw std::length_error("Pitch window is not representable");
        return std::size_t(size);
    }
    static std::size_t transformSize(std::size_t window) {
        const auto maximum = std::size_t(1) << (std::numeric_limits<std::size_t>::digits-1);
        if (window > maximum/2) throw std::length_error("Pitch transform size overflow");
        return std::bit_ceil(window*2);
    }
    static std::size_t workspaceEstimate(std::size_t channels, std::size_t n) {
        // Conservative prepared-capacity account, including FFT roots, complex
        // spectra, channel phase/rings, peak capacities and interpolation state.
        constexpr auto maximum = std::numeric_limits<std::size_t>::max();
        if (channels > (maximum-4096)/128 || n > (maximum-128*channels-4096)/(28*channels+80))
            throw std::length_error("Pitch workspace accounting overflow");
        return n*(28*channels+80)+128*channels+4096;
    }
    static std::size_t admitWorkspace(const ShiftConfig& c, std::size_t n) {
        const auto bytes = workspaceEstimate(c.channels,n);
        if (c.workspaceLimitBytes && bytes > c.workspaceLimitBytes)
            throw std::length_error("Pitch workspace exceeds the caller's resource allowance");
        return n;
    }
    void reset() {
        for (auto& channel : sums_) std::fill(channel.begin(),channel.end(),0.);
        std::fill(weights_.begin(),weights_.end(),0.);
        std::fill(previousPower_.begin(),previousPower_.end(),0.);
        peaks_.clear(); previousPeaks_.clear();
    }
    ShiftConfig config_;
    std::size_t windowSize_,size_,bins_,hop_;
    dsp::FFT fft_;
    std::vector<std::vector<std::complex<float>>> input_,output_;
    std::vector<std::vector<double>> previousPhase_;
    std::vector<double> power_,previousPower_,window_;
    std::vector<double> channelMaximum_;
    std::vector<bool> channelAperiodic_;
    std::vector<double> scanEnvelope_;
    std::vector<bool> dryFrame_;
    std::vector<std::size_t> owners_,previousOwners_;
    std::vector<std::vector<double>> sums_;
    std::vector<double> weights_;
    std::vector<Peak> peaks_,previousPeaks_;
};

} // namespace cell::pitch
