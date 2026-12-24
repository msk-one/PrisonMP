#include "integration_support.h"
#include "test_support.h"
#include "zip_writer.h"

#include "prisonmp/crypto.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

// Mod sync through the real server and connector: the manifest after the
// hello, missing files pulled in batches and paced on Bulk, the session held
// until the game reports the set active, the content cache reused on the
// next join, the player's own folder of the same name set aside, and every
// refusal (restart needed, failed install, another set, missing folder).
// A workshop item is fetched by the server from a mirror of Steam's API and
// CDN, and a player takes the files that match from the item's zip.

namespace {

namespace fs = std::filesystem;

constexpr const char* kListenHost = "127.0.0.1";
constexpr uint16_t kListenPort = 27154;
constexpr uint16_t kRelayPort = 27156;
constexpr uint32_t kConnectorTimeoutMs = 60000;

[[noreturn]] void Fail(const std::string& message) {
    throw std::runtime_error(message);
}

std::string Tail(const std::string& text, size_t maxChars = 1200) {
    return text.size() <= maxChars ? text : text.substr(text.size() - maxChars);
}

void WriteFile(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    Check(out.good());
}

std::string ReadFile(const fs::path& path) {
    return prisonmp::test::ReadTextFile(path);
}

std::string HexOf(const std::string& bytes) {
    return prisonmp::Sha256Hex(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

struct Fixture {
    fs::path dir;
    fs::path mods;
    fs::path configPath;
    fs::path logPath;
    fs::path outPath;
    std::string big;
    prisonmp::test::ChildProcess server;
};

// alpha: a 3 MB file, 300 small files (more than one request batch), an
// empty file; "Beta Mod": a name with a space.
void PrepareMods(Fixture& fixture, const std::string& name, const std::string& modsLine) {
    fixture.dir = prisonmp::test::MakeTestDir(name);
    fixture.mods = fixture.dir / "server-mods";
    fixture.configPath = fixture.dir / "server.conf";
    fixture.logPath = fixture.dir / "server.log";
    fixture.outPath = fixture.dir / "server-stdout.log";
    fixture.big.resize(3 * 1024 * 1024 + 123);
    uint32_t state = 0x1234567u;
    for (char& c : fixture.big) {
        state = state * 1664525u + 1013904223u;
        c = static_cast<char>(state >> 24);
    }
    WriteFile(fixture.mods / "alpha" / "manifest.txt", "Name Alpha\n");
    WriteFile(fixture.mods / "alpha" / "data" / "big.bin", fixture.big);
    WriteFile(fixture.mods / "alpha" / "data" / "empty.txt", "");
    for (int i = 0; i < 300; ++i) {
        WriteFile(fixture.mods / "alpha" / "data" / "small" / ("f" + std::to_string(i) + ".txt"),
                  "small file " + std::to_string(i) + "\n");
    }
    WriteFile(fixture.mods / "Beta Mod" / "manifest.txt", "Name Beta\n");
    std::ofstream out(fixture.configPath, std::ios::trunc);
    out << "config_version=1\nserver_name=PrisonMP-Mods\n";
    out << "listen_host=" << kListenHost << "\nlisten_port=" << kListenPort << "\n";
    out << "max_players=8\nmode=standalone\nsync_check_seconds=0\nlog_path=" << fixture.logPath.string() << "\n";
    out << "mod_root=" << fixture.mods.string() << "\n";
    out << modsLine;
    Check(out.good());
}

void StartServer(Fixture& fixture) {
    std::string error;
    Check(fixture.server.Start(prisonmp::test::ServerExecutable(), {"--config", fixture.configPath.string()},
                               fixture.outPath, true, error));
    if (!prisonmp::test::WaitForFileContent(fixture.logPath, "event=server-listen", 15000)) {
        Fail("server did not listen:\n" + Tail(ReadFile(fixture.outPath)));
    }
}

std::string StopServer(Fixture& fixture) {
    fixture.server.Terminate();
    return ReadFile(fixture.logPath);
}

struct ConnectorRun {
    uint32_t exitCode = 0;
    std::string output;
};

ConnectorRun RunConnector(const Fixture& fixture, const std::string& tag, std::vector<std::string> extra) {
    std::vector<std::string> args = {"--host", kListenHost, "--port", std::to_string(kListenPort), "--name", tag};
    args.insert(args.end(), extra.begin(), extra.end());
    const fs::path outPath = fixture.dir / (tag + ".log");
    prisonmp::test::ChildProcess process;
    std::string error;
    Check(process.Start(prisonmp::test::ConnectorExecutable(), args, outPath, false, error));
    ConnectorRun run;
    if (!process.WaitExit(kConnectorTimeoutMs, run.exitCode)) {
        process.Terminate();
        Fail("connector " + tag + " did not exit:\n" + Tail(ReadFile(outPath)));
    }
    run.output = ReadFile(outPath);
    return run;
}

void Expect(const ConnectorRun& run, const std::string& tag, uint32_t exitCode,
            const std::vector<std::string>& present, const std::vector<std::string>& absent = {}) {
    if (run.exitCode != exitCode) {
        Fail("connector " + tag + " exit " + std::to_string(run.exitCode) + ":\n" + Tail(run.output));
    }
    for (const std::string& needle : present) {
        if (run.output.find(needle) == std::string::npos) {
            Fail("connector " + tag + " lacks '" + needle + "':\n" + Tail(run.output));
        }
    }
    for (const std::string& needle : absent) {
        if (run.output.find(needle) != std::string::npos) {
            Fail("connector " + tag + " unexpectedly has '" + needle + "':\n" + Tail(run.output));
        }
    }
}

void RequireOrder(const std::string& text, const std::vector<std::string>& steps, const std::string& what) {
    size_t at = 0;
    for (const std::string& step : steps) {
        const size_t found = text.find(step, at);
        if (found == std::string::npos) {
            Fail(what + ": missing '" + step + "' in order:\n" + Tail(text, 3000));
        }
        at = found + step.size();
    }
}

void ScenarioDeliveryCacheAndPlacement() {
    Fixture fixture;
    PrepareMods(fixture, "mods-delivery", "mods=alpha,Beta Mod\n");
    StartServer(fixture);
    const fs::path cache = fixture.dir / "cache";
    const fs::path profile = fixture.dir / "profile-a" / "mods";
    WriteFile(profile / "alpha" / "manifest.txt", "players own alpha\n");
    WriteFile(profile / "mine" / "manifest.txt", "players other mod\n");

    const ConnectorRun first =
        RunConnector(fixture, "first",
                     {"--seconds", "8", "--standalone-host", "--expect-actor", "1", "--mod-cache", cache.string(),
                      "--mod-dir", profile.string()});
    Expect(first, "first", 0,
           {"event=mod-manifest-received", "mods=2", "missing=304", "list=\"Alpha,Beta\"",
            "event=mods-downloaded files=304", "event=mods-installed", "event=mods-reported status=active",
            "event=session-accepted"});
    Check(ReadFile(profile / "alpha" / "data" / "big.bin") == fixture.big);
    Check(ReadFile(profile / "alpha" / "data" / "small" / "f299.txt") == "small file 299\n");
    Check(fs::exists(profile / "alpha" / "data" / "empty.txt"));
    Check(ReadFile(profile / "Beta Mod" / "manifest.txt") == "Name Beta\n");
    Check(ReadFile(fixture.dir / "profile-a" / "mods.prisonmp-own" / "alpha" / "manifest.txt") ==
          "players own alpha\n");
    Check(ReadFile(profile / "mine" / "manifest.txt") == "players other mod\n");
    Check(fs::exists(cache / HexOf(fixture.big)));

    const ConnectorRun second =
        RunConnector(fixture, "second",
                     {"--seconds", "3", "--standalone-host", "--expect-actor", "1", "--mod-cache", cache.string()});
    Expect(second, "second", 0,
           {"missing=0 missing-bytes=0", "event=mods-downloaded files=0 bytes=0", "event=mods-reported status=active",
            "event=session-accepted"});

    const std::string log = StopServer(fixture);
    RequireOrder(log,
                 {"event=mod-manifest-sent transport=2", "mods=2 files=304",
                  "event=session-held transport=2 reason=mods", "event=mod-files-requested transport=2 files=256",
                  "event=mod-files-requested transport=2 files=48", "event=mod-upload-done transport=2 files=304",
                  "event=mods-active transport=2", "event=session-assigned session=1 actor=1"},
                 "first join");
    RequireOrder(log, {"event=mod-manifest-sent transport=3", "event=mods-active transport=3",
                       "event=session-assigned session=2 actor=1"},
                 "second join");
    Check(log.find("event=mod-files-requested transport=3") == std::string::npos);
    Check(log.find("event=reject") == std::string::npos);
}

void ScenarioRefusals() {
    Fixture fixture;
    PrepareMods(fixture, "mods-refusals", "mods=Beta Mod\n");
    StartServer(fixture);
    const fs::path cache = fixture.dir / "cache";
    const ConnectorRun restart = RunConnector(
        fixture, "restart",
        {"--seconds", "4", "--standalone-host", "--mod-cache", cache.string(), "--mod-status", "restart",
         "--expect-reject"});
    Expect(restart, "restart", 0, {"event=mods-reported status=restart"}, {"event=session-accepted"});
    const ConnectorRun failed = RunConnector(
        fixture, "failed",
        {"--seconds", "4", "--standalone-host", "--mod-cache", cache.string(), "--mod-status", "failed",
         "--expect-reject"});
    Expect(failed, "failed", 0, {"event=mods-reported status=failed"}, {"event=session-accepted"});
    const ConnectorRun other = RunConnector(
        fixture, "other",
        {"--seconds", "4", "--standalone-host", "--mod-cache", cache.string(), "--mod-wrong-set", "--expect-reject"});
    Expect(other, "other", 0, {"event=mods-reported status=active"}, {"event=session-accepted"});
    const std::string log = StopServer(fixture);
    RequireOrder(log,
                 {"event=mods-mismatch transport=2 reason=restart",
                  "event=reject transport=2 reason=18 message=restart the game to load the server's mods",
                  "event=mods-mismatch transport=3 reason=failed",
                  "event=reject transport=3 reason=18 message=the server's mods could not be installed",
                  "event=mods-mismatch transport=4 reason=set",
                  "event=reject transport=4 reason=18 message=your game runs a different mod set than the server"},
                 "refusals");
    Check(log.find("event=session-assigned") == std::string::npos);
}

void ScenarioStartupValidation() {
    Fixture fixture;
    PrepareMods(fixture, "mods-startup", "mods=alpha,missing\n");
    std::string error;
    Check(fixture.server.Start(prisonmp::test::ServerExecutable(), {"--config", fixture.configPath.string()},
                               fixture.outPath, true, error));
    uint32_t exitCode = 0;
    if (!fixture.server.WaitExit(15000, exitCode)) {
        Fail("server with a missing mod folder kept running");
    }
    Check(exitCode != 0);
    Check(ReadFile(fixture.outPath).find("mods: mod missing: folder not found") != std::string::npos);
    Check(ReadFile(fixture.logPath).find("event=server-listen") == std::string::npos);
}

void WriteBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    Check(out.good());
}

void ScenarioWorkshop() {
    Fixture fixture;
    const std::string url = "https://cdn.steamusercontent.com/ugc/777/ABC123/";
    PrepareMods(fixture, "mods-workshop", "mods=4242\n");
    const fs::path serverMirror = fixture.dir / "steam";
    const fs::path clientMirror = fixture.dir / "steam-later";
    {
        std::ofstream config(fixture.configPath, std::ios::app);
        config << "workshop_mirror=" << serverMirror.string() << "\n";
        Check(config.good());
    }
    std::string payload(200000, '\0');
    uint32_t state = 99;
    for (char& c : payload) {
        state = state * 1664525u + 1013904223u;
        c = static_cast<char>(state >> 24);
    }
    WriteFile(serverMirror / "details.json",
              "{\"response\":{\"result\":1,\"resultcount\":1,\"publishedfiledetails\":[{\"publishedfileid\":\"4242\","
              "\"result\":1,\"consumer_app_id\":233450,\"file_size\":\"1\",\"file_url\":\"" + url +
                  "\",\"title\":\"Test Zones\",\"time_updated\":100,\"banned\":0}]}}");
    WriteBytes(serverMirror / "777.zip", prisonmp::test::MakeZip({{"manifest.txt", "Name Zones\n", true},
                                                                   {"data\\materials.txt", "SERVER\n", true},
                                                                   {"data\\payload.bin", payload, true}}));
    // The player's copy of the item changed since the server fetched it.
    WriteBytes(clientMirror / "777.zip", prisonmp::test::MakeZip({{"manifest.txt", "Name Zones\n", true},
                                                                   {"data\\materials.txt", "CLIENT\n", true},
                                                                   {"data\\payload.bin", payload, true}}));
    StartServer(fixture);
    const fs::path cache = fixture.dir / "cache";
    const fs::path profile = fixture.dir / "profile" / "mods";
    const ConnectorRun run =
        RunConnector(fixture, "workshop",
                     {"--seconds", "4", "--standalone-host", "--expect-actor", "1", "--mod-cache", cache.string(),
                      "--mod-dir", profile.string(), "--workshop-mirror", clientMirror.string()});
    Expect(run, "workshop", 0,
           {"event=mod-workshop-fetched mod=4242", "files=2 of=3", "mismatched=1", "missing=1",
            "workshop-files=2 list=\"Zones\"", "event=mods-downloaded files=1 bytes=7", "event=session-accepted"});
    Check(ReadFile(profile / "4242" / "data" / "materials.txt") == "SERVER\n");
    Check(ReadFile(profile / "4242" / "data" / "payload.bin") == payload);
    std::string log = StopServer(fixture);
    RequireOrder(log,
                 {"event=workshop-fetched id=4242", "title=\"Test Zones\"", "event=server-listen",
                  "event=mod-manifest-sent transport=2", "mods=1 files=3",
                  "event=mod-files-requested transport=2 files=1", "event=mods-active transport=2",
                  "event=session-assigned"},
                 "workshop");
    Check(ReadFile(fixture.mods / "4242" / "data" / "materials.txt") == "SERVER\n");

    fs::remove(fixture.logPath);
    StartServer(fixture);
    log = StopServer(fixture);
    Check(log.find("event=workshop-current id=4242 updated=100") != std::string::npos);
    Check(log.find("event=workshop-fetched") == std::string::npos);
}

// A mod download over a slow link takes longer than the session deadline. The
// clock stops while files are moving, so the player still gets in.
void SlowDownloadOutlivesTheDeadline(Fixture& fixture, const std::string& delayMs) {
    StartServer(fixture);
    prisonmp::test::ChildProcess relay;
    std::string error;
    Check(relay.Start(prisonmp::test::NetemExecutable(),
                      {"--listen-port", std::to_string(kRelayPort), "--upstream-port", std::to_string(kListenPort),
                       "--delay-ms", delayMs, "--log-path", (fixture.dir / "netem.log").string()},
                      fixture.dir / "netem-stdout.log", false, error));
    Check(prisonmp::test::WaitForFileContent(fixture.dir / "netem.log", "event=netem-start", 8000));
    prisonmp::test::ChildProcess player;
    Check(player.Start(prisonmp::test::ConnectorExecutable(),
                       {"--host", kListenHost, "--port", std::to_string(kRelayPort), "--name", "slow", "--seconds",
                        "120", "--standalone-host", "--mod-cache", (fixture.dir / "cache").string()},
                       fixture.dir / "slow.log", false, error));
    Check(prisonmp::test::WaitForFileContent(fixture.logPath, "event=mod-files-requested", 15000));
    const auto started = std::chrono::steady_clock::now();
    const bool joined = prisonmp::test::WaitForFileContent(fixture.logPath, "event=session-assigned", 90000);
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();
    player.Terminate();
    relay.Terminate();
    const std::string log = StopServer(fixture);
    if (!joined || log.find("event=session-deadline") != std::string::npos) {
        Fail("the slow player did not get in:\n" + Tail(log));
    }
    if (seconds < 12) {
        Fail("the download took only " + std::to_string(seconds) + " s, too short to test the deadline");
    }
}

void ScenarioSlowDownloadOutlivesTheDeadline() {
    Fixture fixture;
    PrepareMods(fixture, "mods-slow", "mods=alpha\nsession_deadline_seconds=10\n");
    SlowDownloadOutlivesTheDeadline(fixture, "150");
}

// The server queues a mod this small in one go, so all of the waiting is for
// data that is queued and not delivered yet.
void ScenarioQueuedDownloadOutlivesTheDeadline() {
    Fixture fixture;
    PrepareMods(fixture, "mods-queued", "mods=Beta Mod\nsession_deadline_seconds=10\n");
    WriteFile(fixture.mods / "Beta Mod" / "data" / "medium.bin", fixture.big.substr(0, 300 * 1024));
    SlowDownloadOutlivesTheDeadline(fixture, "1200");
}

// A mod download costs its address one join, which also covers the session
// that follows on the same connection. Past the budget (ten at once here) no
// file is sent.
void ScenarioModDownloadsCountAsJoins() {
    Fixture fixture;
    PrepareMods(fixture, "mods-joins", "mods=Beta Mod\naddress_joins_per_minute=2\n");
    StartServer(fixture);
    for (int i = 1; i <= 11; ++i) {
        const std::string tag = "download-" + std::to_string(i);
        const ConnectorRun run =
            RunConnector(fixture, tag,
                         {"--seconds", "5", "--standalone-connect", "--expect-reject", "--mod-cache",
                          (fixture.dir / ("cache-" + std::to_string(i))).string()});
        // Nobody hosts here, so an admitted player ends with HostUnavailable.
        Expect(run, tag, 0, {i <= 10 ? "reason=11" : "reason=7"}, {"event=session-accepted"});
    }
    const std::string log = StopServer(fixture);
    Check(prisonmp::test::CountOccurrences(log, "event=mod-files-requested") == 10);
    Check(prisonmp::test::CountOccurrences(log, "event=resource-manifest-sent") == 10);
}

} // namespace

PRISONMP_TEST(mod_delivery_suite) {
    ScenarioModDownloadsCountAsJoins();
    ScenarioQueuedDownloadOutlivesTheDeadline();
    ScenarioSlowDownloadOutlivesTheDeadline();
    ScenarioStartupValidation();
    ScenarioWorkshop();
    ScenarioRefusals();
    ScenarioDeliveryCacheAndPlacement();
}
