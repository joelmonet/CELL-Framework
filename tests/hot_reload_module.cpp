// Original Cell Framework implementation; see LICENSE.
// A DSP library for cell_hot_reload: multiplies by HOT_GAIN and by the
// host-owned "trim" parameter (id 1, in dB). Built several times with
// different HOT_GAIN values to stand in for a developer's rebuilds.
#include <cell/hot_reload.hpp>
#include <cmath>

namespace {
struct HotGain final : cell::Processor {
    void prepare(const cell::ProcessSpec& spec) override { prepared = spec.sampleRate; }
    void reset() noexcept override {}
    void process(cell::AudioBlock<float> block, const cell::ParameterBank& bank, const cell::Transport&, std::span<const cell::MidiEvent>) noexcept override {
        const float gain = float(HOT_GAIN * std::pow(10., bank.get(1) / 20.)) * (prepared > 0 ? 1.f : 0.f);
        for (unsigned c = 0; c < block.channelCount; ++c)
            for (unsigned i = 0; i < block.frames; ++i) block.channel(c)[i] *= gain;
    }
    double prepared{};
};
} // namespace

#if defined(HOT_BAD_ABI)
extern "C" CELL_HOT_RELOAD_VISIBLE std::uint64_t cell_hot_reload_abi() { return 42; }
extern "C" CELL_HOT_RELOAD_VISIBLE cell::Processor* cell_hot_reload_create() { return new HotGain(); }
extern "C" CELL_HOT_RELOAD_VISIBLE void cell_hot_reload_destroy(cell::Processor* p) { delete p; }
#else
CELL_HOT_RELOAD_EXPORT(HotGain)
#endif
