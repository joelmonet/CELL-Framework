// Original Cell Framework implementation; see LICENSE.
#pragma once
// SHA-512 and Ed25519 for license signatures: portable C++, no dependencies.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cell::licensing::detail {
class Sha512 {
public:
    Sha512() noexcept { reset(); }
    void reset() noexcept;
    void update(const void* data, std::size_t size) noexcept;
    std::array<std::uint8_t, 64> finish() noexcept;  // and resets
private:
    std::uint64_t state_[8]{};
    std::uint8_t buffer_[128]{};
    std::size_t used_{};
    std::uint64_t length_{};
};
std::array<std::uint8_t, 64> sha512(std::span<const std::uint8_t>) noexcept;

// Ed25519 (RFC 8032). Keys are the 32-byte seed and the 32-byte encoded point.
std::array<std::uint8_t, 32> ed25519PublicKey(const std::array<std::uint8_t, 32>& seed) noexcept;
std::array<std::uint8_t, 64> ed25519Sign(const std::array<std::uint8_t, 32>& seed, std::span<const std::uint8_t> message) noexcept;
bool ed25519Verify(const std::array<std::uint8_t, 32>& publicKey, std::span<const std::uint8_t> message, const std::array<std::uint8_t, 64>& signature) noexcept;
} // namespace cell::licensing::detail
