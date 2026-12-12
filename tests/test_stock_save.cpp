#include "prisonmp/stock_save.h"

#include <cstdint>
#include <cstring>
#include <vector>

#include "stock_fixture.h"
#include "test_support.h"

namespace {

using prisonmp::StockSaveChunkView;
using prisonmp::test::AppendStockInt;
using prisonmp::test::PatternBlock;
using prisonmp::test::StockChunkCountPayload;
using prisonmp::test::StockChunkPayload;

bool ViewInsidePayload(const std::vector<uint8_t>& payload, const StockSaveChunkView& view) {
    if (view.size == 0) {
        return view.data >= payload.data() && view.data <= payload.data() + payload.size();
    }
    return view.data >= payload.data() && view.data + view.size <= payload.data() + payload.size();
}

} // namespace

PRISONMP_TEST(stock_count_decodes_known_small_values) {
    uint32_t chunks = 0;
    uint32_t second = 0;

    const auto zero = StockChunkCountPayload(0, 0);
    Check(zero.size() == 2 && zero[0] == 0x00 && zero[1] == 0x00);
    Check(prisonmp::DecodeStockChunkCount(zero, chunks, second));
    Check(chunks == 0 && second == 0);

    const auto ones = StockChunkCountPayload(1, 1);
    Check(ones.size() == 2 && ones[0] == 0x01 && ones[1] == 0x01);
    Check(prisonmp::DecodeStockChunkCount(ones, chunks, second));
    Check(chunks == 1 && second == 1);

    const auto pair = StockChunkCountPayload(2, 62068);
    Check(pair.size() == 5 && pair[0] == 0x02 && pair[1] == 0x02 && pair[2] == 0x03 && pair[3] == 0x74 &&
          pair[4] == 0xF2);
    Check(prisonmp::DecodeStockChunkCount(pair, chunks, second));
    Check(chunks == 2 && second == 62068);
}

PRISONMP_TEST(stock_count_matches_live_six_byte_payload) {
    // Live-observed 6-byte count payload decodes to the values the stock
    // receiver itself reported for the populated save (36 chunks).
    const std::vector<uint8_t> payload = {0x02, 0x24, 0x04, 0x2A, 0x81, 0x01};
    uint32_t chunks = 0;
    uint32_t second = 0;
    Check(prisonmp::DecodeStockChunkCount(payload, chunks, second));
    Check(chunks == 36);
    Check(second == 98602);
}

PRISONMP_TEST(stock_count_decodes_large_and_boundary_values) {
    uint32_t chunks = 0;
    uint32_t second = 0;

    const auto maxish = StockChunkCountPayload(2048, 1160346);
    Check(maxish.size() == 7);
    Check(maxish[0] == 0x03 && maxish[1] == 0x00 && maxish[2] == 0x08);
    Check(maxish[3] == 0x04 && maxish[4] == 0x9A && maxish[5] == 0xB4 && maxish[6] == 0x11);
    Check(prisonmp::DecodeStockChunkCount(maxish, chunks, second));
    Check(chunks == 2048 && second == 1160346);

    const auto intMax = StockChunkCountPayload(1, 2147483647);
    Check(prisonmp::DecodeStockChunkCount(intMax, chunks, second));
    Check(chunks == 1 && second == 2147483647u);

    const auto negative = StockChunkCountPayload(3, -5);
    Check(negative.size() == 4 && negative[0] == 0x02 && negative[1] == 0x03);
    Check(negative[2] == 0x0A && negative[3] == 0x05);
    Check(prisonmp::DecodeStockChunkCount(negative, chunks, second));
    Check(chunks == 3);
    Check(second == 0xFFFFFFFBu);
}

PRISONMP_TEST(stock_count_rejects_truncated_headers) {
    uint32_t chunks = 111;
    uint32_t second = 222;
    Check(!prisonmp::DecodeStockChunkCount({}, chunks, second));
    Check(!prisonmp::DecodeStockChunkCount({0x02}, chunks, second));
    Check(!prisonmp::DecodeStockChunkCount({0x04, 0x2A, 0x18}, chunks, second));
    Check(!prisonmp::DecodeStockChunkCount({0x01, 0x04, 0x2A, 0x18}, chunks, second));
    Check(chunks == 111 && second == 222);
}

PRISONMP_TEST(stock_count_rejects_invalid_integer_tags) {
    uint32_t chunks = 0;
    uint32_t second = 0;
    // 0x12-0x19 are string/block tags, never integer tags.
    Check(!prisonmp::DecodeStockChunkCount({0x12, 0x01, 0x00}, chunks, second));
    Check(!prisonmp::DecodeStockChunkCount({0x01, 0x19, 0x01, 0x00, 0x00}, chunks, second));
    // Tags beyond the whole custom-encoding space.
    Check(!prisonmp::DecodeStockChunkCount({0x1A, 0x01}, chunks, second));
    Check(!prisonmp::DecodeStockChunkCount({0x01, 0xFF}, chunks, second));
    // Magnitude wider than a stock 32-bit integer (N > 4).
    Check(!prisonmp::DecodeStockChunkCount({0x06, 0x01, 0x00, 0x00, 0x00, 0x00}, chunks, second));
    Check(!prisonmp::DecodeStockChunkCount({0x0E, 0x01, 0x00, 0x00, 0x00, 0x00}, chunks, second));
}

