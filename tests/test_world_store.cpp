#include "test_support.h"

#include "operator_console.h"
#include "world_store.h"

#include "prisonmp/config.h"

#include <filesystem>
#include <fstream>
#include <string>

namespace {

std::filesystem::path TempWorld(const char* name, const std::string& text) {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return path;
}

const char kTinySave[] =
    "Version              The_Jailhouse_1.02  \r\n"
    "ObjectId.next        3  \r\n"
    "BEGIN Cells      \r\n"
    "    BEGIN \"0 0\"        Mat Sand  Con 0.0000000  END\r\n"
    "END\r\n"
    "BEGIN Objects    \r\n"
    "    BEGIN \"[i 1]\"      Id.i 1  Type Prisoner  END\r\n"
    "END\r\n";

} // namespace

PRISONMP_TEST(config_world_and_content_mask) {
    prisonmp::ServerConfig config;
    std::string error;
    Check(prisonmp::ParseServerConfig("config_version=1\nworld=worlds/big prison.prison\ncontent_mask=0x0105\n", config,
                                      error));
    Check(config.worldPath == "worlds/big prison.prison" && config.contentMask == 0x0105);
    Check(prisonmp::ParseServerConfig("config_version=1\ncontent_mask=32767\n", config, error) &&
          config.contentMask == 0x7fff);
    Check(!prisonmp::ParseServerConfig("config_version=1\ncontent_mask=32768\n", config, error));
    Check(!prisonmp::ParseServerConfig("config_version=1\ncontent_mask=0x\n", config, error));
    Check(!prisonmp::ParseServerConfig("config_version=1\ncontent_mask=-1\n", config, error));
    Check(!prisonmp::ParseServerConfig("config_version=1\nworld=\n", config, error));
}

PRISONMP_TEST(console_parses_world_commands) {
    prisonmp::OperatorCommand command;
    std::string error;
    Check(prisonmp::ParseOperatorCommand("world", command, error) &&
          command.kind == prisonmp::OperatorCommandKind::World);
    Check(prisonmp::ParseOperatorCommand("world save saves/backup 1.prison\r", command, error) &&
          command.kind == prisonmp::OperatorCommandKind::WorldSave && command.text == "saves/backup 1.prison");
    Check(prisonmp::ParseOperatorCommand("world reset", command, error) &&
          command.kind == prisonmp::OperatorCommandKind::WorldReset);
    Check(!prisonmp::ParseOperatorCommand("world reset now", command, error));
    Check(prisonmp::ParseOperatorCommand("world list", command, error) &&
          command.kind == prisonmp::OperatorCommandKind::WorldList);
    Check(prisonmp::ParseOperatorCommand("world load Snowy Fort 2.prison", command, error) &&
          command.kind == prisonmp::OperatorCommandKind::WorldLoad && command.text == "Snowy Fort 2.prison");
    for (const char* bad : {"world load", "world load ", "world load ../secret", "world load a/b", "world load a\\b",
                            "world load .hidden", "world load a..b"}) {
        Check(!prisonmp::ParseOperatorCommand(bad, command, error));
    }
    Check(!prisonmp::ParseOperatorCommand("world load " + std::string(65, 'a'), command, error));
    // "world map" takes the same names and is another command.
    Check(prisonmp::ParseOperatorCommand("world map Snowy Fort 2.prison", command, error) &&
          command.kind == prisonmp::OperatorCommandKind::WorldMap && command.text == "Snowy Fort 2.prison");
    for (const char* bad : {"world map", "world map ", "world map ../secret", "world map a/b", "world maps a",
                            "world mapa", "world map .hidden"}) {
        Check(!prisonmp::ParseOperatorCommand(bad, command, error));
    }
    Check(!prisonmp::ParseOperatorCommand("world map ", command, error) &&
          error.find("world map needs the name of a prison") == 0);
    Check(!prisonmp::ParseOperatorCommand("world save", command, error));
    Check(!prisonmp::ParseOperatorCommand("world save ", command, error));
    Check(!prisonmp::ParseOperatorCommand("world saved x", command, error));
    Check(!prisonmp::ParseOperatorCommand("world save " + std::string(261, 'a'), command, error));
}

