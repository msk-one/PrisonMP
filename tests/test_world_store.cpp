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
