// SPDX-License-Identifier: Apache-2.0
#include <cell/process.hpp>
#include <cell/session_scalar.hpp>
#include "allocation_watch.hpp"
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

namespace {
using namespace cell::session;
using namespace std::chrono_literals;
constexpr std::uint32_t envelope = 0x454e5631;
constexpr std::uint32_t last = 24000;
using Payload = std::array<std::uint64_t, maxPayload / sizeof(std::uint64_t)>;

void check(bool success, const char* message) {
    if (!success) throw std::runtime_error(message);
}

Payload payload(std::uint64_t frame) noexcept {
    Payload result{};
    for (std::uint64_t i = 0; i < result.size(); ++i) result[i] = frame * 173 + i * 319;
    return result;
}

bool matches(const Message& message, std::uint64_t frame) noexcept {
    const auto expected = payload(frame);
    return message.schema == envelope && message.size == maxPayload &&
           message.samplePosition == static_cast<std::int64_t>(frame) - 100 &&
           std::memcmp(message.data.data(), expected.data(), maxPayload) == 0;
}

void testChild(std::string_view token) {
    auto peer = Subscriber::connect(token);
    check(bool(peer), "The other process could not attach");
    Message message;
    check(peer->read(message) == ReadResult::updated && message.revision == last && matches(message, last),
          "The other process did not receive the parent's latest publication");
}

void testLink(const char* path) {
    auto publisher = Publisher::create();
    auto isolated = Publisher::create();
    check(publisher && isolated && publisher->token() != isolated->token(), "Could not create independent links");
    std::string token(publisher->token());
    auto peer = Subscriber::connect(token);
    auto otherPeer = Subscriber::connect(isolated->token());
    auto concurrentPeer = Subscriber::connect(token);
    check(peer && otherPeer && concurrentPeer, "Could not attach local peers");
    check(!Subscriber::connect("../invalid") && !Subscriber::connect("csl1-zzzzzzzzzzzzzzzzzzzzzz"),
          "Accepted an invalid or absent link");
    Message message;
    check(peer->read(message) == ReadResult::unchanged, "A fresh link had a publication");
    const std::array<std::byte, maxPayload + 1> oversized{};
    check(!publisher->publish(envelope, oversized) && !publisher->publish(0, {}), "Accepted an invalid frame");

    std::atomic<std::uint64_t> received{};
    std::atomic<bool> valid{true};
    std::atomic<bool> running{true};
    std::thread reader([&] {
        Message latest;
        cell_test::allocations = cell_test::deletions = 0;
        cell_test::audio = true;
        while (running.load(std::memory_order_relaxed)) {
            const auto result = concurrentPeer->read(latest);
            if (result == ReadResult::updated) {
                if (!matches(latest, latest.revision) || latest.revision <= received.load()) valid = false;
                received = latest.revision;
                if (latest.revision == last) break;
            } else if (result != ReadResult::unchanged && result != ReadResult::busy) {
                valid = false;
                break;
            }
        }
        if (cell_test::allocations || cell_test::deletions) valid = false;
        cell_test::audio = false;
    });
    bool accepted = true;
    cell_test::allocations = cell_test::deletions = 0;
    cell_test::audio = true;
    for (std::uint32_t n = 1; n <= last; ++n) {
        const auto values = payload(n);
        accepted &= publisher->publish(envelope, std::as_bytes(std::span(values)), std::int64_t(n) - 100);
    }
    cell_test::audio = false;
    const bool audioSafe = accepted && !cell_test::allocations && !cell_test::deletions;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (received.load() != last && valid.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    running.store(false, std::memory_order_relaxed);
    reader.join();
    check(audioSafe, "Publishing did not stay audio-safe");
    check(valid && received == last, "Concurrent read tore, repeated or lost the final publication");

    check(peer->read(message) == ReadResult::updated && message.revision == last && matches(message, last),
          "A second subscriber did not receive the latest publication");
    check(peer->read(message) == ReadResult::unchanged && otherPeer->read(message) == ReadResult::unchanged,
          "An unchanged or isolated link delivered a frame");

    cell::ChildProcess child;
    check(child.start({cell::Text(path), cell::Text(token)}), "Could not start the second process");
    const auto childDeadline = std::chrono::steady_clock::now() + 5s;
    while (child.isRunning() && std::chrono::steady_clock::now() < childDeadline)
        std::this_thread::sleep_for(2ms);
    check(!child.isRunning() && child.getExitCode() == 0, "Cross-process receipt failed");

    check(publisher->publish(envelope, {}) && peer->read(message) == ReadResult::updated &&
          message.size == 0 && message.samplePosition == noSamplePosition &&
          std::all_of(message.data.begin(), message.data.end(), [](auto byte) { return byte == std::byte{}; }),
          "A short publication retained old payload bytes or a clock");
    check(!decodeScalar(message) && !publishScalar(*publisher, std::numeric_limits<float>::quiet_NaN()) &&
          !publishScalar(*publisher, -0.1f) && !publishScalar(*publisher, 1.1f), "Accepted an invalid JSFX scalar");
    check(publishScalar(*publisher, .375f, 960) && peer->read(message) == ReadResult::updated &&
          decodeScalar(message) == .375f && message.samplePosition == 960, "The normalized scalar did not round-trip");
    publisher.reset();
    check(peer->read(message) == ReadResult::closed && !Subscriber::connect(token),
          "A clean close left the link usable");
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2) testChild(argv[1]);
        else {
            testLink(argv[0]);
            std::cout << "PASS: session isolation, concurrent real-time publication, cross-process receipt and close\n";
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
