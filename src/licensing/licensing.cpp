// Original Cell Framework implementation; see LICENSE.
#include <cell/licensing.hpp>
#include <cell/json.hpp>
#include "crypto.hpp"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <unistd.h>
#include <uuid/uuid.h>
#endif
#endif

namespace cell::licensing {
namespace {
constexpr std::string_view prefix = "CELL1.";

std::int64_t systemNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
std::string base64url(std::span<const std::uint8_t> data) {
    std::string out;
    std::uint32_t buffer = 0;
    int bits = 0;
    for (auto byte : data) {
        buffer = (buffer << 8) | byte;
        bits += 8;
        while (bits >= 6) { bits -= 6; out += alphabet[(buffer >> bits) & 63]; }
    }
    if (bits) out += alphabet[(buffer << (6 - bits)) & 63];
    return out;
}
std::optional<std::vector<std::uint8_t>> fromBase64url(std::string_view text) {
    std::vector<std::uint8_t> out;
    std::uint32_t buffer = 0;
    int bits = 0;
    for (char c : text) {
        int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '-' ? 62 : c == '_' ? 63 : -1;
        if (v < 0) return std::nullopt;
        buffer = (buffer << 6) | std::uint32_t(v);
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back(std::uint8_t(buffer >> bits)); }
    }
    if (bits >= 6 || (buffer & ((1u << bits) - 1))) return std::nullopt;  // no padding garbage
    return out;
}

json::Value toJson(const License& l) {
    json::Value::Array features;
    for (const auto& f : l.features) features.emplace_back(f);
    json::Value::Object o;
    o["id"] = json::Value(l.id);
    o["product"] = json::Value(l.product);
    o["licensee"] = json::Value(l.licensee);
    o["email"] = json::Value(l.email);
    o["edition"] = json::Value(l.edition);
    o["features"] = json::Value(std::move(features));
    o["machine"] = json::Value(l.machine);
    o["issued"] = json::Value(l.issued);
    o["expires"] = json::Value(l.expires);
    return json::Value(std::move(o));
}
std::optional<License> fromJson(const json::Value& v) {
    if (!v.isObject()) return std::nullopt;
    License l;
    const auto text = [&](const char* key, std::string& out) {
        if (const auto* s = v[key].string()) { out = *s; return true; }
        return v[key].isNull();
    };
    const auto number = [&](const char* key, std::int64_t& out) {
        if (const auto* i = v[key].signedInteger()) { out = *i; return true; }
        if (const auto* u = v[key].unsignedInteger()) { out = std::int64_t(*u); return true; }
        return v[key].isNull();
    };
    if (!text("id", l.id) || !text("product", l.product) || !text("licensee", l.licensee) || !text("email", l.email) || !text("edition", l.edition) ||
        !text("machine", l.machine) || !number("issued", l.issued) || !number("expires", l.expires))
        return std::nullopt;
    if (const auto* list = v["features"].array()) {
        for (const auto& f : *list) {
            if (!f.string()) return std::nullopt;
            l.features.push_back(*f.string());
        }
    }
    if (l.product.empty()) return std::nullopt;
    return l;
}

std::span<const std::uint8_t> bytes(std::string_view s) { return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}; }

std::string rawMachineIdentity() {
#if defined(_WIN32)
    HKEY registryKey{};
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0,
                      KEY_QUERY_VALUE | KEY_WOW64_64KEY, &registryKey) != ERROR_SUCCESS)
        return {};
    wchar_t value[128]{};
    DWORD size = sizeof value;
    const auto status = RegGetValueW(registryKey, nullptr, L"MachineGuid", RRF_RT_REG_SZ, nullptr, value, &size);
    RegCloseKey(registryKey);
    if (status != ERROR_SUCCESS) return {};
    std::string out;
    for (const wchar_t* c = value; *c; ++c) out += char(*c);
    return out;
#elif defined(__APPLE__) && TARGET_OS_OSX
    uuid_t id{};
    const timespec wait{1, 0};
    if (gethostuuid(id, &wait) != 0) return {};
    uuid_string_t text{};
    uuid_unparse_upper(id, text);
    return text;
#elif !defined(__APPLE__) && !defined(__ANDROID__)
    for (const char* path : {"/etc/machine-id", "/var/lib/dbus/machine-id"}) {
        std::ifstream in(path);
        std::string id;
        if (in >> id && !id.empty()) return id;
    }
    return {};
