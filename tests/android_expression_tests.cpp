// Original Cell Framework implementation; see LICENSE.
#include "expressive_performance.hpp"
#include <cell/ump_device_queue.hpp>
#include <iostream>

int main() {
    using namespace cell;
    midi::UmpDeviceQueue device;
    constexpr std::int64_t start = 1000000000;
    for (const auto& event : test::expressivePerformance) {
        std::array<std::uint8_t, 8> bytes{};
        const auto timestamp = start + event.frame / 6 * 125000;
        if (midi::UmpDeviceQueue::encode(event.packet(), bytes) != bytes.size() ||
            !device.push(bytes, timestamp)) return 1;
    }

    std::array<MidiEvent, test::expressivePerformance.size()> received{};
    const auto first = device.read(start, 48000, 30, received);
    const auto second = device.read(start + 625000, 48000, 30,
                                    std::span(received).subspan(first.count));
    if (first.reset || second.reset || first.count != 4 || first.count + second.count != received.size())
        return 2;
    for (auto& event : std::span(received).subspan(first.count)) event.frame += 30;
    if (!test::matchesExpressivePerformance(received)) return 3;

    // A device flush drops future expression and asks the consumer to release
    // its held voices exactly once, before it sees any new device data.
    std::array<std::uint8_t, 8> pending{};
    midi::UmpDeviceQueue::encode(test::expressivePerformance.front().packet(), pending);
    if (!device.push(pending, start + 10000000)) return 4;
    device.flush();
    const auto flushed = device.read(start, 48000, 64, received);
    const auto next = device.read(start, 48000, 64, received);
    if (!flushed.reset || flushed.count || next.reset || next.count) return 5;
    std::cout << "PASS Android UMP device queue played the shared expressive take and reset on flush\n";
}
