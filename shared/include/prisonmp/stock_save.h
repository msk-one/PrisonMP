#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace prisonmp {

struct StockSaveChunkView {
    uint32_t index;
    const uint8_t* data;
    size_t size;
};

// Decodes a stock SetNumSaveDataChunks (RPC 1) payload: two sequential stock
// custom integers and nothing else. Rejects malformed tags, truncation, and
// trailing bytes without modifying the outputs.
bool DecodeStockChunkCount(const std::vector<uint8_t>& payload, uint32_t& chunks, uint32_t& uncompressedSize);

// Decodes a stock SaveDataChunk (RPC 3) payload: one length-prefixed byte
// block. The stock wire format carries no chunk index; on success the view
// references bytes inside `payload` and the caller assigns the arrival index.
bool DecodeStockChunk(const std::vector<uint8_t>& payload, StockSaveChunkView& out);

// Production encoders mirroring the recovered stock formats: the
// connector's simulated host and the game proxy use these to produce exact
// stock frames without duplicating the encoding rules.
std::vector<uint8_t> EncodeStockChunkCount(int32_t chunks, int32_t uncompressedSize);
std::vector<uint8_t> EncodeStockChunk(const std::vector<uint8_t>& block);

// Single tagged stock integer (RPC<int> parameter stream, e.g. the RPC 96
// GameSpeedChange payload: speed 0 is the single byte 0x00).
std::vector<uint8_t> EncodeStockIntPayload(int32_t value);

} // namespace prisonmp
