#include "integration_support.h"
#include "test_support.h"

#include "prisonmp/crypto.h"
#include "prisonmp/log_time.h"
#include "prisonmp/resource_api.h"
#include "prisonmp/version.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr const char* kListenHost = "127.0.0.1";
// Shards move to their own ports (RunSessionScenarios).
uint16_t g_listenPort = 27151;
constexpr uint32_t kConnectorTimeoutMs = 30000;

[[noreturn]] void Fail(const std::string& message) {
    throw std::runtime_error(message);
}

std::string Tail(const std::string& text, size_t maxChars = 800) {
    if (text.size() <= maxChars) {
        return text;
    }
    return text.substr(text.size() - maxChars);
}

std::string EmptyResourceSetHashHex() {
    const std::string hex = prisonmp::Sha256Hex(nullptr, 0);
    Check(!hex.empty());
    return hex;
}

void WriteServerConfig(const std::filesystem::path& configPath,
                       const std::filesystem::path& logPath,
                       int maxPlayers,
                       const std::vector<std::string>& resources) {
    std::ofstream out(configPath, std::ios::trunc);
    Check(out.good());
    out << "config_version=1\n";
    out << "server_name=PrisonMP-Integration\n";
    out << "listen_host=" << kListenHost << "\n";
    out << "listen_port=" << g_listenPort << "\n";
    out << "max_players=" << maxPlayers << "\n";
    out << "mode=standalone\n";
    out << "log_path=" << logPath.string() << "\n";
    std::string resourceList;
    for (size_t i = 0; i < resources.size(); ++i) {
        if (i != 0) {
            resourceList += ",";
        }
        resourceList += resources[i];
    }
    out << "resources=" << resourceList << "\n";
    out.flush();
    Check(out.good());
}

struct ServerGuard {
    prisonmp::test::ChildProcess process;
    std::filesystem::path dir;
    std::filesystem::path configPath;
    std::filesystem::path logPath;
    std::filesystem::path outPath;
    std::string output;
};

void PrepareServerDir(ServerGuard& server, const std::string& name, int maxPlayers,
                      const std::vector<std::string>& resources) {
    server.dir = prisonmp::test::MakeTestDir(name);
    server.configPath = server.dir / "server.conf";
    server.logPath = server.dir / "server.log";
    server.outPath = server.dir / "server-stdout.log";
    WriteServerConfig(server.configPath, server.logPath, maxPlayers, resources);
}

void LaunchServer(ServerGuard& server, const std::vector<std::string>& extraArgs) {
    std::vector<std::string> args = {"--config", server.configPath.string()};
    args.insert(args.end(), extraArgs.begin(), extraArgs.end());
    std::string error;
    Check(server.process.Start(prisonmp::test::ServerExecutable(), args, server.outPath,
                               true, error));
}

void SpawnServer(ServerGuard& server, const std::string& name, int maxPlayers,
                 const std::vector<std::string>& resources,
                 const std::vector<std::string>& extraArgs) {
    PrepareServerDir(server, name, maxPlayers, resources);
    LaunchServer(server, extraArgs);
}

void StartRunningServer(ServerGuard& server, const std::string& name, int maxPlayers,
                        const std::vector<std::string>& resources,
                        const std::vector<std::string>& extraArgs = {}) {
    SpawnServer(server, name, maxPlayers, resources, extraArgs);
    if (!prisonmp::test::WaitForFileContent(server.logPath, "event=server-listen", 8000)) {
        server.output = prisonmp::test::ReadTextFile(server.outPath);
        Fail("server did not start listening; output:\n" + Tail(server.output));
    }
}

void StopServer(ServerGuard& server) {
    uint32_t exitCode = 0;
    if (server.process.WaitExit(1500, exitCode)) {
        if (exitCode != 0) {
            server.output = prisonmp::test::ReadTextFile(server.outPath);
            Fail("server exited with code " + std::to_string(exitCode) + ":\n" +
                 Tail(server.output));
        }
    } else {
        server.process.Terminate(); // exact child handle; test teardown only
    }
    server.output = prisonmp::test::ReadTextFile(server.logPath);
}

struct ConnectorRun {
    uint32_t exitCode = 0;
    std::string output;
};

std::vector<std::string> BaseConnectorArgs(uint32_t seconds) {
    return {"--host", kListenHost, "--port", std::to_string(g_listenPort),
            "--seconds", std::to_string(seconds)};
}

ConnectorRun RunConnector(const std::filesystem::path& dir, const std::string& tag,
                          const std::vector<std::string>& args) {
    const std::filesystem::path outPath = dir / (tag + ".log");
    prisonmp::test::ChildProcess process;
    std::string error;
    Check(process.Start(prisonmp::test::ConnectorExecutable(), args, outPath, false, error));
    ConnectorRun run;
    if (!process.WaitExit(kConnectorTimeoutMs, run.exitCode)) {
        Fail("connector " + tag + " did not exit within " +
             std::to_string(kConnectorTimeoutMs) + " ms");
    }
    run.output = prisonmp::test::ReadTextFile(outPath);
    return run;
}

ConnectorRun ExpectConnectorOk(const std::filesystem::path& dir, const std::string& tag,
                               const std::vector<std::string>& args) {
    ConnectorRun run = RunConnector(dir, tag, args);
    if (run.exitCode != 0) {
        Fail("connector " + tag + " failed with exit " + std::to_string(run.exitCode) +
             ":\n" + Tail(run.output));
    }
    return run;
}

ConnectorRun ExpectConnectorRejected(const std::filesystem::path& dir, const std::string& tag,
                                     const std::vector<std::string>& args,
                                     const std::string& reasonMarker) {
    ConnectorRun run = RunConnector(dir, tag, args);
    if (run.exitCode != 0) {
        Fail("rejecting connector " + tag + " failed with exit " +
             std::to_string(run.exitCode) + ":\n" + Tail(run.output));
    }
    if (run.output.find(reasonMarker) == std::string::npos) {
        Fail("connector " + tag + " output lacks '" + reasonMarker + "':\n" +
             Tail(run.output));
    }
    return run;
}

// Starts a connector that is expected to stay alive; the caller waits and
// terminates it. Used for hosts that must remain connected while players join.
prisonmp::test::ChildProcess StartLongConnector(const std::filesystem::path& dir,
                                                const std::string& tag,
                                                const std::vector<std::string>& args,
                                                std::filesystem::path& outPath) {
    outPath = dir / (tag + ".log");
    prisonmp::test::ChildProcess process;
    std::string error;
    Check(process.Start(prisonmp::test::ConnectorExecutable(), args, outPath, false, error));
    return process;
}

void ExpectProcessExit(prisonmp::test::ChildProcess& process, const std::string& tag,
                       uint32_t timeoutMs) {
    uint32_t exitCode = 0;
    if (!process.WaitExit(timeoutMs, exitCode)) {
        Fail("process " + tag + " did not exit within " + std::to_string(timeoutMs) + " ms");
    }
    if (exitCode != 0) {
        Fail("process " + tag + " exited with code " + std::to_string(exitCode));
    }
}

void SendLine(ServerGuard& server, const std::string& line) {
    const std::string bytes = line + "\n";
    DWORD written = 0;
    Check(::WriteFile(static_cast<HANDLE>(server.process.StdinWrite()), bytes.data(),
                      static_cast<DWORD>(bytes.size()), &written, nullptr) != 0);
    Check(written == bytes.size());
}

void ExpectServerLog(const ServerGuard& server, const std::string& needle, uint32_t timeoutMs) {
    if (!prisonmp::test::WaitForFileContent(server.logPath, needle, timeoutMs)) {
        const std::string log = prisonmp::test::ReadTextFile(server.logPath);
        Fail("server log lacks '" + needle + "'; log tail:\n" + Tail(log));
    }
}

void ExpectOutput(const std::filesystem::path& outPath, const std::string& needle,
                  uint32_t timeoutMs, const std::string& tag) {
    if (!prisonmp::test::WaitForFileContent(outPath, needle, timeoutMs)) {
        Fail("output of " + tag + " lacks '" + needle + "':\n" +
             Tail(prisonmp::test::ReadTextFile(outPath)));
    }
}

// Scenario: host becomes actor 1, players become actors 2 and 3 while the host
// stays connected, heartbeats flow, clean disconnects release every session,
// and players are never marked ready (no snapshot support exists yet).
void ScenarioHostPlayersHeartbeatDisconnect() {
    ServerGuard server;
    StartRunningServer(server, "host-players", 8, {});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = BaseConnectorArgs(14);
    hostArgs.insert(hostArgs.end(), {"--name", "host-alpha", "--standalone-host",
                                     "--expect-actor", "1", "--resource-set-hash",
                                     EmptyResourceSetHashHex()});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    {
        std::vector<std::string> args = BaseConnectorArgs(4);
        args.insert(args.end(), {"--name", "player-bravo", "--standalone-connect",
                                 "--expect-actor", "2"});
        ConnectorRun run = ExpectConnectorOk(server.dir, "player2", args);
        Check(run.output.find("actor=2") != std::string::npos);
        Check(run.output.find("rtt=1") != std::string::npos);
    }
    {
        std::vector<std::string> args = BaseConnectorArgs(4);
        args.insert(args.end(), {"--name", "player-charlie", "--standalone-connect",
                                 "--expect-actor", "3"});
        ConnectorRun run = ExpectConnectorOk(server.dir, "player3", args);
        Check(run.output.find("actor=3") != std::string::npos);
        Check(run.output.find("rtt=1") != std::string::npos);
    }

    ExpectProcessExit(host, "host", 25000);
    StopServer(server);
    const std::string& log = server.output;
    Check(log.find("actor=1 role=host") != std::string::npos);
    Check(log.find("actor=2 role=client") != std::string::npos);
    Check(log.find("actor=3 role=client") != std::string::npos);
    Check(log.find("event=session-ready session=1 actor=1") != std::string::npos);
    Check(log.find("event=session-ready session=2") == std::string::npos);
    Check(log.find("event=session-ready session=3") == std::string::npos);
    Check(prisonmp::test::CountOccurrences(log, "event=session-ended") >= 3);
}

