#include "prisonmp/crypto.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <sys/random.h>

#include <cerrno>
#endif

#include <cstring>

namespace prisonmp {

namespace {

// FIPS 180-4 SHA-256, portable so every platform hashes the same way.
constexpr uint32_t kRound[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

constexpr uint32_t Rotr(uint32_t value, uint32_t bits) {
    return (value >> bits) | (value << (32 - bits));
}

void Compress(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) | (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) | static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t s1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
        const uint32_t choose = (e & f) ^ (~e & g);
        const uint32_t t1 = h + s1 + choose + kRound[i] + w[i];
        const uint32_t s0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
        const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + majority;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

} // namespace

Sha256Stream::Sha256Stream() noexcept
    : state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19},
      buffer_{} {}

void Sha256Stream::Update(const uint8_t* data, size_t size) noexcept {
    total_ += size;
    if (buffered_ != 0) {
        const size_t take = size < 64 - buffered_ ? size : 64 - buffered_;
        std::memcpy(buffer_ + buffered_, data, take);
        buffered_ += take;
        data += take;
        size -= take;
        if (buffered_ < 64) {
            return;
        }
        Compress(state_, buffer_);
        buffered_ = 0;
    }
    for (; size >= 64; data += 64, size -= 64) {
        Compress(state_, data);
    }
    if (size != 0) {
        std::memcpy(buffer_, data, size);
        buffered_ = size;
    }
}

Sha256Digest Sha256Stream::Final() noexcept {
    uint8_t tail[128] = {};
    std::memcpy(tail, buffer_, buffered_);
    tail[buffered_] = 0x80;
    const size_t tailSize = buffered_ < 56 ? 64 : 128;
    const uint64_t bits = total_ * 8;
    for (int i = 0; i < 8; ++i) {
        tail[tailSize - 1 - i] = static_cast<uint8_t>(bits >> (8 * i));
    }
    Compress(state_, tail);
    if (tailSize == 128) {
        Compress(state_, tail + 64);
    }
    Sha256Digest digest{};
    for (int i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<uint8_t>(state_[i] >> 24);
        digest[i * 4 + 1] = static_cast<uint8_t>(state_[i] >> 16);
        digest[i * 4 + 2] = static_cast<uint8_t>(state_[i] >> 8);
        digest[i * 4 + 3] = static_cast<uint8_t>(state_[i]);
    }
    return digest;
}

bool Sha256(const uint8_t* data, size_t size, Sha256Digest& digest) noexcept {
    if (!data && size != 0) {
        return false;
    }
    Sha256Stream stream;
    if (size != 0) {
        stream.Update(data, size);
    }
    digest = stream.Final();
    return true;
}

Sha256Digest HmacSha256(const uint8_t* key, size_t keySize, const uint8_t* data, size_t size) noexcept {
    uint8_t block[64] = {};
    if (keySize > sizeof(block)) {
        Sha256Digest hashed{};
        Sha256(key, keySize, hashed);
        std::memcpy(block, hashed.data(), hashed.size());
    } else if (keySize != 0) {
        std::memcpy(block, key, keySize);
    }
    uint8_t inner[64];
    uint8_t outer[64];
    for (size_t i = 0; i < sizeof(block); ++i) {
        inner[i] = static_cast<uint8_t>(block[i] ^ 0x36);
        outer[i] = static_cast<uint8_t>(block[i] ^ 0x5c);
    }
    Sha256Stream first;
    first.Update(inner, sizeof(inner));
    if (size != 0) {
        first.Update(data, size);
    }
    const Sha256Digest message = first.Final();
    Sha256Stream second;
    second.Update(outer, sizeof(outer));
    second.Update(message.data(), message.size());
    return second.Final();
}

bool SecureRandomBytes(void* out, size_t size) noexcept {
#ifdef _WIN32
    return BCRYPT_SUCCESS(BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), static_cast<ULONG>(size),
                                          BCRYPT_USE_SYSTEM_PREFERRED_RNG));
#else
    auto* bytes = static_cast<uint8_t*>(out);
    size_t filled = 0;
    while (filled < size) {
        const ssize_t got = getrandom(bytes + filled, size - filled, 0);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            return false;
        }
        filled += static_cast<size_t>(got);
    }
    return true;
#endif
}

std::string Sha256Hex(const uint8_t* data, size_t size) {
    Sha256Digest digest{};
    if (!Sha256(data, size, digest)) {
        return {};
    }
    return DigestHex(digest);
}

std::string DigestHex(const Sha256Digest& digest) {
    static constexpr char kHexDigits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(digest.size() * 2);
    for (uint8_t byte : digest) {
        hex.push_back(kHexDigits[byte >> 4]);
        hex.push_back(kHexDigits[byte & 0x0F]);
    }
    return hex;
}

} // namespace prisonmp
