#include "integration_support.h"
#include "test_support.h"

#include "prisonmp/config.h"
#include "prisonmp/crypto.h"
#include "prisonmp/resource_manifest.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

// Resource delivery through the real server and connector processes:
// manifests and client entries arrive before SessionAccepted, are verified
// chunk by chunk, and every tampered or stale delivery is rejected before a
// session (and therefore any client script) can start.

namespace {

namespace fs = std::filesystem;

constexpr const char* kListenHost = "127.0.0.1";
constexpr uint16_t kListenPort = 27152;
constexpr uint32_t kConnectorTimeoutMs = 30000;
constexpr const char* kServerMarker = "SERVER-ONLY-MARKER-7f3a";

[[noreturn]] void Fail(const std::string& message) {
    throw std::runtime_error(message);
}

std::string Tail(const std::string& text, size_t maxChars = 900) {
    return text.size() <= maxChars ? text : text.substr(text.size() - maxChars);
}

std::string Hex(const prisonmp::Sha256Digest& digest) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    for (const uint8_t byte : digest) {
        out.push_back(kDigits[byte >> 4]);
        out.push_back(kDigits[byte & 0x0F]);
    }
    return out;
}

std::string HexOf(const std::string& bytes) {
    return prisonmp::Sha256Hex(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

void WriteFile(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    Check(out.good());
}

struct Fixture {
    fs::path dir;
    fs::path root;
    fs::path configPath;
    fs::path logPath;
    fs::path outPath;
    std::string clientLua;
    std::string bigClientLua;
    std::string serverLua;
    prisonmp::test::ChildProcess server;
};

// world_rules: server + client; big_hud: a 40,000-byte client entry that
// spans three chunks; server_only: no client entry at all.
void PrepareResources(Fixture& fixture, const std::string& name, const std::string& speed = "1") {
    fixture.dir = prisonmp::test::MakeTestDir(name);
    fixture.root = fixture.dir / "resources";
    fixture.configPath = fixture.dir / "server.conf";
    fixture.logPath = fixture.dir / "server.log";
    fixture.outPath = fixture.dir / "server-stdout.log";
    fixture.serverLua = std::string("-- ") + kServerMarker + "\nprisonmp.log('server entry')\n";
    fixture.clientLua = "prisonmp.log('client entry')\n";
    fixture.bigClientLua = "-- hud\n" + std::string(40000 - 8, 'h') + "\n";
    WriteFile(fixture.root / "world_rules" / "resource.conf",
              "manifest_version=1\nname=world_rules\nversion=1\nserver=server.lua\n"
              "client=client.lua\npermissions=game.speed\nconfig=speed:int\n");
    WriteFile(fixture.root / "world_rules" / "server.lua", fixture.serverLua);
    WriteFile(fixture.root / "world_rules" / "client.lua", fixture.clientLua);
    WriteFile(fixture.root / "big_hud" / "resource.conf",
              "manifest_version=1\nname=big_hud\nversion=3\nserver=server.lua\nclient=hud.lua\n");
    WriteFile(fixture.root / "big_hud" / "server.lua", fixture.serverLua);
    WriteFile(fixture.root / "big_hud" / "hud.lua", fixture.bigClientLua);
    WriteFile(fixture.root / "server_only" / "resource.conf",
              "manifest_version=1\nname=server_only\nversion=2\nserver=server.lua\n");
    WriteFile(fixture.root / "server_only" / "server.lua", fixture.serverLua);

    std::ofstream out(fixture.configPath, std::ios::trunc);
    out << "config_version=1\nserver_name=PrisonMP-Resources\n";
    out << "listen_host=" << kListenHost << "\nlisten_port=" << kListenPort << "\n";
    out << "max_players=8\nmode=standalone\nlog_path=" << fixture.logPath.string() << "\n";
    out << "resource_root=" << fixture.root.string() << "\n";
    out << "resources=world_rules,big_hud,server_only\n";
    out << "world_rules.speed=" << speed << "\n";
    Check(out.good());
}

prisonmp::Sha256Digest ExpectedSetHash(const Fixture& fixture) {
    prisonmp::ServerConfig config;
    std::string error;
    Check(prisonmp::LoadServerConfig(fixture.configPath, config, error));
    std::vector<prisonmp::ResourcePackage> packages;
    Check(prisonmp::LoadResourcePackages(config, packages, error));
    return prisonmp::ResourceSetHash(packages);
}

void StartServer(Fixture& fixture) {
    std::string error;
    Check(fixture.server.Start(prisonmp::test::ServerExecutable(),
                               {"--config", fixture.configPath.string()}, fixture.outPath, true,
                               error));
    if (!prisonmp::test::WaitForFileContent(fixture.logPath, "event=server-listen", 8000)) {
        Fail("resource server did not listen; output:\n" +
             Tail(prisonmp::test::ReadTextFile(fixture.outPath)));
    }
}

std::string StopServer(Fixture& fixture) {
    fixture.server.Terminate();
    return prisonmp::test::ReadTextFile(fixture.logPath);
}

struct ConnectorRun {
    uint32_t exitCode = 0;
    std::string output;
};

ConnectorRun RunConnector(const Fixture& fixture, const std::string& tag,
                          std::vector<std::string> extra) {
    std::vector<std::string> args = {"--host", kListenHost, "--port", std::to_string(kListenPort),
                                     "--seconds", "3", "--name", tag, "--standalone-host"};
    args.insert(args.end(), extra.begin(), extra.end());
    const fs::path outPath = fixture.dir / (tag + ".log");
    prisonmp::test::ChildProcess process;
    std::string error;
    Check(process.Start(prisonmp::test::ConnectorExecutable(), args, outPath, false, error));
    ConnectorRun run;
    if (!process.WaitExit(kConnectorTimeoutMs, run.exitCode)) {
        Fail("connector " + tag + " did not exit");
    }
    run.output = prisonmp::test::ReadTextFile(outPath);
    return run;
}

void Expect(const ConnectorRun& run, const std::string& tag, uint32_t exitCode,
            const std::vector<std::string>& present, const std::vector<std::string>& absent) {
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

// Every selected client entry arrives intact, in bounded chunks with the right
// offsets, before SessionAccepted; server-only code never reaches the client.
void ScenarioVerifiedDelivery() {
    Fixture fixture;
    PrepareResources(fixture, "resource-delivery");
    const std::string set = Hex(ExpectedSetHash(fixture));
    StartServer(fixture);
    const fs::path dump = fixture.dir / "received";
    const ConnectorRun run =
        RunConnector(fixture, "delivery", {"--expect-actor", "1", "--resource-set-hash", set,
                                           "--resource-dump-dir", dump.string()});
    Expect(run, "delivery", 0,
           {"event=resource-manifest-received set=" + set + " resources=3",
            "event=resource-chunk-received name=world_rules offset=0 size=" +
                std::to_string(fixture.clientLua.size()),
            "event=resource-chunk-received name=big_hud offset=0 size=16384 total=40000",
            "event=resource-chunk-received name=big_hud offset=16384 size=16384 total=40000",
            "event=resource-chunk-received name=big_hud offset=32768 size=7232 total=40000",
            "event=resource-entry-verified name=world_rules version=1 bytes=" +
                std::to_string(fixture.clientLua.size()) + " sha256=" + HexOf(fixture.clientLua),
            "event=resource-entry-verified name=big_hud version=3 bytes=40000 sha256=" +
                HexOf(fixture.bigClientLua),
            "event=resource-entry-verified name=server_only version=2 bytes=0",
            "event=resource-set-verified set=" + set, "event=resource-ready-sent",
            "event=session-accepted", "session=1"},
           {"name=server_only offset", HexOf(fixture.serverLua), kServerMarker, "error="});
    Check(run.output.find("event=resource-set-verified") < run.output.find("event=session-accepted"));
    Check(prisonmp::test::ReadTextFile(dump / "world_rules.client.lua") == fixture.clientLua);
    Check(prisonmp::test::ReadTextFile(dump / "big_hud.client.lua") == fixture.bigClientLua);
    Check(!fs::exists(dump / "server_only.client.lua"));
    for (const auto& entry : fs::directory_iterator(dump)) {
        Check(prisonmp::test::ReadTextFile(entry.path()).find(kServerMarker) == std::string::npos);
    }


    const std::string log = StopServer(fixture);
    Check(log.find("event=resource-manifest-sent") != std::string::npos);
    Check(log.find("set=" + set + " resources=3 chunks=4") != std::string::npos);
    Check(prisonmp::test::CountOccurrences(log, "event=resource-ready ") == 1);
    Check(log.find(kServerMarker) == std::string::npos);
    Check(log.find("event=resource-ready ") < log.find("event=session-assigned"));
}

// A stale expected set is refused at the session request, before delivery.
void ScenarioStaleSetRejectedAtRequest() {
    Fixture fixture;
    PrepareResources(fixture, "resource-stale");
    const std::string staleSet = Hex(ExpectedSetHash(fixture)).replace(0, 4, "0000");
    StartServer(fixture);
    const ConnectorRun run =
        RunConnector(fixture, "stale", {"--resource-set-hash", staleSet, "--expect-reject"});
    Expect(run, "stale", 0, {"reason=13"},
           {"event=resource-manifest-received", "event=session-accepted"});
    const std::string log = StopServer(fixture);
    Check(log.find("resource set mismatch") != std::string::npos);
    Check(log.find("event=resource-manifest-sent") == std::string::npos);
    Check(log.find("event=session-assigned") == std::string::npos);
}

// Client-side tampering (corrupt byte, duplicate chunk, changed total size)
// fails verification before ResourceReady; a wrong ResourceReady hash is
// refused by the server; none of them gets a session.
void ScenarioTamperedDeliveryRejected() {
    Fixture fixture;
    PrepareResources(fixture, "resource-tamper");
    StartServer(fixture);
    // No client entry may ever execute from a rejected delivery.
    const std::vector<std::string> noSession = {"event=resource-set-verified", "event=resource-ready-sent",
                                                "event=session-accepted", "event=resource-client-started",
                                                "event=resource-log"};
    Expect(RunConnector(fixture, "corrupt", {"--corrupt-resource-chunk", "--expect-reject"}), "corrupt", 0,
           {"error=resource-rejected reason=resource entry hash mismatch"}, noSession);
    Expect(RunConnector(fixture, "duplicate", {"--resource-fault", "duplicate", "--expect-reject"}),
           "duplicate", 0, {"error=resource-rejected reason=resource chunk for an unknown or completed entry"},
           noSession);
    Expect(RunConnector(fixture, "resized", {"--resource-fault", "total-size", "--expect-reject"}),
           "resized", 0, {"error=resource-rejected reason=resource chunk offset or size is inconsistent"},
           noSession);
    Expect(RunConnector(fixture, "ready-hash", {"--resource-fault", "ready-hash", "--expect-reject"}),
           "ready-hash", 0, {"event=resource-ready-sent", "reason=13"},
           {"event=session-accepted", "event=resource-client-started", "event=resource-log"});
    const ConnectorRun aborted = RunConnector(fixture, "aborted", {"--abort-after-chunk", "2"});
    Expect(aborted, "aborted", 0, {"event=resource-transfer-aborted chunks=2"},
           {"event=resource-ready-sent", "event=session-accepted", "event=resource-client-started"});
    // The verified set does run once the session is ready.
    Expect(RunConnector(fixture, "after", {"--expect-actor", "1"}), "after", 0,
           {"event=resource-set-verified set=" + Hex(ExpectedSetHash(fixture)), "event=session-accepted",
            "event=resource-client-started resource=world_rules",
            "event=resource-log resource=world_rules side=client message=client entry"},
           {"error="});
    const std::string log = StopServer(fixture);
    Check(log.find("resource ready does not match the server resource set") != std::string::npos);
    Check(prisonmp::test::CountOccurrences(log, "event=session-assigned") == 1);
    Check(prisonmp::test::CountOccurrences(log, "event=resource-ready ") == 1);
}

// Invalid selections stop the server before it listens; the contract names
// the loaded set hash.
void ScenarioStartupValidationAndContract() {
    Fixture bad;
    PrepareResources(bad, "resource-bad-config", "3");
    std::string error;
    Check(bad.server.Start(prisonmp::test::ServerExecutable(), {"--config", bad.configPath.string()},
                           bad.outPath, true, error));
    uint32_t exitCode = 0;
    if (!bad.server.WaitExit(8000, exitCode)) {
        Fail("server with an invalid resource configuration kept running");
    }
    Check(exitCode != 0);
    const std::string output = prisonmp::test::ReadTextFile(bad.outPath);
    Check(output.find("resource 'world_rules': configuration 'world_rules.speed' must be 1 or 2") !=
          std::string::npos);
    Check(prisonmp::test::ReadTextFile(bad.logPath).find("event=server-listen") == std::string::npos);

    Fixture good;
    PrepareResources(good, "resource-contract");
    const fs::path contract = good.dir / "contract.json";
    Check(good.server.Start(prisonmp::test::ServerExecutable(),
                            {"--config", good.configPath.string(), "--write-contract", contract.string()},
                            good.outPath, true, error));
    if (!good.server.WaitExit(8000, exitCode)) {
        Fail("contract writer did not exit");
    }
    Check(exitCode == 0);
    const std::string text = prisonmp::test::ReadTextFile(contract);
    Check(text.find("\"resourceSet\": \"" + Hex(ExpectedSetHash(good)) + "\"") != std::string::npos);
    Check(text.find("\"resources\": [\"world_rules\", \"big_hud\", \"server_only\"]") != std::string::npos);
}

} // namespace

PRISONMP_TEST(resource_delivery_suite) {
    ScenarioVerifiedDelivery();
    ScenarioStaleSetRejectedAtRequest();
    ScenarioTamperedDeliveryRejected();
    ScenarioStartupValidationAndContract();
}