PRISONMP_TEST(stock_count_rejects_trailing_bytes) {
    uint32_t chunks = 0;
    uint32_t second = 0;
    Check(!prisonmp::DecodeStockChunkCount({0x01, 0x01, 0x00}, chunks, second));
    Check(!prisonmp::DecodeStockChunkCount({0x02, 0x24, 0x04, 0x2A, 0x18, 0x01, 0x00}, chunks, second));
}

PRISONMP_TEST(stock_count_failure_preserves_outputs) {
    uint32_t chunks = 4242;
    uint32_t second = 2424;
    const std::vector<uint8_t> bad = {0x02};
    Check(!prisonmp::DecodeStockChunkCount(bad, chunks, second));
    Check(chunks == 4242 && second == 2424);
}

PRISONMP_TEST(stock_chunk_extracts_bytes_known_exactly) {
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    const auto payload = StockChunkPayload(block);
    Check(payload.size() == 5);
    Check(payload[0] == 0x12 && payload[1] == 0x03);
    StockSaveChunkView view{999, nullptr, 999};
    Check(prisonmp::DecodeStockChunk(payload, view));
    Check(view.index == 0);
    Check(view.size == 3);
    Check(std::memcmp(view.data, block.data(), 3) == 0);
    Check(ViewInsidePayload(payload, view));
}

PRISONMP_TEST(stock_chunk_decodes_empty_and_one_byte_blocks) {
    StockSaveChunkView view{7, nullptr, 7};

    const std::vector<uint8_t> empty = {0x00};
    Check(prisonmp::DecodeStockChunk(empty, view));
    Check(view.index == 0 && view.size == 0);
    Check(ViewInsidePayload(empty, view));

    const std::vector<uint8_t> one = {0x11, 0x42};
    Check(prisonmp::DecodeStockChunk(one, view));
    Check(view.index == 0 && view.size == 1 && view.data[0] == 0x42);
    Check(ViewInsidePayload(one, view));
}

PRISONMP_TEST(stock_chunk_decodes_full_sized_stock_block) {
    const std::vector<uint8_t> block = PatternBlock(32767, 0x07);
    const auto payload = StockChunkPayload(block);
    Check(payload.size() == 32770);
    Check(payload[0] == 0x13 && payload[1] == 0xFF && payload[2] == 0x7F);
    StockSaveChunkView view{0, nullptr, 0};
    Check(prisonmp::DecodeStockChunk(payload, view));
    Check(view.index == 0 && view.size == 32767);
    Check(view.data[0] == block[0] && view.data[32766] == block[32766]);
    Check(ViewInsidePayload(payload, view));
}

PRISONMP_TEST(stock_chunk_decodes_live_final_chunk_size) {
    const std::vector<uint8_t> block = PatternBlock(13501, 0x5A);
    const auto payload = StockChunkPayload(block);
    Check(payload.size() == 13504);
    Check(payload[0] == 0x13 && payload[1] == 0xBD && payload[2] == 0x34);
    StockSaveChunkView view{0, nullptr, 0};
    Check(prisonmp::DecodeStockChunk(payload, view));
    Check(view.size == 13501);
    Check(std::memcmp(view.data, block.data(), 13501) == 0);
    Check(ViewInsidePayload(payload, view));
}

PRISONMP_TEST(stock_chunk_decodes_larger_length_prefixes) {
    StockSaveChunkView view{0, nullptr, 0};
    const std::vector<uint8_t> block256 = PatternBlock(256, 0x01);
    const auto payload256 = StockChunkPayload(block256);
    Check(payload256.size() == 259 && payload256[0] == 0x13 && payload256[1] == 0x00 &&
          payload256[2] == 0x01);
    Check(prisonmp::DecodeStockChunk(payload256, view));
    Check(view.size == 256 && view.data[255] == block256[255]);

    const std::vector<uint8_t> block70000 = PatternBlock(70000, 0x02);
    const auto payload70000 = StockChunkPayload(block70000);
    Check(payload70000.size() == 70004);
    Check(payload70000[0] == 0x14 && payload70000[1] == 0x70 && payload70000[2] == 0x11 &&
          payload70000[3] == 0x01);
    Check(prisonmp::DecodeStockChunk(payload70000, view));
    Check(view.size == 70000 && view.data[69999] == block70000[69999]);
    Check(ViewInsidePayload(payload70000, view));
}

PRISONMP_TEST(stock_chunk_rejects_truncated_headers) {
    StockSaveChunkView view{0, nullptr, 0};
    Check(!prisonmp::DecodeStockChunk({}, view));
    Check(!prisonmp::DecodeStockChunk({0x13, 0xFF}, view));
    Check(!prisonmp::DecodeStockChunk({0x14, 0x70, 0x11}, view));
    Check(!prisonmp::DecodeStockChunk({0x12}, view));
    Check(view.data == nullptr && view.size == 0);
}

