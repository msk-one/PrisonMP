#include "integration_support.h"
#include "test_support.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "prisonmp/crypto.h"
#include "prisonmp/protocol.h"
#include "prisonmp/world_directory.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

// Coordinated snapshot integration. A simulated host connector
// produces a synthetic save through the exact stock save RPCs (1 = count,
// 3 = chunk) and answers SnapshotControl phases; a simulated joiner connector
// binds its transfer from Pause, validates the numbered SnapshotData
// envelopes, hashes the exact stock chunk bytes, reports Loaded, and only
// claims SessionReady with the matching transfer id after Resume. The real
// server under test drives the coordinator, the barrier, the bounded queues,
// and the scheduled (nonblocking) chunk delay.

namespace {

constexpr const char* kListenHost = "127.0.0.1";
// The scripting suite moves to its own port so it can run beside the
// session suite.
uint16_t g_listenPort = 27151;
constexpr uint32_t kConnectorTimeoutMs = 30000;

[[noreturn]] void Fail(const std::string& message) {
    throw std::runtime_error(message);
}

std::string Tail(const std::string& text, size_t maxChars = 1200) {
    if (text.size() <= maxChars) {
        return text;
    }
    return text.substr(text.size() - maxChars);
}

void RequireContains(const std::string& text, const std::string& needle, const std::string& what) {
    if (text.find(needle) == std::string::npos) {
        Fail(what + " lacks '" + needle + "':\n" + Tail(text));
    }
}

void RequireAbsent(const std::string& text, const std::string& needle, const std::string& what) {
    if (text.find(needle) != std::string::npos) {
        Fail(what + " must not contain '" + needle + "':\n" + Tail(text));
    }
}

void RequireOrder(const std::string& text, const std::string& first, const std::string& second,
                  const std::string& what) {
    const size_t a = text.find(first);
    const size_t b = text.find(second);
    if (a == std::string::npos || b == std::string::npos || a >= b) {
        Fail(what + " out of order: '" + first + "' then '" + second + "':\n" + Tail(text));
    }
}

void RequireSequence(const std::string& text, const std::vector<std::string>& steps,
                     const std::string& what) {
    size_t at = 0;
    for (const auto& step : steps) {
        const size_t found = text.find(step, at);
        if (found == std::string::npos) {
            Fail(what + " sequence broken at '" + step + "':\n" + Tail(text));
        }
        at = found + step.size();
    }
}

std::string EmptyResourceSetHashHex() {
    const std::string hex = prisonmp::Sha256Hex(nullptr, 0);
    Check(!hex.empty());
    return hex;
}

void WriteServerConfig(const std::filesystem::path& configPath,
                       const std::filesystem::path& logPath,
                       int maxPlayers, const std::string& extraConfig) {
    std::ofstream out(configPath, std::ios::trunc);
    Check(out.good());
    out << "config_version=1\n";
    out << "server_name=PrisonMP-Snapshot\n";
    out << "listen_host=" << kListenHost << "\n";
    out << "listen_port=" << g_listenPort << "\n";
    out << "max_players=" << maxPlayers << "\n";
    out << "mode=standalone\n";
    out << "log_path=" << logPath.string() << "\n";
    if (extraConfig.find("resources=") == std::string::npos) {
        out << "resources=\n";
    }
    out << extraConfig;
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

// Sync probes are off unless a scenario asks for them: each probe counts as
// gameplay, which would shift the exact gameplay counts other scenarios check.
void StartRunningServer(ServerGuard& server, const std::string& name, int maxPlayers,
                        const std::vector<std::string>& extraArgs = {},
                        const std::string& extraConfig = "sync_check_seconds=0\n") {
    server.dir = prisonmp::test::MakeTestDir(name);
    server.configPath = server.dir / "server.conf";
    server.logPath = server.dir / "server.log";
    server.outPath = server.dir / "server-stdout.log";
    WriteServerConfig(server.configPath, server.logPath, maxPlayers, extraConfig);
    std::vector<std::string> args = {"--config", server.configPath.string()};
    args.insert(args.end(), extraArgs.begin(), extraArgs.end());
    std::string error;
    Check(server.process.Start(prisonmp::test::ServerExecutable(), args, server.outPath,
                               true, error));
    if (!prisonmp::test::WaitForFileContent(server.logPath, "event=server-listen", 8000)) {
        Fail("server did not start listening; output:\n" +
             Tail(prisonmp::test::ReadTextFile(server.outPath)));
    }
}

void StopServer(ServerGuard& server) {
    uint32_t exitCode = 0;
    if (server.process.WaitExit(1500, exitCode)) {
        if (exitCode != 0) {
            Fail("server exited with code " + std::to_string(exitCode) + ":\n" +
                 Tail(prisonmp::test::ReadTextFile(server.outPath)));
        }
    } else {
        server.process.Terminate(); // exact child handle; test teardown only
    }
    server.output = prisonmp::test::ReadTextFile(server.logPath);
}

std::vector<std::string> BaseConnectorArgs(uint32_t seconds) {
    return {"--host", kListenHost, "--port", std::to_string(g_listenPort),
            "--seconds", std::to_string(seconds)};
}

// Starts a connector that is expected to stay alive; the caller waits and
// terminates it. Used for hosts/joiners that must persist across a transfer.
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
                       const std::filesystem::path& outPath, uint32_t timeoutMs,
                       uint32_t expectedExitCode = 0) {
    uint32_t exitCode = 0;
    if (!process.WaitExit(timeoutMs, exitCode)) {
        Fail("process " + tag + " did not exit within " + std::to_string(timeoutMs) + " ms");
    }
    if (exitCode != expectedExitCode) {
        Fail("process " + tag + " exited with code " + std::to_string(exitCode) + ":\n" +
             Tail(prisonmp::test::ReadTextFile(outPath)));
    }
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

std::vector<std::string> SimHostArgs(uint32_t seconds, const std::string& name) {
    std::vector<std::string> args = BaseConnectorArgs(seconds);
    args.insert(args.end(), {"--name", name, "--standalone-host", "--expect-actor", "1",
                             "--resource-set-hash", EmptyResourceSetHashHex(),
                             "--snapshot-sim-host"});
    return args;
}

std::vector<std::string> SimJoinerArgs(uint32_t seconds, const std::string& name,
                                       const std::string& expectActor) {
    std::vector<std::string> args = BaseConnectorArgs(seconds);
    args.insert(args.end(), {"--name", name, "--standalone-connect", "--expect-actor",
                             expectActor, "--stock-auth-target", "1", "--snapshot-sim-joiner"});
    return args;
}

// Scenario: valid authorization starts a coordinated transfer. The synthetic
// save reaches only the assigned joiner with the exact stock bytes, the
// count/hash/resume/ready order holds, three distinct actor identities exist,
// and a second joiner is queued until the first transfer completes.
void ScenarioCoordinatedSnapshotTransfer() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-transfer", 8);

    std::filesystem::path hostOut;
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", SimHostArgs(60, "host-sim"), hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    // The joiner holds its Loaded report so the transfer stays active long
    // enough for the second joiner to arrive and be queued deterministically.
    std::filesystem::path joiner1Out;
    std::vector<std::string> joiner1Args = SimJoinerArgs(45, "joiner-one", "2");
    joiner1Args.insert(joiner1Args.end(), {"--snapshot-hold-loaded", "8000"});
    prisonmp::test::ChildProcess joiner1 =
        StartLongConnector(server.dir, "joiner1", joiner1Args, joiner1Out);

    ExpectServerLog(server, "event=snapshot-begin transfer=1", 15000);
    ExpectServerLog(server, "event=snapshot-pause-sent transfer=1 actor=1", 15000);
    ExpectServerLog(server, "event=snapshot-paused transfer=1", 15000);
    ExpectServerLog(server, "event=snapshot-drain transfer=1", 15000);
    ExpectServerLog(server, "event=snapshot-auth-replay transfer=1", 15000);
    ExpectServerLog(server, "event=snapshot-save-count transfer=1 chunks=3", 15000);

    // Second joiner arrives while transfer 1 is active: bounded queue.
    std::filesystem::path joiner2Out;
    prisonmp::test::ChildProcess joiner2 =
        StartLongConnector(server.dir, "joiner2", SimJoinerArgs(45, "joiner-two", "3"),
                           joiner2Out);
    ExpectServerLog(server, "event=snapshot-queued", 15000);
    RequireAbsent(prisonmp::test::ReadTextFile(server.logPath),
                  "event=snapshot-begin transfer=2",
                  "queued joiner must not start a second transfer early");

    ExpectServerLog(server, "event=snapshot-loaded transfer=1", 20000);
    ExpectServerLog(server, "event=snapshot-resume-sent transfer=1", 15000);
    ExpectServerLog(server, "event=snapshot-resumed transfer=1", 15000);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 15000);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 15000);

    // Queued work is released in order: transfer 2 begins and completes.
    ExpectServerLog(server, "event=snapshot-begin transfer=2", 20000);
    ExpectServerLog(server, "event=snapshot-pause-sent transfer=2 actor=1", 15000);
    ExpectServerLog(server, "event=session-ready session=3 actor=3", 20000);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=3", 15000);

    ExpectProcessExit(joiner1, "joiner1", joiner1Out, 60000);
    ExpectProcessExit(joiner2, "joiner2", joiner2Out, 60000);
    ExpectProcessExit(host, "host", hostOut, 70000);
    StopServer(server);

    const std::string& log = server.output;
    // Transition order for transfer 1.
    RequireOrder(log, "event=snapshot-begin transfer=1",
                 "event=snapshot-pause-sent transfer=1 actor=1", "server");
    RequireOrder(log, "event=snapshot-pause-sent transfer=1 actor=1",
                 "event=snapshot-paused transfer=1", "server");
    RequireOrder(log, "event=snapshot-paused transfer=1", "event=snapshot-drain transfer=1",
                 "server");
    RequireOrder(log, "event=snapshot-drain transfer=1",
                 "event=snapshot-auth-replay transfer=1", "server");
    RequireOrder(log, "event=snapshot-auth-replay transfer=1",
                 "event=snapshot-save-count transfer=1 chunks=3", "server");
    // The simulator plays on as soon as its save is cut, long before the
    // joiner (which holds its Loaded report for 8 s) is done with it.
    RequireSequence(log,
                    {"event=snapshot-save-count transfer=1 chunks=3", "event=snapshot-resume-sent transfer=1 actor=1",
                     "event=snapshot-resumed transfer=1", "event=snapshot-loaded transfer=1",
                     "event=snapshot-resume-sent transfer=1 actor=2", "event=session-ready session=2 actor=2"},
                    "server");
    // Queued transfer 2 runs only after transfer 1 completed.
    RequireOrder(log, "event=snapshot-complete transfer=1 actor=2",
                 "event=snapshot-begin transfer=2", "server");
    // Three actor identities with distinct sessions and transfers.
    RequireContains(log, "event=session-ready session=1 actor=1", "server");
    RequireContains(log, "event=session-ready session=2 actor=2", "server");
    RequireContains(log, "event=session-ready session=3 actor=3", "server");

    // Joiner 1 observed the full load order and never saw transfer-2 data.
    const std::string joiner1Log = prisonmp::test::ReadTextFile(joiner1Out);
    RequireContains(joiner1Log, "event=snapshot-pause transfer=1", "joiner1");
    RequireOrder(joiner1Log, "event=save-count-received chunks=3",
                 "event=save-chunk-received transfer=1 index=0", "joiner1");
    RequireOrder(joiner1Log, "event=save-chunk-received transfer=1 index=0",
                 "event=save-chunk-received transfer=1 index=1", "joiner1");
    RequireOrder(joiner1Log, "event=save-chunk-received transfer=1 index=1",
                 "event=save-chunk-received transfer=1 index=2", "joiner1");
    RequireOrder(joiner1Log, "event=save-chunk-received transfer=1 index=2",
                 "event=save-complete", "joiner1");
    RequireOrder(joiner1Log, "event=save-complete", "event=snapshot-loaded-sent transfer=1",
                 "joiner1");
    RequireOrder(joiner1Log, "event=snapshot-loaded-sent transfer=1",
                 "event=snapshot-resume transfer=1", "joiner1");
    RequireOrder(joiner1Log, "event=snapshot-resume transfer=1",
                 "event=session-ready-sent transfer-id=1", "joiner1");
    RequireAbsent(joiner1Log, "event=save-chunk-received transfer=2",
                  "joiner1 must not receive another joiner's save");

    // Joiner 2 loaded its own transfer after being queued.
    const std::string joiner2Log = prisonmp::test::ReadTextFile(joiner2Out);
    RequireContains(joiner2Log, "event=snapshot-pause transfer=2", "joiner2");
    RequireContains(joiner2Log, "event=save-complete", "joiner2");
    RequireContains(joiner2Log, "event=session-ready-sent transfer-id=2", "joiner2");

    // The host applied pause and resume with the recorded speed.
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireContains(hostLog, "event=snapshot-pause transfer=1", "host");
    RequireContains(hostLog, "event=snapshot-paused-sent transfer=1 prev-speed=1 gameplay=0",
                    "host");
    RequireContains(hostLog, "event=auth-replay-received rpc=5 actor=2", "host");
    RequireContains(hostLog, "event=save-sent chunks=3", "host");
    RequireOrder(hostLog, "event=snapshot-resume transfer=1 prev-speed=1",
                 "event=snapshot-resumed-sent transfer=1", "host");
}

// Scenario: with a 1000 ms diagnostic chunk delay, ordinary gameplay from the
// host is held (bounded) while the joiner loads, heartbeats keep flowing, the
// scheduled spread is real, and the held events are released in order after
// resume.
void ScenarioNoGameplayWhileLoading() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-no-gameplay", 8, {"--snapshot-chunk-delay-ms", "1000"});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(45, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-ordinary-events", "3"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", SimJoinerArgs(40, "joiner-one", "2"),
                           joinerOut);

    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 30000);
    ExpectProcessExit(joiner, "joiner", joinerOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 70000);
    StopServer(server);

    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    // The scheduled delay spread the transfer over at least two seconds.
    RequireContains(joinerLog, "event=transfer-elapsed-ms value=", "joiner");
    const std::string elapsedLine = "event=transfer-elapsed-ms value=";
    const size_t at = joinerLog.find(elapsedLine);
    Check(at != std::string::npos);
    const size_t end = joinerLog.find('\n', at);
    const uint64_t elapsedMs =
        std::stoull(joinerLog.substr(at + elapsedLine.size(), end - at - elapsedLine.size()));
    Check(elapsedMs >= 2000);
    // Heartbeats kept being acked while the delayed transfer ran.
    Check(prisonmp::test::CountOccurrences(joinerLog, "event=heartbeat-ack") >= 2);
    // No ordinary gameplay reached the loading joiner before resume, and the
    // three held events arrived after it, in order.
    RequireOrder(joinerLog, "event=save-count-received chunks=3", "event=save-complete",
                 "joiner");
    const size_t resumeAt = joinerLog.find("event=snapshot-resume");
    Check(resumeAt != std::string::npos);
    Check(joinerLog.find("event=gameplay-received rpc=47") == std::string::npos ||
          joinerLog.find("event=gameplay-received rpc=47") > resumeAt);
    Check(prisonmp::test::CountOccurrences(joinerLog, "event=gameplay-received rpc=47") == 3);

    const std::string& log = server.output;
    Check(prisonmp::test::CountOccurrences(log, "event=snapshot-gameplay-held") == 3);
    RequireContains(log, "event=snapshot-gameplay-released", "server");
    RequireOrder(log, "event=snapshot-gameplay-held", "event=snapshot-gameplay-released",
                 "server");
}

// Scenario: a corrupted load digest aborts the transfer, restores the host
// speed, prevents readiness, and a fresh joiner completes a full retry.
void ScenarioHashMismatchAborts() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-mismatch", 8);

    std::filesystem::path hostOut;
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", SimHostArgs(50, "host-sim"), hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path badOut;
    std::vector<std::string> badArgs = SimJoinerArgs(35, "joiner-bad", "2");
    badArgs.insert(badArgs.end(), {"--snapshot-corrupt-digest"});
    prisonmp::test::ChildProcess bad = StartLongConnector(server.dir, "bad", badArgs, badOut);

    ExpectServerLog(server, "event=snapshot-load-mismatch transfer=1", 20000);
    ExpectServerLog(server, "event=snapshot-abort transfer=1 reason=12", 15000);

    // Fresh full retry on a new transport completes normally.
    std::filesystem::path goodOut;
    prisonmp::test::ChildProcess good =
        StartLongConnector(server.dir, "good", SimJoinerArgs(30, "joiner-good", "2"), goodOut);
    ExpectServerLog(server, "event=session-ready session=3 actor=2", 25000);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=2", 15000);

    ExpectProcessExit(bad, "bad", badOut, 60000);
    ExpectProcessExit(good, "good", goodOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 70000);
    StopServer(server);

    const std::string& log = server.output;
    RequireAbsent(log, "event=session-ready session=2", "failed joiner must never be ready");
    RequireOrder(log, "event=snapshot-load-mismatch transfer=1",
                 "event=snapshot-abort transfer=1 reason=12", "server");
    // The failed joiner's digest must not appear as loaded.
    const std::string badLog = prisonmp::test::ReadTextFile(badOut);
    RequireContains(badLog, "event=snapshot-abort reason=12", "bad joiner");
    RequireAbsent(badLog, "event=session-ready-sent", "bad joiner");
    // Host speed restored through the abort control.
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireContains(hostLog, "event=snapshot-abort reason=12 prev-speed=1", "host");
    // The retry hashed the real bytes and matched.
    const std::string goodLog = prisonmp::test::ReadTextFile(goodOut);
    RequireContains(goodLog, "event=save-complete", "good joiner");
    RequireContains(goodLog, "event=session-ready-sent transfer-id=2", "good joiner");
    RequireContains(log, "event=snapshot-loaded transfer=2", "server");
}

// Scenario: a host that never reports Paused hits the 15 s pause timeout;
// the transfer aborts and a later transfer (same host, now cooperative) runs
// as a fresh full snapshot.
void ScenarioPauseTimeoutAborts() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-pause-timeout", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(70, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-never-pause"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", SimJoinerArgs(30, "joiner-one", "2"),
                           joinerOut);
    ExpectServerLog(server, "event=snapshot-abort transfer=1 reason=5", 25000);

    ExpectProcessExit(joiner, "joiner", joinerOut, 40000);

    // Fresh full retry: the never-pause flag applies to the first transfer
    // only, so this second transfer completes end to end.
    std::filesystem::path retryOut;
    prisonmp::test::ChildProcess retry =
        StartLongConnector(server.dir, "retry", SimJoinerArgs(25, "joiner-retry", "2"),
                           retryOut);
    ExpectServerLog(server, "event=session-ready session=3 actor=2", 25000);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=2", 15000);
    ExpectProcessExit(retry, "retry", retryOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 90000);
    StopServer(server);

    RequireAbsent(server.output, "event=session-ready session=2",
                  "timed-out joiner must never be ready");
    RequireContains(server.output, "event=snapshot-pause-sent transfer=1 actor=1", "server");
    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    RequireContains(joinerLog, "event=snapshot-abort reason=5", "joiner");
    RequireAbsent(joinerLog, "event=session-ready-sent", "timed-out joiner");
}