// Scenario: a player session request without an established host is rejected
// with HostUnavailable and never receives a session identity.
void ScenarioNoHostRejected() {
    ServerGuard server;
    StartRunningServer(server, "no-host", 8, {});
    std::vector<std::string> args = BaseConnectorArgs(3);
    args.insert(args.end(), {"--name", "lonely", "--standalone-connect", "--expect-reject"});
    ExpectConnectorRejected(server.dir, "nohost", args, "reason=11");
    StopServer(server);
}

// Scenario: a client name carrying control characters cannot forge server log
// lines; the log writer escapes them so every untrusted string stays on the
// line that logged it.
void ScenarioLogInjectionEscaped() {
    ServerGuard server;
    StartRunningServer(server, "log-injection", 8, {});
    std::vector<std::string> args = BaseConnectorArgs(3);
    args.insert(args.end(), {"--name", "forge\nevent=session-assigned session=99 actor=7",
                             "--standalone-connect", "--expect-reject"});
    ExpectConnectorRejected(server.dir, "forger", args, "reason=11");
    StopServer(server);
    const std::string& log = server.output;
    Check(log.find("\nevent=session-assigned session=99") == std::string::npos);
    Check(log.find("name=forge\\x0aevent=session-assigned session=99 actor=7") != std::string::npos);
    // Every line, in the log file and in the server's own output, starts with
    // its UTC time and then the first key; the forged text never does.
    for (const std::string& text : {log, prisonmp::test::ReadTextFile(server.outPath)}) {
        size_t lines = 0;
        for (size_t at = 0; at < text.size();) {
            size_t end = text.find('\n', at);
            end = end == std::string::npos ? text.size() : end;
            std::string line = text.substr(at, end - at);
            at = end + 1;
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                continue;
            }
            ++lines;
            if (!prisonmp::HasLogLinePrefix(line)) {
                Fail("log line without a time: " + line);
            }
            const std::string rest = line.substr(4 + prisonmp::kLogTimeBytes);
            Check(rest.compare(0, 6, "event=") == 0 || rest.compare(0, 6, "error=") == 0);
            Check(rest.compare(0, 33, "event=session-assigned session=99") != 0);
        }
        Check(lines >= 4);
    }
}

// Scenario: with a join password every game needs it; a wrong or missing one is
// AuthFailed (16) before any resource delivery. The host_key an older
// server.conf still has is ignored, and neither value ever reaches the log.
void ScenarioJoinAuthentication() {
    ServerGuard server;
    PrepareServerDir(server, "join-auth", 8, {});
    {
        std::ofstream config(server.configPath, std::ios::app);
        config << "join_password=letmein-7731\nhost_key=hostkey-5519\n";
    }
    LaunchServer(server, {});
    Check(prisonmp::test::WaitForFileContent(server.logPath, "event=server-listen", 8000));

    const auto hostArgs = [](const std::vector<std::string>& secrets) {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "auth-host", "--standalone-host", "--expect-reject",
                                 "--resource-set-hash", EmptyResourceSetHashHex()});
        args.insert(args.end(), secrets.begin(), secrets.end());
        return args;
    };
    ExpectConnectorRejected(server.dir, "host-no-secrets", hostArgs({}), "reason=16");
    ExpectConnectorRejected(server.dir, "host-wrong-password", hostArgs({"--join-password", "letmein-0000"}),
                            "reason=16");
    // The right password, but the answer to another connection's challenge.
    ExpectConnectorRejected(server.dir, "host-stale-answer",
                            hostArgs({"--join-password", "letmein-7731", "--stale-join-proof"}), "reason=16");
    Check(prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(server.logPath),
                                           "event=resource-manifest-sent") == 0);

    std::filesystem::path hostOut;
    std::vector<std::string> goodHost = BaseConnectorArgs(14);
    goodHost.insert(goodHost.end(), {"--name", "auth-host", "--standalone-host", "--expect-actor", "1",
                                     "--resource-set-hash", EmptyResourceSetHashHex(), "--join-password",
                                     "letmein-7731"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", goodHost, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "auth-player", "--standalone-connect", "--expect-reject"});
        ExpectConnectorRejected(server.dir, "player-no-password", args, "reason=16");
    }
    {
        std::vector<std::string> args = BaseConnectorArgs(4);
        args.insert(args.end(), {"--name", "auth-player", "--standalone-connect", "--expect-actor", "2",
                                 "--join-password", "letmein-7731"});
        ExpectConnectorOk(server.dir, "player-ok", args);
    }

    ExpectProcessExit(host, "host", 25000);
    StopServer(server);
    const std::string& log = server.output;
    Check(prisonmp::test::CountOccurrences(log, "reason=16") >= 4);
    Check(prisonmp::test::CountOccurrences(log, "event=config-ignored key=host_key") == 1);
    Check(log.find("event=world-missing") == std::string::npos);
    Check(log.find("letmein") == std::string::npos);
    Check(log.find("hostkey") == std::string::npos);
}

// Scenario: nobody hosts on a public server. The listen host is a spelling of
// 127.0.0.1 that the server does not take for loopback, so it counts as public
// and the test still opens no port to the network.
void ScenarioPublicServerTakesNoHost() {
    ServerGuard server;
    PrepareServerDir(server, "public-no-host", 8, {});
    {
        std::ofstream config(server.configPath, std::ios::app);
        config << "join_password=letmein-7731\n";
    }
    LaunchServer(server, {"--listen-host", "LOCALHOST"});
    Check(prisonmp::test::WaitForFileContent(server.logPath, "event=server-listen", 8000));
    ExpectServerLog(server, "event=world-missing", 5000);
    std::vector<std::string> host = BaseConnectorArgs(3);
    host.insert(host.end(), {"--name", "public-host", "--standalone-host", "--expect-reject", "--join-password",
                             "letmein-7731"});
    ExpectConnectorRejected(server.dir, "public-host", host, "reason=14");
    StopServer(server);
    Check(server.output.find("its owner must set world= in server.conf") != std::string::npos);
    Check(server.output.find("event=session-assigned") == std::string::npos);
}

// Scenario: a second host while an active host exists is rejected with
// HostConflict.
void ScenarioSecondHostConflict() {
    ServerGuard server;
    StartRunningServer(server, "host-conflict", 8, {});
    std::filesystem::path firstOut;
    std::vector<std::string> firstArgs = BaseConnectorArgs(20);
    firstArgs.insert(firstArgs.end(), {"--name", "host-first", "--standalone-host",
                                       "--expect-actor", "1"});
    prisonmp::test::ChildProcess first =
        StartLongConnector(server.dir, "host1", firstArgs, firstOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "host-second", "--standalone-host",
                                 "--expect-reject"});
        ExpectConnectorRejected(server.dir, "host2", args, "reason=10");
    }
    first.Terminate();
    StopServer(server);
}

// Scenario: with max_players=2 the third session request is rejected with
// ServerFull after the host and first player hold the two slots.
void ScenarioCapacityRejected() {
    ServerGuard server;
    StartRunningServer(server, "capacity", 2, {});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = BaseConnectorArgs(14);
    hostArgs.insert(hostArgs.end(), {"--name", "host-one", "--standalone-host",
                                     "--expect-actor", "1"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "player-two", "--standalone-connect",
                                 "--expect-actor", "2"});
        ExpectConnectorOk(server.dir, "player2", args);
    }
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "player-three", "--standalone-connect",
                                 "--expect-reject"});
        ExpectConnectorRejected(server.dir, "player3", args, "reason=9");
    }
    host.Terminate();
    StopServer(server);
}

