// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace cell::jsfx::test {
constexpr std::size_t frames = 64;
constexpr double sampleRate = 48000;
constexpr const char* velocityId = "org.cellframework.example.jsfx.midivelocity";
constexpr const char* bankId = "org.cellframework.example.jsfx.sysexbank";
constexpr const char* luaBankId = "org.cellframework.example.lua.sysexbank";

inline void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Event {
    std::uint32_t frame{};
    std::vector<std::uint8_t> bytes;
    std::uint16_t port{};
    bool operator==(const Event&) const = default;
};

struct Automation {
    std::uint32_t frame{};
    double plain{}, normalized{};
};

struct Block {
    std::array<float, frames> left{}, right{};
    std::vector<Event> events;
};

inline void checkAudio(const Block& block, std::size_t start, std::size_t end, float gain) {
    for (auto i = start; i < end; ++i)
        require(block.left[i] == 0.25f * gain && block.right[i] == -0.5f * gain,
                "Plug-in audio differs from the recalled gain or automation");
}

template<class Host>
void checkVelocity(Host& host) {
    const auto rendered = host.render({
        {3, {0x92, 60, 93}}, {5, {0x92, 64, 80}, 1}, {16, {0x92, 61, 93}},
        {19, {0x82, 60, 31}}, {19, {0x82, 62, 37}}, {40, {0x92, 61, 0}}
    }, Automation{16, 50, .25});
    // Hosts may expose the zero-velocity Note On as the equivalent Note Off.
    const std::vector<Event> expected{{3, {0x92, 60, 93}}, {16, {0x92, 61, 47}},
        {19, {0x82, 60, 31}}, {19, {0x82, 62, 37}}, {40, {0x82, 61, 0}}};
    require(rendered.events == expected, "JSFX changed MIDI velocity, event order, or sample offsets");
    checkAudio(rendered, 0, frames, 1);
    require(host.render({}).events.empty(), "JSFX replayed MIDI from the previous block");
}

inline void printMidi(std::string_view label, const std::vector<Event>& events) {
    std::cerr << label << " (" << events.size() << ")\n";
    for (const auto& event : events) {
        std::cerr << "  frame " << event.frame << " port " << event.port << ':';
        for (const auto byte : event.bytes) std::cerr << ' ' << std::hex << unsigned(byte);
        std::cerr << std::dec << '\n';
    }
}

inline std::vector<std::uint8_t> readBank(const char* path) {
    std::ifstream input(path, std::ios::binary);
    require(static_cast<bool>(input), "Could not open the CLI-generated bank dump");
    std::vector<std::uint8_t> dump;
    for (unsigned i = 0; i < 11; ++i) {
        const auto byte = input.get();
        require(byte != std::char_traits<char>::eof(), "Bank dump is incomplete");
        dump.push_back(static_cast<std::uint8_t>(byte));
    }
    require(input.get() == std::char_traits<char>::eof() && dump[0] == 0xf0 &&
            dump[1] == 0x7d && dump[2] == 0x43 && dump[3] == 0x4c && dump[4] == 1 && dump[10] == 0xf7,
            "Expected a CELL JSFX fixture bank dump");
    return dump;
}

template<class Host>
void checkBank(Host& host, const char* dumpPath, bool testInvalidInput = true) {
    const auto dump = readBank(dumpPath);
    const std::vector<std::uint8_t> request{0xf0, 0x7d, 0x43, 0x4c, 2, 0xf7};
    const auto recall = [](std::uint8_t slot) {
        return std::vector<std::uint8_t>{0xf0, 0x7d, 0x43, 0x4c, 3, slot, 0xf7};
    };
    auto corrupt = dump;
    corrupt[5] = (corrupt[5] + 1) & 0x7f;
    auto alternate = corrupt;
    alternate[9] = (alternate[9] + 1) & 0x7f;
    const auto rendered = host.render({
        {3, dump}, {5, corrupt}, {6, {0xf0, 0x7e, 1, 2, 0xf7}}, {9, request},
        {18, recall(2)}, {22, request}, {22, {0x82, 61, 31}}
    }, Automation{16, .5, .25});
    const std::vector<Event> expected{{9, dump}, {22, dump}, {22, {0x82, 61, 31}}};
    if (rendered.events != expected) {
        printMidi("Expected bank output", expected);
        printMidi("Received bank output", rendered.events);
        throw std::runtime_error("Bank export changed bytes, offsets, or mixed MIDI order");
    }
    checkAudio(rendered, 0, 16, dump[5] / 64.f);
    checkAudio(rendered, 16, frames, dump[7] / 128.f);

    if (testInvalidInput) {
        const auto ignored = host.render({{4, alternate, 1}, {29, {0xf0, 0x7d, 0x80, 0xf7}}});
        require(ignored.events.empty(), "The plug-in emitted malformed or foreign-port SysEx");
        checkAudio(ignored, 0, frames, dump[7] / 128.f);
        require(host.render({{1, request}}).events == std::vector<Event>{{1, dump}},
                "A foreign-port input changed the current bank");
    }
    auto saved = host.save();
    checkAudio(host.render({{0, alternate}, {0, recall(0)}}, Automation{0, 2, 1}),
               0, frames, alternate[5] / 32.f);
    host.load(saved);
    checkAudio(host.render({}), 0, frames, dump[7] / 128.f);
    for (std::uint8_t slot = 0; slot < 4; ++slot)
        checkAudio(host.render({{0, recall(slot)}}), 0, frames, dump[5 + slot] / 128.f);
    require(host.render({{1, request}}).events == std::vector<Event>{{1, dump}},
            "The saved session did not preserve the exported bank");
}
}
