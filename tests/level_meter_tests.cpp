// SPDX-License-Identifier: Apache-2.0
#include <cell/level_meter.hpp>
#include "allocation_watch.hpp"
#include <iostream>

namespace {
using namespace cell;

void check(bool condition, const char* error) {
    if (!condition) throw std::runtime_error(error);
}

void ballistics(unsigned rate) {
    LevelMeter meter;
    check(meter.prepare(rate), "Meter rejected a valid sample rate");
    const auto quantum = rate / 100;
    AudioBuffer<float> buffer(2, quantum);
    auto block = buffer.block();
    const AudioBlock<float> silence{nullptr, 2, quantum, 0};
    std::fill_n(block.channel(0), quantum, -.5f);
    std::fill_n(block.channel(1), quantum, .25f);
    for (unsigned n = 0; n < 30; ++n) meter.process(block);
    const auto constant = meter.reading();
    check(constant.peak == .5f && std::abs(constant.rms - std::sqrt(.15625f)) < 1e-6f &&
          constant.heldPeak == .5f && !constant.clipped, "Uncalibrated stereo level");
    for (unsigned n = 0; n < 30; ++n) meter.process(silence);
    check(meter.reading().rms == 0 && meter.reading().heldPeak == .5f,
          "An RMS window of silence should expire audio while keeping the peak hold");
    meter.clear();
    block.clear();
    block.channel(1)[0] = -1.5f;
    meter.process(block.slice(0, 1));
    check(meter.reading().clipped && meter.reading().peak == 1.5f && meter.reading().heldPeak == 1.5f,
          "A one-sample overload must surface before its measurement window closes");
    meter.process(block.slice(1, quantum - 1));
    for (unsigned n = 0; n < 75; ++n) meter.process(silence);
    auto level = meter.reading();
    check(level.clipped && level.heldPeak == 1.5f && level.peak < .08f,
          "Display peak fell incorrectly or the overload expired before a slow editor could see it");
    for (unsigned n = 0; n < 25; ++n) meter.process(silence);
    level = meter.reading();
    check(level.clipped && std::abs(level.heldPeak - 1.5f * dbToGain(-6.f)) < 1e-5f,
          "Peak hold should decay at the same rate across sample rates");
    for (unsigned n = 0; n < 50; ++n) meter.process(silence);
    check(!meter.reading().clipped, "An expired clip alert persisted");

    block.clear();
    block.channel(1)[0] = std::numeric_limits<float>::infinity();
    block.channel(1)[1] = std::numeric_limits<float>::quiet_NaN();
    float* disconnected[]{nullptr, block.channel(1)};
    meter.clear();
    meter.process({disconnected, 2, quantum, 0});
    check(meter.reading().rms == 0 && meter.reading().peak == 0 && !meter.reading().clipped,
          "Disconnected channels or malformed samples contaminated the meter");
}

void blocking() {
    constexpr unsigned frames = 19237;
    AudioBuffer<float> buffer(2, frames);
    const auto block = buffer.block();
    for (unsigned i = 0; i < frames; ++i) {
        block.channel(0)[i] = .4f * std::sin(i * .065f);
        block.channel(1)[i] = i == 11 ? -1.f : .15f;
    }
    LevelMeter whole, split;
    cell_test::allocations = cell_test::deletions = 0;
    cell_test::audio = true;
    whole.process(block);
    for (unsigned i = 0; i < frames; i += 127) split.process(block.slice(i, std::min(127u, frames - i)));
    const auto a = whole.reading(), b = split.reading();
    cell_test::audio = false;
    check(cell_test::allocations == 0 && cell_test::deletions == 0, "Meter allocated in a render callback");
    check(a.peak == b.peak && a.rms == b.rms && a.heldPeak == b.heldPeak &&
          a.vu == b.vu && a.clipped && b.clipped,
          "Meter reading changed with callback block size");
}

void vuBallistics(unsigned rate) {
    LevelMeter meter;
    check(meter.prepare(rate), "VU meter rejected a valid sample rate");
    const auto reference = dbToGain(-18.f);
    const auto frames = rate / 100;
    AudioBuffer<float> audio(1, frames);
    const auto tone = audio.block();
    for (unsigned n = 0; n < frames; ++n)
        tone.channel(0)[n] = static_cast<float>(reference * std::numbers::sqrt2 *
            std::sin(2 * std::numbers::pi * n * 1000 / rate));
    for (unsigned n = 0; n < 30; ++n) meter.process(tone);
    check(meter.reading().vu > .985f * reference && meter.reading().vu < reference,
          "VU needle did not reach approximately 99% deflection in 300 ms");
    float maximum{};
    for (unsigned n = 0; n < 100; ++n) {
        meter.process(tone);
        maximum = std::max(maximum, meter.reading().vu);
    }
    check(maximum > 1.006f * reference && maximum < 1.016f * reference &&
          std::abs(gainToDb(meter.reading().vu) + 18.f) < .03f,
          "VU needle overshoot or 0 VU calibration is incorrect");
    meter.process({nullptr, 1, rate * 3 / 10, 0});
    check(meter.reading().vu < .02f * reference, "VU needle failed to return after silence");
}
}

int main() {
    try {
        for (const auto rate : {44100u, 48000u, 96000u}) {
            ballistics(rate);
            vuBallistics(rate);
        }
        blocking();
        std::cout << "PASS: level meter calibration, bursts, block size and real-time allocations\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