// Scenario: a wrong protocol version and a wrong game build are both rejected
// at the version-3 handshake, and the server keeps accepting healthy clients.
void ScenarioWrongProtocolAndBuild() {
    ServerGuard server;
    StartRunningServer(server, "version-build", 8, {});
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "old-protocol", "--protocol-version", "2",
                                 "--expect-reject"});
        ExpectConnectorRejected(server.dir, "protocol", args, "reason=1");
    }
    // A 0.1.x game: it would not say why it was refused, so the reason comes
    // as chat too, before the refusal.
    const std::string release = std::string("PrisonMP ") + prisonmp::kVersion;
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "old-game", "--protocol-version", "13", "--expect-reject"});
        const ConnectorRun run = ExpectConnectorRejected(server.dir, "old-game", args, "reason=1");
        const size_t roster = run.output.find("event=presence change=roster actor=0 reason=0 players=0");
        const size_t chat = run.output.find("event=chat-received actor=0 text=This server runs " + release +
                                            ", you have PrisonMP 0.1.x. Update to join: hub.prison.mp/download");
        Check(roster != std::string::npos && chat != std::string::npos && roster < chat);
        Check(chat < run.output.find("reason=1"));
    }
    // A game of a later version shows the refusal itself.
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "new-game", "--protocol-version", "15", "--expect-reject"});
        const ConnectorRun run = ExpectConnectorRejected(server.dir, "new-game", args, "reason=1");
        Check(run.output.find("event=chat-received") == std::string::npos);
        Check(run.output.find("message=This server runs " + release) != std::string::npos);
    }
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "wrong-build", "--build-id", "10630056",
                                 "--expect-reject"});
        ExpectConnectorRejected(server.dir, "build", args, "reason=2");
    }
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "healthy-host", "--standalone-host",
                                 "--expect-actor", "1"});
        ExpectConnectorOk(server.dir, "healthy", args);
    }
    StopServer(server);
    Check(server.output.find("event=version-refused transport=3 protocol=13 build=10630057 release=unknown") !=
          std::string::npos);
    Check(server.output.find("event=version-refused transport=4 protocol=15 build=10630057 release=" +
                             std::string(prisonmp::kVersion)) != std::string::npos);
}

// Scenario: the server logs which PrisonMP a game runs, and a later release of
// the same protocol, whose Hello and SessionRequest carry more, still joins.
void ScenarioClientInfoAndAddedFields() {
    ServerGuard server;
    StartRunningServer(server, "client-info", 8, {});
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "from-launcher", "--standalone-host", "--expect-actor", "1",
                                 "--launcher-release", "0.2.7", "--added-field-bytes", "300"});
        const ConnectorRun run = ExpectConnectorOk(server.dir, "from-launcher", args);
        Check(run.output.find(std::string(" release=") + prisonmp::kVersion) != std::string::npos);
    }
    ExpectConnectorRejected(server.dir, "too-many-added",
                            {"--host", kListenHost, "--port", std::to_string(g_listenPort), "--seconds", "3", "--name",
                             "too-many", "--added-field-bytes", "1025", "--expect-reject"},
                            "reason=3");
    StopServer(server);
    Check(server.output.find("event=client-info transport=2 release=" + std::string(prisonmp::kVersion) +
                             " launcher=0.2.7 package=installer platform=windows") != std::string::npos);
}

// Scenario: a server with required_dlc lets in a game that says it has them
// and tells every other game what is missing, in words its release can show.
// A real game does not know its DLC at the Hello yet and says it when it
// asks for its session.
void ScenarioRequiredDlc() {
    ServerGuard server;
    PrepareServerDir(server, "required-dlc", 8, {});
    {
        std::ofstream config(server.configPath, std::ios::app);
        config << "required_dlc=island-bound,gangs\n";
    }
    LaunchServer(server, {});
    Check(prisonmp::test::WaitForFileContent(server.logPath, "event=server-listen", 8000));
    const auto game = [](const std::string& name, const std::vector<std::string>& dlc) {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", name, "--standalone-host"});
        args.insert(args.end(), dlc.begin(), dlc.end());
        return args;
    };
    const auto refused = [&](const std::string& name, const std::vector<std::string>& dlc, const std::string& reason) {
        std::vector<std::string> args = game(name, dlc);
        args.push_back("--expect-reject");
        return ExpectConnectorRejected(server.dir, name, args, reason).output;
    };
    const std::string both = "message=This server needs DLC your game does not have: Island Bound and Gangs.";
    // Island Bound is the game's content 5, Gangs 10, Psych Ward 1.
    Check(refused("base-game", {"--dlc", "0", "--dlc-late"}, "reason=21").find(both) != std::string::npos);
    Check(refused("one-of-two", {"--dlc", "34", "--dlc-late"}, "reason=21")
              .find("message=This server needs DLC your game does not have: Gangs.") != std::string::npos);
    Check(refused("no-steam", {"--dlc", "unknown"}, "reason=21").find("could not ask Steam") != std::string::npos);
    // A game that knows at its Hello is refused there.
    Check(refused("early", {"--dlc", "0"}, "reason=21").find(both) != std::string::npos);
    // A release that reports no DLC reads it as another version's refusal.
    Check(refused("older-release", {"--dlc", "unsent"}, "reason=2")
              .find(std::string("PrisonMP ") + prisonmp::kVersion + " cannot tell a server which DLC you have. "
                                                                    "Get the newest at hub.prison.mp/download.") !=
          std::string::npos);
    for (const bool late : {true, false}) {
        std::vector<std::string> args = game(late ? "owner" : "early-owner", {"--dlc", "1058"});
        args.insert(args.end(), {"--expect-actor", "1"});
        if (late) {
            args.push_back("--dlc-late");
        }
        ExpectConnectorOk(server.dir, late ? "owner" : "early-owner", args);
    }
    StopServer(server);
    const auto logged = [&](const std::string& line) { return server.output.find(line) != std::string::npos; };
    Check(logged("event=required-dlc dlc=island-bound,gangs"));
    // The first three got as far as asking for a session, the next two did not.
    Check(logged("event=hello-accepted transport=2 name=base-game"));
    Check(logged("event=dlc-refused transport=2 cause=missing required=island-bound,gangs missing=island-bound,gangs"));
    Check(logged("event=client-dlc transport=3 dlc=psych-ward,island-bound"));
    Check(logged("event=dlc-refused transport=3 cause=missing required=island-bound,gangs missing=gangs"));
    Check(logged("event=hello-accepted transport=4 name=no-steam"));
    Check(logged("event=dlc-refused transport=4 cause=unknown required=island-bound,gangs"));
    Check(logged("event=dlc-refused transport=5 cause=missing"));
    Check(!logged("event=hello-accepted transport=5"));
    Check(logged("event=dlc-refused transport=6 cause=old-game release=" + std::string(prisonmp::kVersion)));
    Check(!logged("event=hello-accepted transport=6"));
    Check(logged("event=client-dlc transport=7 dlc=psych-ward,island-bound,gangs"));
    Check(logged("event=hello-accepted transport=7 name=owner"));
    Check(logged("event=hello-accepted transport=8 name=early-owner"));
    Check(!logged("event=dlc-refused transport=7") && !logged("event=dlc-refused transport=8"));
}

// Scenario: a nonzero expected resource-set hash that does not match the
// server's empty canonical resource list is rejected with ResourceMismatch,
// while the matching empty-list hash is accepted.
void ScenarioStaleResourceHashRejected() {
    ServerGuard server;
    StartRunningServer(server, "resource-hash", 8, {});
    const std::string staleHash(64, 'a');
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "stale-hash", "--standalone-host",
                                 "--resource-set-hash", staleHash, "--expect-reject"});
        ExpectConnectorRejected(server.dir, "stale", args, "reason=13");
    }
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "fresh-hash", "--standalone-host",
                                 "--expect-actor", "1", "--resource-set-hash",
                                 EmptyResourceSetHashHex()});
        ExpectConnectorOk(server.dir, "fresh", args);
    }
    StopServer(server);
}

// Scenario: a disconnected player reserves its actor within the reconnect
// grace; a reconnect with the issued token reclaims actor 2 on a new
// transport, and a wrong token is rejected with InvalidSession. Tokens come
// from a deterministic test override and never appear in any log.
void ScenarioSameTokenReconnect() {
    ServerGuard server;
    StartRunningServer(server, "reconnect", 8, {}, {"--test-tokens-base", "1000000007"});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = BaseConnectorArgs(25);
    hostArgs.insert(hostArgs.end(), {"--name", "host-one", "--standalone-host",
                                     "--expect-actor", "1"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectOutput(hostOut, "actor=1", 15000, "host");

    {
        std::vector<std::string> args = BaseConnectorArgs(4);
        args.insert(args.end(), {"--name", "player-two", "--standalone-connect",
                                 "--expect-actor", "2"});
        ExpectConnectorOk(server.dir, "player2", args);
    }
    ExpectServerLog(server, "event=session-ended session=2", 15000);
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "wrong-token", "--standalone-connect",
                                 "--reconnect-token", "777777", "--expect-reject"});
        ExpectConnectorRejected(server.dir, "wrongtoken", args, "reason=8");
    }
    {
        // Token reclaim on a new transport. The reclaimed record is Loading
        // until a fresh snapshot completes; its AuthoriseConnection begins a
        // coordinated transfer like any other pre-ready authorization.
        std::vector<std::string> args = BaseConnectorArgs(4);
        args.insert(args.end(), {"--name", "player-back", "--standalone-connect",
                                 "--reconnect-token", "1000000008", "--expect-actor", "2",
                                 "--stock-auth-target", "1"});
        ExpectConnectorOk(server.dir, "reclaim", args);
    }
    host.Terminate();
    StopServer(server);
    Check(server.output.find("event=session-reclaimed session=2 actor=2") !=
          std::string::npos);
    Check(server.output.find("1000000008") == std::string::npos);
    Check(server.output.find("event=snapshot-begin transfer=1") != std::string::npos);
    Check(server.output.find("event=session-ready session=2") == std::string::npos);
}

