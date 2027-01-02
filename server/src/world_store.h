#pragma once

#include "prisonmp/config.h"
#include "prisonmp/map_import.h"
#include "prisonmp/protocol.h"
#include "prisonmp/world_directory.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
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

// Where the server keeps what it saves for the prison of world=.
//
// Up to 0.3.5 all of it lay beside the world file: NAME.prison.checkpoint,
// .checkpoint.prev, .checkpoint.speed, .checkpoint.before-reset and
// NAME.prison.data. Now the worlds folder holds prisons, and the server has a
// folder of its own, saves/NAME beside the worlds folder (or beside the
// world file when that is in no folder called worlds):
//   live.checkpoint      the prison as it runs
//   previous.checkpoint  the save before that one
//   speed.txt            the game speed, so a paused prison stays paused
//   resources.data       what resources store
//   kept/                the prison as it was before a reset, a load or a
//                        map import, named by date and time
// checkpoint_path= still names the checkpoint file itself, and then the
// other files lie beside it under the old names.

// Which of the two a server uses. The settings decide, never a file's name:
// a checkpoint_path that happens to end in live.checkpoint is still Beside.
enum class SaveLayout {
    // The saves folder.
    Folder,
    // The files beside the checkpoint that checkpoint_path= names, as every
    // server kept them up to 0.3.5.
    Beside,
};
// Beside with checkpoint_path=, Folder without.
SaveLayout SaveLayoutFor(const ServerConfig& config);

// checkpoint_path, or saves/NAME/live.checkpoint; empty without world=.
std::filesystem::path CheckpointPathFor(const ServerConfig& config);
// The save before the newest one, for this checkpoint.
std::filesystem::path PreviousCheckpointPath(const std::filesystem::path& checkpoint, SaveLayout layout);
// A free name for the prison that a reset ("reset"), a load ("load NAME") or
// a map import ("map NAME") is about to replace. The kept folder is made.
std::filesystem::path KeptCheckpointPath(const std::filesystem::path& checkpoint, SaveLayout layout,
                                         std::string_view what, uint64_t unixSeconds);
// resource_data, or where resources keep saved data for this world.
std::filesystem::path ResourceDataPathFor(const ServerConfig& config);
// Moves what a release up to 0.3.5 left beside the prisons of the worlds
// folder to where it is kept now, for every prison there. Nothing is
// overwritten and nothing is deleted: what cannot move stays and is named.
// A prison whose checkpoint cannot move keeps all its files where they are,
// so the server that stays with that checkpoint finds them beside it.
// Returns lines for the log. Does nothing with checkpoint_path=, and leaves
// resource data where it is with resource_data=: the server goes on reading
// the place that line names.
std::vector<std::string> MoveOldSaves(const ServerConfig& config);
// README.txt in the saves folder says what each file is. Written when it is
// not there; nothing happens with checkpoint_path= or without world=.
void WriteSavesReadme(const ServerConfig& config);
// What a server does about its saves before it reads the world: moves the
// old files, writes the README. When the saves folder cannot be made or the
// live checkpoint could not be moved into it, the server stays with the
// files beside the world for this run (config.checkpointPath is set to the
// old name) and says so: a prison is never started over because a folder
// could not be written. Resource data that could not be moved is read where
// it is for this run (config.resourceDataPath is set to the old folder).
// Lines for the log go to notes.
void PrepareSaves(ServerConfig& config, std::vector<std::string>& notes);

// A world from a stock save block (the compressed FullSave a simulator
// streams through RPC 3): decoded and checked, and served as these exact
// bytes.
bool WorldFromStockBlock(const std::vector<uint8_t>& block, uint32_t contentMask, ServerWorld& out,
                         std::string& error);

// Checkpoint file: "PMPCKPT1", the content mask (u32 little endian), then the
// stock block. Written through a temporary file; the file it replaces is
// kept as PreviousCheckpointPath says.
bool SaveCheckpoint(const ServerWorld& world, const std::filesystem::path& path, SaveLayout layout,
                    std::string& error);
bool LoadCheckpoint(const std::filesystem::path& path, ServerWorld& out, std::string& error);

// The room's speed and who set it when, kept beside the checkpoint (speed.txt
// in the saves folder, PATH.speed with checkpoint_path=), so a paused room is
// still paused after a restart. Load gives normal speed without a readable
// file.
struct RoomSpeed {
    int32_t speed = 1;
    uint64_t sinceUnixSeconds = 0;
    std::string by;
};
bool SaveRoomSpeed(const std::filesystem::path& checkpoint, SaveLayout layout, const RoomSpeed& room);
RoomSpeed LoadRoomSpeed(const std::filesystem::path& checkpoint, SaveLayout layout);

// Writes the world as a .prison file through a temporary file and a rename.
bool SaveServerWorld(const ServerWorld& world, const std::filesystem::path& path, size_t& skippedData,
                     std::string& error);

} // namespace prisonmp
