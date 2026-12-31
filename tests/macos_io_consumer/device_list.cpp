// SPDX-License-Identifier: Apache-2.0
#include <cell/audio_device.hpp>
#include <CellCoreMidi.hpp>
#include <exception>
#include <iostream>

int main() {
    try {
        cell::audio::Device device;
        const auto devices = device.enumerate();
        for (const auto& item : devices.inputs)
            std::cout << "Input " << item.id << ' ' << item.name << '\n';
        for (const auto& item : devices.outputs)
            std::cout << "Output " << item.id << ' ' << item.name << '\n';
        namespace midi = cell::macos::midi1;
        std::cout << midi::MIDIGetNumberOfSources() << " MIDI sources and "
                  << midi::MIDIGetNumberOfDestinations() << " MIDI destinations\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
