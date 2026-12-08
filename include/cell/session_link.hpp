// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace cell::session {

inline constexpr std::size_t maxPayload = 64;
inline constexpr auto noSamplePosition = std::numeric_limits<std::int64_t>::min();

struct Message {
    std::uint64_t revision{};
    std::uint32_t schema{}, size{};
    std::int64_t samplePosition{noSamplePosition};
    std::array<std::byte, maxPayload> data{};
};

enum class ReadResult { updated, unchanged, busy, closed, invalid };

// One publishing thread. Create, move and destroy on a control thread with
// rendering stopped. Pass the lifetime-scoped token to selected peers.
class Publisher {
public:
    Publisher() noexcept;
    ~Publisher();
    Publisher(Publisher&&) noexcept;
    Publisher& operator=(Publisher&&) noexcept;

    static std::optional<Publisher> create();
    std::string_view token() const noexcept;

    // Audio-safe. A new publication replaces the previous snapshot.
    bool publish(std::uint32_t schema, std::span<const std::byte> payload,
                 std::int64_t samplePosition = noSamplePosition) noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

// Each subscriber has its own read cursor. Attach, move and destroy on a
// control thread with rendering stopped. Read from one thread per subscriber.
class Subscriber {
public:
    Subscriber() noexcept;
    ~Subscriber();
    Subscriber(Subscriber&&) noexcept;
    Subscriber& operator=(Subscriber&&) noexcept;

    static std::optional<Subscriber> connect(std::string_view token);

    // Audio-safe. Makes a single attempt. Only updated replaces message.
    ReadResult read(Message& message) noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace cell::session