// Scenario: a host that stalls after one chunk hits the 15 s chunk-inactivity
// timeout; the server aborts, restores the host speed, and clears the partial
// reassembly (the next transfer starts from a clean coordinator).
void ScenarioChunkStallAborts() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-chunk-stall", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(55, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-stall-after", "1"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", SimJoinerArgs(25, "joiner-one", "2"),
                           joinerOut);
    ExpectServerLog(server, "event=snapshot-abort transfer=1 reason=5", 30000);

    ExpectProcessExit(joiner, "joiner", joinerOut, 50000);
    ExpectProcessExit(host, "host", hostOut, 80000);
    StopServer(server);

    RequireAbsent(server.output, "event=session-ready session=2",
                  "stalled joiner must never be ready");
    RequireContains(server.output, "event=snapshot-chunk transfer=1 index=0", "server");
    RequireAbsent(server.output, "event=snapshot-loaded transfer=1", "server");
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireContains(hostLog, "event=snapshot-abort reason=5 prev-speed=1", "host");
    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    RequireContains(joinerLog, "event=snapshot-abort reason=5", "joiner");
}

// Scenario: killing the joiner transport mid-transfer aborts the transfer,
// restores the host speed, and the next joiner gets a fresh full snapshot.
void ScenarioAbruptDisconnectAborts() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-abrupt", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(55, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-stall-after", "2"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", SimJoinerArgs(30, "joiner-one", "2"),
                           joinerOut);
    ExpectServerLog(server, "event=snapshot-chunk transfer=1 index=1", 15000);
    joiner.Terminate(); // exact child handle only

    ExpectServerLog(server, "event=snapshot-abort transfer=1 reason=15", 15000);

    // Fresh joiner, fresh full transfer on a clean coordinator.
    std::filesystem::path retryOut;
    prisonmp::test::ChildProcess retry =
        StartLongConnector(server.dir, "retry", SimJoinerArgs(30, "joiner-retry", "3"),
                           retryOut);
    ExpectServerLog(server, "event=session-ready session=3 actor=3", 25000);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=3", 15000);
    ExpectProcessExit(retry, "retry", retryOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 80000);
    StopServer(server);

    RequireAbsent(server.output, "event=session-ready session=2",
                  "disconnected joiner must never be ready");
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireContains(hostLog, "event=snapshot-abort reason=15 prev-speed=1", "host");
}

// Scenario: control-phase discipline. A Paused report with a wrong sequence is
// rejected without disconnecting the host, the transfer still completes, and a
// later transfer whose gameplay barrier echo is stale aborts explicitly.
void ScenarioStaleControlRejection() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-stale-control", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(60, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-bad-seq", "--snapshot-echo-override", "0",
                                     "--snapshot-echo-override-transfer", "2"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joiner1Out;
    std::vector<std::string> joiner1Args = SimJoinerArgs(40, "joiner-one", "2");
    joiner1Args.insert(joiner1Args.end(), {"--snapshot-post-ready-events", "1"});
    prisonmp::test::ChildProcess joiner1 =
        StartLongConnector(server.dir, "joiner1", joiner1Args, joiner1Out);
    ExpectServerLog(server, "event=snapshot-reject", 20000);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 20000);
    // Wait until the post-ready gameplay event has actually been forwarded
    // to the host, so the transfer-2 barrier snapshot is deterministically 1.
    ExpectServerLog(server, "event=stock-event transport=3 actor=2 rpc=47", 20000);
    ExpectOutput(hostOut, "event=gameplay-received rpc=47 count=1", 15000, "host");

    // Joiner 2 authorizes while joiner 1 is ready and has sent one gameplay
    // event; the host has therefore received gameplay when transfer 2 pauses,
    // so the host's overridden echo of 0 is stale and the transfer aborts.
    std::filesystem::path joiner2Out;
    prisonmp::test::ChildProcess joiner2 =
        StartLongConnector(server.dir, "joiner2", SimJoinerArgs(30, "joiner-two", "3"),
                           joiner2Out);
    ExpectServerLog(server, "event=snapshot-barrier-mismatch transfer=2", 20000);
    ExpectServerLog(server, "event=snapshot-abort transfer=2 reason=12", 15000);

    // Fresh full retry on transfer 3 uses the real echo and completes.
    std::filesystem::path joiner3Out;
    prisonmp::test::ChildProcess joiner3 =
        StartLongConnector(server.dir, "joiner3", SimJoinerArgs(30, "joiner-three", "3"),
                           joiner3Out);
    ExpectServerLog(server, "event=session-ready session=4 actor=3", 25000);
    ExpectServerLog(server, "event=snapshot-complete transfer=3 actor=3", 15000);

    ExpectProcessExit(joiner1, "joiner1", joiner1Out, 60000);
    ExpectProcessExit(joiner2, "joiner2", joiner2Out, 60000);
    ExpectProcessExit(joiner3, "joiner3", joiner3Out, 60000);
    ExpectProcessExit(host, "host", hostOut, 80000);
    StopServer(server);

    const std::string& log = server.output;
    RequireContains(log, "event=snapshot-reject", "server");
    RequireOrder(log, "event=snapshot-reject", "event=snapshot-complete transfer=1 actor=2",
                 "server");
    RequireAbsent(log, "event=session-ready session=3",
                  "barrier-failed joiner must never be ready");
    const std::string joiner2Log = prisonmp::test::ReadTextFile(joiner2Out);
    RequireContains(joiner2Log, "event=snapshot-abort reason=12", "joiner2");
    RequireAbsent(joiner2Log, "event=session-ready-sent", "joiner2");
    RequireContains(log, "event=snapshot-paused transfer=3", "server");
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireContains(hostLog, "event=snapshot-abort reason=12 prev-speed=1", "host");
    const std::string joiner3Log = prisonmp::test::ReadTextFile(joiner3Out);
    RequireContains(joiner3Log, "event=session-ready-sent transfer-id=3", "joiner3");
}

// Scenario: a client-originated abort (the host failing its own transfer
// after a valid Paused report) runs the validated server cleanup: the
// transfer aborts, every paused client is restored, the joiner is never
// ready, and a fresh full retry on the same host completes.
void ScenarioClientAbortAbortsTransfer() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-client-abort", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(60, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-host-abort"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joiner1Out;
    prisonmp::test::ChildProcess joiner1 =
        StartLongConnector(server.dir, "joiner1", SimJoinerArgs(30, "joiner-one", "2"),
                           joiner1Out);
    ExpectServerLog(server, "event=snapshot-paused transfer=1", 20000);
    ExpectServerLog(server, "event=snapshot-abort-request transport=2 transfer=1 reason=15",
                    15000);
    ExpectServerLog(server, "event=snapshot-abort transfer=1 reason=15", 15000);

    // Fresh full retry on the same (now cooperative) host completes.
    std::filesystem::path joiner2Out;
    prisonmp::test::ChildProcess joiner2 =
        StartLongConnector(server.dir, "joiner2", SimJoinerArgs(30, "joiner-two", "2"),
                           joiner2Out);
    ExpectServerLog(server, "event=session-ready session=3 actor=2", 25000);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=2", 15000);

    ExpectProcessExit(joiner1, "joiner1", joiner1Out, 60000);
    ExpectProcessExit(joiner2, "joiner2", joiner2Out, 60000);
    ExpectProcessExit(host, "host", hostOut, 80000);
    StopServer(server);

    const std::string& log = server.output;
    RequireOrder(log, "event=snapshot-abort-request transport=2 transfer=1 reason=15",
                 "event=snapshot-abort transfer=1 reason=15", "server");
    RequireAbsent(log, "event=session-ready session=2",
                  "aborted joiner must never be ready");
    const std::string joiner1Log = prisonmp::test::ReadTextFile(joiner1Out);
    RequireContains(joiner1Log, "event=snapshot-abort reason=15", "joiner1");
    RequireAbsent(joiner1Log, "event=session-ready-sent", "joiner1");
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireContains(hostLog, "event=snapshot-abort-sent transfer=1 reason=15", "host");
    RequireContains(hostLog, "event=snapshot-abort reason=15 prev-speed=1", "host");
    const std::string joiner2Log = prisonmp::test::ReadTextFile(joiner2Out);
    RequireContains(joiner2Log, "event=session-ready-sent transfer-id=2", "joiner2");
}

// Scenario: standalone suppresses stock Photon, so an event that explicitly
// targets the sender's own actor must return through the server to reach the
// sender's stock simulation (live: host RPC96 self-targets had recipients=0
// and the prison clock never advanced). Self-targeted events return to the
// sender exactly once and are not broadcast; a self+other mix reaches each
// exactly once. RPC 96 is never relayed now (fixed speed), so the int RPC 29
// carries the proof.
void ScenarioSelfTargetedStockEventRouting() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-self-target", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(45, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-self-speed-events", "2", "--self-event-rpc", "29"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(40, "joiner-one", "2");
    joinerArgs.insert(joinerArgs.end(), {"--snapshot-mixed-speed-event", "--self-event-rpc", "29"});
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 25000);

    // Self-targeted events: delivered back to the host exactly once each.
    ExpectServerLog(server, "rpc=29 target-count=1 payload-size=1 recipients=1",
                    20000);
    // Mixed self+other event from the joiner: exactly one recipient each.
    ExpectServerLog(server, "rpc=29 target-count=2 payload-size=1 recipients=2",
                    20000);

    ExpectProcessExit(joiner, "joiner", joinerOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 70000);
    StopServer(server);

    const std::string& log = server.output;
    Check(prisonmp::test::CountOccurrences(log, "rpc=29 target-count=1 payload-size=1 recipients=1") == 2);
    Check(prisonmp::test::CountOccurrences(log, "rpc=29 target-count=2 payload-size=1 recipients=2") == 1);
    // The host received both self events plus the mixed event's actor-1 copy.
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireContains(hostLog, "event=gameplay-received rpc=29 count=1", "host");
    RequireContains(hostLog, "event=gameplay-received rpc=29 count=2", "host");
    RequireContains(hostLog, "event=gameplay-received rpc=29 count=3", "host");
    // The joiner received ONLY its own mixed event copy (no broadcast leak).
    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    Check(prisonmp::test::CountOccurrences(joinerLog, "event=gameplay-received rpc=29") == 1);
}

// Scenario: ack-paced stock save lifecycle. The server returns each joiner
// RPC2 acknowledgement to the host on Bulk and must also
// deliver RPC4/8 to the bound joiner on Bulk during the transfer; the joiner
// becomes ready only through the normal snapshot flow.
void ScenarioStockSaveControlAndAckRouting() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-save-control", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(50, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-save-control-model"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(40, "joiner-one", "2");
    joinerArgs.insert(joinerArgs.end(),
                      {"--snapshot-save-control-model", "--snapshot-loading-events", "2"});
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 30000);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 15000);

    ExpectProcessExit(joiner, "joiner", joinerOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 70000);
    StopServer(server);

    const std::string& log = server.output;
    // RPC4 then RPC8 precede the count; chunks and
    // acks alternate.
    RequireSequence(log,
                    {"event=snapshot-save-control transfer=1 rpc=4 actor=1",
                     "event=snapshot-save-control transfer=1 rpc=8 actor=1",
                     "event=snapshot-save-count transfer=1 chunks=3",
                     "event=snapshot-chunk transfer=1 index=0",
                     "event=snapshot-ack transfer=1 actor=2",
                     "event=snapshot-chunk transfer=1 index=1",
                     "event=snapshot-ack transfer=1 actor=2",
                     "event=snapshot-chunk transfer=1 index=2",
                     "event=snapshot-ack transfer=1 actor=2"},
                    "server");
    Check(prisonmp::test::CountOccurrences(log, "event=snapshot-ack transfer=1") == 3);
    RequireAbsent(log, "save control rpc8 outside transfer", "server");
    // The stock world load broadcasts RPC89 before the
    // joiner is Ready. Those are dropped, never relayed, and never end the
    // transfer.
    Check(prisonmp::test::CountOccurrences(
              log, "event=snapshot-joiner-event-dropped transport=3 rpc=89") == 2);
    RequireAbsent(log, "stock event requires an active ready session", "server");
    // No save-control traffic is forwarded as ordinary gameplay.
    Check(log.find("event=stock-event transport=2 actor=1 rpc=4") == std::string::npos);
    Check(log.find("event=stock-event transport=2 actor=1 rpc=8") == std::string::npos);
    Check(log.find("event=stock-event transport=3 actor=2 rpc=2") == std::string::npos);

    // Host: acks returned on Bulk (never gameplay), ack-paced emission.
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireContains(hostLog, "event=save-ack-received index=0", "host");
    RequireContains(hostLog, "event=save-ack-received index=1", "host");
    RequireContains(hostLog, "event=save-ack-received index=2", "host");
    RequireContains(hostLog, "event=save-acked-complete chunks=3", "host");
    RequireOrder(hostLog, "event=save-ack-received index=0", "event=save-chunk-paced index=1",
                 "host");
    RequireAbsent(hostLog, "event=gameplay-received rpc=2", "host");
    RequireAbsent(hostLog, "event=gameplay-received rpc=4", "host");
    RequireAbsent(hostLog, "event=gameplay-received rpc=8", "host");
    RequireAbsent(hostLog, "event=gameplay-received rpc=89", "host");

    // Joiner: RPC4/8 accepted on Bulk (never gameplay), one ack per chunk.
    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    RequireContains(joinerLog, "event=save-control-received rpc=4", "joiner");
    RequireContains(joinerLog, "event=save-control-received rpc=8", "joiner");
    Check(prisonmp::test::CountOccurrences(joinerLog, "event=save-ack-sent") == 3);
    RequireAbsent(joinerLog, "event=gameplay-received rpc=2", "joiner");
    RequireAbsent(joinerLog, "event=gameplay-received rpc=4", "joiner");
}

// Scenario: malformed or out-of-context save acks/control RPCs are rejected
// explicitly (never ordinary gameplay), abort active transfers when they come
// from the bound joiner, and never mark anyone ready by themselves. Every
// rejection disconnects its sender, so the host-originated case runs last on
// its own server.
void ScenarioStockSaveAckRejections() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-ack-rejections", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(120, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-save-control-model"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    // A ready client sending RPC2 outside any transfer is rejected.
    std::filesystem::path joiner1Out;
    std::vector<std::string> joiner1Args = SimJoinerArgs(30, "joiner-one", "2");
    joiner1Args.insert(joiner1Args.end(), {"--snapshot-save-control-model",
                                           "--snapshot-post-ready-rpc2"});
    prisonmp::test::ChildProcess joiner1 =
        StartLongConnector(server.dir, "joiner1", joiner1Args, joiner1Out);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 25000);
    ExpectServerLog(server, "save ack outside active transfer", 15000);
    ExpectServerLog(server, "event=session-ended session=2 actor=2", 15000);

    // Bound joiner with a nonempty first ack: reject + abort, no ready.
    std::filesystem::path joiner2Out;
    std::vector<std::string> joiner2Args = SimJoinerArgs(20, "joiner-bad-nonempty", "3");
    joiner2Args.insert(joiner2Args.end(), {"--snapshot-save-control-model",
                                           "--snapshot-bad-ack", "nonempty"});
    prisonmp::test::ChildProcess joiner2 =
        StartLongConnector(server.dir, "joiner2", joiner2Args, joiner2Out);
    ExpectServerLog(server, "save ack payload must be empty", 20000);
    ExpectServerLog(server, "event=snapshot-abort transfer=2", 20000);

    // Bound joiner with a wrong-target first ack: reject + abort, no ready.
    std::filesystem::path joiner3Out;
    std::vector<std::string> joiner3Args = SimJoinerArgs(20, "joiner-bad-target", "4");
    joiner3Args.insert(joiner3Args.end(), {"--snapshot-save-control-model",
                                           "--snapshot-bad-ack", "wrongtarget"});
    prisonmp::test::ChildProcess joiner3 =
        StartLongConnector(server.dir, "joiner3", joiner3Args, joiner3Out);
    ExpectServerLog(server, "save ack must target the host", 20000);
    ExpectServerLog(server, "event=snapshot-abort transfer=3", 20000);

    // A healthy joiner still completes end to end.
    std::filesystem::path joiner4Out;
    std::vector<std::string> joiner4Args = SimJoinerArgs(30, "joiner-good", "5");
    joiner4Args.insert(joiner4Args.end(), {"--snapshot-save-control-model"});
    prisonmp::test::ChildProcess joiner4 =
        StartLongConnector(server.dir, "joiner4", joiner4Args, joiner4Out);
    ExpectServerLog(server, "event=snapshot-complete transfer=4 actor=5", 25000);
    ExpectServerLog(server, "event=session-ready session=5 actor=5", 15000);

    // Rejected connectors report the server rejection with exit code 1.
    ExpectProcessExit(joiner1, "joiner1", joiner1Out, 60000, 1);
    ExpectProcessExit(joiner2, "joiner2", joiner2Out, 60000, 1);
    ExpectProcessExit(joiner3, "joiner3", joiner3Out, 60000, 1);
    ExpectProcessExit(joiner4, "joiner4", joiner4Out, 60000);
    ExpectProcessExit(host, "host", hostOut, 120000);
    StopServer(server);

    const std::string& log = server.output;
    RequireAbsent(log, "event=session-ready session=3", "server");
    RequireAbsent(log, "event=session-ready session=4", "server");
    RequireAbsent(log, "rpc=2 target-count", "server");
    RequireAbsent(log, "save control outside active transfer", "server");

    // Host-originated save control outside any transfer is rejected.
    ServerGuard controlServer;
    StartRunningServer(controlServer, "snapshot-host-control-rejection", 8);
    std::filesystem::path controlHostOut;
    std::vector<std::string> controlHostArgs = SimHostArgs(60, "host-sim");
    controlHostArgs.insert(controlHostArgs.end(), {"--snapshot-save-control-model",
                                                   "--snapshot-post-control-rpc", "4"});
    prisonmp::test::ChildProcess controlHost =
        StartLongConnector(controlServer.dir, "host", controlHostArgs, controlHostOut);
    ExpectServerLog(controlServer, "event=session-ready session=1 actor=1", 15000);
    std::filesystem::path controlJoinerOut;
    std::vector<std::string> controlJoinerArgs = SimJoinerArgs(30, "joiner-one", "2");
    controlJoinerArgs.insert(controlJoinerArgs.end(), {"--snapshot-save-control-model"});
    prisonmp::test::ChildProcess controlJoiner =
        StartLongConnector(controlServer.dir, "joiner", controlJoinerArgs, controlJoinerOut);
    ExpectServerLog(controlServer, "event=snapshot-complete transfer=1 actor=2", 25000);
    ExpectServerLog(controlServer, "save control outside active transfer", 15000);
    ExpectServerLog(controlServer, "event=session-ended session=1 actor=1", 15000);
    // The rejected host takes the world with it: the joiner's own session
    // ends with HostUnavailable (11).
    ExpectOutput(controlJoinerOut, "event=own-session-ended session=2 actor=2 reason=11", 15000,
                 "joiner");
    ExpectProcessExit(controlJoiner, "joiner", controlJoinerOut, 60000, 1);
    ExpectProcessExit(controlHost, "host", controlHostOut, 70000, 1);
    StopServer(controlServer);
}

