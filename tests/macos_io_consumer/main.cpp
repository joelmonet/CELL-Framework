// SPDX-License-Identifier: Apache-2.0
#include <cell/macos_io.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <mach/mach_time.h>
#include <thread>

namespace {
using namespace std::chrono_literals;

void expect(bool condition, const char* detail) {
    if (!condition) throw std::runtime_error(detail);
}

template <class Condition>
bool await(Condition condition, std::chrono::milliseconds timeout = 2500ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    return condition();
}

void checkAudio(bool capture) {
    struct Observation {
        std::atomic<unsigned> frames{};
        std::atomic<bool> wrongDirection{}, nonfinite{};
    } observation;
    cell::audio::CoreAudioDevice device;
    const auto id = device.defaultDevice(capture);
    expect(id != 0, "No default Core Audio endpoint");
    const auto format = device.open(id, capture ? 2 : 0, capture ? 0 : 2,
        [](void* owner, float* output, const float* input, unsigned frames) noexcept {
            auto& state = *static_cast<Observation*>(owner);
            if (output && !input) {
                for (unsigned frame = 0; frame < frames; ++frame) {
                    output[frame * 2] = (frame & 1) ? 0.01f : -0.01f;
                    output[frame * 2 + 1] = -output[frame * 2];
                }
            } else if (input && !output) {
                for (unsigned i = 0; i < 2 * frames; ++i)
                    if (!std::isfinite(input[i])) state.nonfinite = true;
            } else {
                state.wrongDirection = true;
            }
            state.frames.fetch_add(frames, std::memory_order_relaxed);
        }, &observation);
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        const auto before = observation.frames.load();
        device.start();
        expect(await([&] { return observation.frames.load() > before + format.sampleRate / 20; }),
               capture ? "Core Audio capture did not deliver samples" : "Core Audio playback did not request samples");
        device.stop();
        const auto stopped = observation.frames.load();
        std::this_thread::sleep_for(50ms);
        expect(observation.frames == stopped, "Audio callback continued after stop");
    }
    const auto stats = device.stats();
    device.close();
    expect(!observation.wrongDirection && !observation.nonfinite && !stats.interrupted &&
           stats.callbacks > 1 && stats.frames == observation.frames && !stats.running,
           "Core Audio callback contract failed");
    std::cout << "PASS Core Audio " << (capture ? "capture" : "playback") << " device " << id
              << " at " << format.sampleRate << " Hz, " << format.requestedPeriodFrames << " frames per period, "
              << stats.callbacks << " callbacks and " << stats.frames << " frames\n";
}

void checkLoopback(std::string_view uid) {
    constexpr unsigned signalFrames = 2048, recordingFrames = 24576, warmup = 4096;
    struct Wire {
        std::array<float, 2 * signalFrames> signal{};
        std::array<float, 2 * recordingFrames> recorded{};
        std::atomic<unsigned> frames{};
    } wire;
    std::uint32_t pattern = 0xd2b7187du;
    for (auto& sample : wire.signal) {
        pattern = pattern * 1664525u + 1013904223u;
        sample = (int(pattern >> 24) - 128) / 1024.0f;
    }
    cell::audio::CoreAudioDevice device;
    const auto id = device.deviceForUid(uid);
    expect(id != 0, "Core Audio loopback UID did not resolve");
    const auto format = device.open(id, 2, 2,
        [](void* owner, float* output, const float* input, unsigned count) noexcept {
            auto& state = *static_cast<Wire*>(owner);
            const auto from = state.frames.load(std::memory_order_relaxed);
            std::fill_n(output, count * 2, 0.0f);
            for (unsigned frame = 0; frame < count; ++frame) {
                const auto position = from + frame;
                if (position >= warmup && position < warmup + signalFrames)
                    std::copy_n(state.signal.data() + 2 * (position - warmup), 2, output + 2 * frame);
                if (input && position < recordingFrames)
                    std::copy_n(input + 2 * frame, 2, state.recorded.data() + 2 * position);
            }
            state.frames.store(from + count, std::memory_order_release);
        }, &wire);
    device.start();
    expect(await([&] { return wire.frames >= recordingFrames; }, 4s), "Core Audio loopback had no duplex callbacks");
    device.stop();
    const auto stats = device.stats();
    expect(!stats.interrupted && !stats.missingInputCallbacks, "Core Audio loopback missed duplex frames");

    for (unsigned frame = 0; frame <= recordingFrames - signalFrames; ++frame) {
        if (std::equal(wire.signal.begin(), wire.signal.end(), wire.recorded.begin() + 2 * frame)) {
            std::cout << "PASS Core Audio loopback " << uid << " at " << format.sampleRate << " Hz, "
                      << signalFrames << " exact stereo frames, first frame " << frame << '\n';
            return;
        }
    }
    throw std::runtime_error("Core Audio loopback did not return the exact stereo waveform");
}

void checkMidi() {
    using cell::MidiEvent;
    const std::array<std::array<std::uint32_t, 2>, 3> messages{{
        {0x40903c00, 0x81ab0000}, {0x40a03c00, 0x7845abcd}, {0x40803c00, 0x32340000}
    }};
    struct Observation {
        decltype(messages)& expected;
        std::atomic<unsigned> received{};
        std::atomic<bool> wrong{};
    } observation{messages};
    cell::midi::CoreMidiPort port;
    const cell::midi::CoreMidiPort::Receive receive =
        [](void* owner, const MidiEvent& event, std::uint64_t timestamp) noexcept {
            auto& state = *static_cast<Observation*>(owner);
            const auto index = state.received.load(std::memory_order_relaxed);
            if (index >= state.expected.size() || !timestamp || event.umpCount != 2 ||
                event.ump[0] != state.expected[index][0] || event.ump[1] != state.expected[index][1])
                state.wrong = true;
            state.received.fetch_add(1, std::memory_order_release);
        };
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        observation.received = 0;
        port.open("Cell MIDI 2 qualification", receive, &observation);
        const auto destination = port.destination();
        expect(destination != 0, "Core MIDI did not create a virtual endpoint");
        expect(!port.send(destination, MidiEvent{}), "Invalid UMP was accepted");
        for (const auto& words : messages)
            expect(port.send(destination, MidiEvent::universalPacket(0, words), mach_absolute_time()),
                   "Core MIDI could not send its UMP event list");
        expect(await([&] { return observation.received >= messages.size(); }), "Core MIDI delivered too few UMP messages");
        port.close();
        expect(!observation.wrong && observation.received == messages.size() && !port.destination(),
               "Core MIDI changed the UMP, timestamp, ordering, or lifetime contract");
    }
    std::cout << "PASS Core MIDI virtual endpoint delivered MIDI 2 note on, per-note pressure and note off twice\n";
}
}

int main(int argc, char** argv) try {
    if (argc == 3 && std::string_view(argv[1]) == "--loopback-uid") {
        checkLoopback(argv[2]);
    } else if (argc == 2 && std::string_view(argv[1]) == "--smoke") {
        cell::audio::CoreAudioDevice device;
        const auto output = device.defaultDevice(false);
        std::cout << "PASS Core Audio HAL queried the default output device (" << output << ")\n";
        checkMidi();
    } else if (argc == 1) {
        checkMidi();
        checkAudio(false);
        checkAudio(true);
    } else {
        throw std::invalid_argument("Use cell-macos-io-check [--smoke | --loopback-uid UID]");
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
