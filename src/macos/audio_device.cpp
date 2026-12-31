// SPDX-License-Identifier: Apache-2.0
#include <cell/macos_io.hpp>
#include <stdexcept>

namespace cell::audio {
const char* backendName(Backend backend) noexcept {
    switch (backend) {
        case Backend::pulse: return "PulseAudio";
        case Backend::alsa: return "ALSA";
        case Backend::jack: return "JACK";
        case Backend::wasapi: return "WASAPI";
        case Backend::coreAudio: return "CoreAudio";
        case Backend::aAudio: return "AAudio";
        case Backend::openSL: return "OpenSL ES";
        default: return "Automatic";
    }
}

struct Device::Impl {
    CoreAudioDevice device;
    DeviceFormat format{};
    std::string error;
    bool open{};
};

Device::Device() : impl_(std::make_unique<Impl>()) {}
Device::~Device() = default;

DeviceList Device::enumerate(Backend backend) {
    if (backend != Backend::automatic && backend != Backend::coreAudio)
        throw std::invalid_argument("Select CoreAudio on macOS");
    return impl_->device.enumerate();
}

DeviceFormat Device::open(const DeviceConfig& config, Callback callback, void* owner) {
    close();
    if (config.backend != Backend::automatic && config.backend != Backend::coreAudio)
        throw std::invalid_argument("Select CoreAudio on macOS");
    if (!callback || !(config.inputChannels || config.outputChannels) ||
        config.inputChannels > 64 || config.outputChannels > 64 || config.periodFrames > 65536)
        throw std::invalid_argument("Invalid CoreAudio channel count, period, or callback");

    auto& state = *impl_;
    const auto input = config.inputChannels
        ? (config.input.empty() ? state.device.defaultDevice(true) : state.device.deviceForUid(config.input)) : 0;
    const auto output = config.outputChannels
        ? (config.output.empty() ? state.device.defaultDevice(false) : state.device.deviceForUid(config.output)) : 0;
    if ((config.inputChannels && !input) || (config.outputChannels && !output))
        throw std::invalid_argument("Selected CoreAudio device is unavailable");
    if (input && output && input != output)
        throw std::invalid_argument("Select the same full-duplex or Aggregate Device for CoreAudio input and output");

    const auto id = output ? output : input;
    state.device.configure(id, config.sampleRate, config.periodFrames);
    state.format = state.device.open(id, config.inputChannels, config.outputChannels, callback, owner);
    state.format.requestedPeriodFrames = config.periodFrames;
    state.open = true;
    state.error.clear();
    return state.format;
}

bool Device::start() {
    try {
        impl_->device.start();
        impl_->error.clear();
        return true;
    } catch (const std::exception& error) {
        impl_->error = error.what();
        return false;
    }
}

void Device::stop() noexcept { impl_->device.stop(); }
void Device::close() noexcept {
    impl_->device.close();
    impl_->format = {};
    impl_->open = false;
}
bool Device::isOpen() const noexcept { return impl_->open; }
DeviceFormat Device::format() const {
    if (!impl_->open) throw std::logic_error("Audio device is closed");
    return impl_->format;
}
DeviceStats Device::stats() const noexcept { return impl_->device.stats(); }
std::optional<AAudioPlaybackInfo> Device::aAudioPlaybackInfo() const noexcept { return std::nullopt; }
std::string Device::error() const { return impl_->error; }
}