PRISONMP_TEST(stock_chunk_rejects_oversized_blocks) {
    StockSaveChunkView view{0, nullptr, 0};
    // Declares 32767 bytes but only carries two.
    Check(!prisonmp::DecodeStockChunk({0x13, 0xFF, 0x7F, 'a', 'b'}, view));
    // Declares 70000 bytes but carries none.
    Check(!prisonmp::DecodeStockChunk({0x14, 0x70, 0x11, 0x01}, view));
    Check(view.data == nullptr && view.size == 0);
}

PRISONMP_TEST(stock_chunk_rejects_trailing_bytes) {
    StockSaveChunkView view{0, nullptr, 0};
    Check(!prisonmp::DecodeStockChunk({0x12, 0x03, 'a', 'b', 'c', 0x00}, view));
    Check(!prisonmp::DecodeStockChunk({0x00, 0x00}, view));
    Check(!prisonmp::DecodeStockChunk({0x11, 0x42, 0x43}, view));
}

PRISONMP_TEST(stock_chunk_rejects_invalid_integer_tags) {
    StockSaveChunkView view{0, nullptr, 0};
    // Integer tags are never valid block prefixes; 0x02-0x10 and > 0x19 fail.
    Check(!prisonmp::DecodeStockChunk({0x01}, view));
    Check(!prisonmp::DecodeStockChunk({0x03, 0x05, 0x00}, view));
    Check(!prisonmp::DecodeStockChunk({0x0A, 0x05}, view));
    Check(!prisonmp::DecodeStockChunk({0x10, 0x01}, view));
    Check(!prisonmp::DecodeStockChunk({0x1A, 0x01}, view));
    Check(view.data == nullptr && view.size == 0);
}

PRISONMP_TEST(stock_chunk_view_never_escapes_payload) {
    const std::vector<uint8_t> block = PatternBlock(513, 0x03);
    const auto payload = StockChunkPayload(block);
    StockSaveChunkView view{0, nullptr, 0};
    Check(prisonmp::DecodeStockChunk(payload, view));
    Check(ViewInsidePayload(payload, view));
    Check(view.data >= payload.data() && view.data < payload.data() + payload.size());
}

// --- Production encoders -------------------------------------------------
// The connector and game proxy need to *produce* exact stock frames. These
// tests pin the encoder output against a captured stock frame and prove
// encode/decode agreement in both directions.

PRISONMP_TEST(stock_encode_count_matches_task7_live_vector) {
    const auto payload = prisonmp::EncodeStockChunkCount(36, 98602);
    Check(payload.size() == 6);
    Check(payload[0] == 0x02 && payload[1] == 0x24);   // 36
    Check(payload[2] == 0x04 && payload[3] == 0x2A && payload[4] == 0x81 &&
          payload[5] == 0x01);                          // 98602
    uint32_t chunks = 0;
    uint32_t second = 0;
    Check(prisonmp::DecodeStockChunkCount(payload, chunks, second));
    Check(chunks == 36 && second == 98602);
}

PRISONMP_TEST(stock_encode_roundtrips_count_and_chunk) {
    for (const int32_t count : {0, 1, 2, 127, 255, 2048}) {
        for (const int32_t second : {0, 1, -1, 98602, 0x7fffffff}) {
            const auto payload = prisonmp::EncodeStockChunkCount(count, second);
            uint32_t outChunks = 999;
            uint32_t outSecond = 999;
            Check(prisonmp::DecodeStockChunkCount(payload, outChunks, outSecond));
            Check(outChunks == static_cast<uint32_t>(count));
            Check(outSecond == static_cast<uint32_t>(second));
        }
    }
    for (const size_t size : {0, 1, 2, 100, 32767}) {
        const auto block = PatternBlock(size, static_cast<uint8_t>(size));
        const auto payload = prisonmp::EncodeStockChunk(block);
        StockSaveChunkView view{0, nullptr, 0};
        Check(prisonmp::DecodeStockChunk(payload, view));
        Check(view.size == size);
        Check(std::vector<uint8_t>(view.data, view.data + view.size) == block);
    }
}

PRISONMP_TEST(stock_encode_speed_payload_is_single_tagged_int) {
    // RPC 96 GameSpeedChange carries one stock custom integer; speed zero is a
    // single 0x00 byte (stock framing).
    Check(prisonmp::EncodeStockIntPayload(0) == std::vector<uint8_t>{0x00});
    Check(prisonmp::EncodeStockIntPayload(1) == std::vector<uint8_t>{0x01});
    const auto speed2 = prisonmp::EncodeStockIntPayload(2);
    Check(speed2 == std::vector<uint8_t>({0x02, 0x02}));
    const auto negative = prisonmp::EncodeStockIntPayload(-3);
    Check(negative.size() == 2 && negative[0] == 0x0A && negative[1] == 0x03);
}