// Scenario: killing the host transport (exact child handle) ends the world.
// The surviving player gets its own SessionEnded with HostUnavailable (11)
// and its transport closed, and a fresh host is accepted as actor 1 at once.
void ScenarioHostLossEndsWorld() {
    ServerGuard server;
    StartRunningServer(server, "host-loss", 8, {});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = BaseConnectorArgs(60);
    hostArgs.insert(hostArgs.end(), {"--name", "doomed-host", "--standalone-host",
                                     "--expect-actor", "1"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "doomed-host", hostArgs, hostOut);
    ExpectOutput(hostOut, "actor=1", 15000, "doomed-host");

    std::filesystem::path playerOut;
    std::vector<std::string> playerArgs = BaseConnectorArgs(60);
    playerArgs.insert(playerArgs.end(), {"--name", "survivor", "--standalone-connect",
                                         "--expect-actor", "2"});
    prisonmp::test::ChildProcess player =
        StartLongConnector(server.dir, "survivor", playerArgs, playerOut);

    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);
    host.Terminate(); // exact child handle only

    ExpectServerLog(server, "event=session-ended session=1 actor=1", 40000);
    ExpectServerLog(server, "event=world-cleared reason=host-loss players=1", 10000);
    ExpectOutput(playerOut, "event=own-session-ended session=2 actor=2 reason=11", 10000,
                 "survivor");
    uint32_t survivorExit = 0;
    Check(player.WaitExit(15000, survivorExit));

    std::filesystem::path lateOut;
    std::vector<std::string> lateArgs = BaseConnectorArgs(20);
    lateArgs.insert(lateArgs.end(), {"--name", "late-host", "--standalone-host",
                                     "--expect-actor", "1"});
    prisonmp::test::ChildProcess lateHost =
        StartLongConnector(server.dir, "late-host", lateArgs, lateOut);
    ExpectOutput(lateOut, "actor=1", 15000, "late-host");
    ExpectServerLog(server, "event=session-ready session=3 actor=1", 15000);
    lateHost.Terminate();
    StopServer(server);
}

// Scenario: an explicit server shutdown notifies every attached session and
// exits cleanly; connectors treat the shutdown as a clean termination.
void ScenarioExplicitShutdownNotifies() {
    ServerGuard server;
    StartRunningServer(server, "shutdown", 8, {}, {"--duration-seconds", "6"});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = BaseConnectorArgs(30);
    hostArgs.insert(hostArgs.end(), {"--name", "host-one", "--standalone-host",
                                     "--expect-actor", "1"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path playerOut;
    std::vector<std::string> playerArgs = BaseConnectorArgs(30);
    playerArgs.insert(playerArgs.end(), {"--name", "player-two", "--standalone-connect",
                                         "--expect-actor", "2"});
    prisonmp::test::ChildProcess player =
        StartLongConnector(server.dir, "player", playerArgs, playerOut);

    ExpectProcessExit(host, "host", 25000);
    ExpectProcessExit(player, "player", 25000);
    Check(prisonmp::test::ReadTextFile(hostOut).find("event=server-shutdown") !=
          std::string::npos);
    Check(prisonmp::test::ReadTextFile(playerOut).find("event=server-shutdown") !=
          std::string::npos);

    uint32_t serverExit = 0;
    Check(server.process.WaitExit(20000, serverExit));
    Check(serverExit == 0);
}

// Scenario: a configuration selecting resources without a loadable resource
// root fails startup before any listener opens.
void ScenarioResourceConfigFailsStartup() {
    ServerGuard server;
    SpawnServer(server, "resource-boundary", 8, {"world_rules"}, {});
    uint32_t exitCode = 0;
    if (!server.process.WaitExit(8000, exitCode)) {
        Fail("server with selected resources did not exit during startup");
    }
    Check(exitCode != 0);
    const std::string output = prisonmp::test::ReadTextFile(server.outPath);
    Check(output.find("resource_root is required when resources are selected") != std::string::npos);
    server.process.Terminate();
}

// Decodes the JSON string value of a "key": "..." field; empty when absent.
std::string JsonStringField(const std::string& json, const std::string& key) {
    const std::string marker = "\"" + key + "\": \"";
    size_t at = json.find(marker);
    if (at == std::string::npos) {
        return {};
    }
    std::string out;
    for (at += marker.size(); at < json.size() && json[at] != '"'; ++at) {
        if (json[at] != '\\') {
            out += json[at];
            continue;
        }
        if (++at >= json.size()) {
            return {};
        }
        if (json[at] == 'u' && at + 4 < json.size()) {
            out += static_cast<char>(std::stoi(json.substr(at + 1, 4), nullptr, 16));
            at += 4;
        } else {
            out += json[at];
        }
    }
    return out;
}

// Scenario: --write-contract emits the server's public contract (including the
// empty canonical resource-set hash) after config validation; an invalid
// config fails before any contract file is written.
void ScenarioWriteContract() {
    const std::string emptyHash = EmptyResourceSetHashHex();

    ServerGuard good;
    PrepareServerDir(good, "contract-good", 8, {});
    const std::filesystem::path contractPath = good.dir / "contract.json";
    LaunchServer(good, {"--write-contract", contractPath.string()});
    {
        uint32_t exitCode = 0;
        if (!good.process.WaitExit(8000, exitCode)) {
            Fail("server with --write-contract did not exit");
        }
        Check(exitCode == 0);
    }
    Check(std::filesystem::exists(contractPath));
    const std::string contract = prisonmp::test::ReadTextFile(contractPath);
    Check(contract.find("\"resourceSet\": \"" + emptyHash + "\"") != std::string::npos);
    Check(contract.find("\"resources\": []") != std::string::npos);
    Check(contract.find("\"api\": []") == std::string::npos);
    Check(JsonStringField(contract, "luaContract") == prisonmp::GenerateLuaContract());
    good.process.Terminate();

    ServerGuard bad;
    PrepareServerDir(bad, "contract-bad", 8, {});
    {
        std::ofstream out(bad.configPath, std::ios::trunc);
        Check(out.good());
        out << "config_version=1\n";
        out << "config_version=1\n"; // duplicate key: strict parse must fail
    }
    const std::filesystem::path badContract = bad.dir / "contract.json";
    LaunchServer(bad, {"--write-contract", badContract.string()});
    {
        uint32_t exitCode = 0;
        if (!bad.process.WaitExit(8000, exitCode)) {
            Fail("server with invalid config and --write-contract did not exit");
        }
        Check(exitCode != 0);
    }
    Check(!std::filesystem::exists(badContract));
    bad.process.Terminate();
}

// Scenario: a standalone player that holds non-ready sends a real
// AuthoriseConnection (RPC 5) StockEvent to the ready host. The server turns the
// valid authorization into a coordinated snapshot: the server begins a
// transfer and asks the host to pause instead of routing rpc 5 immediately.
// The plain host connector never answers, so the transfer aborts when the
// player disconnects; rpc 5 is never routed as an ordinary stock event and
// the player is never marked ready.
void ScenarioPendingAuthorization() {
    ServerGuard server;
    StartRunningServer(server, "pending-auth", 8, {});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = BaseConnectorArgs(16);
    hostArgs.insert(hostArgs.end(), {"--name", "host-ready", "--standalone-host",
                                     "--expect-actor", "1"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    {
        std::vector<std::string> args = BaseConnectorArgs(4);
        args.insert(args.end(), {"--name", "player-pending", "--standalone-connect",
                                 "--expect-actor", "2", "--stock-auth-target", "1"});
        ConnectorRun run = ExpectConnectorOk(server.dir, "player", args);
        Check(run.output.find("event=stock-auth-sent rpc=5 actor=2 target=1") !=
              std::string::npos);
        Check(run.output.find("event=server-reject") == std::string::npos);
    }

    ExpectProcessExit(host, "host", 25000);
    Check(prisonmp::test::ReadTextFile(hostOut).find("event=stock-event-received") ==
          std::string::npos);
    StopServer(server);
    const std::string& log = server.output;
    Check(log.find("event=snapshot-begin transfer=1") != std::string::npos);
    Check(log.find("event=snapshot-pause-sent transfer=1 actor=1") != std::string::npos);
    Check(log.find("event=snapshot-abort transfer=1") != std::string::npos);
    Check(log.find("rpc=5") == std::string::npos); // never routed as a stock event
    Check(log.find("event=session-ready session=2") == std::string::npos);
}

// Scenario: a truncated custom event is rejected as Malformed and the server
// keeps serving: the next host still becomes actor 1.
void ScenarioMalformedPacketRejected() {
    ServerGuard server;
    StartRunningServer(server, "malformed", 8, {});
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "garbage", "--malformed", "--expect-reject"});
        ConnectorRun run = ExpectConnectorRejected(server.dir, "malformed", args, "reason=3");
        Check(run.output.find("event=malformed-sent") != std::string::npos);
    }
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "after-garbage", "--standalone-host", "--expect-actor", "1"});
        ExpectConnectorOk(server.dir, "after-malformed", args);
    }
    StopServer(server);
    Check(server.output.find("invalid custom event") != std::string::npos);
    Check(server.output.find("event=session-ready session=1 actor=1") != std::string::npos);
}