PRISONMP_TEST(world_store_loads_and_saves_a_prison) {
    const std::filesystem::path path = TempWorld("prisonmp_test_world.prison", kTinySave);
    prisonmp::ServerConfig config;
    config.worldPath = path.string();
    config.contentMask = 4;
    prisonmp::ServerWorld world;
    std::string error;
    Check(prisonmp::LoadServerWorld(config, world, error));
    Check(world.Loaded() && world.contentMask == 4);
    Check(world.stats.directories == 5 && world.stats.data == 6);
    Check(world.snapshot.chunks.size() == 1);

    const std::filesystem::path saved = std::filesystem::temp_directory_path() / "prisonmp_test_world_saved.prison";
    size_t skipped = 99;
    Check(prisonmp::SaveServerWorld(world, saved, skipped, error) && skipped == 0);
    prisonmp::ServerConfig again = config;
    again.worldPath = saved.string();
    prisonmp::ServerWorld reloaded;
    Check(prisonmp::LoadServerWorld(again, reloaded, error));
    Check(reloaded.snapshot.sha256 == world.snapshot.sha256);
    std::filesystem::remove(path);
    std::filesystem::remove(saved);
}

// "world map": the file's map in a new prison, also when a checkpoint of the
// played prison lies next to it.
PRISONMP_TEST(world_store_loads_only_the_map_of_a_prison) {
    const std::filesystem::path path = TempWorld("prisonmp_test_map_world.prison", kTinySave);
    prisonmp::ServerConfig config;
    config.worldPath = path.string();
    prisonmp::ServerWorld whole;
    std::string error;
    Check(prisonmp::LoadServerWorld(config, whole, error) && whole.Loaded());
    const std::filesystem::path checkpoint = prisonmp::CheckpointPathFor(config);
    Check(prisonmp::SaveCheckpoint(whole, checkpoint, error));

    prisonmp::ServerWorld map;
    prisonmp::MapImportReport report;
    Check(prisonmp::LoadServerWorld(config, map, error, &report));
    Check(map.Loaded() && map.source == "file" && map.snapshot.sha256 != whole.snapshot.sha256);
    Check(report.people == 1 && report.objectsKept == 0);
    Check(map.root.FindSubdir("Objects") != nullptr && map.root.FindSubdir("Objects")->subdirs.empty());
    Check(map.root.FindSubdir("Cells") != nullptr && map.root.FindSubdir("Cells")->subdirs.size() == 1);
    Check(map.root.FindSubdir("Finance") != nullptr && map.root.FindSubdir("Research") != nullptr);
    Check(map.stats.directories > 500 && map.stats.directories == prisonmp::CountDirectory(map.root).directories);

    const std::filesystem::path foreign = TempWorld("prisonmp_test_map_foreign.prison", "Name value\n");
    config.worldPath = foreign.string();
    Check(!prisonmp::LoadServerWorld(config, map, error, &report) &&
          error.find("not a Prison Architect save") != std::string::npos);
    std::filesystem::remove(path);
    std::filesystem::remove(checkpoint);
    std::filesystem::remove(foreign);
}

PRISONMP_TEST(world_store_rejects_missing_or_foreign_files) {
    prisonmp::ServerConfig config;
    prisonmp::ServerWorld world;
    std::string error;
    Check(prisonmp::LoadServerWorld(config, world, error) && !world.Loaded());
    config.worldPath = (std::filesystem::temp_directory_path() / "prisonmp_no_such_world.prison").string();
    Check(!prisonmp::LoadServerWorld(config, world, error) && error.find("cannot read world") == 0);
    const std::filesystem::path foreign = TempWorld("prisonmp_test_foreign.prison", "Name value\n");
    config.worldPath = foreign.string();
    Check(!prisonmp::LoadServerWorld(config, world, error) && error.find("not a Prison Architect save") != std::string::npos);
    std::filesystem::remove(foreign);
    size_t skipped = 0;
    Check(!prisonmp::SaveServerWorld(world, foreign, skipped, error));
}