// Scenario: a real joiner interrupts itself after its first save chunk
// (--abort-after-chunk 1). It never reports Loaded or SessionReady, the
// transfer aborts and the host resumes at its previous speed, and a fresh
// process on the same server gets a full new transfer from chunk 0.
void ScenarioInterruptedJoinerRetries() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-interrupt", 8);

    std::filesystem::path hostOut;
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", SimHostArgs(60, "host-sim"), hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path interruptedOut;
    std::vector<std::string> interruptedArgs = SimJoinerArgs(30, "joiner-cut", "2");
    interruptedArgs.insert(interruptedArgs.end(), {"--abort-after-chunk", "1"});
    prisonmp::test::ChildProcess interrupted =
        StartLongConnector(server.dir, "interrupted", interruptedArgs, interruptedOut);
    ExpectProcessExit(interrupted, "interrupted", interruptedOut, 30000);
    ExpectServerLog(server, "event=snapshot-abort transfer=1", 20000);
    ExpectOutput(hostOut, "event=snapshot-abort reason=", 15000, "host");

    std::filesystem::path retryOut;
    prisonmp::test::ChildProcess retry =
        StartLongConnector(server.dir, "retry", SimJoinerArgs(30, "joiner-retry", "3"), retryOut);
    ExpectServerLog(server, "event=session-ready session=3 actor=3", 25000);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=3", 15000);
    ExpectProcessExit(retry, "retry", retryOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 80000);
    StopServer(server);

    const std::string interruptedLog = prisonmp::test::ReadTextFile(interruptedOut);
    RequireContains(interruptedLog, "event=snapshot-transfer-interrupted transfer=1 chunks=1", "interrupted");
    RequireContains(interruptedLog, "snapshot-interrupted=1 loaded=0 ready=0", "interrupted");
    RequireAbsent(interruptedLog, "event=snapshot-loaded-sent", "interrupted joiner must not load");
    RequireAbsent(interruptedLog, "event=session-ready-sent", "interrupted joiner must not be ready");
    const std::string& log = server.output;
    RequireAbsent(log, "event=snapshot-loaded transfer=1", "aborted transfer must not complete loading");
    RequireAbsent(log, "event=session-ready session=2", "interrupted joiner must never be ready");
    RequireContains(log, "event=snapshot-save-count transfer=2 chunks=3", "server");
    RequireOrder(log, "event=snapshot-abort transfer=1", "event=snapshot-begin transfer=2", "server");
    RequireContains(prisonmp::test::ReadTextFile(hostOut), "prev-speed=1", "host");
}

// A token reconnect reclaims the actor in Loading until
// a fresh snapshot completes, but a game client that reconnects from inside
// its world emits ordinary stock events before its AuthoriseConnection. Those
// are dropped (never forwarded) instead of rejecting the reclaimed session,
// and the reclaim then completes a fresh coordinated transfer to Ready.
void ScenarioReclaimedJoinerGetsFreshSnapshot() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-reclaim", 8, {"--test-tokens-base", "1000000007"});

    std::filesystem::path hostOut;
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", SimHostArgs(60, "host-sim"), hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path firstOut;
    prisonmp::test::ChildProcess first =
        StartLongConnector(server.dir, "first", SimJoinerArgs(8, "joiner-first", "2"), firstOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 20000);
    ExpectProcessExit(first, "first", firstOut, 30000);
    ExpectServerLog(server, "event=session-ended session=2", 15000);

    std::filesystem::path backOut;
    std::vector<std::string> backArgs = SimJoinerArgs(20, "joiner-back", "2");
    backArgs.insert(backArgs.end(), {"--reconnect-token", "1000000008", "--pre-auth-events", "3"});
    prisonmp::test::ChildProcess back = StartLongConnector(server.dir, "back", backArgs, backOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=2", 25000);
    ExpectProcessExit(back, "back", backOut, 40000);
    host.Terminate();
    StopServer(server);

    const std::string& log = server.output;
    RequireContains(log, "event=session-reclaimed session=2 actor=2", "server");
    RequireContains(log, "event=reclaim-event-dropped transport=", "server");
    RequireAbsent(log, "stock event requires an active ready session", "reclaim must not be rejected");
    RequireOrder(log, "event=session-reclaimed session=2 actor=2", "event=snapshot-begin transfer=2", "server");
    size_t readies = 0;
    for (size_t at = log.find("event=session-ready session=2 actor=2"); at != std::string::npos;
         at = log.find("event=session-ready session=2 actor=2", at + 1)) {
        ++readies;
    }
    Check(readies == 2);
    Check(log.find("1000000008") == std::string::npos);
    RequireContains(prisonmp::test::ReadTextFile(backOut), "event=pre-auth-event-sent rpc=95 count=3", "back");
}

// After the host's Resumed completes the
// transfer, a large-world joiner simulates and emits stock events before its
// SessionReady arrives. The server rejected it as a protocol violation; the
// events are now dropped like the rest of the joiner's Loading traffic and the
// late SessionReady still makes it Ready.
void ScenarioLateReadyJoinerEventsDropped() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-late-ready", 8);

    std::filesystem::path hostOut;
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", SimHostArgs(40, "host-sim"), hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(20, "joiner-late", "2");
    joinerArgs.insert(joinerArgs.end(), {"--snapshot-late-ready", "3"});
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 25000);
    ExpectProcessExit(joiner, "joiner", joinerOut, 40000);
    host.Terminate();
    StopServer(server);

    const std::string& log = server.output;
    RequireAbsent(log, "stock event requires an active ready session", "late-ready joiner must not be rejected");
    RequireOrder(log, "event=snapshot-resumed transfer=1", "event=snapshot-joiner-event-dropped transport=", "server");
    RequireOrder(log, "event=snapshot-joiner-event-dropped transport=", "event=session-ready session=2 actor=2", "server");
    RequireContains(prisonmp::test::ReadTextFile(joinerOut), "event=late-ready-event-sent rpc=95 count=3", "joiner");
}

// Holding host events from snapshot-begin would deliver events the host
// sent before serializing twice (once in the save, once on release), so only
// events after the host's save count are held.
void ScenarioPreSaveEventsNotReplayed() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-pre-save", 8, {"--snapshot-chunk-delay-ms", "500"});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(40, "host-sim");
    hostArgs.insert(hostArgs.end(),
                    {"--snapshot-pre-save-events", "3", "--snapshot-ordinary-events", "2"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", SimJoinerArgs(25, "joiner-one", "2"), joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 30000);
    ExpectProcessExit(joiner, "joiner", joinerOut, 45000);
    host.Terminate();
    StopServer(server);

    const std::string& log = server.output;
    Check(prisonmp::test::CountOccurrences(log, "event=snapshot-gameplay-in-save transport=") == 3);
    Check(prisonmp::test::CountOccurrences(log, "event=snapshot-gameplay-held transport=") == 2);
    RequireOrder(log, "event=snapshot-gameplay-in-save transport=", "event=snapshot-save-count transfer=1",
                 "server");
    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    RequireAbsent(joinerLog, "event=gameplay-received rpc=48", "pre-save events are in the snapshot");
    Check(prisonmp::test::CountOccurrences(joinerLog, "event=gameplay-received rpc=47") == 2);
}

// A host event targeted at other actors is not the loading joiner's: it is
// neither held for it nor released to it.
void ScenarioTargetedEventsNotHeldForJoiner() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-targeted-hold", 8, {"--snapshot-chunk-delay-ms", "500"});

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(40, "host-sim");
    hostArgs.insert(hostArgs.end(),
                    {"--snapshot-ordinary-events", "3", "--snapshot-ordinary-target", "1"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", SimJoinerArgs(25, "joiner-one", "2"), joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 30000);
    ExpectProcessExit(joiner, "joiner", joinerOut, 45000);
    host.Terminate();
    StopServer(server);

    RequireAbsent(server.output, "event=snapshot-gameplay-held transport=", "server");
    RequireAbsent(prisonmp::test::ReadTextFile(joinerOut), "event=gameplay-received rpc=47",
                  "joiner");
}

// Dropping held events corrupts the joiner's world, so a full hold queue
// aborts the transfer (fail closed) instead: host speed restored, the joiner
// never Ready.
void ScenarioHeldOverflowAbortsTransfer() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-held-overflow", 8, {"--snapshot-chunk-delay-ms", "2500"});

    // The host's stock byte budget (2 MiB/s, 4 MiB burst) rejects an
    // instant 9 MB burst, so the flood is paced under it (60 KB every 25 ms)
    // and the transfer is kept open long enough for the 8 MiB cap to fill.
    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(40, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-ordinary-events", "150",
                                     "--snapshot-ordinary-payload", "60000",
                                     "--snapshot-ordinary-interval-ms", "25"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", SimJoinerArgs(25, "joiner-one", "2"), joinerOut);
    ExpectServerLog(server, "event=snapshot-abort transfer=1 reason=4", 30000);
    ExpectProcessExit(joiner, "joiner", joinerOut, 45000);
    host.Terminate();
    StopServer(server);

    const std::string& log = server.output;
    RequireContains(log, "event=snapshot-gameplay-held-full transport=", "server");
    RequireOrder(log, "event=snapshot-gameplay-held-full transport=",
                 "event=snapshot-abort transfer=1 reason=4", "server");
    RequireAbsent(log, "event=session-ready session=2", "overflowed joiner must never be ready");
    RequireAbsent(log, "event=snapshot-gameplay-released", "server");
    RequireContains(prisonmp::test::ReadTextFile(hostOut), "event=snapshot-abort reason=4 prev-speed=1",
                    "host");
}

// The joiner's SessionReady can come after the host resumes; host events in
// that gap are held until the joiner is Ready, not dropped.
void ScenarioEventsBeforeLateReadyDelivered() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-ready-gap", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(40, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-resume-events", "3"});
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(20, "joiner-late", "2");
    joinerArgs.insert(joinerArgs.end(), {"--snapshot-late-ready", "1"});
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 25000);
    ExpectProcessExit(joiner, "joiner", joinerOut, 40000);
    host.Terminate();
    StopServer(server);

    const std::string& log = server.output;
    RequireOrder(log, "event=snapshot-resumed transfer=1", "event=snapshot-gameplay-held transport=",
                 "server");
    RequireOrder(log, "event=snapshot-gameplay-held transport=", "event=snapshot-gameplay-released",
                 "server");
    RequireOrder(log, "event=snapshot-gameplay-released", "event=session-ready session=2 actor=2",
                 "server");
    Check(prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(joinerOut),
                                           "event=gameplay-received rpc=61") == 3);
}

} // namespace

// The joiner's SessionReady reached the
// server before the host's Resumed ack, so it was queued, and the joiner's
// next events were dropped as pre-ready traffic. Events that follow a queued
// ready on the same channel are post-ready: they are held and delivered in
// order once the ready applies.
void ScenarioEventsAfterQueuedReadyDelivered() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-queued-ready-events", 8);
    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(30, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-resumed-delay-ms", "2000"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(20, "joiner-eager", "2");
    joinerArgs.insert(joinerArgs.end(), {"--soak-events", "20", "--soak-interval-ms", "50"});
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-ready-queued transfer=1 session=2", 25000);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 15000);
    ExpectProcessExit(joiner, "joiner", joinerOut, 40000);
    ExpectProcessExit(host, "host", hostOut, 40000);
    RequireContains(prisonmp::test::ReadTextFile(hostOut),
                    "event=soak-summary source=2 first=0 last=19 received=20 gaps=0 stale=0",
                    "host");
    StopServer(server);
    RequireContains(server.output, "event=snapshot-joiner-event-held transport=", "server");
    RequireAbsent(server.output, "event=snapshot-joiner-event-dropped", "server");
}

// Scenario: game speed is fixed. Neither the host's own speed changes nor a
// joiner's (self plus host targets) reach anyone, so no world changes speed
// on a player's input; the host is set to the server's 1x when it becomes
// ready, and the old speed_control key is only reported as ignored.
void ScenarioGameSpeedIsServerOnly() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-speed-server-only", 8, {},
                       "sync_check_seconds=0\nspeed_control=host\n");

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(30, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-self-speed-events", "2"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(25, "joiner-one", "2");
    joinerArgs.insert(joinerArgs.end(), {"--snapshot-mixed-speed-event"});
    prisonmp::test::ChildProcess joiner = StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 25000);
    ExpectServerLog(server, "actor=2 reason=server-only", 20000);

    ExpectProcessExit(joiner, "joiner", joinerOut, 45000);
    ExpectProcessExit(host, "host", hostOut, 45000);
    StopServer(server);

    const std::string& log = server.output;
    RequireContains(log, " speed=1 sync-check-seconds=0", "server");
    RequireContains(log, "event=config-ignored key=speed_control reason=speed-is-fixed", "server");
    RequireSequence(log, {"event=session-ready session=1 actor=1", "event=server-speed-sent transport=2 speed=1"},
                    "server");
    Check(prisonmp::test::CountOccurrences(log, "event=speed-change-dropped") == 3);
    Check(prisonmp::test::CountOccurrences(log, "actor=1 reason=server-only") == 2);
    Check(prisonmp::test::CountOccurrences(log, "actor=2 reason=server-only") == 1);
    RequireAbsent(log, "rpc=96 target-count", "server");
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireContains(hostLog, "event=server-speed-control speed=1", "host");
    Check(prisonmp::test::CountOccurrences(hostLog, "event=gameplay-received rpc=96") == 0);
    Check(prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(joinerOut),
                                           "event=gameplay-received rpc=96") == 0);
}

// Scenario: desync probes. Every ready client gets a probe each second; the
// host and an agreeing joiner match the server's gameplay stream exactly in
// rounds with one, two and three players around both joins, while a joiner reporting a
// short stream, a different game speed and a stock SynchronisationError is
// flagged: the stream at once, the speed only after three straight rounds and
// only once. An object count inside the tolerance is never flagged.
void ScenarioSyncProbesFlagDivergence() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-sync-probes", 8, {}, "sync_check_seconds=1\n");

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(26, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-self-speed-events", "2", "--sync-game-speed", "1",
                                     "--sync-object-count", "1000"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);
    ExpectServerLog(server, "clients=1", 10000);

    std::filesystem::path agreeOut;
    std::vector<std::string> agreeArgs = SimJoinerArgs(22, "joiner-agree", "2");
    agreeArgs.insert(agreeArgs.end(), {"--sync-game-speed", "1", "--sync-object-count", "1005"});
    prisonmp::test::ChildProcess agree = StartLongConnector(server.dir, "agree", agreeArgs, agreeOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 25000);
    ExpectServerLog(server, "clients=2", 10000);

    std::filesystem::path driftOut;
    std::vector<std::string> driftArgs = SimJoinerArgs(18, "joiner-drift", "3");
    driftArgs.insert(driftArgs.end(), {"--sync-game-speed", "2", "--sync-object-count", "1000",
                                       "--sync-stream-skew", "--sync-stock-error", "ObjectAdded-test"});
    prisonmp::test::ChildProcess drift = StartLongConnector(server.dir, "drift", driftArgs, driftOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=3", 25000);

    ExpectServerLog(server, "event=sync-stock-error actor=3 cause=ObjectAdded-test", 10000);
    ExpectServerLog(server, "actor=3 value=game-speed host=1 client=2 rounds=3", 10000);

    ExpectProcessExit(drift, "drift", driftOut, 40000);
    ExpectProcessExit(agree, "agree", agreeOut, 40000);
    ExpectProcessExit(host, "host", hostOut, 40000);
    StopServer(server);

    const std::string& log = server.output;
    RequireOrder(log, "clients=1", "clients=2", "server");
    RequireOrder(log, "clients=2", "clients=3", "server");
    RequireContains(log, "event=sync-stream-mismatch", "server");
    Check(prisonmp::test::CountOccurrences(log, "event=desync-suspect") == 1);
    Check(prisonmp::test::CountOccurrences(log, "event=sync-stock-error") == 1);
    for (size_t at = log.find("event=sync-stream-mismatch"); at != std::string::npos;
         at = log.find("event=sync-stream-mismatch", at + 1)) {
        const std::string line = log.substr(at, log.find('\n', at) - at);
        if (line.find(" actor=3 ") == std::string::npos) {
            Fail("stream mismatch for a matching client: " + line);
        }
    }
    for (const auto& [tag, path] : {std::make_pair("host", hostOut), std::make_pair("agree", agreeOut)}) {
        const std::string clientLog = prisonmp::test::ReadTextFile(path);
        RequireContains(clientLog, "event=sync-probe-answered probe=", tag);
        RequireAbsent(clientLog, "stream=mismatch", tag);
    }
    RequireContains(prisonmp::test::ReadTextFile(driftOut), "event=sync-stock-error-sent", "drift");
}

namespace {

// A world large enough for several stock chunks: pseudo-random positions and
// needs do not compress away. The values are deterministic.
std::string ServedWorldText(uint32_t objects) {
    std::string text = "Version              The_Jailhouse_1.02  \r\nObjectId.next        ";
    text += std::to_string(objects + 1) + "  \r\nBEGIN Cells      \r\n";
    text += "    BEGIN \"0 0\"        Mat Sand  Con 0.0000000  END\r\nEND\r\nBEGIN Objects    \r\n";
    uint32_t state = 0x2545F491u;
    const auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return state >> 8;
    };
    for (uint32_t i = 1; i <= objects; ++i) {
        char line[256];
        std::snprintf(line, sizeof(line),
                      "    BEGIN \"[i %u]\"      Id.i %u  Type Prisoner  Pos.x %u.%04u  Pos.y %u.%04u  "
                      "Energy %u.%03u  Seed %u  END\r\n",
                      i, i, next() % 200, next() % 10000, next() % 200, next() % 10000,
                      next() % 100, next() % 1000, next());
        text += line;
    }
    text += "END\r\n";
    return text;
}

std::string LogValue(const std::string& text, const std::string& prefix, const std::string& key) {
    const size_t at = text.find(prefix);
    if (at == std::string::npos) {
        Fail("missing '" + prefix + "':\n" + Tail(text));
    }
    const std::string line = text.substr(at, text.find('\n', at) - at);
    const size_t keyAt = line.find(" " + key + "=");
    if (keyAt == std::string::npos) {
        Fail("missing " + key + " in: " + line);
    }
    const size_t start = keyAt + key.size() + 2;
    return line.substr(start, line.find_first_of(" \r", start) - start);
}