#else
    return {};
#endif
}

std::filesystem::path settingsFolder() {
#if defined(_WIN32)
    if (const char* appData = std::getenv("APPDATA")) return appData;
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME")) return std::filesystem::path(home) / "Library" / "Application Support";
#else
    if (const char* config = std::getenv("XDG_CONFIG_HOME"); config && *config) return config;
    if (const char* home = std::getenv("HOME")) return std::filesystem::path(home) / ".config";
#endif
    return std::filesystem::temp_directory_path();
}
} // namespace

SecretKey generateSecretKey() {
    std::random_device random;  // the OS source: getrandom/urandom, rand_s, arc4random
    SecretKey key{};
    for (std::size_t i = 0; i < key.size(); i += 4) {
        const auto v = random();
        for (std::size_t b = 0; b < 4; ++b) key[i + b] = std::uint8_t(v >> (8 * b));
    }
    return key;
}
PublicKey publicKeyOf(const SecretKey& secret) { return detail::ed25519PublicKey(secret); }

std::string toHex(std::span<const std::uint8_t> data) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (auto b : data) { out += digits[b >> 4]; out += digits[b & 15]; }
    return out;
}
bool fromHex(std::string_view hex, std::span<std::uint8_t> out) {
    if (hex.size() != out.size() * 2) return false;
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (std::size_t i = 0; i < out.size(); ++i) {
        const int hi = digit(hex[2 * i]), lo = digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = std::uint8_t(hi * 16 + lo);
    }
    return true;
}

bool License::allows(std::string_view feature) const {
    for (const auto& f : features) if (f == feature) return true;
    return false;
}

std::string issue(const License& license, const SecretKey& secret) {
    const auto payload = json::write(toJson(license));
    const auto signature = detail::ed25519Sign(secret, bytes(payload));
    return std::string(prefix) + base64url(bytes(payload)) + "." + base64url(signature);
}

const char* describe(Status s) noexcept {
    switch (s) {
    case Status::valid: return "valid";
    case Status::missing: return "no license";
    case Status::malformed: return "not a license";
    case Status::badSignature: return "not signed by this vendor, or altered";
    case Status::wrongProduct: return "for another product";
    case Status::notYetValid: return "not valid yet (check the clock)";
    case Status::expired: return "expired";
    case Status::wrongMachine: return "activated on another machine";
    case Status::clockMovedBack: return "the clock was set back";
    }
    return "unknown";
}

Result verify(std::string_view token, const PublicKey& key, std::string_view product, const VerifyOptions& options) {
    Result result;
    while (!token.empty() && (token.back() == '\n' || token.back() == '\r' || token.back() == ' ')) token.remove_suffix(1);
    while (!token.empty() && (token.front() == ' ' || token.front() == '\n')) token.remove_prefix(1);
    if (token.empty()) return result;
    result.status = Status::malformed;
    if (!token.starts_with(prefix)) return result;
    token.remove_prefix(prefix.size());
    const auto dot = token.find('.');
    if (dot == std::string_view::npos || token.find('.', dot + 1) != std::string_view::npos) return result;
    const auto payload = fromBase64url(token.substr(0, dot));
    const auto signatureBytes = fromBase64url(token.substr(dot + 1));
    if (!payload || !signatureBytes || signatureBytes->size() != 64 || payload->size() > 16384) return result;
    std::array<std::uint8_t, 64> signature{};
    std::copy(signatureBytes->begin(), signatureBytes->end(), signature.begin());
    // The signature covers the payload bytes exactly; check it before parsing.
    if (!detail::ed25519Verify(key, *payload, signature)) { result.status = Status::badSignature; return result; }
    std::optional<License> license;
    try {
        license = fromJson(json::read(std::string_view(reinterpret_cast<const char*>(payload->data()), payload->size())));
    } catch (...) {
    }
    if (!license) return result;
    result.license = *license;
    const auto now = options.now >= 0 ? options.now : systemNow();
    if (license->product != product) result.status = Status::wrongProduct;
    else if (!license->machine.empty() && license->machine != options.machine) result.status = Status::wrongMachine;
    else if (options.lastSeen > 0 && now + options.tolerance < options.lastSeen) result.status = Status::clockMovedBack;
    else if (license->issued > 0 && now + options.tolerance < license->issued) result.status = Status::notYetValid;
    else if (license->expires > 0 && now >= license->expires) result.status = Status::expired;
    else result.status = Status::valid;
    return result;
}

