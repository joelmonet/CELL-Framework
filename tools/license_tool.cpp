// Original Cell Framework implementation; see LICENSE.
// cell-license: the vendor's side of cell/licensing.hpp.
//   cell-license keygen <secret-key-file>
//   cell-license public <secret-key-file>
//   cell-license issue <secret-key-file> --product P [--licensee N] [--email E] [--edition E]
//                [--feature F]... [--expires YYYY-MM-DD] [--machine ID] [--id ID]
//   cell-license verify <public-key-hex> --product P [--machine ID] <token>
//   cell-license machine --product P
#include <cell/licensing.hpp>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <windows.h>
#include <sddl.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace L = cell::licensing;
namespace {
int usage() {
    std::cerr << "usage:\n"
                 "  cell-license keygen <secret-key-file>\n"
                 "  cell-license public <secret-key-file>\n"
                 "  cell-license issue <secret-key-file> --product P [--licensee N] [--email E] [--edition E]\n"
                 "                     [--feature F]... [--expires YYYY-MM-DD] [--machine ID] [--id ID]\n"
                 "  cell-license verify <public-key-hex> --product P [--machine ID] <token>\n"
                 "  cell-license machine --product P\n";
    return 2;
}
bool writeNewSecret(const std::filesystem::path& path, std::string_view text) {
#if defined(_WIN32)
    // Protect the key when it is created, including in a shared directory.
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;OW)(A;;GA;;;SY)", SDDL_REVISION_1, &descriptor, nullptr))
        return false;
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
    const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, &attributes,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    LocalFree(descriptor);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool saved = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                       written == text.size();
    const bool closed = CloseHandle(file) != 0;
#else
    const auto descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (descriptor < 0) return false;
    auto* file = ::fdopen(descriptor, "wb");
    if (!file) {
        ::close(descriptor);
        return false;
    }
    const bool saved = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    const bool closed = std::fclose(file) == 0;
#endif
    return saved && closed;
}

bool readSecret(const std::string& file, L::SecretKey& key) {
    std::ifstream in(file);
    std::string hex;
    return in >> hex && L::fromHex(hex, key);
}
std::int64_t parseDate(const std::string& date) {
    std::tm tm{};
    if (std::sscanf(date.c_str(), "%d-%d-%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday) != 3) return -1;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
#if defined(_WIN32)
    return _mkgmtime(&tm);
#else
    return timegm(&tm);
#endif
}
} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty()) return usage();
    const auto option = [&](const std::string& name, std::string fallback = {}) {
        for (std::size_t i = 0; i + 1 < args.size(); ++i) if (args[i] == name) return args[i + 1];
        return fallback;
    };
    const auto& command = args[0];
    if (command == "keygen" && args.size() == 2) {
        const auto secret = L::generateSecretKey();
        if (!writeNewSecret(args[1], L::toHex(secret) + '\n')) {
            std::cerr << "cannot create a new private key at " << args[1] << '\n';
            return 1;
        }
        const auto pub = L::publicKeyOf(secret);
        std::cout << "secret key written to " << args[1] << " (keep it off the product, out of source control)\n"
                  << "public key: " << L::toHex(pub) << "\n\nIn the product:\n    constexpr cell::licensing::PublicKey vendorKey{";
        for (std::size_t i = 0; i < pub.size(); ++i) std::cout << (i ? "," : "") << "0x" << L::toHex(std::span(&pub[i], 1));
        std::cout << "};\n";
        return 0;
    }
    if (command == "public" && args.size() == 2) {
        L::SecretKey secret{};
        if (!readSecret(args[1], secret)) { std::cerr << "cannot read a secret key from " << args[1] << '\n'; return 1; }
        std::cout << L::toHex(L::publicKeyOf(secret)) << '\n';
        return 0;
    }
    if (command == "issue" && args.size() >= 2) {
        L::SecretKey secret{};
        if (!readSecret(args[1], secret)) { std::cerr << "cannot read a secret key from " << args[1] << '\n'; return 1; }
        L::License license;
        license.product = option("--product");
        if (license.product.empty()) return usage();
        license.licensee = option("--licensee");
        license.email = option("--email");
        license.edition = option("--edition");
        license.machine = option("--machine");
        license.id = option("--id");
        license.issued = std::time(nullptr);
        for (std::size_t i = 0; i + 1 < args.size(); ++i) if (args[i] == "--feature") license.features.push_back(args[i + 1]);
        if (const auto expires = option("--expires"); !expires.empty()) {
            license.expires = parseDate(expires);
            if (license.expires < 0) { std::cerr << "--expires takes YYYY-MM-DD\n"; return 1; }
        }
        std::cout << L::issue(license, secret) << '\n';
        return 0;
    }
    if (command == "verify" && args.size() >= 3) {
        L::PublicKey key{};
        if (!L::fromHex(args[1], key)) { std::cerr << "the public key is 64 hex digits\n"; return 1; }
        L::VerifyOptions options;
        options.machine = option("--machine");
        const auto result = L::verify(args.back(), key, option("--product"), options);
        std::cout << L::describe(result.status);
        if (result.status != L::Status::malformed && result.status != L::Status::badSignature && result.status != L::Status::missing)
            std::cout << ": " << result.license.licensee << " (" << result.license.product << ", " << (result.license.edition.empty() ? "-" : result.license.edition)
                      << ")";
        std::cout << '\n';
        return result.valid() ? 0 : 1;
    }
    if (command == "machine") {
        const auto product = option("--product");
        if (product.empty()) return usage();
        std::cout << L::machineId(product) << '\n';
        return 0;
    }
    return usage();
}
