#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Game-less world store: the Prison Architect save tree ("Directory") and the
// exact formats the game uses to move it around in the supported build
// (docs/architecture.md, "World format").
//
// - Plain text: the .prison file format (Directory::ReadPlainText 0x164C50,
//   WritePlainText 0x165350), including the game's own type inference.
// - Binary: CompressionThread::SerializeDirectory / DeserializeDirectory
//   (0x164430 / 0x164210), the form a joiner receives.
// - Stock block: zlib compress() plus the reversed stock-integer length
//   trailer (0x120260 / 0x1205E0), split into 0x7FFF-byte SaveDataChunks.
namespace prisonmp {

enum class DirectoryType : uint8_t {
    Int = 1,
    Float = 2,
    Char = 3,
    String = 4,
    Bool = 5,
    Raw = 6,
    Double = 7,
    UInt16 = 8,
    UInt64 = 9,
};

struct DirectoryData {
    std::string name;
    DirectoryType type = DirectoryType::String;
    int32_t intValue = 0;
    float floatValue = 0.0f;
    uint8_t charValue = 0;
    std::string stringValue;
    bool boolValue = false;
    std::vector<uint8_t> rawValue;
    double doubleValue = 0.0;
    uint16_t uint16Value = 0;
    uint64_t uint64Value = 0;
};

struct Directory {
    std::string name;
    std::vector<DirectoryData> data;
    std::vector<Directory> subdirs;

    const DirectoryData* FindData(std::string_view key) const;
    const Directory* FindSubdir(std::string_view key) const;
    Directory* FindSubdir(std::string_view key);
};

// Stock limits the server must respect: the binary reader replaces any
// string longer than this with "[SAFESTRING]" without consuming its bytes,
// which would corrupt everything after it on the joiner.
constexpr size_t kDirectoryMaxStringBytes = 0x2800;
constexpr size_t kDirectoryMaxDepth = 64;
constexpr size_t kStockSaveChunkBytes = 0x7fff;
constexpr size_t kWorldMaxUncompressedBytes = 512u * 1024u * 1024u;

struct DirectoryStats {
    size_t directories = 0;
    size_t data = 0;
    size_t maxDepth = 0;
};
DirectoryStats CountDirectory(const Directory& root);

// Parses .prison text into root's data and subdirectories exactly as the
// game would load the file (root's own name is left unchanged).
bool ParsePlainTextDirectory(std::string_view text, Directory& root, std::string& error);
// Writes root the way the game saves a .prison file. Data of a type the
// game cannot write as text (char, raw, u16, u64) is skipped and counted.
std::string WritePlainTextDirectory(const Directory& root, size_t* skippedData = nullptr);

bool SerializeDirectoryBinary(const Directory& root, std::vector<uint8_t>& out, std::string& error);
bool DeserializeDirectoryBinary(const uint8_t* data, size_t size, Directory& root, std::string& error);

bool CompressStockBlock(const std::vector<uint8_t>& raw, std::vector<uint8_t>& out, std::string& error);
bool DecompressStockBlock(const std::vector<uint8_t>& block, std::vector<uint8_t>& out, std::string& error);

// The second integer of stock RPC 1 SetNumSaveDataChunks carries the world's
// 15-bit content (DLC) mask, mixed with the room-view string sizes and the
// chunk count (sender 0x3E57E0, receiver 0x3E5DB0). PrisonMP clients always
// report the standalone room view, whose sizes these defaults are.
constexpr int32_t kStandaloneRoomViewSize30 = 8;
constexpr int32_t kStandaloneRoomViewSize50 = 10;
constexpr uint32_t kStockContentMaskBits = 0x7fff;
int32_t EncodeSaveContentToken(int32_t chunkCount, uint32_t contentMask,
                               int32_t size30 = kStandaloneRoomViewSize30,
                               int32_t size50 = kStandaloneRoomViewSize50);
uint32_t DecodeSaveContentToken(int32_t chunkCount, int32_t token,
                                int32_t size30 = kStandaloneRoomViewSize30,
                                int32_t size50 = kStandaloneRoomViewSize50);

// A world ready to stream to a joiner through stock RPCs 1/3: the compressed
// stock block split into stock-size chunks.
struct WorldSnapshot {
    std::vector<uint8_t> block;
    std::vector<std::vector<uint8_t>> chunks;
    size_t uncompressedBytes = 0;
    std::string sha256;
};
// Builds the snapshot of root as the root of a "FullSave" save tree.
bool BuildWorldSnapshot(const Directory& root, WorldSnapshot& out, std::string& error);

} // namespace prisonmp