// Scenario: a server with world= is stock actor 1 while nobody simulates. A
// host game is refused; the first joiner (actor 1) gets the stored world
// through RPC 4, 8, 1 (chunk count and content token) and ack-paced chunks,
// loads the exact bytes, resumes at the fixed 1x, and is then elected the
// simulator and set to the server's speed.
void ScenarioServedWorldJoin() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("served-world-source");
    const std::filesystem::path worldPath = worldDir / "served.prison";
    const std::string worldText = ServedWorldText(6000);
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << worldText;
        Check(out.good());
    }
    prisonmp::Directory source;
    prisonmp::WorldSnapshot expected;
    std::string error;
    Check(prisonmp::ParsePlainTextDirectory(worldText, source, error));
    Check(prisonmp::BuildWorldSnapshot(source, expected, error));
    Check(expected.chunks.size() >= 2);
    const uint32_t chunks = static_cast<uint32_t>(expected.chunks.size());
    const int32_t token = prisonmp::EncodeSaveContentToken(static_cast<int32_t>(chunks), 0x0004);
    Check(prisonmp::DecodeSaveContentToken(static_cast<int32_t>(chunks), token) == 0x0004);

    ServerGuard server;
    StartRunningServer(server, "served-world", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() + "\ncontent_mask=0x0004\n");
    ExpectServerLog(server, "event=world", 5000);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(10, "host-refused");
    hostArgs.push_back("--expect-reject");
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectProcessExit(host, "host", hostOut, 20000);
    RequireContains(prisonmp::test::ReadTextFile(hostOut), "reason=10", "host");

    const std::filesystem::path saveOut = server.dir / "joiner-one.block";
    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(20, "joiner-one", "1");
    joinerArgs.insert(joinerArgs.end(),
                      {"--snapshot-save-control-model", "--snapshot-save-out", saveOut.string()});
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=1", 30000);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 15000);

    ExpectProcessExit(joiner, "joiner", joinerOut, 50000);
    StopServer(server);

    const std::string& log = server.output;
    RequireContains(log, "this server runs its own world", "server");
    const std::string count = "event=snapshot-served-count transfer=1 chunks=" + std::to_string(chunks) +
                              " token=" + std::to_string(token) + " content-mask=0x0004";
    std::vector<std::string> steps = {
        "event=snapshot-begin transfer=1 joiner-session=1 actor=1 source=world",
        "event=snapshot-pause-sent transfer=1 actor=1", count};
    for (uint32_t i = 0; i < chunks; ++i) {
        steps.push_back("event=snapshot-chunk transfer=1 index=" + std::to_string(i));
    }
    for (uint32_t i = 0; i < chunks; ++i) {
        steps.push_back("event=snapshot-ack transfer=1 actor=1 index=" + std::to_string(i));
    }
    RequireSequence(log, steps, "server");
    RequireSequence(log,
                    {"event=snapshot-loaded transfer=1", "event=snapshot-resume-sent transfer=1 actor=1 prev-speed=1",
                     "event=snapshot-resumed transfer=1 source=world",
                     "event=session-ready session=1 actor=1", "event=snapshot-complete transfer=1 actor=1",
                     "event=simulator-elected session=1 actor=1"},
                    "server");
    Check(prisonmp::test::CountOccurrences(log, "event=snapshot-ack transfer=1 ") == chunks);
    Check(LogValue(log, count, "sha256") == expected.sha256);
    RequireAbsent(log, "event=snapshot-abort", "server");
    RequireAbsent(log, "event=snapshot-reject", "server");

    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    RequireSequence(joinerLog,
                    {"event=save-control-received rpc=4", "event=save-control-received rpc=8",
                     "event=save-count-received chunks=" + std::to_string(chunks) +
                         " second=" + std::to_string(static_cast<uint32_t>(token)),
                     "event=save-complete bytes=" + std::to_string(expected.block.size()) +
                         " sha256=" + expected.sha256,
                     "event=save-written ok=1", "event=snapshot-resume transfer=1 prev-speed=1",
                     "event=role-changed session=1 actor=1 role=1"},
                    "joiner");
    Check(prisonmp::test::CountOccurrences(joinerLog, "event=save-ack-sent") == chunks);
    RequireAbsent(joinerLog, "error=", "joiner");

    // The bytes the joiner received decode to the world the server loaded.
    std::ifstream in(saveOut, std::ios::binary);
    const std::vector<uint8_t> block((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<uint8_t> raw;
    prisonmp::Directory received;
    Check(prisonmp::DecompressStockBlock(block, raw, error));
    Check(prisonmp::DeserializeDirectoryBinary(raw.data(), raw.size(), received, error));
    Check(received.name == "FullSave");
    source.name = "FullSave";
    Check(prisonmp::WritePlainTextDirectory(received) == prisonmp::WritePlainTextDirectory(source));
}

// Scenario: a game that asks to host on a server with a world is told so
// whatever secrets it sends, and a player still needs the join password.
void ScenarioHostRefusedBeforeSecrets() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("host-refused-source");
    const std::filesystem::path worldPath = worldDir / "refused.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    ServerGuard server;
    StartRunningServer(server, "host-refused", 8, {},
                       "sync_check_seconds=0\njoin_password=letmein-7731\nworld=" + worldPath.string() + "\n");

    const auto expectRejected = [&](const std::string& tag, std::vector<std::string> args, const std::string& reason) {
        args.push_back("--expect-reject");
        std::filesystem::path out;
        prisonmp::test::ChildProcess process = StartLongConnector(server.dir, tag, args, out);
        ExpectProcessExit(process, tag, out, 20000);
        RequireContains(prisonmp::test::ReadTextFile(out), "reason=" + reason, tag);
    };
    std::vector<std::string> wrongPassword = SimHostArgs(10, "host-wrong-password");
    wrongPassword.insert(wrongPassword.end(), {"--join-password", "letmein-0000"});
    expectRejected("host-no-password", SimHostArgs(10, "host-no-password"), "10");
    expectRejected("host-wrong-password", wrongPassword, "10");
    std::vector<std::string> player = BaseConnectorArgs(10);
    player.insert(player.end(), {"--name", "player-no-password", "--standalone-connect"});
    expectRejected("player-no-password", player, "16");

    StopServer(server);
    Check(prisonmp::test::CountOccurrences(server.output, "this server runs its own world") == 2);
    RequireAbsent(server.output, "letmein", "server");
    RequireAbsent(server.output, "event=resource-manifest-sent", "server");
}

// Scenario: a public server that is open on purpose. The query says it needs
// no password, a game joins without one and with a needless one, and what one
// address may do is still limited. "LOCALHOST" is a loopback address the server
// takes for a public one, so no port opens to the network.
void ScenarioOpenPublicServer() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("open-server-source");
    const std::filesystem::path worldPath = worldDir / "open.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    ServerGuard server;
    StartRunningServer(server, "open-server", 8, {"--listen-host", "LOCALHOST"},
                       "sync_check_seconds=0\nopen_server=1\nworld=" + worldPath.string() + "\n");
    const auto run = [&](const std::string& tag, const std::vector<std::string>& args) {
        std::filesystem::path out;
        prisonmp::test::ChildProcess process = StartLongConnector(server.dir, tag, args, out);
        ExpectProcessExit(process, tag, out, 40000);
        return prisonmp::test::ReadTextFile(out);
    };
    std::vector<std::string> query = BaseConnectorArgs(5);
    query.push_back("--query");
    RequireContains(run("query", query), " password=0 ", "query");

    std::filesystem::path firstOut;
    std::vector<std::string> firstArgs = SimJoinerArgs(25, "first", "1");
    firstArgs.push_back("--snapshot-save-control-model");
    prisonmp::test::ChildProcess first = StartLongConnector(server.dir, "first", firstArgs, firstOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);
    std::vector<std::string> typed = BaseConnectorArgs(4);
    typed.insert(typed.end(), {"--name", "typed-one", "--standalone-connect", "--expect-actor", "2", "--join-password", "anything"});
    run("typed", typed);

    std::vector<std::string> squat = BaseConnectorArgs(3);
    squat.insert(squat.end(), {"--name", "abuser", "--bind", "127.0.0.2", "--squat", "40"});
    RequireContains(run("squat", squat), "accepted=16 open=16 reason-9=24", "squat");
    std::vector<std::string> flood = BaseConnectorArgs(20);
    flood.insert(flood.end(), {"--name", "abuser", "--bind", "127.0.0.2", "--reconnect-rounds", "150"});
    RequireContains(run("flood", flood), " reason-", "flood");

    ExpectProcessExit(first, "first", firstOut, 60000);
    StopServer(server);
    RequireContains(server.output, "event=open-server ", "server");
    RequireContains(server.output, "join-password=0", "server");
    RequireContains(server.output, "limit=address_pending_max max=16", "server");
    RequireContains(server.output, "limit=address_connects_per_minute", "server");
    RequireAbsent(server.output, "reason=16", "server");
}

// Scenario: a public server that has neither a password nor open_server=1 does
// not start, whether the config or the command line makes it public.
void ScenarioNoAccidentalOpenServer() {
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"open-by-accident", "public listen_host requires join_password"},
        {"blank-password", "remove the line and set open_server=1"},
        {"open-with-password", "contradict"},
    };
    for (const auto& [name, message] : cases) {
        const std::filesystem::path dir = prisonmp::test::MakeTestDir(name);
        const std::filesystem::path out = dir / "server-stdout.log";
        WriteServerConfig(dir / "server.conf", dir / "server.log", 8,
                          name == "blank-password"       ? "join_password=\n"
                          : name == "open-with-password" ? "join_password=abc\nopen_server=1\n"
                                                         : "");
        prisonmp::test::ChildProcess process;
        std::string error;
        Check(process.Start(prisonmp::test::ServerExecutable(),
                            {"--config", (dir / "server.conf").string(), "--listen-host", "LOCALHOST"}, out, false, error));
        ExpectProcessExit(process, name, out, 10000, 1);
        RequireContains(prisonmp::test::ReadTextFile(out), message, name);
    }
}

// Scenarios: a game that takes longer to start than a connection may stay
// without a session (10 s here) still gets the world.
void RunSlowGame(const std::string& name, const std::string& loadMs, const std::string& joinMs, size_t drops) {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir(name + "-source");
    const std::filesystem::path worldPath = worldDir / "slow.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    ServerGuard server;
    StartRunningServer(server, name, 8, {},
                       "sync_check_seconds=0\nsession_deadline_seconds=10\nworld=" + worldPath.string() + "\n");
    std::vector<std::string> args = BaseConnectorArgs(30);
    args.insert(args.end(), {"--name", "slow-game", "--slow-game-load-ms", loadMs, "--slow-game-join-ms", joinMs});
    std::filesystem::path out;
    prisonmp::test::ChildProcess game = StartLongConnector(server.dir, "slow-game", args, out);
    ExpectProcessExit(game, "slow-game", out, 45000);
    StopServer(server);
    RequireSequence(server.output,
                    {"event=session-assigned session=1 actor=1", "event=snapshot-begin transfer=1 joiner-session=1"},
                    "server");
    RequireAbsent(server.output, "event=session-assigned session=2", "server");
    const size_t deadlines = prisonmp::test::CountOccurrences(server.output, "event=session-deadline ");
    if (deadlines != drops) {
        Fail("expected " + std::to_string(drops) + " deadline drops, got " + std::to_string(deadlines) + ":\n" +
             Tail(server.output));
    }
    RequireAbsent(prisonmp::test::ReadTextFile(out), "session failed", "slow-game");
}

// It reports its mods at 8 s and asks for its session at 14 s: the report
// starts the deadline over.
void ScenarioSlowGameKeepsItsConnection() {
    RunSlowGame("slow-game-kept", "8000", "14000", 0);
}

// Its game thread is busy past the deadline too. The server drops it at 12 s,
// it connects again, and only then does the game thread read the join and the
// drop that are both waiting for it.
void ScenarioLateJoinAfterADeadlineDrop() {
    RunSlowGame("slow-game-dropped", "2000", "16000", 1);
}

// Scenario: the first player of a server's own world takes actor 1, loads the
// world from the server like everyone, and is elected the simulator once
// ready (RoleChanged to Host). The next joiner then takes the coordinated
// host path: the simulator pauses, serializes its live world through the
// stock save RPCs, and the joiner loads that, not the stored file.
void ScenarioSimulatorElection() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("simulator-world-source");
    const std::filesystem::path worldPath = worldDir / "simulator.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    ServerGuard server;
    StartRunningServer(server, "simulator-election", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() + "\n");
    ExpectServerLog(server, "event=world", 5000);

    std::filesystem::path simOut;
    std::vector<std::string> simArgs = SimJoinerArgs(45, "simulator", "1");
    simArgs.erase(std::find(simArgs.begin(), simArgs.end(), "--snapshot-sim-joiner"));
    simArgs.insert(simArgs.end(), {"--snapshot-sim-simulator", "--snapshot-save-control-model"});
    prisonmp::test::ChildProcess sim = StartLongConnector(server.dir, "simulator", simArgs, simOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=1", 30000);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 10000);
    ExpectOutput(simOut, "event=role-changed session=1 actor=1 role=1", 10000, "simulator");

    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(30, "joiner", "2");
    joinerArgs.push_back("--snapshot-save-control-model");
    prisonmp::test::ChildProcess joiner =
        StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=2", 30000);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 15000);

    ExpectProcessExit(joiner, "joiner", joinerOut, 40000);
    ExpectProcessExit(sim, "simulator", simOut, 60000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=session-assigned session=1 actor=1 role=client",
                     "event=snapshot-begin transfer=1 joiner-session=1 actor=1 source=world",
                     "event=snapshot-served-count transfer=1",
                     "event=snapshot-resumed transfer=1 source=world",
                     "event=session-ready session=1 actor=1",
                     "event=simulator-elected session=1 actor=1",
                     "event=server-speed-sent transport=2 speed=1",
                     "event=session-assigned session=2 actor=2 role=client",
                     "event=snapshot-begin transfer=2 joiner-session=2 actor=2",
                     "event=snapshot-pause-sent transfer=2 actor=1",
                     "event=snapshot-paused transfer=2",
                     "event=snapshot-auth-replay transfer=2 actor=2",
                     "event=snapshot-save-control transfer=2 rpc=4 actor=1",
                     "event=snapshot-save-count transfer=2 chunks=3",
                     "event=snapshot-complete transfer=2 actor=2"},
                    "server");
    // The simulator resumes and the joiner loads side by side, in either order.
    for (const char* step : {"event=snapshot-resumed transfer=2", "event=snapshot-loaded transfer=2"}) {
        RequireSequence(log, {"event=snapshot-save-count transfer=2 chunks=3", step, "event=snapshot-complete transfer=2 actor=2"},
                        "server");
    }
    RequireAbsent(log, "event=snapshot-begin transfer=2 joiner-session=2 actor=2 source=world", "server");
    RequireAbsent(log, "event=snapshot-abort", "server");
    RequireAbsent(log, "event=reject", "server");

    const std::string simLog = prisonmp::test::ReadTextFile(simOut);
    RequireSequence(simLog,
                    {"event=save-complete", "event=snapshot-resume transfer=1 prev-speed=1",
                     "event=role-changed session=1 actor=1 role=1", "event=snapshot-pause transfer=2",
                     "event=auth-replay-received rpc=5 actor=2", "event=save-acked-complete chunks=3"},
                    "simulator");
    RequireAbsent(simLog, "error=", "simulator");
    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    RequireSequence(joinerLog,
                    {"event=save-count-received chunks=3", "event=save-complete",
                     "event=snapshot-resume transfer=2"},
                    "joiner");
    RequireAbsent(joinerLog, "error=", "joiner");
}

std::vector<uint8_t> ReadBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void SendConsoleLine(ServerGuard& server, const std::string& line) {
    const std::string bytes = line + "\n";
    DWORD written = 0;
    Check(::WriteFile(static_cast<HANDLE>(server.process.StdinWrite()), bytes.data(),
                      static_cast<DWORD>(bytes.size()), &written, nullptr) != 0);
    Check(written == bytes.size());
}

// Scenario: /help answers the player who typed it with the commands that
// player may use, and leaves the others out.
void ScenarioHelpCommand() {
    ServerGuard server;
    StartRunningServer(server, "help-command", 8, {},
                       "sync_check_seconds=0\nadd_ace builtin.everyone command.speed allow\n");
    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(12, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--chat", "/help"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=command actor=1 name=help handled=1", 15000);
    ExpectProcessExit(host, "host", hostOut, 45000);
    StopServer(server);
    RequireContains(server.output, "event=chat-private to=1 text=/speed 0|1|2|3: ", "server");
    Check(prisonmp::test::CountOccurrences(server.output, "event=chat-private to=1 ") == 1);
    RequireContains(prisonmp::test::ReadTextFile(hostOut), "event=chat-received actor=0 text=/speed 0|1|2|3: ", "host");
}

// Scenario: every game that knows SpeedStatus hears the speed and whether its
// player may change it: when it is ready, when the speed changes and when the
// permission does. A 0.2.0 game in the same room is never sent one.
void ScenarioSpeedStatus() {
    ServerGuard server;
    StartRunningServer(server, "speed-status", 8, {},
                       "sync_check_seconds=0\nadd_ace builtin.everyone command.speed allow\n");

    std::filesystem::path hostOut;
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", SimHostArgs(40, "host-sim"), hostOut);
    ExpectServerLog(server, "event=speed-status-sent actor=1 speed=1 may-change=1", 15000);

    std::filesystem::path olderOut;
    std::vector<std::string> olderArgs = SimJoinerArgs(30, "older-game", "2");
    olderArgs.insert(olderArgs.end(), {"--features", "0"});
    prisonmp::test::ChildProcess older = StartLongConnector(server.dir, "older", olderArgs, olderOut);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 25000);

    SendConsoleLine(server, "speed 2");
    ExpectServerLog(server, "event=speed-status-sent actor=1 speed=2 may-change=1", 10000);
    SendConsoleLine(server, "remove_ace builtin.everyone command.speed");
    ExpectServerLog(server, "event=speed-status-sent actor=1 speed=2 may-change=0", 5000);
    // The older game cannot follow a pause or 3x, so nobody gets them.
    SendConsoleLine(server, "speed 0");
    ExpectServerLog(server, "event=console-error error=every game here needs PrisonMP 0.2.1 for that; to update: older-game",
                    5000);
    SendConsoleLine(server, "speed " + std::to_string(prisonmp::kFastestSpeed));
    // Lines that change neither send nothing.
    SendConsoleLine(server, "add_ace builtin.everyone command.say allow");
    ExpectServerLog(server, "event=ace-changed line=add_ace builtin.everyone command.say allow", 5000);

    ExpectProcessExit(older, "older", olderOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 60000);
    StopServer(server);

    Check(prisonmp::test::CountOccurrences(server.output, "event=console-error error=every game here needs") == 2);
    RequireAbsent(server.output, "event=server-speed speed=0", "server");
    Check(prisonmp::test::CountOccurrences(server.output, "event=speed-status-sent actor=1 ") == 3);
    RequireAbsent(server.output, "event=speed-status-sent actor=2", "server");
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireSequence(hostLog, {"event=speed-status speed=1 may-change=1", "event=speed-status speed=2 may-change=1",
                              "event=speed-status speed=2 may-change=0"},
                    "host");
    const std::string olderLog = prisonmp::test::ReadTextFile(olderOut);
    RequireContains(olderLog, "event=server-speed-control speed=2", "older");
    RequireAbsent(olderLog, "error=", "older");
}

