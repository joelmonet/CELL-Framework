// SPDX-License-Identifier: Apache-2.0
#pragma once
// Licensing and activation.
//
// A license is a signed token: the vendor signs its fields with an Ed25519
// secret key (kept on the vendor's machine or server); products embed only
// the public key and verify offline. Nobody can make a valid license without
// the secret key, and editing any field breaks the signature.
//
// What signatures cannot do: stop someone from patching the product's
// binary to skip the check. Like every client-side scheme, this raises the
// cost of piracy; it does not prevent it.
//
//   Vendor:   cell-license keygen / issue  (or issue() on a server)
//   Product:  Store store("Vendor", "Product");
//             auto result = store.check(vendorPublicKey);
//             if (!result.valid()) show the activation UI
//
// Machine-bound licenses (online activation): the product sends an
// ActivationRequest (its key and machineId()) to the vendor's server with
// the app's own HTTP client; the server checks its records and answers with
// a token bound to that machine, which the product saves with Store::save.
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cell::licensing {

using SecretKey = std::array<std::uint8_t, 32>;  // Ed25519 seed
using PublicKey = std::array<std::uint8_t, 32>;

// A new secret key from the operating system's random source.
SecretKey generateSecretKey();
PublicKey publicKeyOf(const SecretKey&);
std::string toHex(std::span<const std::uint8_t>);
// False unless `hex` is exactly 2 * out.size() hex digits.
bool fromHex(std::string_view hex, std::span<std::uint8_t> out);

struct License {
    std::string id;        // the vendor's serial or order number
    std::string product;   // must match the product checking it
    std::string licensee, email, edition;
    std::vector<std::string> features;
    std::string machine;   // empty: any machine; otherwise a machineId()
    std::int64_t issued{};   // Unix seconds
    std::int64_t expires{};  // Unix seconds; 0 = never (perpetual)
    bool allows(std::string_view feature) const;
};

// The token: "CELL1." base64url(JSON fields) "." base64url(signature).
std::string issue(const License&, const SecretKey&);

enum class Status {
    valid,
    missing,         // no token
    malformed,       // not a Cell license token
    badSignature,    // not signed by this vendor, or altered
    wrongProduct,
    notYetValid,     // issued in the future (or the clock is wrong)
    expired,
    wrongMachine,    // bound to another machine
    clockMovedBack,  // the clock is well behind a time already seen
};
const char* describe(Status) noexcept;

struct VerifyOptions {
    std::int64_t now = -1;          // -1: the system clock
    std::string machine;            // required for machine-bound licenses
    std::int64_t lastSeen = 0;      // latest time seen earlier (Store keeps it)
    std::int64_t tolerance = 86400; // clock skew forgiven, in seconds
};
struct Result {
    Status status = Status::missing;
    License license;                // filled when the token parsed
    bool valid() const noexcept { return status == Status::valid; }
};
Result verify(std::string_view token, const PublicKey&, std::string_view product, const VerifyOptions& = {});

// This machine's identifier for `product`: stable across runs, different
// per product, and derived by hashing, so it does not expose the
// underlying hardware or OS identifier. "XXXX-XXXX-XXXX-XXXX".
// Returns an empty string when the platform lacks a usable identifier.
std::string machineId(std::string_view product);

// The license file for one product of one vendor, in the user's settings
// folder (Linux: $XDG_CONFIG_HOME or ~/.config; macOS: ~/Library/Application
// Support; Windows: %APPDATA%), or in `folder`. Main thread.
class Store {
public:
    Store(std::string vendor, std::string product, std::filesystem::path folder = {});
    const std::filesystem::path& file() const noexcept { return file_; }
    std::optional<std::string> token() const;
    bool save(std::string_view token);  // atomic replace
    bool remove();
    // Verifies the saved token for this machine and records the latest time
    // seen, so a clock wound back far is noticed.
    Result check(const PublicKey&, std::int64_t now = -1);
private:
    std::string vendor_, product_;
    std::filesystem::path file_;
};

struct ActivationRequest {
    std::string product, key, machine, version;
    std::string json() const;
    static std::optional<ActivationRequest> parse(std::string_view json);
};
// Vendor side, after the server has checked `request.key` against its own
// records (seat counts, refunds): a token for `base` bound to the machine.
// An empty machine identifier throws std::invalid_argument.
std::string activate(const ActivationRequest& request, License base, const SecretKey&);

} // namespace cell::licensing