PRISONMP_TEST(config_checkpoint_seconds_and_path) {
    prisonmp::ServerConfig config;
    std::string error;
    Check(prisonmp::ParseServerConfig("config_version=1\n", config, error));
    Check(config.checkpointSeconds == 300 && config.checkpointPath.empty());
    Check(prisonmp::ParseServerConfig("config_version=1\ncheckpoint_seconds=0\ncheckpoint_path=saves/live.checkpoint\n",
                                      config, error));
    Check(config.checkpointSeconds == 0 && config.checkpointPath == "saves/live.checkpoint");
    Check(prisonmp::ParseServerConfig("config_version=1\ncheckpoint_seconds=86400\n", config, error));
    Check(!prisonmp::ParseServerConfig("config_version=1\ncheckpoint_seconds=86401\n", config, error));
    Check(!prisonmp::ParseServerConfig("config_version=1\ncheckpoint_seconds=-1\n", config, error));
    Check(!prisonmp::ParseServerConfig("config_version=1\ncheckpoint_path=\n", config, error));

    prisonmp::ServerConfig paths;
    Check(prisonmp::CheckpointPathFor(paths).empty());
    paths.worldPath = "worlds/default.prison";
    Check(prisonmp::CheckpointPathFor(paths) == std::filesystem::path("worlds/default.prison.checkpoint"));
    paths.checkpointPath = "live.checkpoint";
    Check(prisonmp::CheckpointPathFor(paths) == std::filesystem::path("live.checkpoint"));
}

PRISONMP_TEST(console_parses_checkpoint) {
    prisonmp::OperatorCommand command;
    std::string error;
    Check(prisonmp::ParseOperatorCommand("checkpoint\r", command, error) &&
          command.kind == prisonmp::OperatorCommandKind::Checkpoint);
    Check(!prisonmp::ParseOperatorCommand("checkpoint now", command, error));
}

// The room's speed outlives a restart, and a file that is damaged or from a
// later release never leaves a server at a speed it does not know.
PRISONMP_TEST(world_store_keeps_the_room_speed_beside_the_checkpoint) {
    const std::filesystem::path checkpoint = std::filesystem::temp_directory_path() / "prisonmp_test_speed.checkpoint";
    std::filesystem::path file = checkpoint;
    file += ".speed";
    std::filesystem::remove(file);
    Check(prisonmp::LoadRoomSpeed(checkpoint).speed == 1);
    Check(prisonmp::SaveRoomSpeed(checkpoint, {0, 1798217000, "the console"}));
    const prisonmp::RoomSpeed paused = prisonmp::LoadRoomSpeed(checkpoint);
    Check(paused.speed == 0 && paused.sinceUnixSeconds == 1798217000 && paused.by == "the console");
    Check(prisonmp::SaveRoomSpeed(checkpoint, {2, 1798217001, ""}));
    Check(prisonmp::LoadRoomSpeed(checkpoint).speed == 2 && prisonmp::LoadRoomSpeed(checkpoint).by.empty());
    for (const char* bad : {"", "9 1 x", "-1 1 x", "fast", "0"}) {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << bad;
        Check(prisonmp::LoadRoomSpeed(checkpoint).speed == 1);
    }
    std::filesystem::remove(file);
}

PRISONMP_TEST(world_store_checkpoint_round_trip_and_boot_preference) {
    const std::filesystem::path path = TempWorld("prisonmp_test_checkpoint_world.prison", kTinySave);
    prisonmp::ServerConfig config;
    config.worldPath = path.string();
    const std::filesystem::path checkpoint = prisonmp::CheckpointPathFor(config);
    std::filesystem::path previous = checkpoint;
    previous += ".prev";
    std::filesystem::remove(checkpoint);
    std::filesystem::remove(previous);
    prisonmp::ServerWorld file;
    std::string error;
    Check(prisonmp::LoadServerWorld(config, file, error) && file.source == "file" && file.note.empty());

    // A simulator's stream: the stock block of the file world, mask 0x0102.
    prisonmp::ServerWorld streamed;
    Check(prisonmp::WorldFromStockBlock(file.snapshot.block, 0x0102, streamed, error));
    Check(streamed.source == "checkpoint" && streamed.contentMask == 0x0102);
    Check(streamed.snapshot.sha256 == file.snapshot.sha256 && streamed.snapshot.chunks.size() == 1);
    Check(streamed.stats.directories == file.stats.directories);
    Check(prisonmp::SaveCheckpoint(streamed, checkpoint, error));
    Check(!std::filesystem::exists(previous));
    Check(prisonmp::SaveCheckpoint(streamed, checkpoint, error) && std::filesystem::exists(previous));

    prisonmp::ServerWorld booted;
    Check(prisonmp::LoadServerWorld(config, booted, error));
    Check(booted.source == "checkpoint" && booted.contentMask == 0x0102 && booted.path == checkpoint);
    Check(booted.snapshot.sha256 == file.snapshot.sha256);

    // A damaged checkpoint falls back to the world file with a note.
    {
        std::ofstream damaged(checkpoint, std::ios::binary | std::ios::trunc);
        damaged << "PMPCKPT1\x02\x01\x00\x00not zlib";
    }
    prisonmp::ServerWorld fallback;
    Check(prisonmp::LoadServerWorld(config, fallback, error));
    Check(fallback.source == "file" && fallback.note.find("not used") != std::string::npos);
    Check(!prisonmp::WorldFromStockBlock({1, 2, 3}, 0, streamed, error));
    std::filesystem::remove(checkpoint);
    std::filesystem::remove(previous);
    std::filesystem::remove(path);
}