// Scenario: a message type that is retired (8, the old stock hello) or that no
// release has yet is refused before any resource delivery or session
// assignment.
void ScenarioUnknownMessageRefused() {
    ServerGuard server;
    StartRunningServer(server, "unknown-message-refused", 8, {});
    for (const char* type : {"8", "200"}) {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "stock-client", "--unknown-message", type, "--expect-reject"});
        ConnectorRun run = ExpectConnectorRejected(server.dir, std::string("unknown-") + type, args, "reason=3");
        Check(run.output.find("message=message type not supported by this server version") != std::string::npos);
        Check(run.output.find("event=session-accepted") == std::string::npos);
    }
    StopServer(server);
    Check(server.output.find("mode=standalone") != std::string::npos);
    Check(server.output.find("event=session-assigned") == std::string::npos);
}

// Scenario: a disconnected player's actor stays reserved for the grace window
// (a fresh process gets a new actor and token), then expires: its old token
// is rejected and the actor is free for the next fresh process.
void ScenarioGraceExpiryAndFreshProcess() {
    ServerGuard server;
    StartRunningServer(server, "grace-expiry", 8, {},
                       {"--test-tokens-base", "2000000011", "--test-reconnect-grace-ms", "8000"});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = BaseConnectorArgs(75);
    hostArgs.insert(hostArgs.end(), {"--name", "grace-host", "--standalone-host", "--expect-actor", "1"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "leaver", "--standalone-connect", "--expect-actor", "2"});
        ExpectConnectorOk(server.dir, "leaver", args);
    }
    ExpectServerLog(server, "event=session-ended session=2", 15000);
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "fresh-during-grace", "--standalone-connect", "--expect-actor", "3"});
        ExpectConnectorOk(server.dir, "fresh-during-grace", args);
    }
    ExpectServerLog(server, "event=session-expired session=2 actor=2", 20000);
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "late-token", "--standalone-connect", "--reconnect-token",
                                 "2000000012", "--expect-reject"});
        ExpectConnectorRejected(server.dir, "late-token", args, "reason=8");
    }
    {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "fresh-after-grace", "--standalone-connect", "--expect-actor", "2"});
        ExpectConnectorOk(server.dir, "fresh-after-grace", args);
    }
    host.Terminate();
    StopServer(server);
    Check(server.output.find("event=session-reclaimed") == std::string::npos);
    Check(server.output.find("2000000012") == std::string::npos);
}

// Scenario: server query and master listing. A listed server heartbeats the
// master from its game port and says bye with the same token at shutdown; the
// query answers without a session and tracks the player count; a closed port
// fails the query.
void ScenarioServerQueryAndListing() {
    ServerGuard server;
    PrepareServerDir(server, "server-query", 8, {});
    {
        std::ofstream config(server.configPath, std::ios::app);
        config << "public_listing=1\nmaster_server=127.0.0.1:27163\n";
    }
    std::filesystem::path masterOut;
    prisonmp::test::ChildProcess master = StartLongConnector(
        server.dir, "master", {"--listen-heartbeats", "27163", "--seconds", "14"}, masterOut);
    if (!prisonmp::test::WaitForFileContent(masterOut, "event=heartbeat-listening", 5000)) {
        Fail("heartbeat listener did not start");
    }
    LaunchServer(server, {"--duration-seconds", "9"});
    ExpectServerLog(server, "event=server-listen", 8000);

    std::vector<std::string> queryArgs = {"--host", kListenHost, "--port", std::to_string(g_listenPort), "--query"};
    ConnectorRun empty = ExpectConnectorOk(server.dir, "query-empty", queryArgs);
    Check(empty.output.find("event=server-info name=PrisonMP-Integration players=0 max=8 password=0 server-speed=1 "
                            "protocol=14 build=10630057 release=" + std::string(prisonmp::kVersion)) !=
          std::string::npos);
    // The launcher and the server list of 0.1.x ask the old way.
    std::vector<std::string> oldQueryArgs = queryArgs;
    oldQueryArgs.back() = "--query-first-format";
    ConnectorRun old = ExpectConnectorOk(server.dir, "query-first-format", oldQueryArgs);
    Check(old.output.find("players=0 max=8 password=0 server-speed=1 protocol=14 build=10630057 release=unknown") !=
          std::string::npos);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = BaseConnectorArgs(5);
    hostArgs.insert(hostArgs.end(), {"--name", "host-alpha", "--standalone-host", "--expect-actor", "1",
                                     "--resource-set-hash", EmptyResourceSetHashHex()});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);
    ConnectorRun busy = ExpectConnectorOk(server.dir, "query-busy", queryArgs);
    Check(busy.output.find("players=1 max=8") != std::string::npos);

    ConnectorRun closed = RunConnector(server.dir, "query-closed",
                                       {"--host", kListenHost, "--port", "27164", "--query"});
    Check(closed.exitCode == 1);
    Check(closed.output.find("event=server-query-failed") != std::string::npos);

    ExpectProcessExit(host, "host", 20000);
    uint32_t exitCode = 0;
    Check(server.process.WaitExit(15000, exitCode) && exitCode == 0);
    ExpectProcessExit(master, "master", 20000);
    server.output = prisonmp::test::ReadTextFile(server.logPath);
    Check(server.output.find("event=public-listing master=127.0.0.1:27163") != std::string::npos);
    Check(server.output.find("event=master-heartbeat sent=1") != std::string::npos);
    Check(server.output.find("event=master-bye sent=1") != std::string::npos);
    // Three queries from here and the list's check. Its query with another
    // token stays unanswered.
    Check(server.output.find("queries-answered=4") != std::string::npos);
    Check(prisonmp::test::CountOccurrences(server.output, "event=master-check ") == 1);
    const std::string heartbeats = prisonmp::test::ReadTextFile(masterOut);
    Check(heartbeats.find("event=heartbeat from-port=" + std::to_string(g_listenPort) + " protocol=14") !=
          std::string::npos);
    Check(heartbeats.find("event=server-status from-port=" + std::to_string(g_listenPort) +
                          " challenge=7 token-set=1 protocol=14 release=" + prisonmp::kVersion) != std::string::npos);
    Check(heartbeats.find("challenge=8") == std::string::npos);
    Check(heartbeats.find("event=bye from-port=" + std::to_string(g_listenPort) + " token-set=1") != std::string::npos);
    Check(heartbeats.find("heartbeat-invalid") == std::string::npos);
}

