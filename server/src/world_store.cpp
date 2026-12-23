#include "world_store.h"

#include "prisonmp/crypto.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

namespace prisonmp {

namespace {
// A checkpoint holds the compressed block, which the snapshot coordinator
// already caps.
constexpr uintmax_t kSnapshotFileMaxBytes = 64ull * 1024 * 1024 + 64;

// FailureConditions (World+0x4615, false when absent: 0x7B404D) gates every
// failure trigger (0x751EC0, 0x752220 and the riot tick at 0x7538D8).
// Victory.FailureCondition (Victory+0x45C, -1 when absent) is the failure
// already reached; the failure screen (0x756A2F) shows whenever it is set,
// whatever the switch says, so a failed world needs both. Returns whether
// anything changed.
bool SwitchFailureConditionsOff(Directory& root, int32_t& cleared) {
    bool changed = false;
    const auto flag = std::find_if(root.data.begin(), root.data.end(),
                                   [](const DirectoryData& item) { return item.name == "FailureConditions"; });
    if (flag != root.data.end() && (flag->type != DirectoryType::Bool || flag->boolValue)) {
        DirectoryData off;
        off.name = flag->name;
        off.type = DirectoryType::Bool;
        off.boolValue = false;
        *flag = off;
        changed = true;
    }
    cleared = -1;
    if (Directory* victory = root.FindSubdir("Victory")) {
        const auto failure = std::find_if(victory->data.begin(), victory->data.end(),
                                          [](const DirectoryData& item) { return item.name == "FailureCondition"; });
        if (failure != victory->data.end()) {
            if (failure->type == DirectoryType::Int) {
                cleared = failure->intValue;
            }
            victory->data.erase(failure);
            changed = true;
        }
    }
    return changed;
}

// A checkpoint is re-encoded only when the switch changed it.
bool ApplyFailureConditions(const ServerConfig& config, ServerWorld& world, std::string& error) {
    if (config.failureConditions || !SwitchFailureConditionsOff(world.root, world.clearedFailure)) {
        return true;
    }
    world.stats = CountDirectory(world.root);
    if (!world.Loaded()) {
        return true;
    }
    return BuildWorldSnapshot(world.root, world.snapshot, error);
}
} // namespace

bool LoadServerWorld(const ServerConfig& config, ServerWorld& out, std::string& error) {
    out = ServerWorld();
    out.contentMask = config.contentMask;
    if (config.worldPath.empty()) {
        return true;
    }
    std::string checkpointNote;
    const std::filesystem::path checkpoint = CheckpointPathFor(config);
    std::error_code exists;
    if (std::filesystem::exists(checkpoint, exists)) {
        ServerWorld restored;
        std::string checkpointError;
        if (LoadCheckpoint(checkpoint, restored, checkpointError) &&
            ApplyFailureConditions(config, restored, checkpointError)) {
            out = std::move(restored);
            return true;
        }
        checkpointNote = "checkpoint " + checkpoint.string() + " not used: " + checkpointError;
    }
    const std::filesystem::path path(config.worldPath);
    std::error_code ec;
    const uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec) {
        error = "cannot read world " + path.string() + ": " + ec.message();
        return false;
    }
    if (size > kWorldMaxUncompressedBytes) {
        error = "world " + path.string() + " is larger than " + std::to_string(kWorldMaxUncompressedBytes) + " bytes";
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) {
        error = "cannot read world " + path.string();
        return false;
    }
    ServerWorld world;
    world.path = path;
    world.contentMask = config.contentMask;
    world.sourceBytes = text.size();
    if (!ParsePlainTextDirectory(text, world.root, error)) {
        error = "cannot parse world " + path.string() + ": " + error;
        return false;
    }
    if (world.root.FindSubdir("Cells") == nullptr || world.root.FindSubdir("Objects") == nullptr) {
        error = "world " + path.string() + " is not a Prison Architect save (no Cells or Objects)";
        return false;
    }
    ApplyFailureConditions(config, world, error);
    world.stats = CountDirectory(world.root);
    if (!BuildWorldSnapshot(world.root, world.snapshot, error)) {
        error = "cannot build snapshot of " + path.string() + ": " + error;
        return false;
    }
    world.note = checkpointNote;
    out = std::move(world);
    return true;
}

std::filesystem::path CheckpointPathFor(const ServerConfig& config) {
    if (config.worldPath.empty()) {
        return {};
    }
    if (!config.checkpointPath.empty()) {
        return std::filesystem::path(config.checkpointPath);
    }
    std::filesystem::path path(config.worldPath);
    path += ".checkpoint";
    return path;
}

