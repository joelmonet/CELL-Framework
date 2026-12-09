// Original Cell Framework implementation; see LICENSE.
// Ed25519 signatures (RFC 8032), written from the RFC's definitions.
//
// Field elements mod p = 2^255 - 19 use sixteen signed 64-bit limbs of 16
// bits; 2^256 = 38 (mod p) folds products back into range. Points use
// extended twisted-Edwards coordinates (X:Y:Z:T), x = X/Z, y = Y/Z, xy = T/Z.
// Scalar multiplication walks all 256 bits with constant-time swaps, so the
// secret scalar does not steer branches or memory access when signing.
// The curve constants (d, sqrt(-1), the base point) are computed from their
// definitions at first use.
#include "crypto.hpp"
#include <cstring>

namespace cell::licensing::detail {
namespace {
struct Fe { std::int64_t v[16]{}; };

Fe small(std::int64_t x) { Fe f; f.v[0] = x; return f; }

void carry(Fe& a) noexcept {
    for (int i = 0; i < 16; ++i) {
        const std::int64_t c = a.v[i] >> 16;  // arithmetic: floors negatives
        a.v[i] -= c * 65536;
        if (i < 15) a.v[i + 1] += c;
        else a.v[0] += 38 * c;
    }
}
Fe add(const Fe& a, const Fe& b) noexcept { Fe r; for (int i = 0; i < 16; ++i) r.v[i] = a.v[i] + b.v[i]; return r; }
Fe sub(const Fe& a, const Fe& b) noexcept { Fe r; for (int i = 0; i < 16; ++i) r.v[i] = a.v[i] - b.v[i]; return r; }
Fe mul(const Fe& a, const Fe& b) noexcept {
    std::int64_t t[31]{};
    for (int i = 0; i < 16; ++i)
        for (int j = 0; j < 16; ++j) t[i + j] += a.v[i] * b.v[j];
    for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
    Fe r;
    for (int i = 0; i < 16; ++i) r.v[i] = t[i];
    carry(r);
    carry(r);
    return r;
}
Fe square(const Fe& a) noexcept { return mul(a, a); }

// Constant-time: swaps when bit is 1.
void swap(Fe& a, Fe& b, std::int64_t bit) noexcept {
    const std::int64_t mask = -bit;
    for (int i = 0; i < 16; ++i) {
        const std::int64_t t = mask & (a.v[i] ^ b.v[i]);
        a.v[i] ^= t;
        b.v[i] ^= t;
    }
}

// Canonical little-endian bytes (fully reduced below p).
std::array<std::uint8_t, 32> pack(const Fe& in) noexcept {
    Fe t = in;
    carry(t); carry(t); carry(t);
    for (int round = 0; round < 2; ++round) {
        Fe m;
        m.v[0] = t.v[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m.v[i] = t.v[i] - 0xffff - ((m.v[i - 1] >> 16) & 1);
            m.v[i - 1] &= 0xffff;
        }
        m.v[15] = t.v[15] - 0x7fff - ((m.v[14] >> 16) & 1);
        m.v[14] &= 0xffff;
        const std::int64_t negative = (m.v[15] >> 16) & 1;  // t < p: keep t
        swap(t, m, 1 - negative);
    }
    std::array<std::uint8_t, 32> out{};
    for (int i = 0; i < 16; ++i) {
        out[std::size_t(2 * i)] = std::uint8_t(t.v[i] & 0xff);
        out[std::size_t(2 * i + 1)] = std::uint8_t((t.v[i] >> 8) & 0xff);
    }
    return out;
}
Fe unpack(const std::uint8_t* in) noexcept {
    Fe r;
    for (int i = 0; i < 16; ++i) r.v[i] = std::int64_t(in[2 * i]) | (std::int64_t(in[2 * i + 1]) << 8);
    r.v[15] &= 0x7fff;
    return r;
}
bool equal(const Fe& a, const Fe& b) noexcept { return pack(a) == pack(b); }
int parity(const Fe& a) noexcept { return pack(a)[0] & 1; }

// a^(p-2) = 1/a: p-2 = 2^255 - 21 has every bit set below 255 except bits 2 and 4.
Fe invert(const Fe& a) noexcept {
    Fe c = a;
    for (int i = 253; i >= 0; --i) {
        c = square(c);
        if (i != 2 && i != 4) c = mul(c, a);
    }
    return c;
}
// a^((p-5)/8): (p-5)/8 = 2^252 - 3 has every bit set below 252 except bit 1.
Fe powP58(const Fe& a) noexcept {
    Fe c = a;
    for (int i = 250; i >= 0; --i) {
        c = square(c);
        if (i != 1) c = mul(c, a);
    }
    return c;
}

struct Point { Fe X, Y, Z, T; };

struct Curve {
    Fe d, d2, sqrtMinusOne;
    Point base;
    Curve();
};
const Curve& curve() { static const Curve c; return c; }

Point add(const Point& p, const Point& q) noexcept {
    const auto& c = curve();
    const Fe a = mul(sub(p.Y, p.X), sub(q.Y, q.X));
    const Fe b = mul(add(p.Y, p.X), add(q.Y, q.X));
    const Fe cc = mul(mul(p.T, q.T), c.d2);
    const Fe dd = mul(add(p.Z, p.Z), q.Z);
    const Fe e = sub(b, a), f = sub(dd, cc), g = add(dd, cc), h = add(b, a);
    return {mul(e, f), mul(g, h), mul(f, g), mul(e, h)};
}
void swap(Point& p, Point& q, std::int64_t bit) noexcept {
    swap(p.X, q.X, bit); swap(p.Y, q.Y, bit); swap(p.Z, q.Z, bit); swap(p.T, q.T, bit);
}
Point neutral() { return {small(0), small(1), small(1), small(0)}; }

// [s]P for a 32-byte little-endian scalar, over all 256 bits.
Point multiply(const Point& point, const std::uint8_t* s) noexcept {
    Point r = neutral(), q = point;
    for (int i = 255; i >= 0; --i) {
        const std::int64_t bit = (s[i / 8] >> (i % 8)) & 1;
        swap(r, q, bit);
        q = add(q, r);
        r = add(r, r);
        swap(r, q, bit);
    }
    return r;
}

std::array<std::uint8_t, 32> encode(const Point& p) noexcept {
    const Fe zi = invert(p.Z);
    const Fe x = mul(p.X, zi), y = mul(p.Y, zi);
    auto out = pack(y);
    out[31] ^= std::uint8_t(parity(x) << 7);
    return out;
}

// RFC 8032 5.1.3: x from y and the sign bit. False for invalid encodings.
// Takes the constants, so building the curve can decode its base point.
bool decodeWith(const Fe& d, const Fe& sqrtMinusOne, Point& p, const std::uint8_t* in) noexcept {
    std::array<std::uint8_t, 32> y_bytes;
    std::memcpy(y_bytes.data(), in, 32);
    const int sign = y_bytes[31] >> 7;
    y_bytes[31] &= 0x7f;
    const Fe y = unpack(y_bytes.data());
    if (pack(y) != y_bytes) return false;  // y must be below p
    const Fe one = small(1);
    const Fe y2 = square(y);
    const Fe u = sub(y2, one), v = add(mul(d, y2), one);
    const Fe v3 = mul(square(v), v);
    Fe x = mul(mul(u, v3), powP58(mul(u, mul(square(v3), v))));
    const Fe vx2 = mul(v, square(x));
    if (!equal(vx2, u)) {
        if (!equal(vx2, sub(small(0), u))) return false;
        x = mul(x, sqrtMinusOne);
    }
    const bool zero = equal(x, small(0));
    if (zero && sign) return false;
    if (parity(x) != sign) x = sub(small(0), x);
    p = {x, y, one, mul(x, y)};
    return true;
}
bool decode(Point& p, const std::uint8_t* in) noexcept { return decodeWith(curve().d, curve().sqrtMinusOne, p, in); }

Curve::Curve() {
    // d = -121665 / 121666
    d = mul(sub(small(0), small(121665)), invert(small(121666)));
    d2 = add(d, d);
    // sqrt(-1) = 2^((p-1)/4); (p-1)/4 = 2^253 - 5 has every bit set below 253 except bit 2.
    const Fe two = small(2);
    sqrtMinusOne = two;
    for (int i = 251; i >= 0; --i) {
        sqrtMinusOne = square(sqrtMinusOne);
        if (i != 2) sqrtMinusOne = mul(sqrtMinusOne, two);
    }
    // The base point: y = 4/5, x even.
    const Fe y = mul(small(4), invert(small(5)));
    auto bytes = pack(y);
    decodeWith(d, sqrtMinusOne, base, bytes.data());
}

// Group order L = 2^252 + 27742317777372353535851937790883648493.
constexpr std::uint8_t order[32]{0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
                                 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10};

// x mod L for a 64-byte little-endian x, bit by bit (constant time).
std::array<std::uint8_t, 32> reduce(const std::uint8_t* x) noexcept {
    std::uint32_t r[9]{}, l[9]{};
    for (int i = 0; i < 8; ++i)
        l[i] = std::uint32_t(order[4 * i]) | std::uint32_t(order[4 * i + 1]) << 8 | std::uint32_t(order[4 * i + 2]) << 16 | std::uint32_t(order[4 * i + 3]) << 24;
    for (int bit = 511; bit >= 0; --bit) {
        // r = 2r + bit  (r < L < 2^253, so 2r + 1 fits in 9 words)
        for (int i = 8; i > 0; --i) r[i] = (r[i] << 1) | (r[i - 1] >> 31);
        r[0] = (r[0] << 1) | ((x[bit / 8] >> (bit % 8)) & 1);
        // r -= L when r >= L
        std::uint32_t diff[9];
        std::uint64_t borrow = 0;
        for (int i = 0; i < 9; ++i) {
            const std::uint64_t t = std::uint64_t(r[i]) - l[i] - borrow;
            diff[i] = std::uint32_t(t);
            borrow = (t >> 63) & 1;
        }
        const std::uint32_t keep = std::uint32_t(0) - std::uint32_t(borrow);  // all ones when r < L
        for (int i = 0; i < 9; ++i) r[i] = (r[i] & keep) | (diff[i] & ~keep);
    }
    std::array<std::uint8_t, 32> out{};
    for (int i = 0; i < 32; ++i) out[std::size_t(i)] = std::uint8_t(r[i / 4] >> (8 * (i % 4)));
    return out;
}
std::array<std::uint8_t, 32> reduce(const std::array<std::uint8_t, 64>& x) noexcept { return reduce(x.data()); }

bool belowOrder(const std::uint8_t* s) noexcept {
    for (int i = 31; i >= 0; --i) {
        if (s[i] < order[i]) return true;
        if (s[i] > order[i]) return false;
    }
    return false;
}

struct Expanded { std::array<std::uint8_t, 32> scalar, prefix; };
Expanded expand(const std::array<std::uint8_t, 32>& seed) noexcept {
    const auto h = sha512(seed);
    Expanded e;
    std::memcpy(e.scalar.data(), h.data(), 32);
    std::memcpy(e.prefix.data(), h.data() + 32, 32);
    e.scalar[0] &= 248;
    e.scalar[31] &= 127;
    e.scalar[31] |= 64;
    return e;
}
} // namespace

std::array<std::uint8_t, 32> ed25519PublicKey(const std::array<std::uint8_t, 32>& seed) noexcept {
    const auto e = expand(seed);
    return encode(multiply(curve().base, e.scalar.data()));
}

std::array<std::uint8_t, 64> ed25519Sign(const std::array<std::uint8_t, 32>& seed, std::span<const std::uint8_t> message) noexcept {
    const auto e = expand(seed);
    const auto A = encode(multiply(curve().base, e.scalar.data()));
    Sha512 h;
    h.update(e.prefix.data(), 32);
    h.update(message.data(), message.size());
    const auto r = reduce(h.finish());
    const auto R = encode(multiply(curve().base, r.data()));
    h.update(R.data(), 32);
    h.update(A.data(), 32);
    h.update(message.data(), message.size());
    const auto k = reduce(h.finish());
    // S = (r + k * a) mod L, with a 512-bit intermediate.
    std::uint64_t wide[64]{};
    for (int i = 0; i < 32; ++i)
        for (int j = 0; j < 32; ++j) wide[i + j] += std::uint64_t(k[std::size_t(i)]) * e.scalar[std::size_t(j)];
    for (int i = 0; i < 32; ++i) wide[i] += r[std::size_t(i)];
    std::uint8_t bytes[64];
    std::uint64_t c = 0;
    for (int i = 0; i < 64; ++i) {
        c += wide[i];
        bytes[i] = std::uint8_t(c & 0xff);
        c >>= 8;
    }
    const auto S = reduce(bytes);
    std::array<std::uint8_t, 64> signature{};
    std::memcpy(signature.data(), R.data(), 32);
    std::memcpy(signature.data() + 32, S.data(), 32);
    return signature;
}

bool ed25519Verify(const std::array<std::uint8_t, 32>& publicKey, std::span<const std::uint8_t> message, const std::array<std::uint8_t, 64>& signature) noexcept {
    Point A;
    if (!decode(A, publicKey.data())) return false;
    if (!belowOrder(signature.data() + 32)) return false;
    Sha512 h;
    h.update(signature.data(), 32);
    h.update(publicKey.data(), 32);
    h.update(message.data(), message.size());
    const auto k = reduce(h.finish());
    // R' = [S]B - [k]A must encode to R.
    const Point negA{sub(small(0), A.X), A.Y, A.Z, sub(small(0), A.T)};
    const Point check = add(multiply(curve().base, signature.data() + 32), multiply(negA, k.data()));
    const auto encoded = encode(check);
    return std::memcmp(encoded.data(), signature.data(), 32) == 0;
}
} // namespace cell::licensing::detail
