// SPDX-License-Identifier: Apache-2.0
// Run by test_graph_usb_playback.py with isolated ALSA null endpoints.
#include <cell/audio_device.hpp>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace std::chrono_literals;
using namespace cell::audio;

void silence(void*, float* out, const float*, unsigned frames) noexcept {
    if (out) std::fill_n(out, 2 * frames, 0.f);
}

void exercise(unsigned input, unsigned output) {
    Device device;
    DeviceConfig config;
    config.backend = Backend::alsa;
    config.inputChannels = input;
    config.outputChannels = output;
    if (input) config.input = "cell_first";
    if (output) config.output = "cell_second";
    for (int cycle = 0; cycle < 2; ++cycle) {
        device.open(config, silence, nullptr);
        if (!device.isOpen()) throw std::runtime_error(device.error());
        if (output) {
            const auto info = device.linuxPlaybackInfo();
            if (!info || info->alsaWriteEpipeEvents != 0)
                throw std::runtime_error("ALSA counter did not reset on open");
        }
        for (unsigned i = 0; i < 24; ++i) {
            const auto previous = device.stats().callbacks;
            if (!device.start()) throw std::runtime_error(device.error());
            const auto deadline = std::chrono::steady_clock::now() + 1s;
            // A stale stop signal can still allow the initial buffer through.
            // Verify sustained progress after every start.
            while (device.stats().callbacks - previous < 16) {
                if (!device.stats().running || std::chrono::steady_clock::now() >= deadline)
                    throw std::runtime_error("ALSA restart did not sustain callback delivery");
                std::this_thread::sleep_for(100us);
            }
            if (device.alsaWriteEpipeTrace()) throw std::runtime_error("Trace exposed while running");
            device.stop();
            if (output) {
                const auto errors = device.alsaWriteEpipeTrace();
                if (!errors || !errors->empty()) throw std::runtime_error("Unexpected ALSA write error");
            }
        }
        device.close();
        if (device.alsaWriteEpipeTrace()) throw std::runtime_error("Trace exposed after close");
    }
}
} // namespace

int main() try {
    exercise(0, 2);
    exercise(2, 0);
    exercise(2, 2);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