// Scenario: presence and chat. Names are cleaned and made unique, every
// active session gets the roster on join, ready and leave, chat is stamped
// with the sender's actor, a burst beyond five lines is dropped, the operator
// can say and list players, and malformed chat rejects the client.
void ScenarioPresenceAndChat() {
    ServerGuard server;
    StartRunningServer(server, "presence-chat", 8, {});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = BaseConnectorArgs(12);
    hostArgs.insert(hostArgs.end(), {"--name", "  Warden   Alpha ", "--standalone-host", "--expect-actor", "1",
                                     "--resource-set-hash", EmptyResourceSetHashHex(), "--expect-chat", "6"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    {
        std::vector<std::string> args = BaseConnectorArgs(4);
        args.insert(args.end(), {"--name", "warden alpha", "--standalone-connect", "--expect-actor", "2", "--chat",
                                 "lights out", "--chat-count", "8"});
        ConnectorRun run = ExpectConnectorOk(server.dir, "player2", args);
        Check(run.output.find("event=presence change=joined actor=2 reason=0 players=2 "
                              "names=1:Warden Alpha:ready,2:warden alpha (2)") != std::string::npos);
        Check(prisonmp::test::CountOccurrences(run.output, "event=chat-received actor=2 text=lights out") == 5);
    }
    ExpectOutput(hostOut, "event=presence change=left actor=2", 5000, "host");
    SendLine(server, "players");
    SendLine(server, "say count at noon");
    ExpectServerLog(server, "event=chat actor=0", 5000);
    ExpectConnectorRejected(server.dir, "bad-chat", {"--host", kListenHost, "--port", std::to_string(g_listenPort),
                                                     "--seconds", "4", "--chat-invalid", "--expect-reject"},
                            "message=invalid chat");

    ExpectProcessExit(host, "host", 25000);
    StopServer(server);
    const std::string& log = server.output;
    Check(log.find("event=player-name actor=1 name=Warden Alpha") != std::string::npos);
    Check(log.find("event=player-name actor=2 name=warden alpha (2)") != std::string::npos);
    Check(log.find("event=presence change=joined actor=1 reason=0 players=1 recipients=1") != std::string::npos);
    Check(log.find("event=presence change=ready actor=1") != std::string::npos);
    Check(log.find("event=presence change=joined actor=2 reason=0 players=2 recipients=2") != std::string::npos);
    Check(log.find("event=presence change=left actor=2") != std::string::npos);
    Check(prisonmp::test::CountOccurrences(log, "event=chat actor=2 recipients=2 text=lights out") == 5);
    Check(prisonmp::test::CountOccurrences(log, "event=chat-dropped actor=2 reason=rate") == 3);
    // The player is told once, not for every line.
    Check(prisonmp::test::CountOccurrences(
              log, "event=chat-private to=2 text=Slow down: this server takes 60 chat lines a minute.") == 1);
    Check(log.find("event=players count=1") != std::string::npos);
    Check(log.find("event=player actor=1 role=host ready=1 name=Warden Alpha") != std::string::npos);
    Check(log.find("event=chat actor=0 recipients=1 text=count at noon") != std::string::npos);
    Check(log.find("message=invalid chat") != std::string::npos);

    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    Check(prisonmp::test::CountOccurrences(hostLog, "event=chat-received actor=2 text=lights out") == 5);
    Check(hostLog.find("event=chat-received actor=0 text=count at noon") != std::string::npos);
    Check(hostLog.find("event=chat-result received=6 expected=6") != std::string::npos);
}

// Scenario: a player with the right makes another one an admin by name. Both are
// told, the server keeps it in ops.txt across a restart, and the admin cannot
// give the rights away for themselves while the console can take them.
void ScenarioOpSurvivesARestart() {
    ServerGuard server;
    PrepareServerDir(server, "op-command", 8, {});
    {
        std::ofstream config(server.configPath, std::ios::app);
        config << "bans_path=" << (server.dir / "bans.txt").string()
               << "\nadd_ace group.admin command allow\nadd_ace builtin.everyone command.op allow\n"
               << "server_message=Mind the east yard\n";
    }
    const std::string key = (server.dir / "second.key").string();
    const auto startHost = [&](const std::string& tag, std::filesystem::path& out) {
        std::vector<std::string> args = BaseConnectorArgs(40);
        args.insert(args.end(), {"--name", "Warden", "--standalone-host", "--expect-actor", "1", "--resource-set-hash",
                                 EmptyResourceSetHashHex(), "--identity-key", (server.dir / "first.key").string()});
        return StartLongConnector(server.dir, tag, args, out);
    };
    const auto second = [&](const std::string& tag, const std::string& chat) {
        std::vector<std::string> args = BaseConnectorArgs(3);
        args.insert(args.end(), {"--name", "Second Player", "--standalone-connect", "--identity-key", key,
                                 "--chat", chat});
        return ExpectConnectorOk(server.dir, tag, args).output;
    };

    LaunchServer(server, {});
    ExpectServerLog(server, "event=server-listen", 8000);
    std::filesystem::path hostOut;
    prisonmp::test::ChildProcess host = startHost("host-1", hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);
    // The server menu says who is an admin the moment it changes.
    ExpectOutput(hostOut, "event=server-menu bag=0 key=prisonmp:menu.message value=Mind the east yard", 5000, "host");
    ExpectOutput(hostOut, "event=server-menu bag=0 key=prisonmp:menu.name value=", 5000, "host");
    Check(prisonmp::test::ReadTextFile(hostOut).find("key=prisonmp:menu.admin") == std::string::npos);
    // The game hears of the right it got, and lost, without a rejoin.
    SendLine(server, "op 1");
    ExpectServerLog(server, "event=speed-status-sent actor=1 speed=1 may-change=1", 5000);
    ExpectOutput(hostOut, "event=server-menu bag=1 key=prisonmp:menu.admin value=yes", 5000, "host");
    SendLine(server, "deop Warden");
    ExpectServerLog(server, "event=op-revoked identifier=license:", 5000);
    ExpectOutput(hostOut, "event=server-menu bag=1 key=prisonmp:menu.admin value=none", 5000, "host");
    Check(second("nobody", "/op Nobody Here").find("text=Nobody here is called Nobody Here.") != std::string::npos);
    Check(second("denied", "/kick 1").find("text=You are not allowed to use /kick.") != std::string::npos);
    // A name proves nothing: it only says who that is and what to type. The
    // number is not known before, because left sessions keep theirs a while.
    std::vector<std::string> namedArgs = BaseConnectorArgs(15);
    namedArgs.insert(namedArgs.end(), {"--name", "Second Player", "--standalone-connect", "--identity-key", key,
                                       "--chat", "/op Second Player"});
    std::filesystem::path namedOut;
    prisonmp::test::ChildProcess named = StartLongConnector(server.dir, "by-name", namedArgs, namedOut);
    ExpectServerLog(server, "text=Second Player (player ", 10000);
    ExpectServerLog(server, "anyone can pick that name.", 2000);
    const std::string answered = prisonmp::test::ReadTextFile(server.logPath);
    const std::string open = "text=Second Player (player ";
    const std::string number = answered.substr(answered.find(open) + open.size(), 1);
    Check(answered.find("use /op " + number + ".") != std::string::npos);
    // Only the console's "op 1" above has promoted anybody so far.
    Check(prisonmp::test::CountOccurrences(answered, "event=op-granted") == 1);
    SendLine(server, "op " + number);
    ExpectServerLog(server, "event=op-granted identifier=license:", 5000);
    ExpectOutput(namedOut, "text=The server made you an admin.", 5000, "by-name");
    ExpectProcessExit(named, "by-name", 30000);
    const std::string file = prisonmp::test::ReadTextFile(server.dir / "ops.txt");
    Check(file.find("license:") != std::string::npos && file.find(" Second Player\n") != std::string::npos);
    StopServer(server);
    host.Terminate();
    Check(server.output.find("event=op-granted identifier=license:") != std::string::npos);
    Check(server.output.find("name=Second Player (player ") != std::string::npos);
    Check(server.output.find("event=speed-status-sent actor=1 speed=1 may-change=0", server.output.find("event=op-revoked ")) !=
          std::string::npos);

    std::filesystem::remove(server.logPath);
    LaunchServer(server, {});
    ExpectServerLog(server, "event=server-listen", 8000);
    ExpectServerLog(server, "ops=1 ops-path=", 1000);
    host = startHost("host-2", hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);
    SendLine(server, "aces");
    ExpectServerLog(server, " group.admin source=op since=", 5000);
    Check(second("says", "/say all quiet").find("event=chat-received actor=0 text=all quiet") != std::string::npos);
    Check(second("own", "/deop Second Player").find("text=You cannot take your own admin rights away.") != std::string::npos);
    const std::string license = file.substr(file.find("license:"), 48);
    SendLine(server, "deop " + license);
    ExpectServerLog(server, "event=op-revoked identifier=" + license + " name=Second Player by=console", 5000);
    Check(prisonmp::test::ReadTextFile(server.dir / "ops.txt").find("license:") == std::string::npos);
    host.Terminate();
    StopServer(server);
}

// Scenario: host_admin=1 makes the player whose PC keeps the named identity
// key an admin, with no rule written by hand, and tells them. Another player
// stays without rights, and the host cannot be deopped.
void ScenarioHostIsAdmin() {
    ServerGuard server;
    PrepareServerDir(server, "host-admin", 8, {});
    const std::string hostKey = (server.dir / "host.key").string();
    {
        std::ofstream config(server.configPath, std::ios::app);
        config << "bans_path=" << (server.dir / "bans.txt").string() << "\nhost_admin=1\nhost_key_path=" << hostKey
               << "\n";
    }
    LaunchServer(server, {});
    ExpectServerLog(server, "event=server-listen", 8000);
    ExpectServerLog(server, "event=host-admin state=on identifier=license:", 1000);
    Check(prisonmp::test::ReadTextFile(server.logPath).find("admin-rule=added") != std::string::npos);
    std::vector<std::string> args = BaseConnectorArgs(40);
    args.insert(args.end(), {"--name", "Warden", "--standalone-host", "--expect-actor", "1", "--resource-set-hash",
                             EmptyResourceSetHashHex(), "--identity-key", hostKey});
    std::filesystem::path hostOut;
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", args, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);
    ExpectServerLog(server, "event=host-admin-joined actor=1", 5000);
    ExpectOutput(hostOut, "key=prisonmp:menu.admin value=yes", 5000, "host");
    ExpectOutput(hostOut, "text=This server runs on your PC, so you are an admin here.", 5000, "host");
    ExpectServerLog(server, "event=speed-status-sent actor=1 speed=1 may-change=1", 5000);
    std::vector<std::string> other = BaseConnectorArgs(3);
    other.insert(other.end(), {"--name", "Second Player", "--standalone-connect", "--identity-key",
                               (server.dir / "second.key").string(), "--chat", "/kick 1"});
    const std::string denied = ExpectConnectorOk(server.dir, "second", other).output;
    Check(denied.find("text=You are not allowed to use /kick.") != std::string::npos);
    Check(denied.find("This server runs on your PC") == std::string::npos);
    SendLine(server, "deop 1");
    ExpectServerLog(server, "is this server's host. host_admin=0 in server.conf ends that.", 5000);
    host.Terminate();
    StopServer(server);
}

// Scenario: "restart" on the console saves and stops like quit, and leaves
// with the exit code that asks the server's starter for another start. A
// player with the right to restart resources cannot restart the server.
void ScenarioRestartAsksTheStarter() {
    ServerGuard server;
    PrepareServerDir(server, "restart-server", 8, {});
    {
        std::ofstream config(server.configPath, std::ios::app);
        config << "bans_path=" << (server.dir / "bans.txt").string()
               << "\nadd_ace builtin.everyone command.restart allow\n";
    }
    LaunchServer(server, {});
    ExpectServerLog(server, "event=server-listen", 8000);
    std::vector<std::string> args = BaseConnectorArgs(4);
    args.insert(args.end(), {"--name", "Warden", "--standalone-host", "--expect-actor", "1", "--resource-set-hash",
                             EmptyResourceSetHashHex(), "--chat", "/restart"});
    const std::string refused = ExpectConnectorOk(server.dir, "player", args).output;
    Check(refused.find("Only the console and the admin panel restart the server.") != std::string::npos);
    SendLine(server, "restart");
    uint32_t exitCode = 0;
    if (!server.process.WaitExit(15000, exitCode)) {
        Fail("the server did not stop for a restart");
    }
    Check(exitCode == 75);
    const std::string log = prisonmp::test::ReadTextFile(server.logPath);
    Check(log.find("event=console-restart") != std::string::npos &&
          log.find("event=console-restart") < log.find("event=server-stopped") &&
          log.find(" restart=1") != std::string::npos);
}

// Abusive clients connect from this address, players from kListenHost, so on
// one PC they are two addresses to the server.
constexpr const char* kAbuserAddress = "127.0.0.2";

std::vector<std::string> AbuserArgs(uint32_t seconds, const std::vector<std::string>& mode) {
    std::vector<std::string> args = BaseConnectorArgs(seconds);
    args.insert(args.end(), {"--name", "abuser", "--bind", kAbuserAddress});
    args.insert(args.end(), mode.begin(), mode.end());
    return args;
}

// The number after key= in a connector's summary line, 0 when it is absent.
uint32_t SummaryValue(const std::string& output, const std::string& key) {
    const size_t line = output.find("-summary ");
    const size_t at = line == std::string::npos ? line : output.find(" " + key + "=", line);
    return at == std::string::npos ? 0 : static_cast<uint32_t>(std::stoul(output.substr(at + key.size() + 2)));
}

// A server with a host and players 2 to last connected from one address.
struct Room {
    ServerGuard server;
    std::vector<prisonmp::test::ChildProcess> players;

    void Join(int actor, uint32_t seconds) {
        std::vector<std::string> args = BaseConnectorArgs(seconds);
        args.insert(args.end(), {"--name", "player-" + std::to_string(actor), "--expect-actor", std::to_string(actor),
                                 actor == 1 ? "--standalone-host" : "--standalone-connect"});
        std::filesystem::path out;
        players.push_back(StartLongConnector(server.dir, "player" + std::to_string(actor), args, out));
        ExpectServerLog(server, "event=session-assigned session=" + std::to_string(actor) + " actor=" +
                                    std::to_string(actor), 10000);
        if (actor == 1) {
            ExpectServerLog(server, "event=session-ready session=1 actor=1", 10000);
        }
    }

    // Every player stayed connected for its whole window and left on its own.
    void ExpectUndisturbed() {
        for (size_t i = 0; i < players.size(); ++i) {
            ExpectProcessExit(players[i], "player" + std::to_string(i + 1), 60000);
        }
        StopServer(server);
        Check(server.output.find("event=transport-timeout") == std::string::npos);
        Check(server.output.find(kAbuserAddress) == std::string::npos);
    }
};

// Scenario: one address opens 40 connections and only sends heartbeats. It
// gets 16 of them, the rest are refused as ServerFull, and players from
// another address still fill the room, while the server answers queries. The
// log names the address by its ip: identifier only.
void ScenarioSquattersKeepNobodyOut() {
    Room room;
    StartRunningServer(room.server, "squatters", 8, {});
    room.Join(1, 24);
    room.Join(2, 23);
    std::filesystem::path squatOut;
    prisonmp::test::ChildProcess squat =
        StartLongConnector(room.server.dir, "squat", AbuserArgs(12, {"--squat", "40"}), squatOut);
    ExpectServerLog(room.server, "event=hello-accepted transport=17 name=abuser", 10000);
    for (int actor = 3; actor <= 8; ++actor) {
        room.Join(actor, 14);
    }
    ConnectorRun query = ExpectConnectorOk(room.server.dir, "query",
                                           {"--host", kListenHost, "--port", std::to_string(g_listenPort), "--query"});
    Check(query.output.find("players=8 max=8") != std::string::npos);
    ExpectProcessExit(squat, "squat", 20000);
    room.ExpectUndisturbed();
    const std::string summary = prisonmp::test::ReadTextFile(squatOut);
    if (SummaryValue(summary, "accepted") != 16 || SummaryValue(summary, "open") != 16 ||
        SummaryValue(summary, "reason-9") == 0) {
        Fail("unexpected squat result:\n" + Tail(summary));
    }
    Check(room.server.output.find("event=address-limited ip=ip:") != std::string::npos);
    Check(room.server.output.find("limit=address_pending_max max=16 refused=") != std::string::npos);
}

// Scenario: one address sends 100 connect requests and never answers the
// server. Those half-open handshakes take transport slots too; players from
// another address still get in at once, and the server drops them and says so.
void ScenarioHalfOpenConnectionsKeepNobodyOut() {
    Room room;
    StartRunningServer(room.server, "half-open", 8, {});
    room.Join(1, 20);
    std::filesystem::path halfOpenOut;
    prisonmp::test::ChildProcess halfOpen =
        StartLongConnector(room.server.dir, "half-open", AbuserArgs(10, {"--squat", "100", "--half-open"}), halfOpenOut);
    ExpectOutput(halfOpenOut, "event=half-open-sent count=100", 5000, "half-open");
    for (int actor = 2; actor <= 8; ++actor) {
        room.Join(actor, 14);
    }
    ExpectServerLog(room.server, "event=handshakes-expired count=", 15000);
    ExpectProcessExit(halfOpen, "half-open", 20000);
    room.ExpectUndisturbed();
}

// Scenario: connections that never ask for a session are dropped with Timeout
// after session_deadline_seconds; a player in a session is not, however long
// it stays.
void ScenarioSessionDeadline() {
    Room room;
    PrepareServerDir(room.server, "session-deadline", 8, {});
    {
        std::ofstream config(room.server.configPath, std::ios::app);
        config << "session_deadline_seconds=10\n";
    }
    LaunchServer(room.server, {});
    ExpectServerLog(room.server, "event=server-listen", 8000);
    room.Join(1, 20);
    room.Join(2, 19);
    ConnectorRun squat = ExpectConnectorOk(room.server.dir, "squat", AbuserArgs(15, {"--squat", "2"}));
    if (SummaryValue(squat.output, "accepted") != 2 || SummaryValue(squat.output, "open") != 0 ||
        SummaryValue(squat.output, "reason-5") != 2) {
        Fail("unexpected squat result:\n" + Tail(squat.output));
    }
    room.ExpectUndisturbed();
    Check(prisonmp::test::CountOccurrences(room.server.output, "event=session-deadline ") == 2);
    Check(room.server.output.find("message=no session within 10 seconds") != std::string::npos);
}

// Scenario: one address connects over and over. Past its budget it is refused
// as RateLimited, and a player from another address joins as usual.
void ScenarioReconnectFlood() {
    Room room;
    StartRunningServer(room.server, "reconnect-flood", 8, {});
    room.Join(1, 40);
    room.Join(2, 39);
    ConnectorRun flood =
        ExpectConnectorOk(room.server.dir, "flood", AbuserArgs(30, {"--reconnect-rounds", "200"}));
    const uint32_t accepted = SummaryValue(flood.output, "accepted");
    const uint32_t allowed = 120 + SummaryValue(flood.output, "ms") * 2 / 1000 + 1;
    if (accepted < 120 || accepted > allowed || SummaryValue(flood.output, "reason-7") == 0) {
        Fail("unexpected reconnect result, allowed " + std::to_string(allowed) + ":\n" + Tail(flood.output));
    }
    room.Join(3, 5);
    room.ExpectUndisturbed();
    Check(room.server.output.find("limit=address_connects_per_minute max=120 refused=") != std::string::npos);
}

// Scenario: one client joins, leaves and reclaims its session on one
// connection without a pause. Every round sends it the resources again, so
// past the address's join budget it is refused as RateLimited; a player from
// another address joins as usual.
void ScenarioJoinFlood() {
    Room room;
    StartRunningServer(room.server, "join-flood", 8, {});
    room.Join(1, 30);
    std::vector<std::string> args =
        AbuserArgs(20, {"--standalone-connect", "--join-rounds", "200", "--expect-reject"});
    ConnectorRun flood = ExpectConnectorRejected(room.server.dir, "flood", args, "reason=7");
    const size_t joins = prisonmp::test::CountOccurrences(flood.output, "event=session-accepted");
    if (joins < 40 || joins > 44) {
        Fail("the abuser joined " + std::to_string(joins) + " times:\n" + Tail(flood.output));
    }
    std::vector<std::string> player = BaseConnectorArgs(4);
    player.insert(player.end(), {"--name", "player", "--standalone-connect", "--expect-actor", "3"});
    ExpectConnectorOk(room.server.dir, "player", player);
    room.ExpectUndisturbed();
    Check(prisonmp::test::CountOccurrences(room.server.output, "event=resource-manifest-sent") == joins + 2);
    Check(room.server.output.find("limit=address_joins_per_minute max=8 refused=1") != std::string::npos);
}

// Scenario: a full room behind one address comes back three times in a row,
// as after a server restart, all eight at once, while eight more games at the
// same address sit in their menu with an open connection. Nobody is refused.
void ScenarioFullRoomRejoinsFromOneAddress() {
    ServerGuard server;
    StartRunningServer(server, "one-address", 8, {}, {"--test-reconnect-grace-ms", "200"});
    std::vector<std::string> idleArgs = BaseConnectorArgs(30);
    idleArgs.insert(idleArgs.end(), {"--name", "idle", "--squat", "8"});
    std::filesystem::path idleOut;
    prisonmp::test::ChildProcess idle = StartLongConnector(server.dir, "idle", idleArgs, idleOut);
    ExpectServerLog(server, "event=hello-accepted transport=9 name=idle", 10000);
    for (int wave = 0; wave < 3; ++wave) {
        const std::string suffix = "-" + std::to_string(wave);
        std::vector<std::string> hostArgs = BaseConnectorArgs(6);
        hostArgs.insert(hostArgs.end(), {"--name", "host", "--standalone-host", "--expect-actor", "1"});
        std::filesystem::path out;
        std::vector<prisonmp::test::ChildProcess> games;
        const size_t before = prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(server.logPath),
                                                               "event=session-ready");
        games.push_back(StartLongConnector(server.dir, "host" + suffix, hostArgs, out));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(server.logPath), "event=session-ready") ==
               before) {
            Check(std::chrono::steady_clock::now() < deadline);
            ::Sleep(20);
        }
        for (int player = 2; player <= 8; ++player) {
            std::vector<std::string> args = BaseConnectorArgs(3);
            args.insert(args.end(), {"--name", "game-" + std::to_string(player), "--standalone-connect"});
            games.push_back(StartLongConnector(server.dir, "game" + std::to_string(player) + suffix, args, out));
        }
        for (size_t i = games.size(); i-- > 0;) {
            ExpectProcessExit(games[i], "game" + std::to_string(i + 1) + suffix, 20000);
        }
        ::Sleep(1500); // the host's reservation runs out
    }
    idle.Terminate();
    StopServer(server);
    Check(prisonmp::test::CountOccurrences(server.output, "event=session-assigned") == 24);
    Check(server.output.find("event=reject") == std::string::npos);
    Check(server.output.find("event=address-limited") == std::string::npos);
}

