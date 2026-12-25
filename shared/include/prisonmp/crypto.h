#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace prisonmp {

using Sha256Digest = std::array<uint8_t, 32>;

bool Sha256(const uint8_t* data, size_t size, Sha256Digest& digest) noexcept;

// Incremental SHA-256 for data that does not fit in memory at once.
class Sha256Stream {
public:
    Sha256Stream() noexcept;
    void Update(const uint8_t* data, size_t size) noexcept;
    Sha256Digest Final() noexcept;

private:
    uint32_t state_[8];
    uint8_t buffer_[64];
    size_t buffered_ = 0;
    uint64_t total_ = 0;
};
// HMAC-SHA256 (RFC 2104).
Sha256Digest HmacSha256(const uint8_t* key, size_t keySize, const uint8_t* data, size_t size) noexcept;
std::string Sha256Hex(const uint8_t* data, size_t size);
std::string DigestHex(const Sha256Digest& digest);
// Fills out from the operating system's CSPRNG; false on failure.
bool SecureRandomBytes(void* out, size_t size) noexcept;

} // namespace prisonmp