namespace {

const char kFailedSave[] =
    "Version              The_Jailhouse_1.02  \r\n"
    "ObjectId.next        3  \r\n"
    "FailureConditions    true  \r\n"
    "BEGIN Cells      \r\n"
    "    BEGIN \"0 0\"        Mat Sand  Con 0.0000000  END\r\n"
    "END\r\n"
    "BEGIN Objects    \r\n"
    "    BEGIN \"[i 1]\"      Id.i 1  Type Prisoner  END\r\n"
    "END\r\n"
    "BEGIN Victory    \r\n"
    "    FailureCondition     14  \r\n"
    "    RecentDeath.x        37.63750  \r\n"
    "    BEGIN Conditions \r\n"
    "        BEGIN Riot       END\r\n"
    "        BEGIN TooManyDeaths Value 1  State Warning  END\r\n"
    "    END\r\n"
    "END\r\n"
    "BEGIN AdviserSystem \r\n"
    "    BEGIN PlayedMessageHashes Size 0  END\r\n"
    "    BEGIN Speeches   \r\n"
    "        Size                 5  \r\n"
    "        BEGIN \"[i 0]\"      AdvisorId 2  CaptionId grant_intro  IsIncoming false  IsSurvey false  END\r\n"
    "        BEGIN \"[i 1]\"      AdvisorId 1  CaptionId (empty)  IsIncoming true  IsSurvey false  END\r\n"
    "        BEGIN \"[i 2]\"      AdvisorId 1  CaptionId victory_adviserwarning_Riot1  IsIncoming false  IsSurvey false  END\r\n"
    "        BEGIN \"[i 3]\"      AdvisorId 1  CaptionId (empty)  IsIncoming true  IsSurvey false  END\r\n"
    "        BEGIN \"[i 4]\"      AdvisorId 1  CaptionId victory_advisernotice_Riot1  IsIncoming false  IsSurvey false  END\r\n"
    "    END\r\n"
    "END\r\n";

// The adviser's queued speeches as "caption/incoming" in order, and whether
// Size and the "[i N]" names agree with them.
std::string QueuedSpeeches(const prisonmp::Directory& root, bool& consistent) {
    consistent = false;
    const prisonmp::Directory* adviser = root.FindSubdir("AdviserSystem");
    const prisonmp::Directory* speeches = adviser ? adviser->FindSubdir("Speeches") : nullptr;
    if (speeches == nullptr) {
        return "none";
    }
    const prisonmp::DirectoryData* size = speeches->FindData("Size");
    consistent = size != nullptr && size->type == prisonmp::DirectoryType::Int &&
                 size->intValue == static_cast<int32_t>(speeches->subdirs.size());
    std::string out;
    for (size_t i = 0; i < speeches->subdirs.size(); ++i) {
        const prisonmp::Directory& speech = speeches->subdirs[i];
        consistent = consistent && speech.name == "[i " + std::to_string(i) + "]";
        const prisonmp::DirectoryData* caption = speech.FindData("CaptionId");
        const prisonmp::DirectoryData* incoming = speech.FindData("IsIncoming");
        out += (out.empty() ? "" : " ") + (caption ? caption->stringValue : std::string("?")) + "/" +
               (incoming && incoming->boolValue ? "in" : "out");
    }
    return out;
}

prisonmp::Directory SnapshotRoot(const prisonmp::ServerWorld& world) {
    std::vector<uint8_t> raw;
    prisonmp::Directory root;
    std::string error;
    Check(prisonmp::DecompressStockBlock(world.snapshot.block, raw, error));
    Check(prisonmp::DeserializeDirectoryBinary(raw.data(), raw.size(), root, error));
    return root;
}

bool FailureConditionsOff(const prisonmp::Directory& root) {
    const prisonmp::DirectoryData* flag = root.FindData("FailureConditions");
    const prisonmp::Directory* victory = root.FindSubdir("Victory");
    return (flag == nullptr || (flag->type == prisonmp::DirectoryType::Bool && !flag->boolValue)) &&
           (victory == nullptr || victory->FindData("FailureCondition") == nullptr);
}

bool FailedAsSaved(const prisonmp::Directory& root) {
    const prisonmp::DirectoryData* flag = root.FindData("FailureConditions");
    const prisonmp::Directory* victory = root.FindSubdir("Victory");
    const prisonmp::DirectoryData* failure = victory ? victory->FindData("FailureCondition") : nullptr;
    return flag != nullptr && flag->type == prisonmp::DirectoryType::Bool && flag->boolValue &&
           failure != nullptr && failure->type == prisonmp::DirectoryType::Int && failure->intValue == 14;
}

} // namespace

