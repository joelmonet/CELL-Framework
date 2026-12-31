// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cell/audio_device.hpp>
#include <cell/midi.hpp>
#include <string_view>

namespace cell::audio {

// Standalone macOS HAL stream using the device's native float32 format and
// sample rate. Zero selects the default device for the requested direction.
// Duplex requires a single device supporting both directions.
class CoreAudioDevice {
public:
    CoreAudioDevice();
    ~CoreAudioDevice();
    CoreAudioDevice(const CoreAudioDevice&) = delete;
    CoreAudioDevice& operator=(const CoreAudioDevice&) = delete;

    DeviceList enumerate() const;
    void configure(std::uint32_t device, unsigned sampleRate, unsigned periodFrames);
    std::uint32_t defaultDevice(bool input) const;
    std::uint32_t deviceForUid(std::string_view uid) const;
    DeviceFormat open(std::uint32_t device, unsigned inputs, unsigned outputs, Callback, void* owner);
    void start();
    void stop() noexcept;
    void close() noexcept;
    DeviceStats stats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}

namespace cell::midi {

// A Core MIDI virtual destination and output port for host-endian MIDI 2.0
// UMPs. Timestamps are native host ticks, with zero meaning immediate on send.
// Receive runs on the system MIDI thread. Keep the callback bounded, with no
// blocking, allocation or lifecycle calls. Delivery is capped at eventCapacity
// events per system callback. The caller must copy any event it retains.
class CoreMidiPort {
public:
    using Receive = void (*)(void*, const MidiEvent&, std::uint64_t hostTime) noexcept;

    CoreMidiPort();
    ~CoreMidiPort();
    CoreMidiPort(const CoreMidiPort&) = delete;
    CoreMidiPort& operator=(const CoreMidiPort&) = delete;

    void open(std::string_view name, Receive, void* owner);
    void close() noexcept;
    std::uint32_t destination() const noexcept;
    bool send(std::uint32_t destination, const MidiEvent&, std::uint64_t hostTime = 0) const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