// Scenario: admins set the game speed. A player granted command.speed sends
// /speed 2 before its game is ready and gets 2x once it is; with the grant
// removed a joiner's /speed is refused to it alone; the console sets 1x.
void ScenarioAdminSpeedCommand() {
    ServerGuard server;
    StartRunningServer(server, "admin-speed-command", 8, {},
                       "sync_check_seconds=0\nadd_ace builtin.everyone command.speed allow\n");

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(30, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--chat", "/speed 2"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=server-speed speed=2 by=actor:1", 15000);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);
    SendConsoleLine(server, "remove_ace builtin.everyone command.speed");
    ExpectServerLog(server, "event=ace-changed", 5000);

    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(22, "joiner-one", "2");
    joinerArgs.insert(joinerArgs.end(), {"--chat", "/speed 1"});
    prisonmp::test::ChildProcess joiner = StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=player-command actor=2 name=speed result=denied", 15000);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 25000);
    SendConsoleLine(server, "speed 9");
    SendConsoleLine(server, "speed 1");
    ExpectServerLog(server, "event=server-speed speed=1 by=console", 10000);
    SendConsoleLine(server, "players");
    ExpectServerLog(server, "event=player actor=2 ", 5000);

    ExpectProcessExit(joiner, "joiner", joinerOut, 45000);
    ExpectProcessExit(host, "host", hostOut, 45000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log, {"event=server-speed speed=2 by=actor:1", "event=server-speed-sent transport=2 speed=2"},
                    "server");
    RequireContains(log, "event=console-error error=speed needs 0 (paused), 1, 2 or 3", "server");
    RequireContains(log, "event=resource-speed-sent resource= speed=1", "server");
    Check(prisonmp::test::CountOccurrences(log, "event=server-speed ") == 2);
    Check(prisonmp::test::CountOccurrences(log, "event=chat-private to=2 text=You are not allowed to use /speed.") == 1);
    const std::string hostLog = prisonmp::test::ReadTextFile(hostOut);
    RequireSequence(hostLog, {"event=chat-received actor=0 text=Game speed set to 2x by host-sim.",
                              "event=server-speed-control speed=2", "event=server-speed-control speed=1"},
                    "host");
    RequireAbsent(hostLog, "not allowed", "host");
    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    RequireContains(joinerLog, "event=chat-received actor=0 text=You are not allowed to use /speed.", "joiner");
    RequireContains(joinerLog, "event=chat-received actor=0 text=Game speed set to 1x.", "joiner");

    // Player addresses stay out of the log: it carries each peer's keyed ip:
    // hash, and only the server window shows the address.
    RequireContains(log, "event=transport-connect transport=2 ip=ip:", "server");
    const size_t player = log.find("event=player actor=2 ");
    Check(player != std::string::npos &&
          log.find("identifiers=ip:", player) < log.find('\n', player));
    RequireAbsent(log, "address 127.0.0.1", "server");
    RequireContains(prisonmp::test::ReadTextFile(server.outPath),
                    "player 2 address 127.0.0.1 (shown here only, not logged)", "server window");
}

// The stock block a simulated simulator streams as its save, written where
// the connector reads it with --snapshot-save-block.
prisonmp::WorldSnapshot WriteSimulatorBlock(const std::filesystem::path& path, uint32_t objects) {
    prisonmp::Directory root;
    prisonmp::WorldSnapshot snapshot;
    std::string error;
    Check(prisonmp::ParsePlainTextDirectory(ServedWorldText(objects), root, error));
    Check(prisonmp::BuildWorldSnapshot(root, snapshot, error));
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(snapshot.block.data()),
              static_cast<std::streamsize>(snapshot.block.size()));
    Check(out.good());
    return snapshot;
}

std::vector<uint8_t> CheckpointFile(const std::vector<uint8_t>& block) {
    std::vector<uint8_t> file = {'P', 'M', 'P', 'C', 'K', 'P', 'T', '1', 0x04, 0, 0, 0};
    file.insert(file.end(), block.begin(), block.end());
    return file;
}

// Scenario: checkpoints. The server pulls the simulator's save as stock actor
// 100 on the console command: only the simulator pauses, its RPC 4/8 stay on
// the server, every chunk is acked by the server, and the decoded world is
// written to checkpoint_path. Once the simulator leaves, the next player is
// served that checkpoint, not the original world file. A quit with a
// simulator present takes a last checkpoint (the old one kept as .prev), and
// the next boot loads it.
void ScenarioCheckpoint() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("checkpoint-source");
    const std::filesystem::path worldPath = worldDir / "checkpoint.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    const std::filesystem::path checkpointPath = worldDir / "saved.checkpoint";
    const std::filesystem::path playedPath = worldDir / "played.block";
    const std::filesystem::path laterPath = worldDir / "later.block";
    const prisonmp::WorldSnapshot played = WriteSimulatorBlock(playedPath, 4500);
    const prisonmp::WorldSnapshot later = WriteSimulatorBlock(laterPath, 5200);
    Check(played.block != later.block);
    const std::string config = "sync_check_seconds=0\nworld=" + worldPath.string() +
                               "\ncontent_mask=0x0004\ncheckpoint_seconds=0\ncheckpoint_path=" + checkpointPath.string() + "\n";

    ServerGuard server;
    StartRunningServer(server, "checkpoint", 8, {}, config);
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path simOut;
    std::vector<std::string> simArgs = SimJoinerArgs(20, "simulator", "1");
    simArgs.erase(std::find(simArgs.begin(), simArgs.end(), "--snapshot-sim-joiner"));
    simArgs.insert(simArgs.end(), {"--snapshot-sim-simulator", "--snapshot-save-control-model",
                                   "--snapshot-save-block", playedPath.string(),
                                   "--snapshot-save-content-mask", "4"});
    prisonmp::test::ChildProcess sim = StartLongConnector(server.dir, "simulator", simArgs, simOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);
    SendConsoleLine(server, "checkpoint");
    ExpectServerLog(server, "event=checkpoint-saved transfer=2", 20000);
    Check(ReadBytes(checkpointPath) == CheckpointFile(played.block));
    ExpectProcessExit(sim, "simulator", simOut, 40000);
    ExpectServerLog(server, "event=handover-begin players=0 world=checkpoint", 15000);

    const std::filesystem::path servedOut = server.dir / "next.block";
    std::filesystem::path nextOut;
    std::vector<std::string> nextArgs = SimJoinerArgs(25, "next", "1");
    nextArgs.erase(std::find(nextArgs.begin(), nextArgs.end(), "--snapshot-sim-joiner"));
    nextArgs.insert(nextArgs.end(), {"--snapshot-sim-simulator", "--snapshot-save-control-model",
                                     "--snapshot-save-out", servedOut.string(),
                                     "--snapshot-save-block", laterPath.string(),
                                     "--snapshot-save-content-mask", "4"});
    prisonmp::test::ChildProcess next = StartLongConnector(server.dir, "next", nextArgs, nextOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=3 actor=1", 30000);
    ExpectServerLog(server, "event=simulator-elected session=2 actor=1", 10000);
    Check(ReadBytes(servedOut) == played.block);
    SendConsoleLine(server, "quit");
    ExpectServerLog(server, "event=server-stopped", 30000);
    uint32_t nextExit = 0;
    Check(next.WaitExit(15000, nextExit)); // ends with the server, nonzero by design
    StopServer(server);
    Check(ReadBytes(checkpointPath) == CheckpointFile(later.block));
    std::filesystem::path previousPath = checkpointPath;
    previousPath += ".prev";
    Check(ReadBytes(previousPath) == CheckpointFile(played.block));

    const std::string& log = server.output;
    const std::string playedChunks = std::to_string(played.chunks.size());
    std::vector<std::string> steps = {
        "event=snapshot-resumed transfer=1 source=world",
        "event=simulator-elected session=1 actor=1",
        "event=checkpoint-begin transfer=2 trigger=console simulator=1",
        "event=snapshot-auth-replay transfer=2 actor=100",
        "event=checkpoint-save-control transfer=2 rpc=4",
        "event=checkpoint-save-control transfer=2 rpc=8",
        "event=checkpoint-save-count transfer=2 chunks=" + playedChunks,
        "event=checkpoint-saved transfer=2 path=",
        "event=handover-begin players=0 world=checkpoint",
        "event=snapshot-begin transfer=3 joiner-session=2 actor=1 source=world",
        "event=snapshot-served-count transfer=3 chunks=" + playedChunks,
        "event=snapshot-resumed transfer=3 source=world",
        "event=simulator-elected session=2 actor=1",
        "event=console-quit",
        "event=checkpoint-begin transfer=4 trigger=shutdown simulator=1",
        "event=checkpoint-saved transfer=4",
        "event=server-stopped"};
    RequireSequence(log, steps, "server");
    RequireContains(log, "sha256=" + played.sha256, "server");
    RequireContains(log, "sha256=" + later.sha256, "server");
    RequireAbsent(log, "event=checkpoint-failed", "server");
    RequireAbsent(log, "event=checkpoint-content-mask", "server");
    RequireAbsent(log, "credential=empty", "server");
    RequireContains(log, "event=checkpoint-begin transfer=2 trigger=console simulator=1 credential=own", "server");
    RequireAbsent(log, "event=snapshot-abort", "server");
    RequireAbsent(log, "event=reject", "server");
    // A save stops nobody.
    for (const char* transfer : {"2", "4"}) {
        RequireAbsent(log, std::string("event=snapshot-pause-sent transfer=") + transfer, "server");
        RequireAbsent(log, std::string("event=snapshot-resume-sent transfer=") + transfer, "server");
    }
    RequireAbsent(log, "event=snapshot-save-control transfer=2", "server");

    const std::string simLog = prisonmp::test::ReadTextFile(simOut);
    RequireSequence(simLog,
                    {"event=role-changed session=1 actor=1 role=1",
                     "event=auth-replay-received rpc=5 actor=100", "event=save-control-sent rpc=4 target=100",
                     "event=save-acked-complete chunks=" + playedChunks},
                    "simulator");
    RequireAbsent(simLog, "event=snapshot-pause transfer=2", "simulator");
    RequireAbsent(simLog, "error=", "simulator");
    const std::string nextLog = prisonmp::test::ReadTextFile(nextOut);
    RequireSequence(nextLog,
                    {"event=snapshot-resume transfer=3", "event=auth-replay-received rpc=5 actor=100",
                     "event=save-acked-complete chunks=" + std::to_string(later.chunks.size()),
                     "event=server-shutdown"},
                    "next");
    RequireAbsent(nextLog, "error=", "next");

    ServerGuard reboot;
    StartRunningServer(reboot, "checkpoint-reboot", 8, {}, config);
    ExpectServerLog(reboot, "event=world source=checkpoint", 5000);
    SendConsoleLine(reboot, "quit");
    ExpectServerLog(reboot, "event=server-stopped", 10000);
    StopServer(reboot);
    RequireContains(reboot.output, "sha256=" + later.sha256, "reboot");
    RequireAbsent(reboot.output, "event=checkpoint-begin", "reboot");
}

// Scenario: a simulator that refuses the checkpoint request (the stock
// IncorrectPassword, RPC 7 to actor 100) fails the checkpoint at once: the
// simulator is resumed, no file is written and play goes on.
void ScenarioCheckpointRefused() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("checkpoint-refused-source");
    const std::filesystem::path worldPath = worldDir / "refused.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(2000);
        Check(out.good());
    }
    const std::filesystem::path checkpointPath = worldDir / "refused.checkpoint";
    ServerGuard server;
    StartRunningServer(server, "checkpoint-refused", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() +
                           "\ncheckpoint_seconds=0\ncheckpoint_path=" + checkpointPath.string() + "\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path simOut;
    std::vector<std::string> simArgs = SimJoinerArgs(15, "simulator", "1");
    simArgs.erase(std::find(simArgs.begin(), simArgs.end(), "--snapshot-sim-joiner"));
    simArgs.insert(simArgs.end(), {"--snapshot-sim-simulator", "--snapshot-save-control-model",
                                   "--snapshot-refuse-checkpoint"});
    prisonmp::test::ChildProcess sim = StartLongConnector(server.dir, "simulator", simArgs, simOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);
    SendConsoleLine(server, "checkpoint");
    ExpectServerLog(server, "event=checkpoint-failed transfer=2 reason=incorrect-password", 10000);
    ExpectOutput(simOut, "event=snapshot-abort", 10000, "simulator");
    ExpectProcessExit(sim, "simulator", simOut, 40000);
    StopServer(server);
    Check(!std::filesystem::exists(checkpointPath));
    RequireSequence(server.output,
                    {"event=checkpoint-begin transfer=2 trigger=console simulator=1 credential=own",
                     "event=snapshot-auth-replay transfer=2 actor=100",
                     "event=checkpoint-target-dropped transport=2 rpc=7",
                     "event=checkpoint-failed transfer=2 reason=incorrect-password"},
                    "server");
    RequireAbsent(server.output, "event=checkpoint-saved", "server");
    RequireAbsent(prisonmp::test::ReadTextFile(simOut), "error=", "simulator");
}

std::vector<std::string> SimulatorArgs(uint32_t seconds, const std::string& name,
                                       const std::string& expectActor,
                                       const std::filesystem::path& block);

// Scenario: final checkpoint. The simulator uploads its world as it leaves
// cleanly, as the game proxy does in CloseMap before the world is deleted.
// The server writes it as the checkpoint (the timer checkpoint kept as
// .prev) before the handover, so the next player is served exactly the world
// the simulator left with.
void ScenarioFinalCheckpoint() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("final-checkpoint-source");
    const std::filesystem::path worldPath = worldDir / "final.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    const std::filesystem::path checkpointPath = worldDir / "final.checkpoint";
    const std::filesystem::path playedPath = worldDir / "played.block";
    const std::filesystem::path leftPath = worldDir / "left.block";
    const std::filesystem::path laterPath = worldDir / "later.block";
    const prisonmp::WorldSnapshot played = WriteSimulatorBlock(playedPath, 4500);
    const prisonmp::WorldSnapshot left = WriteSimulatorBlock(leftPath, 4900);
    WriteSimulatorBlock(laterPath, 5200);
    Check(played.block != left.block);
    ServerGuard server;
    StartRunningServer(server, "final-checkpoint", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() +
                           "\ncontent_mask=0x0004\ncheckpoint_seconds=0\ncheckpoint_path=" +
                           checkpointPath.string() + "\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path simOut;
    std::vector<std::string> simArgs = SimulatorArgs(20, "simulator", "1", playedPath);
    simArgs.insert(simArgs.end(), {"--snapshot-save-content-mask", "4", "--final-checkpoint-block", leftPath.string()});
    prisonmp::test::ChildProcess sim = StartLongConnector(server.dir, "simulator", simArgs, simOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);
    SendConsoleLine(server, "checkpoint");
    ExpectServerLog(server, "event=checkpoint-saved transfer=2", 20000);
    Check(ReadBytes(checkpointPath) == CheckpointFile(played.block));
    ExpectProcessExit(sim, "simulator", simOut, 40000);
    ExpectServerLog(server, "event=handover-begin players=0 world=checkpoint sha256=" + left.sha256, 15000);
    Check(ReadBytes(checkpointPath) == CheckpointFile(left.block));
    std::filesystem::path previousPath = checkpointPath;
    previousPath += ".prev";
    Check(ReadBytes(previousPath) == CheckpointFile(played.block));

    const std::filesystem::path servedOut = server.dir / "next.block";
    std::filesystem::path nextOut;
    std::vector<std::string> nextArgs = SimulatorArgs(25, "next", "1", laterPath);
    nextArgs.insert(nextArgs.end(), {"--snapshot-save-content-mask", "4", "--snapshot-save-out", servedOut.string()});
    prisonmp::test::ChildProcess next = StartLongConnector(server.dir, "next", nextArgs, nextOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=3 actor=1", 30000);
    ExpectServerLog(server, "event=simulator-elected session=2 actor=1", 10000);
    Check(ReadBytes(servedOut) == left.block);
    SendConsoleLine(server, "quit");
    ExpectServerLog(server, "event=server-stopped", 30000);
    uint32_t nextExit = 0;
    Check(next.WaitExit(15000, nextExit));
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=checkpoint-saved transfer=2",
                     "event=checkpoint-upload-begin transport=",
                     "event=checkpoint-saved trigger=simulator-close upload=1",
                     "sha256=" + left.sha256 + " content-mask=0x0004",
                     "event=session-ended session=1 actor=1 reason=0",
                     "event=handover-begin players=0 world=checkpoint sha256=" + left.sha256,
                     "event=snapshot-begin transfer=3 joiner-session=2 actor=1 source=world"},
                    "server");
    RequireAbsent(log, "event=checkpoint-upload-refused", "server");
    RequireAbsent(log, "event=checkpoint-failed", "server");
    RequireAbsent(log, "event=reject", "server");
    const std::string simText = prisonmp::test::ReadTextFile(simOut);
    RequireSequence(simText, {"event=final-checkpoint-upload upload=1", "event=final-checkpoint-acked upload=1 saved=1"},
                    "simulator");
    RequireAbsent(simText, "error=", "simulator");
}

std::vector<std::string> SimulatorArgs(uint32_t seconds, const std::string& name,
                                       const std::string& expectActor,
                                       const std::filesystem::path& block) {
    std::vector<std::string> args = SimJoinerArgs(seconds, name, expectActor);
    args.erase(std::find(args.begin(), args.end(), "--snapshot-sim-joiner"));
    args.insert(args.end(), {"--snapshot-sim-simulator", "--snapshot-save-control-model",
                             "--snapshot-save-block", block.string()});
    return args;
}

// Scenario: world reset. A simulator plays the server's world, and the server
// has no checkpoint of it yet. "world reset" on the console has the simulator
// save the prison first, keeps that save aside, loads the world file again
// and hands it over: the simulator joins again in place and is elected on
// the file's world.
void ScenarioWorldReset() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("world-reset-source");
    const std::filesystem::path worldPath = worldDir / "reset.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    const std::filesystem::path checkpointPath = worldDir / "saved.checkpoint";
    const std::filesystem::path playedPath = worldDir / "played.block";
    const prisonmp::WorldSnapshot played = WriteSimulatorBlock(playedPath, 4500);
    ServerGuard server;
    StartRunningServer(server, "world-reset", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() +
                           "\ncontent_mask=0x0004\ncheckpoint_seconds=0\ncheckpoint_path=" + checkpointPath.string() + "\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path simOut;
    std::vector<std::string> simArgs = SimulatorArgs(40, "simulator", "1", playedPath);
    simArgs.insert(simArgs.end(), {"--snapshot-save-content-mask", "4", "--handover-rejoin"});
    prisonmp::test::ChildProcess sim = StartLongConnector(server.dir, "simulator", simArgs, simOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);
    Check(!std::filesystem::exists(checkpointPath));

    SendConsoleLine(server, "world reset");
    ExpectServerLog(server, "event=world-reset result=ok by=console", 30000);
    ExpectServerLog(server, "event=simulator-elected session=2 actor=1", 30000);
    std::filesystem::path keptPath = checkpointPath;
    keptPath += ".before-reset";
    Check(ReadBytes(keptPath) == CheckpointFile(played.block));
    SendConsoleLine(server, "quit");
    ExpectServerLog(server, "event=server-stopped", 30000);
    uint32_t simExit = 0;
    Check(sim.WaitExit(15000, simExit)); // ends with the server, nonzero by design
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=simulator-elected session=1 actor=1",
                     "event=world-reset result=announced by=console",
                     "event=checkpoint-begin transfer=2 trigger=reset simulator=1",
                     "event=checkpoint-saved transfer=2",
                     "event=world-reset result=ok by=console kept=",
                     "event=session-ended session=1 actor=1 reason=17",
                     "event=handover-begin players=1 world=file",
                     "event=session-assigned session=2 actor=1",
                     "event=simulator-elected session=2 actor=1"},
                    "server");
    RequireAbsent(log, "event=reject", "server");
    const std::string text = prisonmp::test::ReadTextFile(simOut);
    RequireSequence(text, {"event=handover-rejoin session=1 actor=1", "event=session-accepted"}, "simulator");
}