PRISONMP_TEST(world_store_switches_failure_conditions_off_by_default) {
    const std::filesystem::path path = TempWorld("prisonmp_test_failed_world.prison", kFailedSave);
    prisonmp::ServerConfig config;
    config.worldPath = path.string();
    std::filesystem::remove(prisonmp::CheckpointPathFor(config));
    prisonmp::ServerWorld world;
    std::string error;
    Check(prisonmp::LoadServerWorld(config, world, error));
    Check(world.clearedFailure == 14);
    Check(world.root.FindData("FailureConditions") != nullptr);
    Check(FailureConditionsOff(world.root) && FailureConditionsOff(SnapshotRoot(world)));
    // Only the failure itself goes: the rest of Victory stays as saved.
    const prisonmp::Directory served = SnapshotRoot(world);
    const prisonmp::Directory* victory = served.FindSubdir("Victory");
    Check(victory != nullptr && victory->FindData("RecentDeath.x") != nullptr);
    Check(victory != nullptr && victory->FindSubdir("Conditions") != nullptr);

    // A save without the key already has them off (the game's default) and
    // is served unchanged.
    const std::filesystem::path tiny = TempWorld("prisonmp_test_tiny_world.prison", kTinySave);
    config.worldPath = tiny.string();
    std::filesystem::remove(prisonmp::CheckpointPathFor(config));
    Check(prisonmp::LoadServerWorld(config, world, error));
    prisonmp::Directory tinyRoot;
    prisonmp::WorldSnapshot tinySnapshot;
    Check(prisonmp::ParsePlainTextDirectory(kTinySave, tinyRoot, error));
    Check(prisonmp::BuildWorldSnapshot(tinyRoot, tinySnapshot, error));
    Check(world.clearedFailure == -1 && world.snapshot.sha256 == tinySnapshot.sha256);
    Check(SnapshotRoot(world).FindData("FailureConditions") == nullptr);
    std::filesystem::remove(tiny);
    std::filesystem::remove(path);
}

