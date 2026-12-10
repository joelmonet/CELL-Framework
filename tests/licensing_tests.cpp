// Original Cell Framework implementation; see LICENSE.
// cell/licensing.hpp: SHA-512 and Ed25519 against independent references
// (Python's hashlib, RFC 8032 test 1, and signatures made by OpenSSL 3.0),
// then license issue/verify with every failure status, the license store
// with clock-rollback detection, machine binding and activation.
#include <cell/licensing.hpp>
#include <cell/uuid.hpp>
#include "crypto.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace L = cell::licensing;
namespace D = cell::licensing::detail;
namespace {
void need(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
std::vector<std::uint8_t> hex(std::string_view s) {
    std::vector<std::uint8_t> v(s.size() / 2);
    need(L::fromHex(s, v), "hex");
    return v;
}
template <std::size_t N> std::array<std::uint8_t, N> fixed(std::string_view s) {
    std::array<std::uint8_t, N> a{};
    need(L::fromHex(s, a), "hex");
    return a;
}
struct Vector { const char *seed, *pub, *message, *signature; };
// Made with OpenSSL 3.0.13 (genpkey ed25519; pkeyutl -sign -rawin).
const Vector openssl[]{
        {"9fa4d811fa3d7722d298708ea2d4e1b588010d90b377a58a6f48711a2af58a46", "95b37a6dd99f2dac0a8ef3c1a68d5f00f2324374a407939f4124b5ec2ff605a8", "9f", "3d42a3d7a84ee2add466d561c4e018fc5f4ae1eabfd1be394f10f25c19b2ca68ceb5a282efdf1dffda90646b88ff0a9dbf5c67bb274a1cea74d6ee3772931402"},
        {"ecde578c5eef56301a3dd49eee3991ef1b452b86eec34876602dac9cefe919ff", "0fa0ac3b07d712c8b15684de3222e4074dfb6908c51c52eb3e5cccafbf146bfd", "6ef2fa173557839c5ceb255746ecb38b174faf514e2dcc14a026b8b04fff7b29b80c14fc9988ec67083cbd9858d34074a66b250efaeaa308cd7e55d63521fbbb", "9298a0ca8f61fbfd21085fb9b3fe9f7e4fa1e8c2b1a3a80c827fac38e1dde4040a4e79ae142273c07e01faf99f68cc1af5273ff9a1b8f6a354be03f211162100"},
        {"0454933119f1af655a5fc864ad7dfa28812d40a6e8625bd60acd2c75e5038e8d", "0b37b22d899dc7d86c9840af3cabe6a414081798aef9a326d78366c638900521", "59006d784ce3ef9eeb6d527776193127a728125fde62dee178268d411c47d129c049ac3c087be50858ecc05e50f00fb005ac7478d9f2271ec9ab534a74ac3dbafe290833b606933ba8149e66e9f9b45dae4f2f775c4811bbfeb77729c63d2cac35f00ba59b6eb9f94501760f73c7ae692b0b088cd5fdd6849059f018b7123ce6cd", "b6e7518a0d207982d3ffcad7784f922ad1e1f327a39fa770b9ce3edf108b60e0cbdec6c8848a43e68fb658f1426fc3d62de5937832f33a9ecf65a75e88f92401"},
        {"43855c657345f1b24ac52472687dae29d82894c74c950f9094c497844cf8e91a", "e828c5a259b4097c808695f5ddefa12d205eec7609e9e35c652e03fe9e44b4b0", "dc97f0e7a9a59ea2960937066bc5b969cfdfd2d36eeae56003ffd0c12ae456254dc7306cd5f813fe5e37646b304523785d4900aaa21fc42bc2751312af6109e568e22632a504bfd47ef551997522773c13eb5df09e07032fcf6d154421c0a75f55c636264b84e5f9e4b38e17481c1ba4665f4d5ee87a8c9471f7de3df7912343048b03bb62223c7baab40e0203c5366b3b81b79c3cca4e0ecd803d09b162e258c6058e4c70731aa71fece75e918746b695ef98f363fc604dd82a97eeae13a5720ebc36879e6319ec834cd18d5fd468237459107e0090903591740a0fbd161d57e2245ff75743d0467bc824bd1f4340d406a040632aa0ca3eb34397e0e070eae5d62d9823900de6bd5a8f1f02740bb1d29c7eacdfa60a0696691e69b8879c719c933889f2b21cb410b8af97170a11b7754da686e48ab8d611f4a4aed7451e67c14e42744c4c00e0c25284a8e67f776127a737f14350f29c347516265afe14a36c709f84a6652c3223ea7d2baf8072ef9258e904256f44907e8089f3e6378e3da92b6b8dc840d5504b9d1b32426c5bd8e384437ca1b5a416f4d01db0c51c56181adea148d8c1952d0cc6f88b622ca255b9c4421968db54e1184f104ab75669ffde6810104d112e0af118cabce5f581681a766a12396b06f0908a4aa61bae8252ee5cf21377611a2bc43e1d9d891815a7fca98a616f1d454e8d74f9d26d0a35e183fbeb2261a8a22eeb3153e1cfb68712234e0ddbf0a4774e718deacc92a28041482abea041747867c2b59a1922983375b1f3bac41a71ff3b223f2aa416b872419e76dbad29cdb27b1a4c94e240a05bb20d8ab88e1f34c3065693977ba3d77ddfdf85eb9a489a550ee04922866b4b6a5ef9c5204aa731c1f3ba08007cf1284ff6da6aa9486bd2d697ac7657eabb868153b6b09dcacb0328937ea60089ca7bc577d65f0b3a89007af81ebc332bf92bda813caad466a61a626aa5dd3aa546eb0234a83c9411beee805f6f954e39bc185f8e988dc1ce71c8afba0fe44287d700256c0e760330c4301b2c75e370e6cd787a4a851306c4cbb2c49c9f77d59e9d9ab7e8d9d99e3405a6e271fd8033f710b2573319885ee3162c386500086d0e4c30badf63642ac5f41de462b030372167e6732568f506467486c433b1b0dcd6ae44c317de3bea6ccbd06ad2a8e6a88fe1d3b6bc71bb3033539540b7aeddc40b31d288f8d7295da218b59b6e5cd024a0492e018b26b46cf21abe01b38c77f5d4d5e553b9ece2147c265e01fc0eb99a5ec1e27a43cd9273e2eb549bf889692b646d8f70fad2043a7a4b1bd18312c6897b3815aaa798501814ba53682c5259dbc4c70a4fa1adc71fed84e315c3a4deeaaea2150a7c83e17837714d266c479d739212f8ac843ee14ad417974d12ee", "e66a55357ddbba7fdc43bcfe953eb1d081024cb5a7e461bddd3d9fc60cbc3be6b1bb170e7e8ba809897501ba93f4d7e01a03acb01aa22bb039c73c35fd3fcb05"},
};
} // namespace

int main() {
    try {
        // SHA-512 (digests from Python's hashlib).
        const std::string million(1000000, 'a');
        need(L::toHex(D::sha512({})) == "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e", "sha512('')");
        need(L::toHex(D::sha512(std::span(reinterpret_cast<const std::uint8_t*>("abc"), 3))) ==
                 "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", "sha512('abc')");
        need(L::toHex(D::sha512(std::span(reinterpret_cast<const std::uint8_t*>(million.data()), million.size()))) ==
                 "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973ebde0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b", "sha512(a x 10^6)");
        // RFC 8032 section 7.1, test 1 (empty message).
        {
            const auto seed = fixed<32>("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
            need(L::toHex(D::ed25519PublicKey(seed)) == "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "RFC 8032 test 1 public key");
            need(L::toHex(D::ed25519Sign(seed, {})) ==
                     "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
                 "RFC 8032 test 1 signature");
        }
        for (const auto& v : openssl) {
            const auto seed = fixed<32>(v.seed);
            const auto message = hex(v.message);
            need(L::toHex(D::ed25519PublicKey(seed)) == v.pub, "OpenSSL public key");
            const auto signature = D::ed25519Sign(seed, message);
            need(L::toHex(signature) == v.signature, "OpenSSL signature for a " + std::to_string(message.size()) + "-byte message");
            need(D::ed25519Verify(fixed<32>(v.pub), message, signature), "verify");
            auto bent = signature;
            bent[40] ^= 4;
            need(!D::ed25519Verify(fixed<32>(v.pub), message, bent), "a changed signature fails");
        }
        std::cout << "PASS crypto: SHA-512 (3 digests), RFC 8032 test 1, " << std::size(openssl) << " OpenSSL signatures byte for byte\n";

        // Issue and verify.
        const auto secret = L::generateSecretKey();
        const auto key = L::publicKeyOf(secret);
        L::License license;
        license.id = "ORDER-1001";
        license.product = "com.example.synth";
        license.licensee = "Ada Lovelace";
        license.email = "ada@example.com";
        license.edition = "pro";
        license.features = {"surround", "presets"};
        license.issued = 1'800'000'000;
        const auto token = L::issue(license, secret);
        L::VerifyOptions at;
        at.now = 1'800'000'100;
        auto r = L::verify(token, key, "com.example.synth", at);
        need(r.valid() && r.license.licensee == "Ada Lovelace" && r.license.allows("surround") && !r.license.allows("video"), "a fresh license verifies");
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 20; ++i) L::verify(token, key, "com.example.synth", at);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 20;

        const auto expect = [&](std::string_view t, L::Status status, const char* what, L::VerifyOptions o, std::string_view product = "com.example.synth",
                                const L::PublicKey* k = nullptr) {
            const auto got = L::verify(t, k ? *k : key, product, o).status;
            need(got == status, std::string(what) + ": got '" + L::describe(got) + "'");
        };
        std::string altered = token;
        altered[12] = altered[12] == 'A' ? 'B' : 'A';
        expect(altered, L::Status::badSignature, "an edited payload", at);
        const auto otherKey = L::publicKeyOf(L::generateSecretKey());
        expect(token, L::Status::badSignature, "another vendor's key", at, "com.example.synth", &otherKey);
        expect(token, L::Status::wrongProduct, "another product", at, "com.example.drums");
        expect("", L::Status::missing, "an empty token", at);
        expect("hello", L::Status::malformed, "text", at);
        expect("CELL1.abc", L::Status::malformed, "a truncated token", at);
        expect(token + ".x", L::Status::malformed, "an extra part", at);
        L::VerifyOptions early = at;
        early.now = 1'800'000'000 - 3 * 86400;
        expect(token, L::Status::notYetValid, "before issue (beyond a day of skew)", early);
        auto timed = license;
        timed.expires = 1'800'086'400;
        const auto trial = L::issue(timed, secret);
        expect(trial, L::Status::valid, "a trial before it ends", at);
        L::VerifyOptions late = at;
        late.now = 1'800'086'400;
        expect(trial, L::Status::expired, "a trial at its end", late);
        L::VerifyOptions rolled = at;
        rolled.lastSeen = at.now + 5 * 86400;
        expect(token, L::Status::clockMovedBack, "a clock set back five days", rolled);
        std::cout << "PASS licenses: valid, edited, wrong key, wrong product, malformed, not yet valid, expired, clock set back; verify "
                  << ms << " ms\n";

        // Machine binding and activation.
        const auto here = L::machineId("com.example.synth");
        need(here.size() == 19 && here[4] == '-' && here == L::machineId("com.example.synth"), "machine id format and stability: " + here);
        need(here != L::machineId("com.example.drums"), "machine ids differ per product");
        L::ActivationRequest request{"com.example.synth", "ORDER-1001", here, "1.2.0"};
        const auto parsed = L::ActivationRequest::parse(request.json());
        need(parsed && parsed->key == "ORDER-1001" && parsed->machine == here, "activation request round trip");
        L::License base;
        base.licensee = "Ada Lovelace";
        base.edition = "pro";
        // issued 0: activate() stamps the real time, so the store test below
        // (which uses the real clock) sees a license that is already valid.
        const auto bound = L::activate(*parsed, base, secret);
        L::VerifyOptions onThis;
        onThis.machine = here;
        expect(bound, L::Status::valid, "a machine-bound license on its machine", onThis);
        L::VerifyOptions onOther = onThis;
        onOther.machine = "AAAA-BBBB-CCCC-DDDD";
        expect(bound, L::Status::wrongMachine, "a machine-bound license elsewhere", onOther);
        expect(bound, L::Status::wrongMachine, "a machine-bound license without a machine identifier", L::VerifyOptions{});
        auto missingMachine = request;
        missingMachine.machine.clear();
        need(!L::ActivationRequest::parse(missingMachine.json()), "an activation request requires a machine identifier");
        bool refused = false;
        try {
            (void)L::activate(missingMachine, base, secret);
        } catch (const std::invalid_argument&) {
            refused = true;
        }
        need(refused, "activation refuses to issue an unbound token");
        std::cout << "PASS activation: machine id " << here << ", request JSON, bound token valid here and refused elsewhere\n";

        // The store.
        const auto folder = std::filesystem::temp_directory_path() / ("cell-license-" + cell::Uuid{}.toString().toStdString());
        L::Store store("Example Audio", "com.example.synth", folder);
        need(store.check(key).status == L::Status::missing, "no file yet");
        need(store.save(bound), "save");
        need(store.token() == bound, "the token is read back");
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        need(store.check(key, now).valid(), "the saved license checks");
        need(store.check(key, now - 3 * 86400).status == L::Status::clockMovedBack, "the store notices a clock set back");
        need(store.check(key, now + 60).valid(), "and recovers when the clock is right");
        need(store.remove() && !store.token(), "remove");
        std::filesystem::remove_all(folder);
        std::cout << "PASS store: " << store.file().filename().string() << " saved atomically, checked, clock rollback noticed, removed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