// Scenario: world load. The worlds folder has a second prison. "world load"
// with a name that is not there is refused and nothing changes; with the
// other prison's name the simulator saves first, that save is kept aside,
// and the simulator joins again in place on the other prison.
void ScenarioWorldLoad() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("world-load-source");
    const std::filesystem::path worldPath = worldDir / "home.prison";
    const std::filesystem::path otherPath = worldDir / "Other Fort.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
        std::ofstream other(otherPath, std::ios::binary | std::ios::trunc);
        other << ServedWorldText(3600);
        Check(other.good());
    }
    const std::filesystem::path checkpointPath = worldDir / "saved.checkpoint";
    const std::filesystem::path playedPath = worldDir / "played.block";
    const prisonmp::WorldSnapshot played = WriteSimulatorBlock(playedPath, 4500);
    ServerGuard server;
    StartRunningServer(server, "world-load", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() +
                           "\ncontent_mask=0x0004\ncheckpoint_seconds=0\ncheckpoint_path=" + checkpointPath.string() + "\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path simOut;
    std::vector<std::string> simArgs = SimulatorArgs(50, "simulator", "1", playedPath);
    simArgs.insert(simArgs.end(), {"--snapshot-save-content-mask", "4", "--handover-rejoin"});
    prisonmp::test::ChildProcess sim = StartLongConnector(server.dir, "simulator", simArgs, simOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);

    SendConsoleLine(server, "world list");
    ExpectServerLog(server, "event=world-list prisons=Other Fort, home", 5000);
    SendConsoleLine(server, "world load Nowhere");
    ExpectServerLog(server, "event=console-error error=the server's worlds folder has no prison called Nowhere", 5000);
    SendConsoleLine(server, "world load Other Fort");
    ExpectServerLog(server, "event=world-reset result=ok by=console", 30000);
    // The loaded prison is the checkpoint already, before anybody played it.
    Check(std::filesystem::exists(checkpointPath) && ReadBytes(checkpointPath) != CheckpointFile(played.block));
    ExpectServerLog(server, "event=simulator-elected session=2 actor=1", 30000);
    std::filesystem::path keptPath = checkpointPath;
    keptPath += ".before-reset";
    Check(ReadBytes(keptPath) == CheckpointFile(played.block));
    SendConsoleLine(server, "quit");
    ExpectServerLog(server, "event=server-stopped", 30000);
    uint32_t simExit = 0;
    Check(sim.WaitExit(15000, simExit)); // ends with the server, nonzero by design
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=simulator-elected session=1 actor=1",
                     "event=world-reset result=announced by=console file=Other Fort.prison",
                     "event=checkpoint-saved transfer=2",
                     "event=world-reset result=ok by=console kept=",
                     "file=Other Fort.prison",
                     "event=session-ended session=1 actor=1 reason=17",
                     "event=handover-begin players=1 world=file",
                     "event=simulator-elected session=2 actor=1"},
                    "server");
    RequireAbsent(log, "event=reject", "server");
    Check(prisonmp::test::CountOccurrences(log, "event=world-reset result=announced") == 1);
}

// Scenario: world map. "world map" changes to what was built in another
// prison of the worlds folder, as a new prison: the people of that save are
// not in the world the simulator joins again on, and the log says what was
// left behind.
void ScenarioWorldMap() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("world-map-source");
    const std::filesystem::path worldPath = worldDir / "home.prison";
    const std::filesystem::path otherPath = worldDir / "Other Fort.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
        std::ofstream other(otherPath, std::ios::binary | std::ios::trunc);
        other << ServedWorldText(3600);
        Check(other.good());
    }
    const std::filesystem::path checkpointPath = worldDir / "saved.checkpoint";
    const std::filesystem::path playedPath = worldDir / "played.block";
    const prisonmp::WorldSnapshot played = WriteSimulatorBlock(playedPath, 4500);
    ServerGuard server;
    StartRunningServer(server, "world-map", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() +
                           "\ncontent_mask=0x0004\ncheckpoint_seconds=0\ncheckpoint_path=" + checkpointPath.string() + "\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path simOut;
    std::vector<std::string> simArgs = SimulatorArgs(50, "simulator", "1", playedPath);
    simArgs.insert(simArgs.end(), {"--snapshot-save-content-mask", "4", "--handover-rejoin"});
    prisonmp::test::ChildProcess sim = StartLongConnector(server.dir, "simulator", simArgs, simOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);

    SendConsoleLine(server, "world map Nowhere");
    ExpectServerLog(server, "event=console-error error=the server's worlds folder has no prison called Nowhere", 5000);
    SendConsoleLine(server, "world map Other Fort");
    ExpectServerLog(server, "event=world-reset result=ok by=console", 30000);
    // The checkpoint the server wrote at once is the new prison with that map.
    // (Its file: eight bytes of name, the content mask, the stock block.)
    const std::vector<uint8_t> file = ReadBytes(checkpointPath);
    Check(file.size() > 12 && file != CheckpointFile(played.block));
    const std::vector<uint8_t> block(file.begin() + 12, file.end());
    std::vector<uint8_t> raw;
    prisonmp::Directory kept;
    std::string error;
    Check(prisonmp::DecompressStockBlock(block, raw, error) &&
          prisonmp::DeserializeDirectoryBinary(raw.data(), raw.size(), kept, error));
    Check(kept.FindSubdir("Objects") != nullptr && kept.FindSubdir("Objects")->subdirs.empty());
    Check(kept.FindSubdir("Research") != nullptr && kept.FindSubdir("Cells") != nullptr);
    ExpectServerLog(server, "event=simulator-elected session=2 actor=1", 30000);
    std::filesystem::path keptPath = checkpointPath;
    keptPath += ".before-reset";
    Check(ReadBytes(keptPath) == CheckpointFile(played.block));
    SendConsoleLine(server, "quit");
    ExpectServerLog(server, "event=server-stopped", 30000);
    uint32_t simExit = 0;
    Check(sim.WaitExit(15000, simExit)); // ends with the server, nonzero by design
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=simulator-elected session=1 actor=1",
                     "event=world-reset result=announced by=console file=Other Fort.prison map-only=1",
                     "event=checkpoint-saved transfer=2",
                     "event=world-map file=Other Fort.prison objects=0 rooms=0 zones=0 patrol-points=0 left-people=3600 ",
                     "event=world-reset result=ok by=console kept=",
                     "file=Other Fort.prison",
                     "event=session-ended session=1 actor=1 reason=17",
                     "event=handover-begin players=1 world=file",
                     "event=simulator-elected session=2 actor=1"},
                    "server");
    RequireAbsent(log, "event=reject", "server");
}

// Scenario: first player lost. Actor 1 of a server world leaves before it
// was elected while a second player waits for it: the world is handed over
// at once instead of keeping actor 1 for the reclaim grace, and the waiting
// player rejoins in place as actor 1, loads the server's world and is
// elected.
void ScenarioFirstPlayerLost() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("first-lost-source");
    const std::filesystem::path worldPath = worldDir / "first.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    WriteSimulatorBlock(worldDir / "second.block", 4500);
    ServerGuard server;
    StartRunningServer(server, "first-lost", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() + "\ncheckpoint_seconds=0\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path firstOut;
    std::vector<std::string> firstArgs = BaseConnectorArgs(8);
    firstArgs.insert(firstArgs.end(), {"--name", "first", "--standalone-connect", "--expect-actor", "1"});
    prisonmp::test::ChildProcess first = StartLongConnector(server.dir, "first", firstArgs, firstOut);
    ExpectServerLog(server, "event=session-assigned session=1 actor=1", 15000);

    std::filesystem::path secondOut;
    std::vector<std::string> secondArgs = SimulatorArgs(40, "second", "2", worldDir / "second.block");
    secondArgs.push_back("--handover-rejoin");
    prisonmp::test::ChildProcess second = StartLongConnector(server.dir, "second", secondArgs, secondOut);
    ExpectServerLog(server, "event=snapshot-queued transport=", 15000);
    ExpectProcessExit(first, "first", firstOut, 20000);
    ExpectServerLog(server, "event=simulator-elected session=3 actor=1", 30000);
    ExpectProcessExit(second, "second", secondOut, 60000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=session-assigned session=1 actor=1",
                     "event=session-assigned session=2 actor=2",
                     "event=snapshot-queued transport=",
                     "event=session-ended session=1 actor=1 reason=0",
                     "event=first-player-lost session=1 reason=not-simulator",
                     "event=session-ended session=2 actor=2 reason=17",
                     "event=handover-begin players=1 world=file",
                     "event=session-assigned session=3 actor=1",
                     "event=snapshot-begin transfer=1 joiner-session=3 actor=1 source=world",
                     "event=simulator-elected session=3 actor=1"},
                    "server");
    RequireAbsent(log, "event=reject", "server");
    const std::string text = prisonmp::test::ReadTextFile(secondOut);
    RequireSequence(text, {"event=handover-rejoin", "event=session-accepted"}, "second");
    RequireAbsent(text, "error=", "second");
}

// Scenario: scripting round trip. A server resource keeps global and player
// state, reads the served world, and talks to client scripts both ways with
// table payloads. The late joiner gets the existing state, a client event
// reaches the server handler with the sender's actor, a script checkpoint
// fires checkpoint_saved over the new world, and a leaving player's bag is
// cleared on the remaining client.
void ScenarioScriptingRoundTrip() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("scripting-source");
    const std::filesystem::path worldPath = worldDir / "scripting.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    const std::filesystem::path root = worldDir / "resources";
    std::filesystem::create_directories(root / "script_probe");
    const auto write = [](const std::filesystem::path& path, const std::string& text) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
        Check(out.good());
    };
    write(root / "script_probe" / "resource.conf",
          "manifest_version=1\nname=script_probe\nversion=1\nserver=server.lua\nclient=client.lua\n"
          "permissions=world.checkpoint,world.edit\n");
    write(root / "script_probe" / "server.lua",
          "prisonmp.on('resource_start', function()\n"
          "  prisonmp.setGlobalState('motd', {text = 'hello', level = 3})\n"
          "  prisonmp.setMenuName('Northbank Prison')\n"
          "  prisonmp.setMenuMessage('Shift change at noon')\n"
          "  prisonmp.log('probe own-key=' .. tostring(pcall(prisonmp.setGlobalState, 'prisonmp:menu.name', 'x')) ..\n"
          "    ' bad-text=' .. tostring(pcall(prisonmp.setMenuMessage, 'a\\tb')))\n"
          "  prisonmp.log('probe sim-early=' .. tostring(prisonmp.simulatorEval('return 1', 'script_probe:sim')))\n"
          "end)\n"
          "prisonmp.on('script_probe:sim', function(ok, who, bytes)\n"
          "  prisonmp.log('probe sim ok=' .. tostring(ok) .. ' who=' .. tostring(who) .. ' bytes=' .. tostring(bytes))\n"
          "end)\n"
          "prisonmp.on('script_probe:during', function(ok, who, bytes)\n"
          "  prisonmp.log('probe during ok=' .. tostring(ok) .. ' who=' .. tostring(who) .. ' bytes=' .. tostring(bytes))\n"
          "end)\n"
          "prisonmp.on('simulator_elected', function(actor)\n"
          "  prisonmp.log('probe elected=' .. actor .. ' objects=' .. tostring(prisonmp.worldCount('Objects')) ..\n"
          "    ' next=' .. tostring(prisonmp.worldValue('ObjectId.next')) ..\n"
          "    ' version=' .. tostring(prisonmp.worldValue('Version')))\n"
          "end)\n"
          "prisonmp.on('player_ready', function(actor)\n"
          "  if actor == 1 then\n"
          "    prisonmp.log('probe sim-sent=' .. tostring(prisonmp.simulatorEval('return 1 + 1', 'script_probe:sim')))\n"
          "  end\n"
          "  prisonmp.setPlayerState(actor, 'role', actor == 1 and 'warden' or 'guard')\n"
          "  prisonmp.log('probe ready=' .. actor .. ' players=' .. #prisonmp.getPlayers() ..\n"
          "    ' role=' .. prisonmp.getPlayerState(actor, 'role') .. ' motd=' .. prisonmp.getGlobalState('motd').text)\n"
          "  prisonmp.triggerClient('script_probe:welcome', actor, {n = actor, tags = {'a', 'b'}}, nil, 2.5)\n"
          "end)\n"
          "prisonmp.on('script_probe:pong', function(actor, value, tag)\n"
          "  prisonmp.log('probe pong actor=' .. actor .. ' value=' .. value .. ' tag=' .. tag)\n"
          "  prisonmp.trigger('script_probe:local', actor)\n"
          "end)\n"
          "prisonmp.on('script_probe:local', function(actor)\n"
          "  prisonmp.log('probe local actor=' .. actor)\n"
          "  if actor == 2 then\n"
          "    prisonmp.log('probe checkpoint-requested=' .. tostring(prisonmp.checkpoint()))\n"
          "    prisonmp.log('probe during-sent=' .. tostring(prisonmp.simulatorEval('return 3 + 3 + 3', 'script_probe:during')))\n"
          "  end\n"
          "end)\n"
          "prisonmp.on('checkpoint_saved', function(trigger)\n"
          "  prisonmp.log('probe checkpoint=' .. trigger .. ' objects=' .. tostring(prisonmp.worldCount('Objects')) ..\n"
          "    ' saved=' .. tostring(prisonmp.worldInfo('checkpoints')))\n"
          "end)\n"
          "prisonmp.on('player_left', function(actor) prisonmp.log('probe left=' .. actor) end)\n");
    write(root / "script_probe" / "client.lua",
          "prisonmp.on('state_changed', function(bag, key, value)\n"
          "  if type(value) == 'table' then value = value.text end\n"
          "  prisonmp.log('probe state bag=' .. bag .. ' key=' .. key .. ' value=' .. tostring(value))\n"
          "end)\n"
          "prisonmp.on('script_probe:welcome', function(payload, missing, ratio)\n"
          "  prisonmp.log('probe welcome actor=' .. prisonmp.getLocalActor() .. ' n=' .. payload.n ..\n"
          "    ' tag=' .. payload.tags[2] .. ' missing=' .. tostring(missing) .. ' ratio=' .. ratio ..\n"
          "    ' motd=' .. prisonmp.getGlobalState('motd').text)\n"
          "  prisonmp.triggerServer('script_probe:pong', payload.n * 10, payload.tags[1])\n"
          "end)\n");
    const std::filesystem::path checkpointPath = worldDir / "scripting.checkpoint";
    WriteSimulatorBlock(worldDir / "a.block", 4500);
    WriteSimulatorBlock(worldDir / "b.block", 4600);
    ServerGuard server;
    StartRunningServer(server, "scripting", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() +
                           "\ncheckpoint_seconds=0\ncheckpoint_path=" + checkpointPath.string() +
                           "\nresource_root=" + root.string() + "\nresources=script_probe\n");
    ExpectServerLog(server, "event=world source=file", 5000);
    ExpectServerLog(server, "event=resource-started resource=script_probe", 5000);

    std::filesystem::path aOut;
    prisonmp::test::ChildProcess a =
        StartLongConnector(server.dir, "a", SimulatorArgs(45, "a", "1", worldDir / "a.block"), aOut);
    ExpectServerLog(server, "message=probe elected=1 objects=3000 next=3001 version=The_Jailhouse_1.02", 30000);
    ExpectServerLog(server, "message=probe pong actor=1 value=10 tag=a", 15000);
    ExpectServerLog(server, "message=probe sim ok=true who=connector bytes=12", 15000);

    std::filesystem::path bOut;
    prisonmp::test::ChildProcess b =
        StartLongConnector(server.dir, "b", SimulatorArgs(20, "b", "2", worldDir / "b.block"), bOut);
    ExpectServerLog(server, "message=probe ready=2 players=2 role=guard motd=hello", 30000);
    ExpectServerLog(server, "message=probe pong actor=2 value=20 tag=a", 15000);
    ExpectServerLog(server, "message=probe local actor=2", 5000);
    ExpectServerLog(server, "message=probe checkpoint-requested=true", 5000);
    ExpectServerLog(server, "message=probe checkpoint=script objects=4500 saved=1", 20000);
    ExpectServerLog(server, "message=probe during ok=true who=connector bytes=16", 15000);
    ExpectProcessExit(b, "b", bOut, 30000);
    ExpectServerLog(server, "message=probe left=2", 15000);
    ExpectProcessExit(a, "a", aOut, 40000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"message=probe sim-early=false",
                     "event=resource-started resource=script_probe",
                     "message=probe elected=1 objects=3000",
                     "event=simulator-eval-sent resource=script_probe id=1",
                     "message=probe sim-sent=true",
                     "message=probe ready=1 players=1 role=warden motd=hello",
                     "message=probe pong actor=1 value=10 tag=a",
                     "message=probe local actor=1",
                     "event=script-event actor=1 name=script_probe:pong args=2",
                     "message=probe ready=2 players=2 role=guard motd=hello",
                     "message=probe pong actor=2 value=20 tag=a",
                     "message=probe local actor=2",
                     "event=checkpoint-saved transfer=",
                     "message=probe checkpoint=script objects=4500 saved=1",
                     "message=probe left=2"},
                    "server");
    RequireSequence(log,
                    {"event=simulator-eval-sent resource=script_probe id=1",
                     "event=simulator-result resource=script_probe id=1 ok=1 values=2",
                     "message=probe sim ok=true who=connector bytes=12"},
                    "server");
    // A world native asked for during the checkpoint waits for its end and
    // then runs, instead of being refused.
    RequireSequence(log,
                    {"event=checkpoint-begin", "event=simulator-eval-deferred resource=script_probe reason=transfer-active",
                     "message=probe during-sent=true", "event=checkpoint-saved transfer=",
                     "event=simulator-eval-sent resource=script_probe id=2",
                     "event=simulator-result resource=script_probe id=2 ok=1 values=2",
                     "message=probe during ok=true who=connector bytes=16"},
                    "server");
    RequireAbsent(log, "event=simulator-eval-refused resource=script_probe reason=transfer-active", "server");
    // The menu's texts and the time of the checkpoint reach the games, and no
    // resource sees or sets the server's own keys.
    Check(log.find("message=probe own-key=false") != std::string::npos);
    Check(log.find(" bad-text=false") != std::string::npos);
    const std::string aLog = prisonmp::test::ReadTextFile(aOut);
    RequireSequence(aLog,
                    {"event=server-menu bag=0 key=prisonmp:menu.message value=Shift change at noon",
                     "event=server-menu bag=0 key=prisonmp:menu.name value=Northbank Prison",
                     "event=server-menu bag=0 key=prisonmp:menu.saved value=number"},
                    "a");
    RequireAbsent(aLog, "key=prisonmp:menu.admin", "a");
    RequireAbsent(aLog, "probe state bag=0 key=prisonmp:", "a");
    RequireAbsent(log, "event=reject", "server");
    RequireAbsent(log, "event=resource-failed", "server");
    RequireAbsent(log, "event=script-event-dropped", "server");
    const std::string bText = prisonmp::test::ReadTextFile(bOut);
    RequireSequence(bText,
                    {"event=state-change bag=0 key=motd present=1",
                     "message=probe state bag=0 key=motd value=hello",
                     "message=probe state bag=1 key=role value=warden",
                     "message=probe state bag=2 key=role value=guard",
                     "event=script-event-received name=script_probe:welcome args=3",
                     "message=probe welcome actor=2 n=2 tag=b missing=nil ratio=2.5 motd=hello",
                     "event=script-event-sent name=script_probe:pong args=2"},
                    "b");
    RequireAbsent(bText, "event=resource-client-failed", "b");
    const std::string aText = prisonmp::test::ReadTextFile(aOut);
    RequireSequence(aText,
                    {"message=probe welcome actor=1 n=1 tag=b missing=nil ratio=2.5 motd=hello",
                     "message=probe state bag=2 key=role value=guard",
                     "message=probe state bag=2 key=role value=nil"},
                    "a");
    RequireAbsent(aText, "event=resource-client-failed", "a");
}