// A save names the mods it was made with. A game that has them would switch
// to them and drop out of the session, so the served world names the
// server's own set.
PRISONMP_TEST(world_store_names_the_servers_mods_in_the_world) {
    const std::string save = std::string(kTinySave) +
                             "BEGIN Mods       \n"
                             "    BEGIN Mod        Name \"Somebody's Mod\"  FileID F111  END\n"
                             "    BEGIN Mod        Name Other  FileID F222  END\n"
                             "END\n";
    const std::filesystem::path path = TempWorld("prisonmp_test_modded_world.prison", save.c_str());
    prisonmp::ServerConfig config;
    config.worldPath = path.string();
    std::filesystem::remove(prisonmp::CheckpointPathFor(config));
    prisonmp::ServerWorld world;
    std::string error;
    Check(prisonmp::LoadServerWorld(config, world, error));
    Check(SnapshotRoot(world).FindSubdir("Mods") != nullptr);

    // A server without mods serves it without the section.
    bool changed = false;
    Check(prisonmp::SetWorldMods(world, prisonmp::ModManifest{}, changed, error) && changed);
    Check(world.root.FindSubdir("Mods") == nullptr && SnapshotRoot(world).FindSubdir("Mods") == nullptr);
    const std::string without = world.snapshot.sha256;
    Check(prisonmp::SetWorldMods(world, prisonmp::ModManifest{}, changed, error) && !changed);
    Check(world.snapshot.sha256 == without);

    // A server with mods names its own: a Workshop item by its id, a folder
    // of the owner's by its name only.
    prisonmp::ModManifest mods;
    prisonmp::ModEntry workshop;
    workshop.name = "437608858";
    workshop.gameName = "CCTV Camera Arrows";
    prisonmp::ModEntry local;
    local.name = "my-mod";
    local.gameName = "My Mod";
    mods.mods = {workshop, local};
    Check(prisonmp::SetWorldMods(world, mods, changed, error) && changed);
    const prisonmp::Directory served = SnapshotRoot(world);
    const prisonmp::Directory* section = served.FindSubdir("Mods");
    Check(section != nullptr && section->subdirs.size() == 2);
    Check(section->subdirs[0].name == "Mod" && section->subdirs[0].FindData("Name")->stringValue == "CCTV Camera Arrows");
    Check(section->subdirs[0].FindData("FileID")->stringValue == "F437608858");
    Check(section->subdirs[1].FindData("Name")->stringValue == "My Mod" && section->subdirs[1].FindData("FileID") == nullptr);
    Check(prisonmp::SetWorldMods(world, mods, changed, error) && !changed);
    // The rest of the prison is as it was.
    Check(served.FindSubdir("Cells") != nullptr && served.FindSubdir("Objects") != nullptr);
    std::filesystem::remove(path);
}

PRISONMP_TEST(world_store_keeps_the_worlds_failure_conditions_when_asked) {
    const std::filesystem::path path = TempWorld("prisonmp_test_failed_world_kept.prison", kFailedSave);
    prisonmp::ServerConfig config;
    config.worldPath = path.string();
    config.failureConditions = true;
    std::filesystem::remove(prisonmp::CheckpointPathFor(config));
    prisonmp::ServerWorld world;
    std::string error;
    Check(prisonmp::LoadServerWorld(config, world, error));
    Check(world.clearedFailure == -1);
    Check(FailedAsSaved(world.root) && FailedAsSaved(SnapshotRoot(world)));
    bool consistent = false;
    Check(QueuedSpeeches(SnapshotRoot(world), consistent) ==
          "grant_intro/out /in victory_adviserwarning_Riot1/out /in victory_advisernotice_Riot1/out");
    Check(consistent && world.clearedCalls == 0);
    std::filesystem::remove(path);
}