bool WorldFromStockBlock(const std::vector<uint8_t>& block, uint32_t contentMask, ServerWorld& out,
                         std::string& error) {
    std::vector<uint8_t> raw;
    ServerWorld world;
    if (!DecompressStockBlock(block, raw, error) ||
        !DeserializeDirectoryBinary(raw.data(), raw.size(), world.root, error)) {
        return false;
    }
    if (world.root.FindSubdir("Cells") == nullptr || world.root.FindSubdir("Objects") == nullptr) {
        error = "not a Prison Architect save (no Cells or Objects)";
        return false;
    }
    world.source = "checkpoint";
    world.contentMask = contentMask;
    world.sourceBytes = block.size();
    world.stats = CountDirectory(world.root);
    world.snapshot.block = block;
    world.snapshot.uncompressedBytes = raw.size();
    for (size_t offset = 0; offset < block.size(); offset += kStockSaveChunkBytes) {
        const size_t count = (std::min)(block.size() - offset, kStockSaveChunkBytes);
        world.snapshot.chunks.emplace_back(block.begin() + static_cast<std::ptrdiff_t>(offset),
                                           block.begin() + static_cast<std::ptrdiff_t>(offset + count));
    }
    world.snapshot.sha256 = Sha256Hex(block.data(), block.size());
    out = std::move(world);
    return true;
}

namespace {
constexpr char kCheckpointMagic[8] = {'P', 'M', 'P', 'C', 'K', 'P', 'T', '1'};
constexpr size_t kCheckpointHeaderBytes = sizeof(kCheckpointMagic) + 4;
} // namespace

bool SaveCheckpoint(const ServerWorld& world, const std::filesystem::path& path, std::string& error) {
    if (!world.Loaded()) {
        error = "no world loaded";
        return false;
    }
    std::filesystem::path temp = path;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(kCheckpointMagic, sizeof(kCheckpointMagic));
        const uint8_t mask[4] = {static_cast<uint8_t>(world.contentMask & 0xFF),
                                 static_cast<uint8_t>((world.contentMask >> 8) & 0xFF),
                                 static_cast<uint8_t>((world.contentMask >> 16) & 0xFF),
                                 static_cast<uint8_t>((world.contentMask >> 24) & 0xFF)};
        out.write(reinterpret_cast<const char*>(mask), sizeof(mask));
        out.write(reinterpret_cast<const char*>(world.snapshot.block.data()),
                  static_cast<std::streamsize>(world.snapshot.block.size()));
        out.flush();
        if (!out.good()) {
            error = "cannot write " + temp.string();
            return false;
        }
    }
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        std::filesystem::path previous = path;
        previous += ".prev";
        std::filesystem::copy_file(path, previous, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            std::filesystem::remove(temp, ec);
            error = "cannot keep the previous checkpoint as " + previous.string();
            return false;
        }
    }
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        error = "cannot replace " + path.string();
        return false;
    }
    return true;
}

bool LoadCheckpoint(const std::filesystem::path& path, ServerWorld& out, std::string& error) {
    std::error_code ec;
    const uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec) {
        error = "cannot read: " + ec.message();
        return false;
    }
    if (size < kCheckpointHeaderBytes || size > kSnapshotFileMaxBytes) {
        error = "size " + std::to_string(size) + " out of range";
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad() || bytes.size() != size) {
        error = "cannot read";
        return false;
    }
    if (!std::equal(std::begin(kCheckpointMagic), std::end(kCheckpointMagic), bytes.begin())) {
        error = "not a PrisonMP checkpoint";
        return false;
    }
    const uint32_t mask = static_cast<uint32_t>(bytes[8]) | (static_cast<uint32_t>(bytes[9]) << 8) |
                          (static_cast<uint32_t>(bytes[10]) << 16) | (static_cast<uint32_t>(bytes[11]) << 24);
    const std::vector<uint8_t> block(bytes.begin() + kCheckpointHeaderBytes, bytes.end());
    ServerWorld world;
    if (!WorldFromStockBlock(block, mask, world, error)) {
        return false;
    }
    world.path = path;
    out = std::move(world);
    return true;
}

bool SaveServerWorld(const ServerWorld& world, const std::filesystem::path& path, size_t& skippedData,
                     std::string& error) {
    if (!world.Loaded()) {
        error = "no world loaded";
        return false;
    }
    const std::string text = WritePlainTextDirectory(world.root, &skippedData);
    std::filesystem::path temp = path;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out.good()) {
            error = "cannot write " + temp.string();
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        error = "cannot replace " + path.string();
        return false;
    }
    return true;
}

} // namespace prisonmp