// Scenario: simulator handover. A simulates for B and C, the server takes a
// checkpoint, then A leaves. B and C keep their transports, get
// SimulatorChanged and ask for new sessions in place: the first back becomes
// actor 1, loads the checkpoint from the server and is elected; the other
// becomes actor 2 and loads the new simulator's world. Nobody is rejected.
void ScenarioSimulatorHandover() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("handover-source");
    const std::filesystem::path worldPath = worldDir / "handover.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    const std::filesystem::path checkpointPath = worldDir / "handover.checkpoint";
    const prisonmp::WorldSnapshot played = WriteSimulatorBlock(worldDir / "a.block", 4500);
    WriteSimulatorBlock(worldDir / "b.block", 4600);
    WriteSimulatorBlock(worldDir / "c.block", 4700);
    ServerGuard server;
    StartRunningServer(server, "handover", 8, {},
                       "sync_check_seconds=0\nworld=" + worldPath.string() +
                           "\ncheckpoint_seconds=0\ncheckpoint_path=" + checkpointPath.string() + "\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path aOut;
    prisonmp::test::ChildProcess a = StartLongConnector(
        server.dir, "a", SimulatorArgs(25, "a", "1", worldDir / "a.block"), aOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);

    std::filesystem::path bOut;
    std::vector<std::string> bArgs = SimulatorArgs(70, "b", "2", worldDir / "b.block");
    bArgs.push_back("--handover-rejoin");
    prisonmp::test::ChildProcess b = StartLongConnector(server.dir, "b", bArgs, bOut);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 20000);
    std::filesystem::path cOut;
    std::vector<std::string> cArgs = SimulatorArgs(70, "c", "3", worldDir / "c.block");
    cArgs.push_back("--handover-rejoin");
    prisonmp::test::ChildProcess c = StartLongConnector(server.dir, "c", cArgs, cOut);
    ExpectServerLog(server, "event=session-ready session=3 actor=3", 20000);

    SendConsoleLine(server, "checkpoint");
    ExpectServerLog(server, "event=checkpoint-saved transfer=4", 20000);
    ExpectProcessExit(a, "a", aOut, 40000);
    ExpectServerLog(server, "event=handover-begin players=2 world=checkpoint sha256=" + played.sha256, 15000);
    ExpectServerLog(server, "event=snapshot-complete transfer=5 actor=1", 30000);
    ExpectServerLog(server, "event=snapshot-complete transfer=6 actor=2", 30000);
    ExpectServerLog(server, "event=session-ready session=5", 20000);
    ExpectProcessExit(b, "b", bOut, 60000);
    ExpectProcessExit(c, "c", cOut, 60000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=checkpoint-saved transfer=4",
                     "event=session-ended session=1 actor=1 reason=0",
                     "event=session-ended session=2 actor=2 reason=17",
                     "event=session-ended session=3 actor=3 reason=17",
                     "event=handover-begin players=2 world=checkpoint",
                     "event=session-assigned session=4 actor=1",
                     "event=snapshot-begin transfer=5 joiner-session=4 actor=1 source=world",
                     "event=snapshot-served-count transfer=5",
                     "event=simulator-elected session=4 actor=1",
                     "event=snapshot-begin transfer=6 joiner-session=5 actor=2",
                     "event=snapshot-pause-sent transfer=6 actor=1",
                     "event=snapshot-complete transfer=6 actor=2"},
                    "server");
    RequireContains(log, "sha256=" + played.sha256, "server");
    RequireSequence(log, {"event=handover-begin players=2", "event=session-assigned session=5 actor=2"}, "server");
    Check(prisonmp::test::CountOccurrences(log, "event=handover-rejoined") >= 2); // a third when the new simulator leaves first
    RequireAbsent(log, "event=reject", "server");
    RequireAbsent(log, "event=snapshot-abort", "server");
    RequireAbsent(log, "event=world-cleared", "server");
    for (const auto& [tag, out] : {std::pair<std::string, std::filesystem::path>{"b", bOut}, {"c", cOut}}) {
        const std::string text = prisonmp::test::ReadTextFile(out);
        RequireSequence(text, {"event=handover-rejoin", "event=session-accepted", "event=snapshot-resume"}, tag);
        RequireAbsent(text, "error=", tag);
    }
}

// Scenario: a paused room stays paused. A player joins it, the server takes a
// checkpoint, the simulator leaves and the world is handed over, a 0.2.0 game
// is turned away with the reason, and the server restarts: the speed is 0 for
// every game throughout, until the console resumes it.
void ScenarioPausedRoom() {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir("paused-source");
    const std::filesystem::path worldPath = worldDir / "paused.prison";
    {
        std::ofstream out(worldPath, std::ios::binary | std::ios::trunc);
        out << ServedWorldText(3000);
        Check(out.good());
    }
    WriteSimulatorBlock(worldDir / "a.block", 4500);
    WriteSimulatorBlock(worldDir / "b.block", 4600);
    WriteSimulatorBlock(worldDir / "c.block", 4700);
    const std::string config = "sync_check_seconds=0\nworld=" + worldPath.string() +
                               "\ncheckpoint_seconds=0\ncheckpoint_path=" + (worldDir / "paused.checkpoint").string() + "\n";
    // Paused before anyone played: no checkpoint yet, and still paused after a
    // restart. Then back to normal for the players.
    ServerGuard first;
    StartRunningServer(first, "paused-before-play", 8, {}, config);
    SendConsoleLine(first, "speed 0");
    ExpectServerLog(first, "event=server-speed speed=0 by=console", 5000);
    SendConsoleLine(first, "quit");
    ExpectServerLog(first, "event=server-stopped", 10000);
    StopServer(first);

    ServerGuard server;
    StartRunningServer(server, "paused-room", 8, {}, config);
    ExpectServerLog(server, "event=world source=file", 5000);
    SendConsoleLine(server, "status");
    ExpectServerLog(server, "speed=0 paused since 20", 5000);
    SendConsoleLine(server, "speed 1");
    ExpectServerLog(server, "event=server-speed speed=1 by=console", 5000);

    std::filesystem::path aOut;
    prisonmp::test::ChildProcess a =
        StartLongConnector(server.dir, "a", SimulatorArgs(35, "a", "1", worldDir / "a.block"), aOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);
    std::filesystem::path bOut;
    std::vector<std::string> bArgs = SimulatorArgs(80, "b", "2", worldDir / "b.block");
    bArgs.push_back("--handover-rejoin");
    prisonmp::test::ChildProcess b = StartLongConnector(server.dir, "b", bArgs, bOut);
    ExpectServerLog(server, "event=session-ready session=2 actor=2", 20000);

    SendConsoleLine(server, "speed 0");
    ExpectServerLog(server, "event=server-speed speed=0 by=console", 5000);
    SendConsoleLine(server, "status");
    ExpectServerLog(server, "speed=0 paused since 20", 5000);

    std::filesystem::path cOut;
    std::vector<std::string> cArgs = SimulatorArgs(80, "c", "3", worldDir / "c.block");
    cArgs.push_back("--handover-rejoin");
    prisonmp::test::ChildProcess c = StartLongConnector(server.dir, "c", cArgs, cOut);
    ExpectServerLog(server, "event=session-ready session=3 actor=3", 20000);
    std::filesystem::path olderOut;
    std::vector<std::string> olderArgs = SimJoinerArgs(10, "older", "4");
    olderArgs.insert(olderArgs.end(), {"--features", "0", "--expect-reject"});
    prisonmp::test::ChildProcess older = StartLongConnector(server.dir, "older", olderArgs, olderOut);
    ExpectProcessExit(older, "older", olderOut, 20000);
    RequireContains(prisonmp::test::ReadTextFile(olderOut), "reason=1", "older");
    SendConsoleLine(server, "checkpoint");
    ExpectServerLog(server, "event=checkpoint-saved transfer=", 20000);
    ExpectProcessExit(a, "a", aOut, 50000);
    ExpectServerLog(server, "event=handover-begin players=2 world=checkpoint", 15000);
    ExpectServerLog(server, "event=session-ready session=5", 40000);
    SendConsoleLine(server, "quit");
    ExpectServerLog(server, "event=server-stopped", 30000);
    uint32_t exitCode = 0;
    Check(b.WaitExit(20000, exitCode) && c.WaitExit(20000, exitCode));
    StopServer(server);

    const std::string& log = server.output;
    Check(prisonmp::test::CountOccurrences(log, "speed=0 paused since 20") == 2); // once from the start, once live
    RequireContains(log, "event=older-game-refused transport=", "server");
    RequireContains(log, "The game on this server is paused, which your PrisonMP cannot follow.", "server");
    RequireContains(log, "text=The game is paused. An admin can resume it.", "server");
    const size_t pausedAt = log.find("event=server-speed speed=0 by=console");
    RequireAbsent(log.substr(pausedAt), "prev-speed=1", "server");
    RequireSequence(log, {"event=handover-begin players=2", "event=server-speed-sent transport=", "event=console-quit"},
                    "server");
    RequireAbsent(log.substr(log.find("event=handover-begin")), " speed=1", "server");
    for (const auto& [tag, out] : {std::pair<std::string, std::filesystem::path>{"b", bOut}, {"c", cOut}}) {
        const std::string text = prisonmp::test::ReadTextFile(out);
        RequireSequence(text, {"event=speed-status speed=0", "event=handover-rejoin", "event=snapshot-resume",
                               "event=speed-status speed=0"},
                        tag);
        RequireAbsent(text, "error=", tag);
    }

    ServerGuard reboot;
    StartRunningServer(reboot, "paused-reboot", 8, {}, config);
    RequireContains(prisonmp::test::ReadTextFile(reboot.logPath), " speed=0 ", "reboot");
    SendConsoleLine(reboot, "status");
    ExpectServerLog(reboot, "speed=0 paused since 20", 5000);
    SendConsoleLine(reboot, "speed 2");
    ExpectServerLog(reboot, "event=server-speed speed=2 by=console", 5000);
    SendConsoleLine(reboot, "quit");
    ExpectServerLog(reboot, "event=server-stopped", 10000);
    StopServer(reboot);
    RequireContains(reboot.output, "Game resumed at 2x.", "reboot");
}

// Waits until the server log holds at least count lines with needle.
void ExpectServerLogCount(const ServerGuard& server, const std::string& needle, size_t count,
                          uint32_t timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    size_t seen = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        seen = prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(server.logPath), needle);
        if (seen >= count) {
            return;
        }
        ::Sleep(50);
    }
    Fail("server log has '" + needle + "' " + std::to_string(seen) + " times, expected " +
         std::to_string(count) + "; log tail:\n" + Tail(prisonmp::test::ReadTextFile(server.logPath)));
}

std::filesystem::path WriteServedWorld(const std::string& name) {
    const std::filesystem::path worldDir = prisonmp::test::MakeTestDir(name);
    std::ofstream out(worldDir / "world.prison", std::ios::binary | std::ios::trunc);
    out << ServedWorldText(3000);
    Check(out.good());
    return worldDir;
}

// Scenario: a full room loses its simulator. Eight players share a server
// world, the simulator is removed, and the seven others join again in
// place: the first back is elected and the other six wait in the snapshot
// queue for its world. They already hold their sessions, so waiting never
// counts against the free slots, and nobody is refused.
void ScenarioFullRoomHandover() {
    const std::filesystem::path worldDir = WriteServedWorld("full-room-source");
    ServerGuard server;
    StartRunningServer(server, "full-room", 8, {},
                       "sync_check_seconds=0\nworld=" + (worldDir / "world.prison").string() +
                           "\ncheckpoint_seconds=0\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::vector<prisonmp::test::ChildProcess> players;
    std::vector<std::filesystem::path> outs(8);
    for (int player = 1; player <= 8; ++player) {
        const std::string tag = "p" + std::to_string(player);
        const std::filesystem::path block = worldDir / (tag + ".block");
        WriteSimulatorBlock(block, 4000 + static_cast<uint32_t>(player) * 100);
        std::vector<std::string> args = SimulatorArgs(180, tag, std::to_string(player), block);
        if (player != 1) {
            args.push_back("--handover-rejoin");
        }
        players.push_back(StartLongConnector(server.dir, tag, args, outs[static_cast<size_t>(player) - 1]));
        ExpectServerLog(server,
                        "event=session-ready session=" + std::to_string(player) + " actor=" + std::to_string(player),
                        30000);
    }
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 5000);

    SendConsoleLine(server, "kick 1 making room");
    ExpectServerLog(server, "event=handover-begin players=7", 15000);
    ExpectProcessExit(players[0], "p1", outs[0], 20000, 1);
    // Seven new sessions, 9 to 15: one elected, six through the queue.
    ExpectServerLog(server, "event=simulator-elected session=9 actor=1", 30000);
    for (int session = 10; session <= 15; ++session) {
        ExpectServerLog(server, "event=session-ready session=" + std::to_string(session) + " actor=", 60000);
    }

    SendConsoleLine(server, "quit");
    for (size_t player = 1; player < players.size(); ++player) {
        ExpectProcessExit(players[player], "p" + std::to_string(player + 1), outs[player], 30000);
    }
    StopServer(server);

    const std::string& log = server.output;
    RequireAbsent(log, "message=snapshot queue full", "server");
    RequireAbsent(log, "reason=9 message=", "server");
    Check(prisonmp::test::CountOccurrences(log, "event=reject ") == 1); // the kick
    RequireAbsent(log, "event=snapshot-abort", "server");
    RequireAbsent(log, "event=join-failed", "server");
    Check(prisonmp::test::CountOccurrences(log, "event=handover-rejoined") == 7);
    for (size_t player = 1; player < players.size(); ++player) {
        const std::string text = prisonmp::test::ReadTextFile(outs[player]);
        RequireSequence(text, {"event=handover-rejoin", "event=session-accepted", "event=snapshot-resume"},
                        "p" + std::to_string(player + 1));
        RequireAbsent(text, "error=", "p" + std::to_string(player + 1));
    }
}

// Scenario: the first player back fails its load. It holds actor 1 of a
// world with no simulator while a second player waits for it. The room is
// handed over again each time so the second player can take actor 1; the
// failing game is refused after three failed loads, whichever actor it held.
void ScenarioSimulatorCandidateLoadFails() {
    const std::filesystem::path worldDir = WriteServedWorld("candidate-fails-source");
    WriteSimulatorBlock(worldDir / "first.block", 4500);
    WriteSimulatorBlock(worldDir / "second.block", 4600);
    ServerGuard server;
    StartRunningServer(server, "candidate-fails", 8, {},
                       "sync_check_seconds=0\nworld=" + (worldDir / "world.prison").string() +
                           "\ncheckpoint_seconds=0\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path firstOut;
    std::vector<std::string> firstArgs = SimulatorArgs(120, "first", "1", worldDir / "first.block");
    firstArgs.insert(firstArgs.end(),
                     {"--handover-rejoin", "--snapshot-corrupt-digest", "--snapshot-hold-loaded", "3000"});
    prisonmp::test::ChildProcess first = StartLongConnector(server.dir, "first", firstArgs, firstOut);
    ExpectServerLog(server, "event=snapshot-begin transfer=1 joiner-session=1 actor=1 source=world", 15000);

    std::filesystem::path secondOut;
    std::vector<std::string> secondArgs = SimulatorArgs(120, "second", "2", worldDir / "second.block");
    secondArgs.push_back("--handover-rejoin");
    prisonmp::test::ChildProcess second = StartLongConnector(server.dir, "second", secondArgs, secondOut);
    ExpectServerLog(server, "event=snapshot-queued transport=", 15000);

    ExpectServerLog(server, "event=join-failed session=1 actor=1 reason=12 attempt=1 candidate=1", 20000);
    ExpectOutput(secondOut, " actor=1 role=1", 60000, "second");
    ExpectProcessExit(first, "first", firstOut, 60000, 1);
    ExpectServerLog(server, "message=world load failed", 5000);

    SendConsoleLine(server, "quit");
    ExpectProcessExit(second, "second", secondOut, 30000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=snapshot-queued transport=",
                     "event=snapshot-load-mismatch transfer=1",
                     "event=snapshot-abort transfer=1 reason=12",
                     "event=join-failed session=1 actor=1 reason=12 attempt=1 candidate=1",
                     "event=session-ended session=1 actor=1 reason=17",
                     "event=handover-begin players=2"},
                    "server");
    Check(prisonmp::test::CountOccurrences(log, "event=join-failed ") == 3);
    Check(prisonmp::test::CountOccurrences(log, "event=reject ") == 1);
    RequireContains(log, "attempt=3", "server");
    RequireContains(log, "reason=15 message=world load failed", "server");
    Check(prisonmp::test::CountOccurrences(log, "event=simulator-elected ") == 1);
    const std::string firstLog = prisonmp::test::ReadTextFile(firstOut);
    RequireContains(firstLog, "event=server-reject", "first");
    RequireAbsent(firstLog, "event=role-changed", "first");
    RequireAbsent(prisonmp::test::ReadTextFile(secondOut), "error=", "second");
}