// Scenario: the operator bans an address by the ip: identifier the log shows.
// Its open connections end at once and new ones are refused as Banned, before
// they are sent anything; players from another address are not touched.
void ScenarioBanByIpIdentifier() {
    Room room;
    PrepareServerDir(room.server, "ban-ip", 8, {});
    {
        std::ofstream config(room.server.configPath, std::ios::app);
        config << "bans_path=" << (room.server.dir / "bans.txt").string() << "\n";
    }
    LaunchServer(room.server, {});
    ExpectServerLog(room.server, "event=server-listen", 8000);
    room.Join(1, 16);
    std::filesystem::path squatOut;
    prisonmp::test::ChildProcess squat =
        StartLongConnector(room.server.dir, "squat", AbuserArgs(6, {"--squat", "3"}), squatOut);
    ExpectServerLog(room.server, "event=hello-accepted transport=5 name=abuser", 10000);
    const std::string log = prisonmp::test::ReadTextFile(room.server.logPath);
    const std::string marker = "event=transport-connect transport=5 ip=";
    const size_t at = log.find(marker);
    Check(at != std::string::npos);
    const std::string identifier = log.substr(at + marker.size(), 43);
    SendLine(room.server, "ban " + identifier + " squatting");
    ExpectServerLog(room.server, "event=banned identifier=" + identifier + " by=console reason=squatting", 5000);
    ExpectProcessExit(squat, "squat", 15000);
    Check(SummaryValue(prisonmp::test::ReadTextFile(squatOut), "reason-20") == 3);
    ConnectorRun again = ExpectConnectorOk(room.server.dir, "again", AbuserArgs(3, {"--squat", "2"}));
    Check(SummaryValue(again.output, "accepted") == 0 && SummaryValue(again.output, "reason-20") == 2);
    room.ExpectUndisturbed();
}

