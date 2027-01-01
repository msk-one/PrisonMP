#include "world_store.h"

#include "prisonmp/crypto.h"
#include "prisonmp/protocol.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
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

namespace {

constexpr const char* kLiveCheckpoint = "live.checkpoint";

std::string LowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); });
    return text;
}

// saves beside the worlds folder, or beside the world file when it lies in
// no folder called worlds.
std::filesystem::path SavesRootFor(const std::filesystem::path& world) {
    const std::filesystem::path folder = world.parent_path();
    return (LowerAscii(folder.filename().string()) == "worlds" ? folder.parent_path() : folder) / "saves";
}

// "2027-01-01 18.34", UTC, for a file name.
std::string DateStamp(uint64_t unixSeconds) {
    const std::time_t time = static_cast<std::time_t>(unixSeconds);
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &time);
#else
    gmtime_r(&time, &parts);
#endif
    // Room for the widest numbers a date can hold: the Linux build refuses
    // a buffer that five full-width integers would not fit.
    char text[80];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02d %02d.%02d", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
                  parts.tm_hour, parts.tm_min);
    return text;
}

// The first of NAME.checkpoint, NAME (2).checkpoint and so on that is free.
std::filesystem::path FreeKeptName(const std::filesystem::path& folder, const std::string& name) {
    std::error_code ec;
    for (int n = 1; n < 10000; ++n) {
        const std::filesystem::path path =
            folder / (name + (n == 1 ? std::string() : " (" + std::to_string(n) + ")") + ".checkpoint");
        if (!std::filesystem::exists(path, ec)) {
            return path;
        }
    }
    return folder / (name + ".checkpoint");
}

} // namespace

std::filesystem::path CheckpointPathFor(const ServerConfig& config) {
    if (config.worldPath.empty()) {
        return {};
    }
    if (!config.checkpointPath.empty()) {
        return std::filesystem::path(config.checkpointPath);
    }
    const std::filesystem::path world(config.worldPath);
    return SavesRootFor(world) / world.stem() / kLiveCheckpoint;
}

SaveLayout SaveLayoutFor(const ServerConfig& config) {
    return config.checkpointPath.empty() ? SaveLayout::Folder : SaveLayout::Beside;
}

std::filesystem::path PreviousCheckpointPath(const std::filesystem::path& checkpoint, SaveLayout layout) {
    if (layout == SaveLayout::Folder) {
        return checkpoint.parent_path() / "previous.checkpoint";
    }
    std::filesystem::path previous = checkpoint;
    previous += ".prev";
    return previous;
}

std::filesystem::path KeptCheckpointPath(const std::filesystem::path& checkpoint, SaveLayout layout,
                                         std::string_view what, uint64_t unixSeconds) {
    std::error_code ec;
    if (layout == SaveLayout::Folder) {
        const std::filesystem::path folder = checkpoint.parent_path() / "kept";
        std::filesystem::create_directories(folder, ec);
        return FreeKeptName(folder, DateStamp(unixSeconds) + " before " + std::string(what));
    }
    for (int n = 1; n < 10000; ++n) {
        std::filesystem::path kept = checkpoint;
        kept += n == 1 ? std::string(".before-reset") : ".before-reset-" + std::to_string(n);
        if (!std::filesystem::exists(kept, ec)) {
            return kept;
        }
    }
    return checkpoint;
}

std::filesystem::path ResourceDataPathFor(const ServerConfig& config) {
    if (!config.resourceDataPath.empty()) {
        return std::filesystem::path(config.resourceDataPath);
    }
    if (config.worldPath.empty()) {
        return std::filesystem::path("resource-data");
    }
    if (SaveLayoutFor(config) == SaveLayout::Beside) {
        return std::filesystem::path(config.worldPath + ".data");
    }
    return CheckpointPathFor(config).parent_path() / "resources.data";
}

