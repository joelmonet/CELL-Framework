// Original Cell Framework implementation; see LICENSE.
#pragma once

#include <cell/midi.hpp>

namespace cell::test {

// Synthetic MIDI 2.0 recording at 48 kHz. The offsets are spaced in
// six-frame units so the same recording is exact on a nanosecond clock.
struct PerformanceEvent {
    std::uint32_t frame, first, second;
    std::int32_t voice;
    unsigned activeVoices;

    MidiEvent packet() const noexcept {
        return MidiEvent::universalPacket(frame, std::array{first, second});
    }
};

inline constexpr std::array expressivePerformance{
    PerformanceEvent{6,  0x40913c00, 0x92a00000, 41, 1},
    PerformanceEvent{12, 0x40613c00, 0x92345678, 41, 1},
    PerformanceEvent{18, 0x40914000, 0x87000000, 42, 2},
    PerformanceEvent{24, 0x40a14000, 0x456789ab, 42, 2},
    PerformanceEvent{30, 0x40613c00, 0x76543210, 41, 2},
    PerformanceEvent{36, 0x40813c00, 0x28000000, 41, 1},
    PerformanceEvent{42, 0x40a14000, 0x89abcdef, 42, 1},
    PerformanceEvent{48, 0x40614000, 0x81234567, 42, 1},
    PerformanceEvent{54, 0x40814000, 0x35000000, 42, 0},
};

// Check the recording at the receiving boundary, including the surviving
// voice after the first note-off and velocity on both releases.
inline bool matchesExpressivePerformance(std::span<const MidiEvent> received) noexcept {
    if (received.size() != expressivePerformance.size()) return false;
    std::array<bool, 128> active{};
    unsigned activeCount = 0;
    for (std::size_t i = 0; i < received.size(); ++i) {
        const auto& expected = expressivePerformance[i];
        const auto& event = received[i];
        if (event.frame != expected.frame || event.umpCount != 2 ||
            event.ump[0] != expected.first || event.ump[1] != expected.second) return false;
        const auto key = (event.ump[0] >> 8) & 127;
        const auto status = (event.ump[0] >> 20) & 15;
        if (status == 9) {
            if (active[key]) return false;
            active[key] = true;
            ++activeCount;
        } else {
            if (!active[key]) return false;
            if (status == 8) {
                active[key] = false;
                --activeCount;
            } else if (!midi::perNoteExpression(event)) return false;
        }
        if (activeCount != expected.activeVoices) return false;
    }
    return activeCount == 0;
}

} // namespace cell::test