// Scenario: the first player back never asks for the world. Its session
// holds actor 1 with no transfer while a second player waits behind it.
// After kSimulatorCandidateIdleMs the room is handed over again and the
// second player takes actor 1 and is elected.
void ScenarioSimulatorCandidateStalls() {
    const std::filesystem::path worldDir = WriteServedWorld("candidate-stalls-source");
    WriteSimulatorBlock(worldDir / "second.block", 4600);
    ServerGuard server;
    StartRunningServer(server, "candidate-stalls", 8, {},
                       "sync_check_seconds=0\nworld=" + (worldDir / "world.prison").string() +
                           "\ncheckpoint_seconds=0\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path firstOut;
    std::vector<std::string> firstArgs = BaseConnectorArgs(90);
    firstArgs.insert(firstArgs.end(), {"--name", "first", "--standalone-connect", "--expect-actor", "1"});
    prisonmp::test::ChildProcess first = StartLongConnector(server.dir, "first", firstArgs, firstOut);
    ExpectServerLog(server, "event=session-assigned session=1 actor=1", 15000);

    std::filesystem::path secondOut;
    std::vector<std::string> secondArgs = SimulatorArgs(90, "second", "2", worldDir / "second.block");
    secondArgs.push_back("--handover-rejoin");
    prisonmp::test::ChildProcess second = StartLongConnector(server.dir, "second", secondArgs, secondOut);
    ExpectServerLog(server, "event=snapshot-queued transport=", 15000);

    ExpectServerLog(server, "event=simulator-candidate-timeout session=1 actor=1", 30000);
    ExpectServerLog(server, "event=simulator-elected session=3 actor=1", 30000);
    ExpectProcessExit(first, "first", firstOut, 20000);
    SendConsoleLine(server, "quit");
    ExpectProcessExit(second, "second", secondOut, 30000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=session-assigned session=1 actor=1",
                     "event=session-assigned session=2 actor=2",
                     "event=snapshot-queued transport=",
                     "event=simulator-candidate-timeout session=1 actor=1",
                     "event=join-failed session=1 actor=1 reason=5 attempt=1 candidate=1",
                     "event=session-ended session=1 actor=1 reason=17",
                     "event=session-ended session=2 actor=2 reason=17",
                     "event=handover-begin players=2",
                     "event=session-assigned session=3 actor=1",
                     "event=snapshot-begin transfer=1 joiner-session=3 actor=1 source=world",
                     "event=simulator-elected session=3 actor=1"},
                    "server");
    RequireAbsent(log, "event=reject", "server");
    RequireContains(prisonmp::test::ReadTextFile(firstOut), "event=join-again-declined session=1 actor=1", "first");
    RequireAbsent(prisonmp::test::ReadTextFile(secondOut), "error=", "second");
}

// Scenario: a joiner's load fails once (the host never pauses for the first
// transfer). The server ends that session with SimulatorChanged, the game
// joins again on the same transport, gets its actor back at once and loads.
void ScenarioFailedLoadJoinsAgain() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-join-again", 8);

    std::filesystem::path hostOut;
    std::vector<std::string> hostArgs = SimHostArgs(50, "host-sim");
    hostArgs.insert(hostArgs.end(), {"--snapshot-never-pause"});
    prisonmp::test::ChildProcess host = StartLongConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    std::vector<std::string> joinerArgs = SimJoinerArgs(40, "joiner-one", "2");
    joinerArgs.push_back("--handover-rejoin");
    prisonmp::test::ChildProcess joiner = StartLongConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-abort transfer=1 reason=5", 25000);
    ExpectServerLog(server, "event=session-ready session=3 actor=2", 25000);

    ExpectProcessExit(joiner, "joiner", joinerOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 80000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=snapshot-abort transfer=1 reason=5",
                     "event=join-failed session=2 actor=2 reason=5 attempt=1 candidate=0",
                     "event=session-ended session=2 actor=2 reason=17",
                     "event=session-assigned session=3 actor=2",
                     "event=snapshot-begin transfer=2 joiner-session=3 actor=2",
                     "event=handover-rejoined transport=",
                     "event=snapshot-complete transfer=2 actor=2"},
                    "server");
    RequireAbsent(log, "event=session-ready session=2", "the failed session must never be ready");
    RequireAbsent(log, "event=reject", "server");
    RequireAbsent(log, "event=handover-begin", "server");
    const std::string joinerLog = prisonmp::test::ReadTextFile(joinerOut);
    RequireSequence(joinerLog,
                    {"event=snapshot-abort reason=5", "event=handover-rejoin session=2 actor=2",
                     "event=session-accepted", "event=snapshot-resume"},
                    "joiner");
    RequireAbsent(joinerLog, "error=", "joiner");
}

// Scenario: a joiner whose load fails every time is refused after three
// attempts, so it cannot pause the room over and over. A player who joins
// after it loads normally.
void ScenarioFailedLoadIsRefusedAfterThreeAttempts() {
    ServerGuard server;
    StartRunningServer(server, "snapshot-three-attempts", 8);

    std::filesystem::path hostOut;
    prisonmp::test::ChildProcess host =
        StartLongConnector(server.dir, "host", SimHostArgs(25, "host-sim"), hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path badOut;
    std::vector<std::string> badArgs = SimJoinerArgs(40, "joiner-bad", "2");
    badArgs.insert(badArgs.end(), {"--snapshot-corrupt-digest", "--handover-rejoin"});
    prisonmp::test::ChildProcess bad = StartLongConnector(server.dir, "bad", badArgs, badOut);
    ExpectServerLog(server, "reason=15 message=world load failed", 30000);
    ExpectProcessExit(bad, "bad", badOut, 20000, 1);

    std::filesystem::path goodOut;
    prisonmp::test::ChildProcess good =
        StartLongConnector(server.dir, "good", SimJoinerArgs(10, "joiner-good", "3"), goodOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=4 actor=3", 25000);
    ExpectProcessExit(good, "good", goodOut, 60000);
    ExpectProcessExit(host, "host", hostOut, 80000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=join-failed session=2 actor=2 reason=12 attempt=1 candidate=0",
                     "event=join-failed session=3 actor=2 reason=12 attempt=2 candidate=0",
                     "event=join-failed session=4 actor=2 reason=12 attempt=3 candidate=0",
                     "reason=15 message=world load failed",
                     "event=session-ended session=4 actor=2 reason=12",
                     "event=snapshot-complete transfer=4 actor=3"},
                    "server");
    Check(prisonmp::test::CountOccurrences(log, "event=snapshot-abort transfer=") == 3);
    Check(prisonmp::test::CountOccurrences(log, "event=reject ") == 1);
    for (const char* session : {"2", "3", "4"}) {
        RequireAbsent(log, std::string("event=session-ready session=") + session + " ", "server");
    }
    const std::string badLog = prisonmp::test::ReadTextFile(badOut);
    Check(prisonmp::test::CountOccurrences(badLog, "event=handover-rejoin ") == 2);
    RequireContains(badLog, "event=server-reject", "bad joiner");
    RequireAbsent(badLog, "event=session-ready-sent", "bad joiner");
    Check(prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(hostOut), "event=snapshot-abort reason=12 prev-speed=1") == 3);
}

// Scenario: a game joins a restarted server from inside its old world. Its
// game sends events from that world before its AuthoriseConnection. The
// server drops them and the join goes on; it used to refuse the game for a
// stock event without a ready session.
void ScenarioEventsBeforeAuthorizationDropped() {
    const std::filesystem::path worldDir = WriteServedWorld("early-events-source");
    WriteSimulatorBlock(worldDir / "first.block", 4500);
    ServerGuard server;
    StartRunningServer(server, "early-events", 8, {},
                       "sync_check_seconds=0\nworld=" + (worldDir / "world.prison").string() +
                           "\ncheckpoint_seconds=0\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::filesystem::path firstOut;
    std::vector<std::string> firstArgs = SimulatorArgs(15, "first", "1", worldDir / "first.block");
    firstArgs.insert(firstArgs.end(), {"--pre-auth-events", "3"});
    prisonmp::test::ChildProcess first = StartLongConnector(server.dir, "first", firstArgs, firstOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);
    ExpectProcessExit(first, "first", firstOut, 40000);
    StopServer(server);

    const std::string& log = server.output;
    Check(prisonmp::test::CountOccurrences(log, "event=pre-join-event-dropped transport=") == 3);
    RequireOrder(log, "event=pre-join-event-dropped transport=", "event=snapshot-begin transfer=1", "server");
    RequireAbsent(log, "event=reject", "server");
    RequireAbsent(log, "event=stock-event transport=", "nothing from before the join is relayed");
}

// Scenario: rejoins the server itself asks for are free. The join budget is at
// its smallest (ten at once), six players at one address join, and the
// simulator is removed twice: 6 + 5 + 4 session requests, none refused.
void ScenarioHandoverRejoinsAreFree() {
    const std::filesystem::path worldDir = WriteServedWorld("free-rejoins-source");
    ServerGuard server;
    StartRunningServer(server, "free-rejoins", 8, {},
                       "sync_check_seconds=0\nworld=" + (worldDir / "world.prison").string() +
                           "\ncheckpoint_seconds=0\naddress_joins_per_minute=2\n");
    ExpectServerLog(server, "event=world source=file", 5000);

    std::vector<prisonmp::test::ChildProcess> players;
    std::vector<std::filesystem::path> outs(6);
    for (int player = 1; player <= 6; ++player) {
        const std::string tag = "p" + std::to_string(player);
        const std::filesystem::path block = worldDir / (tag + ".block");
        WriteSimulatorBlock(block, 4000 + static_cast<uint32_t>(player) * 100);
        std::vector<std::string> args = SimulatorArgs(120, tag, std::to_string(player), block);
        args.push_back("--handover-rejoin");
        players.push_back(StartLongConnector(server.dir, tag, args, outs[static_cast<size_t>(player) - 1]));
        ExpectServerLog(server, "event=session-ready session=" + std::to_string(player) + " actor=", 30000);
    }
    for (int left = 5; left >= 4; --left) {
        const size_t ready = prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(server.logPath),
                                                              "event=session-ready ");
        SendConsoleLine(server, "kick 1 making room");
        ExpectServerLog(server, "event=handover-begin players=" + std::to_string(left), 15000);
        ExpectServerLogCount(server, "event=session-ready ", ready + static_cast<size_t>(left), 60000);
    }
    SendConsoleLine(server, "quit");
    ::Sleep(3000);
    StopServer(server);
    Check(prisonmp::test::CountOccurrences(server.output, "event=session-assigned ") == 15);
    Check(prisonmp::test::CountOccurrences(server.output, "event=reject ") == 2); // the kicks
    RequireAbsent(server.output, "event=address-limited", "server");
}

// Scenario: a land purchase. A simulates for B, and A's game buys land: it
// loads the bigger prison and tells every other game so (RPC 10), which makes
// a stock game wait for the host's whole save. A PrisonMP server never passes
// that on. It ends B's session with SimulatorChanged on its open transport,
// B asks for a new session in place and loads A's world again, and A stays
// the simulator throughout.
void ScenarioLandPurchaseReloadsTheOthers() {
    const std::filesystem::path worldDir = WriteServedWorld("land-source");
    ServerGuard server;
    StartRunningServer(server, "land", 8, {},
                       "sync_check_seconds=0\nworld=" + (worldDir / "world.prison").string() +
                           "\ncheckpoint_seconds=0\n");
    ExpectServerLog(server, "event=world source=file", 5000);
    WriteSimulatorBlock(worldDir / "a.block", 4500);
    WriteSimulatorBlock(worldDir / "b.block", 4600);

    std::filesystem::path aOut;
    std::vector<std::string> aArgs = SimulatorArgs(45, "a", "1", worldDir / "a.block");
    aArgs.push_back("--land-purchase-on-ready");
    prisonmp::test::ChildProcess a = StartLongConnector(server.dir, "a", aArgs, aOut);
    ExpectServerLog(server, "event=simulator-elected session=1 actor=1", 30000);

    std::filesystem::path bOut;
    std::vector<std::string> bArgs = SimulatorArgs(30, "b", "2", worldDir / "b.block");
    bArgs.push_back("--handover-rejoin");
    prisonmp::test::ChildProcess b = StartLongConnector(server.dir, "b", bArgs, bOut);
    ExpectServerLog(server, "event=world-reload players=1 reason=land-purchased", 30000);
    ExpectServerLog(server, "event=handover-rejoined", 20000);
    ExpectServerLogCount(server, "event=session-ready ", 3, 30000);
    ExpectProcessExit(b, "b", bOut, 60000);
    ExpectProcessExit(a, "a", aOut, 60000);
    StopServer(server);

    const std::string& log = server.output;
    RequireSequence(log,
                    {"event=session-ready session=2 actor=2",
                     "event=session-ended session=2 actor=2 reason=17",
                     "event=world-reload players=1 reason=land-purchased",
                     "event=session-assigned session=3 actor=2",
                     "event=snapshot-begin transfer=",
                     "event=snapshot-pause-sent transfer=",
                     "event=session-ready session=3 actor=2"},
                    "server");
    Check(prisonmp::test::CountOccurrences(log, "event=simulator-elected") == 1);
    RequireAbsent(log, "event=reject", "server");
    RequireAbsent(log, "event=snapshot-abort", "server");
    RequireAbsent(log, "event=world-cleared", "server");
    RequireAbsent(log, "event=handover-begin players=1", "server");
    const std::string aText = prisonmp::test::ReadTextFile(aOut);
    RequireContains(aText, "event=land-purchased-sent actor=1", "a");
    RequireAbsent(aText, "error=", "a");
    const std::string bText = prisonmp::test::ReadTextFile(bOut);
    RequireSequence(bText, {"event=handover-rejoin", "event=session-accepted", "event=snapshot-resume"}, "b");
    RequireAbsent(bText, "event=land-purchased-received", "b");
    RequireAbsent(bText, "error=", "b");
}

struct NamedScenario {
    const char* name;
    void (*run)();
};

const NamedScenario kSnapshotScenarios[] = {
    {"first-player-lost", ScenarioFirstPlayerLost},
    {"final-checkpoint", ScenarioFinalCheckpoint},
    {"simulator-handover", ScenarioSimulatorHandover},
    {"checkpoint-refused", ScenarioCheckpointRefused},
    {"checkpoint", ScenarioCheckpoint},
    {"served-world-join", ScenarioServedWorldJoin},
    {"host-refused-before-secrets", ScenarioHostRefusedBeforeSecrets},
    {"open-public-server", ScenarioOpenPublicServer},
    {"no-accidental-open-server", ScenarioNoAccidentalOpenServer},
    {"slow-game-keeps-its-connection", ScenarioSlowGameKeepsItsConnection},
    {"late-join-after-a-deadline-drop", ScenarioLateJoinAfterADeadlineDrop},
    {"simulator-election", ScenarioSimulatorElection},
    {"coordinated-snapshot-transfer", ScenarioCoordinatedSnapshotTransfer},
    {"no-gameplay-while-loading", ScenarioNoGameplayWhileLoading},
    {"hash-mismatch-aborts", ScenarioHashMismatchAborts},
    {"pause-timeout-aborts", ScenarioPauseTimeoutAborts},
    {"chunk-stall-aborts", ScenarioChunkStallAborts},
    {"abrupt-disconnect-aborts", ScenarioAbruptDisconnectAborts},
    {"stale-control-rejection", ScenarioStaleControlRejection},
    {"client-abort-aborts-transfer", ScenarioClientAbortAbortsTransfer},
    {"self-targeted-stock-event-routing", ScenarioSelfTargetedStockEventRouting},
    {"stock-save-control-and-ack-routing", ScenarioStockSaveControlAndAckRouting},
    {"stock-save-ack-rejections", ScenarioStockSaveAckRejections},
    {"interrupted-joiner-retries", ScenarioInterruptedJoinerRetries},
    {"reclaimed-joiner-gets-fresh-snapshot", ScenarioReclaimedJoinerGetsFreshSnapshot},
    {"late-ready-joiner-events-dropped", ScenarioLateReadyJoinerEventsDropped},
    {"pre-save-events-not-replayed", ScenarioPreSaveEventsNotReplayed},
    {"targeted-events-not-held-for-joiner", ScenarioTargetedEventsNotHeldForJoiner},
    {"held-overflow-aborts-transfer", ScenarioHeldOverflowAbortsTransfer},
    {"events-before-late-ready-delivered", ScenarioEventsBeforeLateReadyDelivered},
    {"events-after-queued-ready-delivered", ScenarioEventsAfterQueuedReadyDelivered},
    {"sync-probes-flag-divergence", ScenarioSyncProbesFlagDivergence},
    {"game-speed-is-server-only", ScenarioGameSpeedIsServerOnly},
    {"admin-speed-command", ScenarioAdminSpeedCommand},
    {"help-command", ScenarioHelpCommand},
    {"speed-status", ScenarioSpeedStatus},
    {"paused-room", ScenarioPausedRoom},
    {"full-room-handover", ScenarioFullRoomHandover},
    {"simulator-candidate-load-fails", ScenarioSimulatorCandidateLoadFails},
    {"simulator-candidate-stalls", ScenarioSimulatorCandidateStalls},
    {"failed-load-joins-again", ScenarioFailedLoadJoinsAgain},
    {"failed-load-refused-after-three-attempts", ScenarioFailedLoadIsRefusedAfterThreeAttempts},
    {"events-before-authorization-dropped", ScenarioEventsBeforeAuthorizationDropped},
    {"handover-rejoins-are-free", ScenarioHandoverRejoinsAreFree},
    {"land-purchase-reloads-the-others", ScenarioLandPurchaseReloadsTheOthers},
    {"world-reset", ScenarioWorldReset},
    {"world-load", ScenarioWorldLoad},
    {"world-map", ScenarioWorldMap},
};

// Runs every shards-th scenario from shard on, each shard on its own port so
// CTest can run the shards side by side.
void RunSnapshotScenarios(size_t shard, size_t shards) {
    g_listenPort = static_cast<uint16_t>(shards == 1 ? 27151 : 27171 + shard);
    // PRISONMP_SCENARIO=NAME runs only that scenario (when iterating on one).
    char only[64] = {};
    const DWORD onlyLength = ::GetEnvironmentVariableA("PRISONMP_SCENARIO", only, sizeof(only));
    for (size_t i = shard; i < std::size(kSnapshotScenarios); i += shards) {
        if (onlyLength > 0 && onlyLength < sizeof(only) && kSnapshotScenarios[i].name != std::string(only)) {
            continue;
        }
        const auto started = std::chrono::steady_clock::now();
        kSnapshotScenarios[i].run();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        std::cout << "scenario " << kSnapshotScenarios[i].name << " ok ms=" << ms.count() << '\n';
    }
}

} // namespace

PRISONMP_TEST(snapshot_transport_suite) {
    RunSnapshotScenarios(0, 1);
}

PRISONMP_TEST(snapshot_transport_shard_1) {
    RunSnapshotScenarios(0, 4);
}

PRISONMP_TEST(snapshot_transport_shard_2) {
    RunSnapshotScenarios(1, 4);
}

PRISONMP_TEST(snapshot_transport_shard_3) {
    RunSnapshotScenarios(2, 4);
}

PRISONMP_TEST(snapshot_transport_shard_4) {
    RunSnapshotScenarios(3, 4);
}

// Scripting runs on its own so the platform suite stays quick to iterate.
PRISONMP_TEST(scripting_suite) {
    g_listenPort = 27155;
    ScenarioScriptingRoundTrip();
    std::cout << "scenario scripting-round-trip ok" << '\n';
}