// The game queues its CEO's riot warning and the "contract revoked" call as
// adviser speeches, each behind an incoming-call ring; a world brought back
// from failure keeps every other speech.
PRISONMP_TEST(world_store_drops_the_failure_calls_the_game_queued) {
    const std::filesystem::path path = TempWorld("prisonmp_test_failed_world_calls.prison", kFailedSave);
    prisonmp::ServerConfig config;
    config.worldPath = path.string();
    std::filesystem::remove(prisonmp::CheckpointPathFor(config));
    prisonmp::ServerWorld world;
    std::string error;
    Check(prisonmp::LoadServerWorld(config, world, error));
    Check(world.clearedFailure == 14 && world.clearedCalls == 2);
    bool consistent = false;
    Check(QueuedSpeeches(world.root, consistent) == "grant_intro/out" && consistent);
    Check(QueuedSpeeches(SnapshotRoot(world), consistent) == "grant_intro/out" && consistent);

    // Nothing else queued: nothing changes.
    const std::filesystem::path tiny = TempWorld("prisonmp_test_tiny_world_calls.prison", kTinySave);
    config.worldPath = tiny.string();
    std::filesystem::remove(prisonmp::CheckpointPathFor(config));
    Check(prisonmp::LoadServerWorld(config, world, error));
    Check(world.clearedCalls == 0 && QueuedSpeeches(world.root, consistent) == "none");

    // Other speeches only: the world is served as saved.
    const std::string calmText = std::string(kTinySave) +
        "BEGIN AdviserSystem \r\n"
        "    BEGIN Speeches   \r\n"
        "        Size                 2  \r\n"
        "        BEGIN \"[i 0]\"      AdvisorId 1  CaptionId (empty)  IsIncoming true  IsSurvey false  END\r\n"
        "        BEGIN \"[i 1]\"      AdvisorId 2  CaptionId grant_intro  IsIncoming false  IsSurvey false  END\r\n"
        "    END\r\n"
        "END\r\n";
    const std::filesystem::path calm = TempWorld("prisonmp_test_calm_world_calls.prison", calmText);
    config.worldPath = calm.string();
    std::filesystem::remove(prisonmp::CheckpointPathFor(config));
    Check(prisonmp::LoadServerWorld(config, world, error));
    prisonmp::Directory calmRoot;
    prisonmp::WorldSnapshot calmSnapshot;
    Check(prisonmp::ParsePlainTextDirectory(calmText, calmRoot, error));
    Check(prisonmp::BuildWorldSnapshot(calmRoot, calmSnapshot, error));
    Check(world.clearedCalls == 0 && world.snapshot.sha256 == calmSnapshot.sha256);
    Check(QueuedSpeeches(SnapshotRoot(world), consistent) == "/in grant_intro/out" && consistent);
    std::filesystem::remove(calm);
    std::filesystem::remove(tiny);
    std::filesystem::remove(path);
}

// A checkpoint the simulator saved after the prison failed boots playable.
PRISONMP_TEST(world_store_brings_a_failed_checkpoint_back) {
    const std::filesystem::path path = TempWorld("prisonmp_test_failed_checkpoint.prison", kFailedSave);
    prisonmp::ServerConfig config;
    config.worldPath = path.string();
    config.failureConditions = true;
    const std::filesystem::path checkpoint = prisonmp::CheckpointPathFor(config);
    std::filesystem::path previous = checkpoint;
    previous += ".prev";
    std::filesystem::remove(checkpoint);
    std::filesystem::remove(previous);
    prisonmp::ServerWorld failed;
    std::string error;
    Check(prisonmp::LoadServerWorld(config, failed, error));
    prisonmp::ServerWorld streamed;
    Check(prisonmp::WorldFromStockBlock(failed.snapshot.block, 0x0102, streamed, error));
    Check(prisonmp::SaveCheckpoint(streamed, checkpoint, error));

    prisonmp::ServerWorld kept;
    Check(prisonmp::LoadServerWorld(config, kept, error) && kept.source == "checkpoint");
    Check(kept.snapshot.sha256 == failed.snapshot.sha256 && FailedAsSaved(SnapshotRoot(kept)));

    config.failureConditions = false;
    prisonmp::ServerWorld booted;
    Check(prisonmp::LoadServerWorld(config, booted, error));
    Check(booted.source == "checkpoint" && booted.contentMask == 0x0102 && booted.note.empty());
    Check(booted.clearedFailure == 14 && booted.clearedCalls == 2 && booted.snapshot.sha256 != failed.snapshot.sha256);
    Check(FailureConditionsOff(booted.root) && FailureConditionsOff(SnapshotRoot(booted)));
    Check(!booted.snapshot.chunks.empty() && booted.snapshot.chunks.front().size() == booted.snapshot.block.size());
    // Two calls and their two rings are the only directories that go.
    Check(booted.stats.directories + 4 == failed.stats.directories);

    // Once off, the checkpoint the simulator saves back is served as is.
    prisonmp::ServerWorld again;
    Check(prisonmp::WorldFromStockBlock(booted.snapshot.block, 0x0102, again, error));
    Check(prisonmp::SaveCheckpoint(again, checkpoint, error));
    prisonmp::ServerWorld rebooted;
    Check(prisonmp::LoadServerWorld(config, rebooted, error));
    Check(rebooted.clearedFailure == -1 && rebooted.snapshot.sha256 == booted.snapshot.sha256);
    std::filesystem::remove(checkpoint);
    std::filesystem::remove(previous);
    std::filesystem::remove(path);
}