std::vector<std::string> MoveOldSaves(const ServerConfig& config) {
    std::vector<std::string> lines;
    if (config.worldPath.empty() || !config.checkpointPath.empty()) {
        return lines;
    }
    const std::filesystem::path world(config.worldPath);
    const std::filesystem::path folder = world.parent_path().empty() ? std::filesystem::path(".") : world.parent_path();
    const std::filesystem::path root = SavesRootFor(world);
    struct Found {
        std::filesystem::path from;
        std::filesystem::path to;
        // A kept save: its name is picked when it moves, after the ones
        // before it have taken theirs.
        std::string keptName;
        // The folder of the prison it belongs to.
        std::filesystem::path prison;
        // The checkpoint itself.
        bool live = false;
    };
    std::vector<Found> found;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        const size_t at = LowerAscii(name).find(".prison.");
        if (at == std::string::npos) {
            continue;
        }
        const std::string prison = name.substr(0, at + 7);
        const std::string rest = name.substr(at + 7);
        // The folder of the server's own world is named as server.conf
        // writes it. On Windows the old files may differ from that in case
        // and are still this world's. Where case tells two files apart,
        // Case.prison is another prison than case.prison, with saves of
        // its own: only a name that is the same file counts.
        const std::string worldName = world.filename().string();
        bool own = prison == worldName;
        if (!own && LowerAscii(prison) == LowerAscii(worldName)) {
            std::error_code same;
            own = std::filesystem::equivalent(folder / prison, world, same) && !same;
        }
        const std::filesystem::path target = root / (own ? world.stem() : std::filesystem::path(prison).stem());
        std::filesystem::path to;
        std::string keptName;
        if (rest == ".checkpoint") {
            to = target / kLiveCheckpoint;
        } else if (rest == ".checkpoint.prev") {
            to = target / "previous.checkpoint";
        } else if (rest == ".checkpoint.speed") {
            to = target / "speed.txt";
        } else if (rest == ".data") {
            // With resource_data= the server reads the place that line
            // names. Moving this folder would leave it reading nothing.
            if (!config.resourceDataPath.empty()) {
                continue;
            }
            to = target / "resources.data";
        } else if (rest.rfind(".checkpoint.before-reset", 0) == 0) {
            const std::string number = rest.substr(sizeof(".checkpoint.before-reset") - 1);
            if (!number.empty() &&
                (number[0] != '-' || number.size() < 2 ||
                 !std::all_of(number.begin() + 1, number.end(), [](char c) { return c >= '0' && c <= '9'; }))) {
                continue;
            }
            // Named by when it was written: that is when the reset was.
            uint64_t written = 0;
            const auto time = std::filesystem::last_write_time(it->path(), ec);
            if (!ec) {
                const auto age = std::filesystem::file_time_type::clock::now() - time;
                const auto then = std::chrono::system_clock::now() -
                                  std::chrono::duration_cast<std::chrono::system_clock::duration>(age);
                written = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(then.time_since_epoch()).count());
            }
            ec.clear();
            to = target / "kept";
            keptName = DateStamp(written) + " before reset";
        } else {
            continue;
        }
        found.push_back({it->path(), to, keptName, target, rest == ".checkpoint"});
    }
    // The checkpoints go first, and what belongs to a prison follows only
    // if its checkpoint did not have to stay. A server that stays with the
    // checkpoint beside the world file then finds the speed, the save
    // before and the resource data beside it too. The rest in the order of
    // their names, so "before-reset" comes before "-2".
    std::sort(found.begin(), found.end(),
              [](const Found& a, const Found& b) { return a.live != b.live ? a.live : a.from < b.from; });
    std::vector<std::filesystem::path> stayed;
    for (Found& file : found) {
        if (!file.live && std::find(stayed.begin(), stayed.end(), file.prison) != stayed.end()) {
            lines.push_back("event=saves-kept-in-place file=" + file.from.string() +
                            " reason=the checkpoint of this prison stayed where it was");
            continue;
        }
        std::error_code move;
        if (!file.keptName.empty()) {
            std::filesystem::create_directories(file.to, move);
            file.to = FreeKeptName(file.to, file.keptName);
        }
        if (std::filesystem::exists(file.to, move)) {
            lines.push_back("event=saves-kept-in-place file=" + file.from.string() + " reason=" + file.to.string() +
                            " is there already");
            continue;
        }
        std::filesystem::create_directories(file.to.parent_path(), move);
        move.clear();
        std::filesystem::rename(file.from, file.to, move);
        if (move && file.live) {
            stayed.push_back(file.prison);
        }
        lines.push_back(move ? "event=saves-kept-in-place file=" + file.from.string() + " reason=" + move.message()
                             : "event=saves-moved from=" + file.from.string() + " to=" + file.to.string());
    }
    return lines;
}

