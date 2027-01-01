#pragma once

#include "prisonmp/config.h"
#include "prisonmp/map_import.h"
#include "prisonmp/protocol.h"
#include "prisonmp/world_directory.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace prisonmp {

// The world the server owns, loaded from server.conf's world= at boot with
// the game's own .prison parser and kept ready to stream as a stock save.
struct ServerWorld {
    std::filesystem::path path;
    // "file" (the .prison of world=) or "checkpoint" (a simulator's save).
    std::string source = "file";
    // Set when a checkpoint file existed but could not be used.
    std::string note;
    Directory root;
    WorldSnapshot snapshot;
    DirectoryStats stats;
    uint32_t contentMask = 0;
    uint64_t sourceBytes = 0;
    // The failure (Victory.FailureCondition) the world had reached when the
    // server switched failure conditions off at boot; -1 for none.
    int32_t clearedFailure = -1;
    // The CEO's failure calls (warning and notice) still queued then.
    int32_t clearedCalls = 0;

    bool Loaded() const { return !snapshot.block.empty(); }
};

// No world= leaves the result empty and succeeds. The checkpoint file, when
// it exists and reads back, is the world; otherwise the world file, which
// fails when missing, not a Prison Architect save (no Cells or Objects), or
// too large.
// With mapOnly the world is the map of the world file in a new prison
// (prisonmp/map_import.h), whatever checkpoint there is, and mapOnly says
// what stayed behind.
bool LoadServerWorld(const ServerConfig& config, ServerWorld& out, std::string& error,
                     MapImportReport* mapOnly = nullptr);

// A save names the mods it was made with (its Mods section), and a game that
// has those mods switches to them when it loads the save, which takes it out
// of the session. So the world the server serves names the server's own mod
// set, and none without one. Sets changed when the section was rewritten;
// the snapshot is rebuilt then.
bool SetWorldMods(ServerWorld& world, const ModManifest& mods, bool& changed, std::string& error);
// The options the world was created with or server.conf set, as "gangs=0
// staff-needs=1 ..." for the log. Gangs and weather are the game's modes.
std::string DescribeWorldOptions(const Directory& root);

// checkpoint_path, or the world path plus ".checkpoint"; empty without world=.
std::filesystem::path CheckpointPathFor(const ServerConfig& config);

// A world from a stock save block (the compressed FullSave a simulator
// streams through RPC 3): decoded and checked, and served as these exact
// bytes.
bool WorldFromStockBlock(const std::vector<uint8_t>& block, uint32_t contentMask, ServerWorld& out,
                         std::string& error);

// Checkpoint file: "PMPCKPT1", the content mask (u32 little endian), then the
// stock block. Written through a temporary file; the file it replaces is
// kept as PATH.prev.
bool SaveCheckpoint(const ServerWorld& world, const std::filesystem::path& path, std::string& error);
bool LoadCheckpoint(const std::filesystem::path& path, ServerWorld& out, std::string& error);

// The room's speed and who set it when, kept beside the checkpoint as
// PATH.speed, so a paused room is still paused after a restart. Load gives
// normal speed without a readable file.
struct RoomSpeed {
    int32_t speed = 1;
    uint64_t sinceUnixSeconds = 0;
    std::string by;
};
bool SaveRoomSpeed(const std::filesystem::path& checkpoint, const RoomSpeed& room);
RoomSpeed LoadRoomSpeed(const std::filesystem::path& checkpoint);

// Writes the world as a .prison file through a temporary file and a rename.
bool SaveServerWorld(const ServerWorld& world, const std::filesystem::path& path, size_t& skippedData,
                     std::string& error);

} // namespace prisonmp