std::string machineId(std::string_view product) {
    const auto raw = rawMachineIdentity();
    if (raw.empty()) return {};
    detail::Sha512 h;
    const std::string_view tag = "cell-machine-1";
    h.update(tag.data(), tag.size());
    h.update("", 1);
    h.update(product.data(), product.size());
    h.update("", 1);
    h.update(raw.data(), raw.size());
    const auto digest = h.finish();
    // 80 bits in Crockford base32, grouped for reading aloud.
    static constexpr char crockford[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    std::string out;
    std::uint64_t buffer = 0;
    int bits = 0;
    for (int i = 0; i < 10; ++i) {
        buffer = (buffer << 8) | digest[std::size_t(i)];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            if (!out.empty() && (out.size() + 1) % 5 == 0) out += '-';
            out += crockford[(buffer >> bits) & 31];
        }
    }
    return out;
}

Store::Store(std::string vendor, std::string product, std::filesystem::path folder)
    : vendor_(std::move(vendor)), product_(std::move(product)) {
    file_ = (folder.empty() ? settingsFolder() / vendor_ : folder) / (product_ + ".license");
}

std::optional<std::string> Store::token() const {
    std::ifstream in(file_, std::ios::binary);
    if (!in) return std::nullopt;
    std::stringstream text;
    text << in.rdbuf();
    try {
        const auto v = json::read(text.str());
        if (const auto* t = v["token"].string()) return *t;
    } catch (...) {
    }
    return std::nullopt;
}

namespace {
std::int64_t readLastSeen(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    try {
        const auto v = json::read(text.str());
        // Positive numbers come back unsigned from the JSON reader.
        if (const auto* i = v["lastSeen"].signedInteger()) return *i;
        if (const auto* u = v["lastSeen"].unsignedInteger()) return std::int64_t(*u);
    } catch (...) {
    }
    return 0;
}
bool writeAtomically(const std::filesystem::path& file, const std::string& token, std::int64_t lastSeen) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    json::Value::Object o;
    o["token"] = json::Value(token);
    o["lastSeen"] = json::Value(lastSeen);
    const auto temporary = file.string() + ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << json::write(json::Value(std::move(o))) << '\n';
        if (!out) return false;
    }
    std::filesystem::rename(temporary, file, ec);
    return !ec;
}
} // namespace

bool Store::save(std::string_view token) { return writeAtomically(file_, std::string(token), std::max(readLastSeen(file_), systemNow())); }

bool Store::remove() {
    std::error_code ec;
    return std::filesystem::remove(file_, ec) || !std::filesystem::exists(file_);
}

Result Store::check(const PublicKey& key, std::int64_t now) {
    const auto saved = token();
    if (!saved) return {};
    VerifyOptions options;
    options.now = now >= 0 ? now : systemNow();
    options.machine = machineId(product_);
    options.lastSeen = readLastSeen(file_);
    auto result = verify(*saved, key, product_, options);
    if (result.status != Status::clockMovedBack && options.now > options.lastSeen) writeAtomically(file_, *saved, options.now);
    return result;
}

std::string ActivationRequest::json() const {
    json::Value::Object o;
    o["product"] = json::Value(product);
    o["key"] = json::Value(key);
    o["machine"] = json::Value(machine);
    o["version"] = json::Value(version);
    return json::write(json::Value(std::move(o)));
}
std::optional<ActivationRequest> ActivationRequest::parse(std::string_view text) {
    try {
        const auto v = json::read(text);
        ActivationRequest r;
        const auto* product = v["product"].string();
        const auto* key = v["key"].string();
        const auto* machine = v["machine"].string();
        if (!product || !key || !machine || machine->empty()) return std::nullopt;
        r.product = *product;
        r.key = *key;
        r.machine = *machine;
        if (const auto* version = v["version"].string()) r.version = *version;
        return r;
    } catch (...) {
        return std::nullopt;
    }
}

std::string activate(const ActivationRequest& request, License base, const SecretKey& secret) {
    if (request.machine.empty()) throw std::invalid_argument("a machine identifier is required for activation");
    base.product = request.product;
    base.machine = request.machine;
    if (base.id.empty()) base.id = request.key;
    if (base.issued == 0) base.issued = systemNow();
    return issue(base, secret);
}

} // namespace cell::licensing
