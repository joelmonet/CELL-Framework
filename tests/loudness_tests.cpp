// Original Cell Framework implementation; see LICENSE.
// cell/loudness.hpp against the published conformance cases: the K-weighting
// coefficients BS.1770 lists for 48 kHz, EBU Tech 3341 integrated-loudness
// cases 1-6, EBU Tech 3342 loudness-range cases 1-4, true-peak accuracy
// (Tech 3341 tolerance +0.2/-0.4 dB) across frequency and phase, other
// sample rates, and allocation-free processing.
#include <cell/loudness.hpp>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <new>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
bool counting = false;
std::size_t allocations = 0;
} // namespace
void* operator new(std::size_t size) {
    if (counting) ++allocations;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace L = cell::loudness;
namespace {
constexpr double pi = 3.14159265358979323846;
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
bool near(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; }

// Feeds segments of a sine (per-channel amplitudes in dBFS) through a meter.
struct Segment { double seconds; std::vector<double> dbfs; };
L::Readings run(double rate, const std::vector<Segment>& segments, std::span<const L::Channel> layout = {}, double frequency = 1000) {
    const auto channels = unsigned(segments.front().dbfs.size());
    auto meter = std::make_unique<L::Meter>();
    meter->prepare(rate, channels, layout);
    constexpr std::uint32_t block = 512;
    std::vector<std::vector<float>> buffers(channels, std::vector<float>(block));
    std::vector<const float*> pointers(channels);
    std::uint64_t n = 0;
    for (const auto& s : segments) {
        auto remaining = std::uint64_t(std::llround(s.seconds * rate));
        while (remaining) {
            const auto frames = std::uint32_t(std::min<std::uint64_t>(block, remaining));
            for (unsigned c = 0; c < channels; ++c) {
                const double amplitude = std::pow(10., s.dbfs[c] / 20.);
                for (std::uint32_t i = 0; i < frames; ++i) buffers[c][i] = float(amplitude * std::sin(2 * pi * frequency * double(n + i) / rate));
                pointers[c] = buffers[c].data();
            }
            meter->process(pointers.data(), frames);
            n += frames;
            remaining -= frames;
        }
    }
    return meter->readings();
}

std::string show(double v) {
    std::ostringstream s;
    s << std::fixed << std::setprecision(2) << v;
    return s.str();
}
} // namespace

int main() {
    try {
        // BS.1770-4 Table 1 and 2: the 48 kHz coefficients.
        const auto k = L::KWeighting::design(48000);
        need(near(k.shelf.b0, 1.53512485958697, 1e-8) && near(k.shelf.b1, -2.69169618940638, 1e-8) && near(k.shelf.b2, 1.19839281085285, 1e-8) &&
                 near(k.shelf.a1, -1.69065929318241, 1e-8) && near(k.shelf.a2, 0.73248077421585, 1e-8),
             "pre-filter coefficients");
        need(near(k.highPass.a1, -1.99004745483398, 1e-8) && near(k.highPass.a2, 0.99007225036621, 1e-8), "RLB high-pass coefficients");
        std::cout << "PASS K-weighting: designed coefficients match BS.1770's 48 kHz table to 1e-8\n";

        // EBU Tech 3341 cases 1-6 (1 kHz sine; stereo unless stated).
        struct Case { const char* name; std::vector<Segment> segments; double expected; };
        const std::vector<Case> cases{
            {"case 1: -23 dBFS 20 s", {{20, {-23, -23}}}, -23},
            {"case 2: -33 dBFS 20 s", {{20, {-33, -33}}}, -33},
            {"case 3: -36/-23/-36", {{10, {-36, -36}}, {60, {-23, -23}}, {10, {-36, -36}}}, -23},
            {"case 4: -72/-36/-23/-36/-72", {{10, {-72, -72}}, {10, {-36, -36}}, {60, {-23, -23}}, {10, {-36, -36}}, {10, {-72, -72}}}, -23},
            {"case 5: -26/-20/-26", {{20, {-26, -26}}, {20.1, {-20, -20}}, {20, {-26, -26}}}, -23},
        };
        for (const auto& c : cases) {
            const auto r = run(48000, c.segments);
            need(near(r.integrated, c.expected, .1), std::string(c.name) + ": integrated " + show(r.integrated));
            std::cout << "PASS Tech 3341 " << c.name << ": I = " << show(r.integrated) << " LUFS\n";
        }
        {
            const L::Channel layout[]{L::Channel::left, L::Channel::right, L::Channel::centre, L::Channel::leftSurround, L::Channel::rightSurround};
            const auto r = run(48000, {{20, {-28, -28, -24, -30, -30}}}, layout);
            need(near(r.integrated, -23, .1), "case 6 (5.0): " + show(r.integrated));
            std::cout << "PASS Tech 3341 case 6: 5.0 channels with surround weighting, I = " << show(r.integrated) << " LUFS\n";
        }
        {
            const auto r = run(48000, {{20, {-23, -23}}});
            need(near(r.momentary, -23, .1) && near(r.shortTerm, -23, .1), "momentary and short-term of a steady tone");
            std::cout << "PASS momentary and short-term: M = " << show(r.momentary) << ", S = " << show(r.shortTerm) << "\n";
        }

        // EBU Tech 3342 loudness range cases 1-4 (tolerance +/-1 LU).
        const std::vector<std::pair<std::vector<Segment>, double>> ranges{
            {{{20, {-20, -20}}, {20, {-30, -30}}}, 10},
            {{{20, {-20, -20}}, {20, {-15, -15}}}, 5},
            {{{20, {-40, -40}}, {20, {-20, -20}}}, 20},
            {{{20, {-50, -50}}, {20, {-35, -35}}, {20, {-20, -20}}, {20, {-35, -35}}, {20, {-50, -50}}}, 15},
        };
        for (std::size_t i = 0; i < ranges.size(); ++i) {
            const auto r = run(48000, ranges[i].first);
            need(near(r.range, ranges[i].second, 1), "LRA case " + std::to_string(i + 1) + ": " + show(r.range));
            std::cout << "PASS Tech 3342 case " << i + 1 << ": LRA = " << show(r.range) << " LU (expected " << ranges[i].second << ")\n";
        }

        // Other sample rates.
        for (double rate : {44100., 96000., 192000.}) {
            const auto r = run(rate, {{20, {-23, -23}}});
            need(near(r.integrated, -23, .1), "case 1 at " + std::to_string(int(rate)) + " Hz: " + show(r.integrated));
        }
        std::cout << "PASS sample rates: case 1 reads -23.0 at 44.1, 96 and 192 kHz\n";

        // True peak: sines of known amplitude, many frequencies and phases.
        {
            std::mt19937 random(7);
            double worstOver = 0, worstUnder = 0;
            for (double rate : {44100., 48000., 96000.}) {
                for (double f = 50; f < 0.45 * rate && f <= 20000; f *= 1.37) {
                    for (int trial = 0; trial < 4; ++trial) {
                        const double phase = std::uniform_real_distribution<double>(0, 2 * pi)(random);
                        L::TruePeak tp;
                        tp.prepare(rate);
                        float peak = 0;
                        const double amplitude = 0.5;
                        // Steady state: a sine that starts abruptly really does
                        // overshoot at its onset, so the first samples are skipped.
                        for (int i = 0; i < int(rate * 0.05); ++i) {
                            const float v = tp.push(float(amplitude * std::sin(2 * pi * f * i / rate + phase)));
                            if (i > 4 * L::TruePeak::tapsPerPhase) peak = std::max(peak, v);
                        }
                        const double error = 20 * std::log10(peak / amplitude);
                        worstOver = std::max(worstOver, error);
                        worstUnder = std::min(worstUnder, error);
                    }
                }
            }
            need(worstOver <= .2 && worstUnder >= -.4, "true-peak error " + show(worstUnder) + " to +" + show(worstOver) + " dB");
            // Tech 3341's classic: a sine at fs/4 sampled 45 degrees off its peaks.
            L::TruePeak tp;
            tp.prepare(48000);
            float samplePeak = 0, truePeak = 0;
            for (int i = 0; i < 4800; ++i) {
                const float x = float(std::sin(2 * pi * 12000 * i / 48000. + pi / 4));
                samplePeak = std::max(samplePeak, std::abs(x));
                const float v = tp.push(x);
                if (i > 4 * L::TruePeak::tapsPerPhase) truePeak = std::max(truePeak, v);
            }
            need(near(20 * std::log10(samplePeak), -3.01, .02) && near(20 * std::log10(truePeak), 0, .2), "fs/4 at 45 degrees");
            std::cout << "PASS true peak: error " << show(worstUnder) << " to +" << show(worstOver) << " dB from 50 Hz to 20 kHz at 44.1/48/96 kHz; fs/4 at 45 deg: sample "
                      << show(20 * std::log10(samplePeak)) << " dBFS, true " << show(20 * std::log10(truePeak)) << " dBTP\n";
        }

        // Real time: no allocation in process, and the cost of metering.
        {
            auto meter = std::make_unique<L::Meter>();
            meter->prepare(48000, 2);
            std::vector<float> l(512), r(512);
            for (int i = 0; i < 512; ++i) l[std::size_t(i)] = r[std::size_t(i)] = float(.1 * std::sin(i * .05));
            const float* p[]{l.data(), r.data()};
            counting = true;
            const auto start = std::chrono::steady_clock::now();
            for (int b = 0; b < 48000 * 10 / 512; ++b) meter->process(p, 512);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            counting = false;
            need(allocations == 0, "process allocated");
            std::cout << "PASS real time: no allocations; stereo 48 kHz metering costs " << show(ms / 10) << " ms per second of audio ("
                      << show(ms / 10 / 10) << " % of one core)\n";
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
