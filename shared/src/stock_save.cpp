#include "prisonmp/stock_save.h"

namespace prisonmp {
namespace {

// Stock custom integer: 0 and 1 are a bare byte; tags 2..9 mark a positive
// value with (tag - 1) little-endian magnitude bytes; tags 10..17 mark a
// negative value with (tag - 9) magnitude bytes, decoded negated. Tags 18..25
// belong to the string/block length family and are never valid integers, and
// stock integers never need more than four magnitude bytes.
bool ReadStockInt(const uint8_t* data, size_t size, size_t& offset, int32_t& value) {
    if (offset >= size) {
        return false;
    }
    const uint8_t tag = data[offset++];
    if (tag < 0x02) {
        value = tag;
        return true;
    }
    if (tag >= 0x12) {
        return false;
    }
    const bool negative = tag >= 0x0A;
    const uint32_t count = negative ? static_cast<uint32_t>(tag - 0x09u) : static_cast<uint32_t>(tag - 0x01u);
    if (count > 4 || size - offset < count) {
        return false;
    }
    uint32_t magnitude = 0;
    for (uint32_t i = 0; i < count; ++i) {
        magnitude |= static_cast<uint32_t>(data[offset + i]) << (8u * i);
    }
    offset += count;
    if (!negative) {
        if (magnitude > 0x7FFFFFFFu) {
            return false;
        }
        value = static_cast<int32_t>(magnitude);
        return true;
    }
    if (magnitude > 0x80000000u) {
        return false;
    }
    value = static_cast<int32_t>(0u - magnitude);
    return true;
}

} // namespace

bool DecodeStockChunkCount(const std::vector<uint8_t>& payload, uint32_t& chunks, uint32_t& uncompressedSize) {
    size_t offset = 0;
    int32_t count = 0;
    int32_t second = 0;
    if (!ReadStockInt(payload.data(), payload.size(), offset, count) ||
        !ReadStockInt(payload.data(), payload.size(), offset, second)) {
        return false;
    }
    if (offset != payload.size() || count < 0) {
        return false;
    }
    chunks = static_cast<uint32_t>(count);
    uncompressedSize = static_cast<uint32_t>(second);
    return true;
}

bool DecodeStockChunk(const std::vector<uint8_t>& payload, StockSaveChunkView& out) {
    if (payload.empty()) {
        return false;
    }
    const uint8_t* bytes = payload.data();
    const size_t size = payload.size();
    const uint8_t tag = bytes[0];
    if (tag == 0x00) {
        if (size != 1) {
            return false;
        }
        out.index = 0;
        out.data = bytes + 1;
        out.size = 0;
        return true;
    }
    if (tag == 0x11) {
        // Stock's bare tag for a one-byte block: exactly one byte follows.
        if (size != 2) {
            return false;
        }
        out.index = 0;
        out.data = bytes + 1;
        out.size = 1;
        return true;
    }
    if (tag < 0x12 || tag > 0x19) {
        return false;
    }
    const uint32_t count = static_cast<uint32_t>(tag - 0x11u);
    if (size - 1 < count) {
        return false;
    }
    uint64_t length = 0;
    for (uint32_t i = 0; i < count; ++i) {
        length |= static_cast<uint64_t>(bytes[1 + i]) << (8u * i);
    }
    const size_t header = 1 + count;
    if (length > size - header || length != size - header) {
        return false;
    }
    out.index = 0;
    out.data = bytes + header;
    out.size = static_cast<size_t>(length);
    return true;
}

namespace {

void AppendStockInt(std::vector<uint8_t>& out, int32_t value) {
    if (value == 0 || value == 1) {
        out.push_back(static_cast<uint8_t>(value));
        return;
    }
    const bool negative = value < 0;
    uint32_t magnitude =
        negative ? (0u - static_cast<uint32_t>(value)) : static_cast<uint32_t>(value);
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

void AppendStockBlock(std::vector<uint8_t>& out, const std::vector<uint8_t>& block) {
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

} // namespace

std::vector<uint8_t> EncodeStockChunkCount(int32_t chunks, int32_t uncompressedSize) {
    std::vector<uint8_t> payload;
    AppendStockInt(payload, chunks);
    AppendStockInt(payload, uncompressedSize);
    return payload;
}

std::vector<uint8_t> EncodeStockChunk(const std::vector<uint8_t>& block) {
    std::vector<uint8_t> payload;
    AppendStockBlock(payload, block);
    return payload;
}

std::vector<uint8_t> EncodeStockIntPayload(int32_t value) {
    std::vector<uint8_t> payload;
    AppendStockInt(payload, value);
    return payload;
}

} // namespace prisonmp
