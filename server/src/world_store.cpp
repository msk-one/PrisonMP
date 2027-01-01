#include "world_store.h"

#include "prisonmp/crypto.h"
#include "prisonmp/protocol.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>
#include <utility>

namespace prisonmp {

namespace {
// A checkpoint holds the compressed block, which the snapshot coordinator
// already caps.
constexpr uintmax_t kSnapshotFileMaxBytes = 64ull * 1024 * 1024 + 64;

// The CEO's calls about a failure: 0x752220 queues
// "victory_adviserwarning_<condition>" and 0x751EC0
// "victory_advisernotice_<condition>" as adviser speeches
// (AdviserSystem.Speeches), each behind an incoming-call ring. With failure
// conditions off they are stale, and a prison brought back would still ring
// with the call that the contract is revoked. Returns how many went.
int32_t DropFailureCalls(Directory& root) {
    Directory* adviser = root.FindSubdir("AdviserSystem");
    Directory* speeches = adviser ? adviser->FindSubdir("Speeches") : nullptr;
    if (speeches == nullptr) {
        return 0;
    }
    const auto failureCall = [](const Directory& speech) {
        const DirectoryData* caption = speech.FindData("CaptionId");
        return caption != nullptr && caption->type == DirectoryType::String &&
               caption->stringValue.rfind("victory_adviser", 0) == 0;
    };
    const auto ring = [](const Directory& speech) {
        const DirectoryData* caption = speech.FindData("CaptionId");
        const DirectoryData* incoming = speech.FindData("IsIncoming");
        return incoming != nullptr && incoming->type == DirectoryType::Bool && incoming->boolValue &&
               (caption == nullptr || caption->stringValue.empty());
    };
    if (std::none_of(speeches->subdirs.begin(), speeches->subdirs.end(), failureCall)) {
        return 0;
    }
    std::vector<Directory> kept;
    int32_t dropped = 0;
    for (size_t i = 0; i < speeches->subdirs.size(); ++i) {
        Directory& speech = speeches->subdirs[i];
        if (failureCall(speech)) {
            ++dropped;
        } else if (!(ring(speech) && i + 1 < speeches->subdirs.size() && failureCall(speeches->subdirs[i + 1]))) {
            kept.push_back(std::move(speech));
        }
    }
    for (size_t i = 0; i < kept.size(); ++i) {
        kept[i].name = "[i " + std::to_string(i) + "]";
    }
    speeches->subdirs = std::move(kept);
    for (DirectoryData& item : speeches->data) {
        if (item.name == "Size" && item.type == DirectoryType::Int) {
            item.intValue = static_cast<int32_t>(speeches->subdirs.size());
        }
    }
    return dropped;
}

// FailureConditions (World+0x4615, false when absent: 0x7B404D) gates every
// failure trigger (0x751EC0, 0x752220 and the riot tick at 0x7538D8).
// Victory.FailureCondition (Victory+0x45C, -1 when absent) is the failure
// already reached; the failure screen (0x756A2F) shows whenever it is set,
// whatever the switch says, so a failed world needs both, and the CEO's
// calls about it go too. Returns whether anything changed.
bool SwitchFailureConditionsOff(Directory& root, int32_t& cleared, int32_t& calls) {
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
    calls = DropFailureCalls(root);
    return changed || calls != 0;
}

// Writes a value of the world's top level; returns whether it was another.
bool SetWorldValue(Directory& root, DirectoryData value) {
    const auto found = std::find_if(root.data.begin(), root.data.end(),
                                    [&value](const DirectoryData& item) { return item.name == value.name; });
    if (found == root.data.end()) {
        root.data.push_back(std::move(value));
        return true;
    }
    if (found->type == value.type && found->boolValue == value.boolValue && found->intValue == value.intValue) {
        return false;
    }
    *found = std::move(value);
    return true;
}

bool SetWorldSwitch(Directory& root, const char* name, bool on) {
    DirectoryData value;
    value.name = name;
    value.type = DirectoryType::Bool;
    value.boolValue = on;
    return SetWorldValue(root, std::move(value));
}

// GangsMode (World+0x4644) is 0 without gangs, 1 with the base game's and 2
// to 4 with the Gangs DLC's; WeatherMode (World+0x4638) is 0 without weather
// and 1 with the base game's. On keeps a mode the world already has.
bool SetWorldMode(Directory& root, const char* name, bool on) {
    const DirectoryData* current = root.FindData(name);
    DirectoryData value;
    value.name = name;
    value.type = DirectoryType::Int;
    value.intValue = !on ? 0 : current && current->type == DirectoryType::Int && current->intValue > 0
                               ? current->intValue
                               : 1;
    return SetWorldValue(root, std::move(value));
}

// Older saves say the same under these names, and the loader (0x7CC2D0) lets
// them win over the modes.
bool DropWorldValue(Directory& root, const char* name) {
    const auto found = std::find_if(root.data.begin(), root.data.end(),
                                    [name](const DirectoryData& item) { return item.name == name; });
    if (found == root.data.end()) {
        return false;
    }
    root.data.erase(found);
    return true;
}

bool SetWorldOptions(Directory& root, const WorldOptions& options) {
    bool changed = false;
    if (options.gangs) {
        changed |= DropWorldValue(root, "EnabledGangs");
        changed |= SetWorldMode(root, "GangsMode", *options.gangs);
    }
    if (options.weather) {
        changed |= DropWorldValue(root, "EnabledWeather");
        changed |= SetWorldMode(root, "WeatherMode", *options.weather);
        changed |= SetWorldSwitch(root, "EnabledTemperature", *options.weather);
    }
    const std::pair<const char*, const std::optional<bool>&> switches[] = {
        {"StaffNeeds", options.staffNeeds},         {"EscapePlans", options.escapePlans},
        {"EnabledEvents", options.events},          {"EnabledIntake", options.continuousIntake},
        {"EnabledVisibility", options.fogOfWar},    {"UnlimitedFunds", options.unlimitedFunds},
        {"CheatsEnabled", options.cheats},
    };
    for (const auto& [name, on] : switches) {
        if (on) {
            changed |= SetWorldSwitch(root, name, *on);
        }
    }
    return changed;
}

// The world as server.conf wants it. A checkpoint is re-encoded only when
// that changed it.
bool ApplyWorldSettings(const ServerConfig& config, ServerWorld& world, std::string& error) {
    bool changed = SetWorldOptions(world.root, config.worldOptions);
    if (!config.failureConditions) {
        changed |= SwitchFailureConditionsOff(world.root, world.clearedFailure, world.clearedCalls);
    }
    if (!changed) {
        return true;
    }
    world.stats = CountDirectory(world.root);
    if (!world.Loaded()) {
        return true;
    }
    return BuildWorldSnapshot(world.root, world.snapshot, error);
}
} // namespace

bool LoadServerWorld(const ServerConfig& config, ServerWorld& out, std::string& error, MapImportReport* mapOnly) {
    out = ServerWorld();
    out.contentMask = config.contentMask;
    if (config.worldPath.empty()) {
        return true;
    }
    std::string checkpointNote;
    const std::filesystem::path checkpoint = CheckpointPathFor(config);
    std::error_code exists;
    if (mapOnly == nullptr && std::filesystem::exists(checkpoint, exists)) {
        ServerWorld restored;
        std::string checkpointError;
        if (LoadCheckpoint(checkpoint, restored, checkpointError) &&
            ApplyWorldSettings(config, restored, checkpointError)) {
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
    if (mapOnly != nullptr) {
        Directory made;
        made.name = world.root.name;
        if (!MakeMapOnlyWorld(world.root, made, *mapOnly, error)) {
            error = "cannot take the map of " + path.string() + ": " + error;
            return false;
        }
        world.root = std::move(made);
    }
    ApplyWorldSettings(config, world, error);
    world.stats = CountDirectory(world.root);
    if (!BuildWorldSnapshot(world.root, world.snapshot, error)) {
        error = "cannot build snapshot of " + path.string() + ": " + error;
        return false;
    }
    world.note = checkpointNote;
    out = std::move(world);
    return true;
}

bool SetWorldMods(ServerWorld& world, const ModManifest& mods, bool& changed, std::string& error) {
    changed = false;
    if (!world.Loaded()) {
        return true;
    }
    // As the game writes it: BEGIN Mods, one "Mod" each with its Name and,
    // for a Workshop item, FileID F<id>.
    Directory wanted;
    wanted.name = "Mods";
    for (const ModEntry& mod : mods.mods) {
        Directory entry;
        entry.name = "Mod";
        DirectoryData name;
        name.name = "Name";
        name.type = DirectoryType::String;
        name.stringValue = mod.gameName.empty() ? mod.name : mod.gameName;
        entry.data.push_back(std::move(name));
        const bool workshop = !mod.name.empty() && mod.name.find_first_not_of("0123456789") == std::string::npos;
        if (workshop) {
            DirectoryData file;
            file.name = "FileID";
            file.type = DirectoryType::String;
            file.stringValue = "F" + mod.name;
            entry.data.push_back(std::move(file));
        }
        wanted.subdirs.push_back(std::move(entry));
    }
    const auto same = [](const Directory& a, const Directory& b) {
        if (a.subdirs.size() != b.subdirs.size()) {
            return false;
        }
        for (size_t i = 0; i < a.subdirs.size(); ++i) {
            const Directory& x = a.subdirs[i];
            const Directory& y = b.subdirs[i];
            if (x.name != y.name || x.data.size() != y.data.size()) {
                return false;
            }
            for (size_t k = 0; k < x.data.size(); ++k) {
                if (x.data[k].name != y.data[k].name || x.data[k].stringValue != y.data[k].stringValue) {
                    return false;
                }
            }
        }
        return true;
    };
    auto& subdirs = world.root.subdirs;
    const auto found = std::find_if(subdirs.begin(), subdirs.end(), [](const Directory& d) { return d.name == "Mods"; });
    if (found == subdirs.end() ? wanted.subdirs.empty() : same(*found, wanted)) {
        return true;
    }
    if (found != subdirs.end() && wanted.subdirs.empty()) {
        subdirs.erase(found);
    } else if (found != subdirs.end()) {
        *found = std::move(wanted);
    } else {
        subdirs.push_back(std::move(wanted));
    }
    changed = true;
    world.stats = CountDirectory(world.root);
    return BuildWorldSnapshot(world.root, world.snapshot, error);
}

std::string DescribeWorldOptions(const Directory& root) {
    const std::pair<const char*, const char*> options[] = {
        {"gangs", "GangsMode"},          {"staff-needs", "StaffNeeds"},
        {"escape-plans", "EscapePlans"}, {"events", "EnabledEvents"},
        {"continuous-intake", "EnabledIntake"},
        {"fog-of-war", "EnabledVisibility"},
        {"weather", "WeatherMode"},      {"unlimited-funds", "UnlimitedFunds"},
        {"cheats", "CheatsEnabled"},
    };
    std::string out;
    for (const auto& [name, key] : options) {
        const DirectoryData* value = root.FindData(key);
        const int32_t state = !value                              ? 0
                              : value->type == DirectoryType::Int ? value->intValue
                                                                  : (value->boolValue ? 1 : 0);
        out += (out.empty() ? "" : " ") + std::string(name) + "=" + std::to_string(state);
    }
    return out;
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

namespace {
std::filesystem::path RoomSpeedPath(std::filesystem::path checkpoint) {
    checkpoint += ".speed";
    return checkpoint;
}
} // namespace

bool SaveRoomSpeed(const std::filesystem::path& checkpoint, const RoomSpeed& room) {
    const std::filesystem::path path = RoomSpeedPath(checkpoint);
    std::filesystem::path temp = path;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << room.speed << ' ' << room.sinceUnixSeconds << ' ' << room.by << '\n';
        out.flush();
        if (!out.good()) {
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, path, ec);
    return !ec;
}

RoomSpeed LoadRoomSpeed(const std::filesystem::path& checkpoint) {
    std::ifstream in(RoomSpeedPath(checkpoint), std::ios::binary);
    RoomSpeed room;
    if (!(in >> room.speed >> room.sinceUnixSeconds) || !IsRoomSpeed(room.speed)) {
        return {};
    }
    std::getline(in >> std::ws, room.by);
    return room;
}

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
