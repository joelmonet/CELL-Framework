// Original Cell Framework implementation; see LICENSE.
#include <cell/plugin.hpp>

#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
}

int main() {
    const auto& descriptor = cell::plugin::descriptor();
    require(descriptor.parameters.size() == 2 && descriptor.parameters[1].id == 4 &&
                descriptor.parameters[1].text(1.0) == "Invert",
            "Sparse sliders and their choices must survive conversion");

    cell::Engine engine(descriptor, cell::plugin::createProcessor());
    cell::AudioBuffer<float> audio(2, 64);
    const auto block = audio.block();
    const auto fill = [&] {
        std::fill_n(block.channel(0), block.frames, 0.5f);
        std::fill_n(block.channel(1), block.frames, -0.25f);
    };

    engine.prepare(48000, 64);
    const std::array events{cell::ParameterEvent{32, 4, 1.0}};
    fill();
    engine.process(block, events);
    require(block.channel(0)[31] == 0.5f && block.channel(0)[32] == -0.5f &&
                block.channel(1)[31] == -0.25f && block.channel(1)[32] == 0.25f,
            "The EEL2 effect must receive the edit at its requested sample offset");

    require(engine.parameters().set(1, -6.0), "The host must be able to edit gain");
    const auto state = engine.saveState();
    cell::Engine restored(descriptor, cell::plugin::createProcessor());
    require(restored.loadState(state), "The effect must restore CELL parameter state");
    restored.prepare(44100, 64);
    restored.reset();
    fill();
    restored.process(block);
    const auto expected = float(-0.5 * std::pow(10.0, -6.0 / 20.0));
    require(std::abs(block.channel(0)[0] - expected) < 1e-6f &&
                std::abs(block.channel(1)[63] + expected / 2) < 1e-6f,
            "Restored gain and polarity must survive reset at a new sample rate");
}