// Scenario: queries that use up the server's reply budget do not keep the
// server list's own check from being answered.
void ScenarioQueryFloodKeepsTheListing() {
    ServerGuard server;
    PrepareServerDir(server, "query-flood", 8, {});
    {
        std::ofstream config(server.configPath, std::ios::app);
        config << "public_listing=1\nmaster_server=127.0.0.1:27165\n";
    }
    std::filesystem::path masterOut;
    prisonmp::test::ChildProcess master = StartLongConnector(
        server.dir, "master", {"--listen-heartbeats", "27165", "--check-delay-ms", "4000", "--seconds", "9"}, masterOut);
    ExpectOutput(masterOut, "event=heartbeat-listening", 5000, "master");
    LaunchServer(server, {"--duration-seconds", "9"});
    ExpectServerLog(server, "event=server-listen", 8000);
    // Runs before, during and after the check.
    ConnectorRun flood = ExpectConnectorOk(
        server.dir, "flood", {"--host", kListenHost, "--port", std::to_string(g_listenPort), "--query-flood", "6"});
    ExpectOutput(masterOut, "event=server-status from-port=" + std::to_string(g_listenPort), 100, "master");
    // The budget was really gone: 100 at once and 50 a second.
    Check(SummaryValue(flood.output, "sent") > 5000);
    Check(SummaryValue(flood.output, "answered") >= 100 && SummaryValue(flood.output, "answered") < 500);
    ExpectProcessExit(master, "master", 15000);
    uint32_t exitCode = 0;
    Check(server.process.WaitExit(15000, exitCode) && exitCode == 0);
}

struct NamedScenario {
    const char* name;
    void (*run)();
};

const NamedScenario kSessionScenarios[] = {
    {"host-players-heartbeat-disconnect", ScenarioHostPlayersHeartbeatDisconnect},
    {"no-host-rejected", ScenarioNoHostRejected},
    {"log-injection-escaped", ScenarioLogInjectionEscaped},
    {"join-authentication", ScenarioJoinAuthentication},
    {"second-host-conflict", ScenarioSecondHostConflict},
    {"public-server-takes-no-host", ScenarioPublicServerTakesNoHost},
    {"capacity-rejected", ScenarioCapacityRejected},
    {"wrong-protocol-and-build", ScenarioWrongProtocolAndBuild},
    {"stale-resource-hash-rejected", ScenarioStaleResourceHashRejected},
    {"same-token-reconnect", ScenarioSameTokenReconnect},
    {"host-loss-ends-world", ScenarioHostLossEndsWorld},
    {"explicit-shutdown-notifies", ScenarioExplicitShutdownNotifies},
    {"resource-config-fails-startup", ScenarioResourceConfigFailsStartup},
    {"write-contract", ScenarioWriteContract},
    {"pending-authorization", ScenarioPendingAuthorization},
    {"malformed-packet", ScenarioMalformedPacketRejected},
    {"unknown-message-refused", ScenarioUnknownMessageRefused},
    {"grace-expiry", ScenarioGraceExpiryAndFreshProcess},
    {"server-query-and-listing", ScenarioServerQueryAndListing},
    {"presence-and-chat", ScenarioPresenceAndChat},
    {"squatters-keep-nobody-out", ScenarioSquattersKeepNobodyOut},
    {"half-open-connections-keep-nobody-out", ScenarioHalfOpenConnectionsKeepNobodyOut},
    {"session-deadline", ScenarioSessionDeadline},
    {"reconnect-flood", ScenarioReconnectFlood},
    {"join-flood", ScenarioJoinFlood},
    {"full-room-rejoins-from-one-address", ScenarioFullRoomRejoinsFromOneAddress},
    {"ban-by-ip-identifier", ScenarioBanByIpIdentifier},
    {"client-info-and-added-fields", ScenarioClientInfoAndAddedFields},
    {"required-dlc", ScenarioRequiredDlc},
    {"query-flood-keeps-the-listing", ScenarioQueryFloodKeepsTheListing},
    {"op-survives-a-restart", ScenarioOpSurvivesARestart},
    {"host-is-admin", ScenarioHostIsAdmin},
    {"restart-asks-the-starter", ScenarioRestartAsksTheStarter},
};

// Runs every shards-th scenario from shard on, each shard on its own port so
// CTest can run the shards side by side.
void RunSessionScenarios(size_t shard, size_t shards) {
    g_listenPort = static_cast<uint16_t>(shards == 1 ? 27151 : 27181 + shard);
    // PRISONMP_SCENARIO=NAME runs only that scenario (when iterating on one).
    char only[64] = {};
    const DWORD onlyLength = ::GetEnvironmentVariableA("PRISONMP_SCENARIO", only, sizeof(only));
    for (size_t i = shard; i < std::size(kSessionScenarios); i += shards) {
        if (onlyLength > 0 && onlyLength < sizeof(only) && kSessionScenarios[i].name != std::string(only)) {
            continue;
        }
        const auto started = std::chrono::steady_clock::now();
        kSessionScenarios[i].run();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        std::cout << "scenario " << kSessionScenarios[i].name << " ok ms=" << ms.count() << '\n';
    }
}

} // namespace

PRISONMP_TEST(session_transport_suite) {
    RunSessionScenarios(0, 1);
}

PRISONMP_TEST(session_transport_shard_1) {
    RunSessionScenarios(0, 4);
}

PRISONMP_TEST(session_transport_shard_2) {
    RunSessionScenarios(1, 4);
}

PRISONMP_TEST(session_transport_shard_3) {
    RunSessionScenarios(2, 4);
}

PRISONMP_TEST(session_transport_shard_4) {
    RunSessionScenarios(3, 4);
}
