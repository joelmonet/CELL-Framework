// Original Cell Framework implementation; see LICENSE.
#include <cell/detail/parameter_state.hpp>
#include <cell/plugin.hpp>

#include <iostream>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

constexpr unsigned frames = 2048;
constexpr cell::ParamId division = 1, mix = 4, calibrate = 7;

void checkEcho(cell::Engine& engine, unsigned echo, float left, float right) {
    cell::AudioBuffer<float> samples(2, frames);
    const auto block = samples.block();
    block.clear();
    block.channel(0)[0] = 1;
    block.channel(1)[0] = .5f;
    engine.process(block);
    require(block.channel(0)[0] == .375f && block.channel(1)[0] == .1875f,
            "The wet slider did not survive state restore");
    require(block.channel(0)[echo] == left && block.channel(1)[echo] == right,
            "The private calibration or delay division did not survive state restore");
}

} // namespace

int main() {
    try {
        const auto& descriptor = cell::plugin::descriptor();
        std::vector<std::byte> saved;
        {
            cell::Engine source(descriptor, cell::plugin::createProcessor());
            require(source.parameters().set(division, 1) && source.parameters().set(mix, .625) &&
                    source.parameters().set(calibrate, 1), "Could not set calibration controls");
            source.prepare(2000, frames);
            cell::AudioBuffer<float> silence(2, 32);
            silence.block().clear();
            source.process(silence.block());
            require(source.parameters().set(calibrate, 0), "Could not turn off calibration");
            saved = source.saveState();
        }

        cell::Engine reopened(descriptor, cell::plugin::createProcessor());
        require(reopened.loadState(saved), "Could not load private state before activation");
        require(reopened.saveState() == saved, "Saving before activation dropped the pending EEL2 data");
        reopened.prepare(2000, frames);
        require(reopened.parameters().get(calibrate) == 0, "Calibration was active in the saved preset");
        checkEcho(reopened, 1000, .3125f, .234375f);

        reopened.prepare(4000, frames);
        checkEcho(reopened, 2000, .3125f, .234375f);
        const auto valid = reopened.saveState();
        auto corrupted = valid;
        corrupted.back() ^= std::byte{1};
        require(!reopened.loadState(corrupted) &&
                    !reopened.loadState(std::span(valid).first(valid.size() - 1)) &&
                    reopened.saveState() == valid,
                "Invalid or truncated private state changed the live processor");

        const auto legacy = cell::detail::writeParameterState(descriptor.id, reopened.parameters());
        require(reopened.loadState(legacy), "Could not load the slider-only state used by older exports");
        checkEcho(reopened, 2000, .625f, .3125f);
        require(reopened.loadState(saved), "Could not restore private state into an already active processor");
        checkEcho(reopened, 2000, .3125f, .234375f);
        std::cout << "PASS: JSFX private scalar and RAM state, pre-activation recall, reprepare, corruption, and legacy state\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