namespace {

int32_t WorldMode(const prisonmp::Directory& root, const char* key) {
    const prisonmp::DirectoryData* value = root.FindData(key);
    return value && value->type == prisonmp::DirectoryType::Int ? value->intValue : -1;
}

int32_t WorldSwitch(const prisonmp::Directory& root, const char* key) {
    const prisonmp::DirectoryData* value = root.FindData(key);
    return value && value->type == prisonmp::DirectoryType::Bool ? (value->boolValue ? 1 : 0) : -1;
}

} // namespace

PRISONMP_TEST(world_store_sets_only_the_world_options_server_conf_names) {
    const std::string save = std::string("EnabledGangs         false  \r\nStaffNeeds           true  \r\n") + kTinySave;
    const std::filesystem::path path = TempWorld("prisonmp_test_options_world.prison", save.c_str());
    prisonmp::ServerConfig config;
    config.worldPath = path.string();
    const std::filesystem::path checkpoint = prisonmp::CheckpointPathFor(config);
    std::filesystem::path previous = checkpoint;
    previous += ".prev";
    std::filesystem::remove(checkpoint);
    std::filesystem::remove(previous);
    prisonmp::ServerWorld world;
    std::string error;

    // Nothing set: the world as it was saved.
    Check(prisonmp::LoadServerWorld(config, world, error));
    Check(WorldSwitch(SnapshotRoot(world), "StaffNeeds") == 1 && WorldMode(SnapshotRoot(world), "GangsMode") == -1);
    Check(WorldSwitch(SnapshotRoot(world), "EnabledGangs") == 0);

    // The older name of a set option goes, because the game reads it last.
    config.worldOptions.gangs = true;
    config.worldOptions.staffNeeds = false;
    config.worldOptions.weather = true;
    config.worldOptions.cheats = true;
    Check(prisonmp::LoadServerWorld(config, world, error));
    prisonmp::Directory served = SnapshotRoot(world);
    Check(WorldSwitch(served, "CheatsEnabled") == 1);
    Check(WorldMode(served, "GangsMode") == 1 && served.FindData("EnabledGangs") == nullptr);
    Check(WorldSwitch(served, "StaffNeeds") == 0);
    Check(WorldMode(served, "WeatherMode") == 1 && WorldSwitch(served, "EnabledTemperature") == 1);
    Check(served.FindData("EscapePlans") == nullptr && served.FindData("UnlimitedFunds") == nullptr);
    Check(prisonmp::DescribeWorldOptions(served) ==
          "gangs=1 staff-needs=0 escape-plans=0 events=0 continuous-intake=0 fog-of-war=0 weather=1 unlimited-funds=0 "
          "cheats=1");

    // They hold for a checkpoint too, which then loads unchanged.
    prisonmp::ServerWorld live;
    Check(prisonmp::WorldFromStockBlock(world.snapshot.block, 0, live, error));
    Check(prisonmp::SaveCheckpoint(live, checkpoint, error));
    prisonmp::ServerWorld again;
    Check(prisonmp::LoadServerWorld(config, again, error));
    Check(again.source == "checkpoint" && again.snapshot.sha256 == world.snapshot.sha256);
    config.worldOptions.gangs = false;
    Check(prisonmp::LoadServerWorld(config, again, error));
    Check(again.source == "checkpoint" && WorldMode(SnapshotRoot(again), "GangsMode") == 0);

    // On keeps a mode the world already has.
    std::filesystem::remove(checkpoint);
    const std::string enhanced = std::string("GangsMode            3  \r\n") + kTinySave;
    const std::filesystem::path other = TempWorld("prisonmp_test_options_mode.prison", enhanced.c_str());
    config.worldPath = other.string();
    config.worldOptions = {};
    config.worldOptions.gangs = true;
    std::filesystem::remove(prisonmp::CheckpointPathFor(config));
    Check(prisonmp::LoadServerWorld(config, again, error));
    Check(WorldMode(SnapshotRoot(again), "GangsMode") == 3);
    std::filesystem::remove(previous);
    std::filesystem::remove(other);
    std::filesystem::remove(path);
}
