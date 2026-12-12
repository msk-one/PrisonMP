#pragma once

// Synthetic stock-format fixture builders for the decoder tests.
// These encode the stock custom-integer and length-prefixed block formats
// recovered from the pinned executable disassembly; no game save data is
// copied. Stock wire facts under test:
//   - integers: 0/1 as one bare byte; else header (N+1) positive / (N+9)
//     negative followed by N little-endian magnitude bytes;
//   - byte blocks: empty as one 0x00 byte, size 1 as a bare 0x11 tag, else
//     header (N+0x11) followed by the N-byte little-endian length.

#include <cstdint>
#include <vector>

namespace prisonmp::test {

inline void AppendStockInt(std::vector<uint8_t>& out, int32_t value) {
    if (value == 0 || value == 1) {
        out.push_back(static_cast<uint8_t>(value));
        return;
    }
    const bool negative = value < 0;
    uint32_t magnitude = negative ? (0u - static_cast<uint32_t>(value)) : static_cast<uint32_t>(value);
    uint32_t count = 0;
    for (uint32_t rest = magnitude; rest != 0; rest >>= 8) {
        ++count;
    }
    out.push_back(static_cast<uint8_t>((negative ? 9u : 1u) + count));
    for (uint32_t i = 0; i < count; ++i) {
        out.push_back(static_cast<uint8_t>(magnitude & 0xffu));
        magnitude >>= 8;
    }
}

inline std::vector<uint8_t> StockChunkCountPayload(int32_t chunks, int32_t second) {
    std::vector<uint8_t> payload;
    AppendStockInt(payload, chunks);
    AppendStockInt(payload, second);
    return payload;
}

inline void AppendStockBlock(std::vector<uint8_t>& out, const std::vector<uint8_t>& block) {
    if (block.empty()) {
        out.push_back(0x00);
        return;
    }
    if (block.size() == 1) {
        out.push_back(0x11);
        out.push_back(block[0]);
        return;
    }
    uint64_t length = block.size();
    uint32_t count = 0;
    for (uint64_t rest = length; rest != 0; rest >>= 8) {
        ++count;
    }
    out.push_back(static_cast<uint8_t>(0x11u + count));
    for (uint32_t i = 0; i < count; ++i) {
        out.push_back(static_cast<uint8_t>(length & 0xffu));
        length >>= 8;
    }
    out.insert(out.end(), block.begin(), block.end());
}

inline std::vector<uint8_t> StockChunkPayload(const std::vector<uint8_t>& block) {
    std::vector<uint8_t> payload;
    AppendStockBlock(payload, block);
    return payload;
}

inline std::vector<uint8_t> PatternBlock(size_t size, uint8_t seed) {
    std::vector<uint8_t> block(size);
    uint8_t value = seed;
    for (auto& byte : block) {
        byte = value;
        value = static_cast<uint8_t>(value * 31u + 17u);
    }
    return block;
}

} // namespace prisonmp::test