void WriteSavesReadme(const ServerConfig& config) {
    if (config.worldPath.empty() || !config.checkpointPath.empty()) {
        return;
    }
    const std::filesystem::path root = SavesRootFor(std::filesystem::path(config.worldPath));
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    const std::filesystem::path readme = root / "README.txt";
    if (std::filesystem::exists(readme, ec)) {
        return;
    }
    std::ofstream out(readme, std::ios::binary | std::ios::trunc);
    out << "What the PrisonMP server saves. One folder for each prison that world= in server.conf has named.\r\n"
           "\r\n"
           "live.checkpoint      The prison as it runs. Saved every few minutes and when the server stops.\r\n"
           "previous.checkpoint  The save before that one, in case the newest is damaged.\r\n"
           "speed.txt            The game speed, so a paused prison is still paused after a restart.\r\n"
           "resources.data       What the server's resources store.\r\n"
           "kept                 The prison as it was before world reset, world load or world map,\r\n"
           "                     named by date and time (UTC).\r\n"
           "\r\n"
           "To go back to a kept save: stop the server, copy the file over live.checkpoint, start the server.\r\n"
           "To start a prison over from its .prison file: type world reset in the server's window.\r\n"
           "To back up a server: this folder and server.conf.\r\n";
}

void PrepareSaves(ServerConfig& config, std::vector<std::string>& notes) {
    if (config.worldPath.empty() || !config.checkpointPath.empty()) {
        return;
    }
    for (std::string& line : MoveOldSaves(config)) {
        notes.push_back(std::move(line));
    }
    const std::filesystem::path live = CheckpointPathFor(config);
    std::filesystem::path beside(config.worldPath);
    beside += ".checkpoint";
    std::error_code ec;
    std::filesystem::create_directories(live.parent_path(), ec);
    const bool folder = !ec && std::filesystem::is_directory(live.parent_path(), ec);
    const bool stranded = std::filesystem::exists(beside, ec) && !std::filesystem::exists(live, ec);
    if (!folder || stranded) {
        notes.push_back("event=saves-folder-not-used folder=" + live.parent_path().string() +
                        " detail=the server keeps its saves beside the world file for this run, as before: " +
                        (folder ? "the checkpoint there could not be moved" : "the folder cannot be made"));
        config.checkpointPath = beside.string();
        return;
    }
    // Resource data that could not move is read where it still is.
    const std::filesystem::path oldData(config.worldPath + ".data");
    if (config.resourceDataPath.empty() && std::filesystem::is_directory(oldData, ec) &&
        !std::filesystem::exists(ResourceDataPathFor(config), ec)) {
        notes.push_back("event=resource-data-not-moved folder=" + oldData.string() +
                        " detail=the resources keep their data there for this run");
        config.resourceDataPath = oldData.string();
    }
    WriteSavesReadme(config);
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
std::filesystem::path RoomSpeedPath(std::filesystem::path checkpoint, SaveLayout layout) {
    if (layout == SaveLayout::Folder) {
        return checkpoint.parent_path() / "speed.txt";
    }
    checkpoint += ".speed";
    return checkpoint;
}
} // namespace

bool SaveRoomSpeed(const std::filesystem::path& checkpoint, SaveLayout layout, const RoomSpeed& room) {
    const std::filesystem::path path = RoomSpeedPath(checkpoint, layout);
    std::filesystem::path temp = path;
    temp += ".tmp";
    std::error_code folder;
    std::filesystem::create_directories(path.parent_path(), folder);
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

RoomSpeed LoadRoomSpeed(const std::filesystem::path& checkpoint, SaveLayout layout) {
    std::ifstream in(RoomSpeedPath(checkpoint, layout), std::ios::binary);
    RoomSpeed room;
    if (!(in >> room.speed >> room.sinceUnixSeconds) || !IsRoomSpeed(room.speed)) {
        return {};
    }
    std::getline(in >> std::ws, room.by);
    return room;
}

bool SaveCheckpoint(const ServerWorld& world, const std::filesystem::path& path, SaveLayout layout,
                    std::string& error) {
    if (!world.Loaded()) {
        error = "no world loaded";
        return false;
    }
    std::filesystem::path temp = path;
    temp += ".tmp";
    std::error_code folder;
    std::filesystem::create_directories(path.parent_path(), folder);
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
        const std::filesystem::path previous = PreviousCheckpointPath(path, layout);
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
