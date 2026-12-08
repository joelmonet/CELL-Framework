// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cell/session_link.hpp>
#include <cmath>
#include <cstring>

namespace cell::session {

// CSL1 is one IEEE float in [0, 1] for knobs, meters and envelopes.
inline constexpr std::uint32_t scalarV1 = 0x43534c31;
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);

inline bool publishScalar(Publisher& publisher, float value,
                          std::int64_t samplePosition = noSamplePosition) noexcept {
    return std::isfinite(value) && value >= 0.f && value <= 1.f &&
        publisher.publish(scalarV1, std::as_bytes(std::span(&value, 1)), samplePosition);
}

inline std::optional<float> decodeScalar(const Message& message) noexcept {
    if (message.schema != scalarV1 || message.size != sizeof(float)) return {};
    float value{};
    std::memcpy(&value, message.data.data(), sizeof(value));
    if (!std::isfinite(value) || value < 0.f || value > 1.f) return {};
    return value;
}

} // namespace cell::session
