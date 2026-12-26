#include "integration_support.h"
#include "test_support.h"

#include "prisonmp/crypto.h"
#include "prisonmp/stock_rpc_policy.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// Soak suite. Simulated hosts and joiners run coordinated snapshots
// and steady sequence-numbered gameplay through prisonmp_netem, a seeded UDP
// relay that adds delay, jitter, loss and blackholes. Every client checks each
// sender's sequence for gaps and stale deliveries and fails on either. The
// malformed-input scenario sprays mutated wire messages before and after
// session setup while a bystander session keeps its gameplay intact.

namespace {

constexpr const char* kListenHost = "127.0.0.1";
constexpr uint16_t kServerPort = 27151;
constexpr uint16_t kRelayPort = 27152;

[[noreturn]] void Fail(const std::string& message) {
    throw std::runtime_error(message);
}

std::string Tail(const std::string& text, size_t maxChars = 1500) {
    return text.size() <= maxChars ? text : text.substr(text.size() - maxChars);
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

std::string EmptyResourceSetHashHex() {
    return prisonmp::Sha256Hex(nullptr, 0);
}

struct ServerGuard {
    prisonmp::test::ChildProcess process;
    std::filesystem::path dir;
    std::filesystem::path logPath;
    std::filesystem::path outPath;
    std::string output;
};

void StartRunningServer(ServerGuard& server, const std::string& name, const std::string& extraConfig = "") {
    server.dir = prisonmp::test::MakeTestDir(name);
    const auto configPath = server.dir / "server.conf";
    server.logPath = server.dir / "server.log";
    server.outPath = server.dir / "server-stdout.log";
    {
        std::ofstream out(configPath, std::ios::trunc);
        out << "config_version=1\nserver_name=PrisonMP-Soak\nlisten_host=" << kListenHost
            << "\nlisten_port=" << kServerPort << "\nmax_players=8\nmode=standalone\nlog_path="
            << server.logPath.string() << "\nresources=\n" << extraConfig;
        Check(out.good());
    }
    std::string error;
    Check(server.process.Start(prisonmp::test::ServerExecutable(),
                               {"--config", configPath.string()}, server.outPath, true, error));
    if (!prisonmp::test::WaitForFileContent(server.logPath, "event=server-listen", 8000)) {
        Fail("server did not start listening:\n" +
             Tail(prisonmp::test::ReadTextFile(server.outPath)));
    }
}

void StopServer(ServerGuard& server) {
    uint32_t exitCode = 0;
    if (server.process.WaitExit(1500, exitCode)) {
        Fail("server exited early with code " + std::to_string(exitCode) + ":\n" +
             Tail(prisonmp::test::ReadTextFile(server.outPath)));
    }
    server.process.Terminate(); // exact child handle; test teardown only
    server.output = prisonmp::test::ReadTextFile(server.logPath);
}

struct RelayGuard {
    prisonmp::test::ChildProcess process;
    std::filesystem::path logPath;
};

void StartRelay(RelayGuard& relay, const std::filesystem::path& dir,
                const std::vector<std::string>& impairment) {
    relay.logPath = dir / "netem.log";
    std::vector<std::string> args = {"--listen-port", std::to_string(kRelayPort),
                                     "--upstream-port", std::to_string(kServerPort),
                                     "--log-path", relay.logPath.string()};
    args.insert(args.end(), impairment.begin(), impairment.end());
    std::string error;
    Check(relay.process.Start(prisonmp::test::NetemExecutable(), args, dir / "netem-stdout.log",
                              false, error));
    if (!prisonmp::test::WaitForFileContent(relay.logPath, "event=netem-start", 8000)) {
        Fail("relay did not start:\n" + Tail(prisonmp::test::ReadTextFile(dir / "netem-stdout.log")));
    }
}

// Value of key=N in the last line of the relay log that has it.
uint64_t LastRelayCounter(const RelayGuard& relay, const std::string& key) {
    const std::string log = prisonmp::test::ReadTextFile(relay.logPath);
    const size_t at = log.rfind(key + "=");
    return at == std::string::npos ? 0 : std::strtoull(log.c_str() + at + key.size() + 1, nullptr, 10);
}

std::vector<std::string> ConnectorArgs(uint16_t port, uint32_t seconds, const std::string& name) {
    return {"--host", kListenHost, "--port", std::to_string(port), "--seconds",
            std::to_string(seconds), "--name", name};
}

std::vector<std::string> SimHost(uint16_t port, uint32_t seconds) {
    auto args = ConnectorArgs(port, seconds, "soak-host");
    args.insert(args.end(), {"--standalone-host", "--expect-actor", "1", "--resource-set-hash",
                             EmptyResourceSetHashHex(), "--snapshot-sim-host"});
    return args;
}

std::vector<std::string> SimJoiner(uint16_t port, uint32_t seconds, const std::string& name) {
    auto args = ConnectorArgs(port, seconds, name);
    args.insert(args.end(), {"--standalone-connect", "--stock-auth-target", "1",
                             "--snapshot-sim-joiner"});
    return args;
}

void AddSoak(std::vector<std::string>& args, uint32_t events, uint32_t intervalMs) {
    args.insert(args.end(), {"--soak-events", std::to_string(events), "--soak-interval-ms",
                             std::to_string(intervalMs)});
}

prisonmp::test::ChildProcess StartConnector(const std::filesystem::path& dir, const std::string& tag,
                                            const std::vector<std::string>& args,
                                            std::filesystem::path& outPath) {
    outPath = dir / (tag + ".log");
    prisonmp::test::ChildProcess process;
    std::string error;
    Check(process.Start(prisonmp::test::ConnectorExecutable(), args, outPath, false, error));
    return process;
}

std::string ExpectExit(prisonmp::test::ChildProcess& process, const std::string& tag,
                       const std::filesystem::path& outPath, uint32_t timeoutMs,
                       uint32_t expectedExitCode = 0) {
    uint32_t exitCode = 0;
    if (!process.WaitExit(timeoutMs, exitCode)) {
        Fail("process " + tag + " did not exit within " + std::to_string(timeoutMs) + " ms");
    }
    const std::string output = prisonmp::test::ReadTextFile(outPath);
    if (exitCode != expectedExitCode) {
        Fail("process " + tag + " exited with code " + std::to_string(exitCode) + ":\n" +
             Tail(output));
    }
    return output;
}

void ExpectServerLog(const ServerGuard& server, const std::string& needle, uint32_t timeoutMs) {
    if (!prisonmp::test::WaitForFileContent(server.logPath, needle, timeoutMs)) {
        Fail("server log lacks '" + needle + "':\n" +
             Tail(prisonmp::test::ReadTextFile(server.logPath)));
    }
}

// Host and joiner both soak through the relay. The joiner's snapshot must
// complete, each side must see the other's sequence with no gap or stale
// delivery up to the last event, and the relay must really have dropped.
void RunImpairedSoak(const std::string& name, const std::vector<std::string>& impairment,
                     uint32_t events, uint32_t intervalMs, uint32_t hostSeconds,
                     uint32_t joinerSeconds, bool expectDrops) {
    ServerGuard server;
    StartRunningServer(server, name);
    RelayGuard relay;
    StartRelay(relay, server.dir, impairment);

    std::filesystem::path hostOut;
    auto hostArgs = SimHost(kRelayPort, hostSeconds);
    AddSoak(hostArgs, events, intervalMs);
    auto host = StartConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 30000);

    std::filesystem::path joinerOut;
    auto joinerArgs = SimJoiner(kRelayPort, joinerSeconds, "soak-joiner");
    joinerArgs.insert(joinerArgs.end(), {"--expect-actor", "2"});
    AddSoak(joinerArgs, events, intervalMs);
    auto joiner = StartConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 90000);

    const std::string last = "last=" + std::to_string(events - 1);
    const std::string joinerLog = ExpectExit(joiner, "joiner", joinerOut, (joinerSeconds + 30) * 1000);
    const std::string hostLog = ExpectExit(host, "host", hostOut, (hostSeconds + 30) * 1000);
    RequireContains(joinerLog, "event=soak-summary source=1 ", "joiner");
    RequireContains(joinerLog, last, "joiner");
    RequireContains(joinerLog, "gaps=0 stale=0", "joiner");
    RequireContains(hostLog, "event=soak-summary source=2 first=0 " + last + " received=" +
                                 std::to_string(events) + " gaps=0 stale=0",
                    "host");
    RequireAbsent(joinerLog + hostLog, "error=soak-failed", "clients");
    if (expectDrops && (LastRelayCounter(relay, "up-drop") == 0 ||
                        LastRelayCounter(relay, "down-drop") == 0)) {
        Fail("relay dropped nothing:\n" + Tail(prisonmp::test::ReadTextFile(relay.logPath)));
    }
    relay.process.Terminate();
    StopServer(server);
    RequireAbsent(server.output, "event=snapshot-abort", "server");
}

// 80 +/- 20 ms each way and 2% loss in both directions.
void ScenarioModerateLinkSoak() {
    RunImpairedSoak("soak-moderate",
                    {"--delay-ms", "80", "--jitter-ms", "20", "--loss-pct", "2", "--seed", "11"},
                    200, 50, 45, 32, true);
}

// 200 +/- 80 ms each way and 10% loss in both directions.
void ScenarioHarshLinkSoak() {
    RunImpairedSoak("soak-harsh",
                    {"--delay-ms", "200", "--jitter-ms", "80", "--loss-pct", "10", "--seed", "12"},
                    200, 50, 70, 50, true);
}

// A 4 s outage of the joiner's link during its soak: both sessions survive
// and the reliable channel fills the hole with no gap.
void ScenarioShortOutageSurvives() {
    RunImpairedSoak("soak-short-outage",
                    {"--delay-ms", "30", "--jitter-ms", "10", "--seed", "13", "--blackhole",
                     "2:9000:4000"},
                    300, 50, 50, 36, false);
}

// A 25 s outage of the joiner's link: the server drops the joiner, and the
// host's session and soak carry on untouched.
void ScenarioLongOutageDropsOnlyThatClient() {
    ServerGuard server;
    StartRunningServer(server, "soak-long-outage");
    RelayGuard relay;
    StartRelay(relay, server.dir, {"--delay-ms", "30", "--seed", "14", "--blackhole", "2:8000:25000"});

    std::filesystem::path hostOut;
    auto hostArgs = SimHost(kRelayPort, 50);
    AddSoak(hostArgs, 600, 50);
    auto host = StartConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 30000);

    std::filesystem::path joinerOut;
    auto joinerArgs = SimJoiner(kRelayPort, 40, "doomed-joiner");
    joinerArgs.insert(joinerArgs.end(), {"--expect-actor", "2"});
    auto joiner = StartConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 30000);
    ExpectServerLog(server, "event=session-ended session=2 actor=2", 40000);

    uint32_t joinerExit = 0;
    Check(joiner.WaitExit(60000, joinerExit));
    const std::string hostLog = ExpectExit(host, "host", hostOut, 80000);
    RequireContains(hostLog, "event=soak-sent count=600 of=600", "host");
    RequireAbsent(hostLog, "error=soak-failed", "host");
    // The host keeps its transport and session until its own graceful exit,
    // which may reach the server before teardown; only a drop counts.
    RequireAbsent(hostLog, "event=transport-disconnect", "host");
    RequireAbsent(hostLog, "event=server-reject", "host");
    RequireContains(hostLog, "event=verification-result accepted=1 session=1", "host");
    relay.process.Terminate();
    StopServer(server);
    const size_t hostEnded = server.output.find("event=session-ended session=1 ");
    const size_t joinerEnded = server.output.find("event=session-ended session=2 ");
    Check(joinerEnded != std::string::npos);
    Check(hostEnded == std::string::npos || hostEnded > joinerEnded);
}

uint32_t NumberAfter(const std::string& text, const std::string& key, const std::string& what) {
    const size_t at = text.find(key);
    if (at == std::string::npos) {
        Fail(what + " lacks '" + key + "':\n" + Tail(text));
    }
    return static_cast<uint32_t>(std::strtoul(text.c_str() + at + key.size(), nullptr, 10));
}

// Joiner A gameplay that reaches the server between the host's pause and its
// save cut can reach the host only after it serialized (the cut is still in
// flight), so it is not in the save. Joiner B must then get it through the
// hold queue: B's first event from A is exactly the one after the last the
// host had when it saved, with no gap and no duplicate.
void ScenarioNonHostEventsAcrossTheSaveCut() {
    ServerGuard server;
    StartRunningServer(server, "soak-nonhost-cut");
    RelayGuard relay;
    StartRelay(relay, server.dir, {"--delay-ms", "120", "--seed", "15"});

    std::filesystem::path hostOut;
    auto host = StartConnector(server.dir, "host", SimHost(kRelayPort, 50), hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 30000);

    std::filesystem::path aOut;
    auto aArgs = SimJoiner(kRelayPort, 40, "joiner-a");
    aArgs.insert(aArgs.end(), {"--expect-actor", "2"});
    AddSoak(aArgs, 800, 20);
    auto joinerA = StartConnector(server.dir, "joiner-a", aArgs, aOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 30000);
    ExpectServerLog(server, "actor=2 rpc=47 ", 15000);

    std::filesystem::path bOut;
    auto bArgs = SimJoiner(kRelayPort, 30, "joiner-b");
    bArgs.insert(bArgs.end(), {"--expect-actor", "3"});
    auto joinerB = StartConnector(server.dir, "joiner-b", bArgs, bOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=2 actor=3", 30000);

    const std::string bLog = ExpectExit(joinerB, "joiner-b", bOut, 60000);
    const std::string aLog = ExpectExit(joinerA, "joiner-a", aOut, 70000);
    const std::string hostLog = ExpectExit(host, "host", hostOut, 80000);
    RequireContains(aLog, "event=soak-sent count=800 of=800", "joiner-a");
    const uint32_t inSave =
        NumberAfter(hostLog, "event=save-cut-soak transfer=2 source=2 last=", "host");
    const std::string bSummaryKey = "event=soak-summary source=2 first=";
    const uint32_t bFirst = NumberAfter(bLog, bSummaryKey, "joiner-b");
    RequireContains(bLog, "last=799 ", "joiner-b");
    RequireAbsent(bLog, "error=soak-failed", "joiner-b");
    if (bFirst != inSave + 1) {
        Fail("joiner-b first event from A is " + std::to_string(bFirst) + ", host save had A up to " +
             std::to_string(inSave) + "\n" + Tail(bLog));
    }
    relay.process.Terminate();
    StopServer(server);
    RequireAbsent(server.output, "event=snapshot-abort", "server");
}

// Resource abuse next to a soaking bystander host and joiner. A Ready joiner
// floods stock events far above the rates of a large prison (host peak
// about 180 events/s, joiners about 45/s after ready) and must be rejected
// as RateLimited; a sessionless client may not broadcast custom events in
// standalone mode. The bystanders lose nothing and nobody else is rejected.
void ScenarioAbuseLeavesBystandersIntact() {
    ServerGuard server;
    StartRunningServer(server, "soak-abuse");

    std::filesystem::path hostOut;
    auto hostArgs = SimHost(kServerPort, 60);
    AddSoak(hostArgs, 800, 50);
    auto host = StartConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    auto joinerArgs = SimJoiner(kServerPort, 50, "bystander");
    joinerArgs.insert(joinerArgs.end(), {"--expect-actor", "2"});
    AddSoak(joinerArgs, 800, 50);
    auto joiner = StartConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 30000);

    std::filesystem::path countOut;
    auto countArgs = SimJoiner(kServerPort, 15, "flood-count");
    countArgs.insert(countArgs.end(), {"--flood-stock", "5000"});
    auto countFlood = StartConnector(server.dir, "flood-count", countArgs, countOut);
    RequireContains(ExpectExit(countFlood, "flood-count", countOut, 40000), "event=flood-result sent=5000 rejected=1 reason=7",
                    "count flood");

    std::filesystem::path bytesOut;
    auto bytesArgs = SimJoiner(kServerPort, 15, "flood-bytes");
    bytesArgs.insert(bytesArgs.end(), {"--flood-stock", "200", "--flood-payload-bytes", "60000"});
    auto bytesFlood = StartConnector(server.dir, "flood-bytes", bytesArgs, bytesOut);
    RequireContains(ExpectExit(bytesFlood, "flood-bytes", bytesOut, 40000), "event=flood-result sent=200 rejected=1 reason=7",
                    "byte flood");

    std::filesystem::path customOut;
    auto customArgs = ConnectorArgs(kServerPort, 5, "sessionless-custom");
    customArgs.push_back("--expect-reject");
    auto custom = StartConnector(server.dir, "sessionless-custom", customArgs, customOut);
    RequireContains(ExpectExit(custom, "sessionless-custom", customOut, 20000),
                    "message=custom event requires a ready session", "sessionless custom event");

    const std::string joinerLog = ExpectExit(joiner, "joiner", joinerOut, 80000);
    const std::string hostLog = ExpectExit(host, "host", hostOut, 90000);
    RequireContains(hostLog, "event=soak-summary source=2 first=0 last=799 received=800 gaps=0 stale=0",
                    "host");
    RequireContains(joinerLog, "last=799 ", "joiner");
    RequireAbsent(joinerLog + hostLog, "error=soak-failed", "bystanders");
    RequireAbsent(joinerLog + hostLog, "event=server-reject", "bystanders");
    RequireAbsent(joinerLog + hostLog, "custom-event-received", "bystanders");
    StopServer(server);
    RequireContains(server.output, "reason=7 message=stock event rate limit", "server");
}

// Stock RPC policy next to a soaking bystander host and joiner. Unregistered
// RPC ids are always rejected. In observe mode an oversized payload for a
// fixed-size RPC and a world update from a joiner are logged once per client
// and kind but still forwarded. In enforce mode (the default) the oversized
// one is rejected as TooLarge, the world update is dropped and its sender
// stays, and the simulator's side of a join is rejected as PermissionDenied.
// Bystanders lose nothing.
void RunStockRpcPolicy(const std::string& mode) {
    ServerGuard server;
    StartRunningServer(server, "soak-rpc-policy-" + mode,
                       "stock_rpc_policy=" + mode + "\n");
    std::filesystem::path hostOut;
    auto hostArgs = SimHost(kServerPort, 60);
    AddSoak(hostArgs, 600, 50);
    auto host = StartConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    auto joinerArgs = SimJoiner(kServerPort, 50, "bystander");
    joinerArgs.insert(joinerArgs.end(), {"--expect-actor", "2"});
    AddSoak(joinerArgs, 600, 50);
    auto joiner = StartConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 30000);

    const bool enforce = mode == "enforce";
    struct Attack {
        const char* tag;
        const char* rpc;
        const char* bytes;
        const char* reason;
    };
    std::vector<Attack> attacks = {
        {"unregistered", "12", "8", "3"},
        {"oversize", "36", "100", enforce ? "4" : "0"},
        {"wrong-role", "13", "8", "0"},
    };
    if (enforce) {
        attacks.push_back({"forbidden", "6", "0", "14"});
    }
    for (const Attack& attack : attacks) {
        std::filesystem::path attackOut;
        auto args = SimJoiner(kServerPort, 6, std::string("policy-") + attack.tag);
        args.insert(args.end(), {"--flood-stock", "3", "--flood-payload-bytes", attack.bytes, "--flood-rpc",
                                 attack.rpc, "--flood-expect-reason", attack.reason});
        auto attacker = StartConnector(server.dir, std::string("policy-") + attack.tag, args, attackOut);
        RequireContains(ExpectExit(attacker, attack.tag, attackOut, 40000), "event=flood-result sent=3 ",
                        attack.tag);
    }

    const std::string joinerLog = ExpectExit(joiner, "joiner", joinerOut, 80000);
    const std::string hostLog = ExpectExit(host, "host", hostOut, 90000);
    RequireContains(hostLog, "event=soak-summary source=2 first=0 last=599 received=600 gaps=0 stale=0", "host");
    RequireContains(joinerLog, "last=599 ", "joiner");
    RequireAbsent(joinerLog + hostLog, "error=soak-failed", "bystanders");
    RequireAbsent(joinerLog + hostLog, "event=server-reject", "bystanders");
    StopServer(server);
    const std::string& log = server.output;
    RequireContains(log, "reason=3 message=stock rpc not registered", "server");
    if (enforce) {
        RequireContains(log, "reason=4 message=stock rpc payload too large", "server");
        RequireContains(log, "reason=14 message=stock rpc not allowed for joiners", "server");
        Check(prisonmp::test::CountOccurrences(log, "role=client rpc=13 name=ObjectAdded size=8 limit=24 "
                                                    "verdict=unexpected-role action=dropped") == 3);
        RequireAbsent(joinerLog + hostLog, "event=gameplay-received rpc=13 ", "bystanders");
        RequireContains(log, "rpc=12 name=FirstQueued size=8 limit=0 verdict=unregistered action=disconnected", "server");
        RequireContains(log, "rpc=36 name=BeginResearch size=100 limit=8 verdict=oversize action=disconnected", "server");
        RequireContains(log, "rpc=6 name=KickPlayer size=0 limit=0 verdict=forbidden action=disconnected", "server");
        RequireContains(log, "text=The server closed the connection: your game sent a message only the game that runs "
                             "the prison may send (KickPlayer, 6).",
                        "server");
    } else {
        Check(prisonmp::test::CountOccurrences(log, "rpc=36 verdict=oversize size=100 mode=observe") == 1);
        Check(prisonmp::test::CountOccurrences(log, "rpc=13 verdict=unexpected-role size=8 mode=observe") == 1);
        RequireAbsent(log, "stock rpc payload too large", "server");
        RequireAbsent(log, "stock rpc not allowed for joiners", "server");
    }
    Check(prisonmp::test::CountOccurrences(log, "event=stock-rpc-policy transport=2 ") == 0);
    Check(prisonmp::test::CountOccurrences(log, "event=stock-rpc-policy transport=3 ") == 0);
    Check(prisonmp::test::CountOccurrences(log, "event=stock-rpc-refused transport=2 ") == 0);
    Check(prisonmp::test::CountOccurrences(log, "event=stock-rpc-refused transport=3 ") == 0);
}

// A second player uses every control the game has: each message he may send
// reaches the simulating game. A world update and a message for a player who
// is gone are dropped on the way, and he stays connected through all of it.
void ScenarioJoinerUsesEveryControl() {
    ServerGuard server;
    StartRunningServer(server, "soak-joiner-controls");
    std::filesystem::path hostOut;
    auto host = StartConnector(server.dir, "host", SimHost(kServerPort, 30), hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    // Not controls: the save acknowledgement, the join itself and the speed,
    // which the server keeps.
    const std::set<uint16_t> handledByServer = {2, 5, 96};
    std::string list = "13:8,94:0:7";
    std::vector<uint16_t> sent;
    for (uint16_t rpc = 1; rpc < 143; ++rpc) {
        const prisonmp::StockRpcLimits limits = prisonmp::StockRpcLimitsFor(rpc);
        if (prisonmp::CheckStockRpc(rpc, 0, false) != prisonmp::StockRpcVerdict::Allowed ||
            handledByServer.count(rpc) != 0) {
            continue;
        }
        list += "," + std::to_string(rpc) + ":" + std::to_string((std::min)(limits.maxPayloadBytes, 8u));
        sent.push_back(rpc);
    }
    Check(sent.size() == 110);
    std::filesystem::path joinerOut;
    auto joinerArgs = SimJoiner(kServerPort, 12, "second-player");
    joinerArgs.insert(joinerArgs.end(), {"--expect-actor", "2", "--stock-rpcs", list});
    auto joiner = StartConnector(server.dir, "joiner", joinerArgs, joinerOut);
    RequireContains(ExpectExit(joiner, "joiner", joinerOut, 40000), "event=stock-rpcs-result sent=112 rejected=0",
                    "joiner");
    const std::string hostLog = ExpectExit(host, "host", hostOut, 60000);
    StopServer(server);
    for (const uint16_t rpc : sent) {
        const std::string received = "event=gameplay-received rpc=" + std::to_string(rpc) + " ";
        if (prisonmp::test::CountOccurrences(hostLog, received) != 1) {
            Fail("the simulating game did not get rpc " + std::to_string(rpc) + " once:\n" + Tail(server.output));
        }
    }
    RequireAbsent(hostLog, "event=gameplay-received rpc=13 ", "host");
    RequireContains(server.output, "rpc=13 name=ObjectAdded size=8 limit=24 verdict=unexpected-role action=dropped",
                    "server");
    RequireContains(server.output, "rpc=94 name=WireDataRequested size=0 limit=0 verdict=target-left action=dropped",
                    "server");
    RequireAbsent(server.output, "event=reject", "server");
}

void ScenarioStockRpcPolicy() {
    RunStockRpcPolicy("observe");
    RunStockRpcPolicy("enforce");
}

// Malformed input from three directions while a bystander host and joiner
// soak on a clean link: pre-session rounds (connect, Hello, one mutated
// message) and joiners that complete a snapshot and then spray mutated
// messages. The server must stay up and the bystanders must lose nothing.
void ScenarioMalformedSprayLeavesBystandersIntact() {
    ServerGuard server;
    StartRunningServer(server, "soak-malformed");

    std::filesystem::path hostOut;
    auto hostArgs = SimHost(kServerPort, 75);
    AddSoak(hostArgs, 1000, 50);
    auto host = StartConnector(server.dir, "host", hostArgs, hostOut);
    ExpectServerLog(server, "event=session-ready session=1 actor=1", 15000);

    std::filesystem::path joinerOut;
    auto joinerArgs = SimJoiner(kServerPort, 65, "bystander");
    joinerArgs.insert(joinerArgs.end(), {"--expect-actor", "2"});
    AddSoak(joinerArgs, 1000, 50);
    auto joiner = StartConnector(server.dir, "joiner", joinerArgs, joinerOut);
    ExpectServerLog(server, "event=snapshot-complete transfer=1 actor=2", 30000);

    std::filesystem::path preOut;
    auto preArgs = ConnectorArgs(kServerPort, 5, "fuzz-pre");
    preArgs.insert(preArgs.end(), {"--fuzz-rounds", "150", "--fuzz-seed", "7"});
    auto pre = StartConnector(server.dir, "fuzz-pre", preArgs, preOut);

    for (uint32_t attacker = 0; attacker < 4; ++attacker) {
        std::filesystem::path attackOut;
        auto attackArgs = SimJoiner(kServerPort, 20, "fuzz-ready-" + std::to_string(attacker));
        attackArgs.insert(attackArgs.end(), {"--fuzz-after-ready", "40", "--fuzz-seed",
                                             std::to_string(100 + attacker)});
        auto attack = StartConnector(server.dir, "fuzz-ready-" + std::to_string(attacker),
                                     attackArgs, attackOut);
        const std::string attackLog =
            ExpectExit(attack, "fuzz-ready-" + std::to_string(attacker), attackOut, 45000);
        RequireContains(attackLog, "event=fuzz-result sent=", "attacker");
    }
    const std::string preLog = ExpectExit(pre, "fuzz-pre", preOut, 120000);
    RequireContains(preLog, "event=fuzz-summary rounds=150 handshakes=150", "pre-session fuzz");

    const std::string joinerLog = ExpectExit(joiner, "joiner", joinerOut, 90000);
    const std::string hostLog = ExpectExit(host, "host", hostOut, 100000);
    RequireContains(hostLog, "event=soak-summary source=2 first=0 last=999 received=1000 gaps=0 stale=0",
                    "host");
    RequireContains(joinerLog, "last=999", "joiner");
    RequireAbsent(joinerLog + hostLog, "error=soak-failed", "bystanders");
    StopServer(server);
    RequireContains(server.output, "event=reject", "server");
}

} // namespace

PRISONMP_TEST(soak_suite) {
    ScenarioStockRpcPolicy();
    std::cout << "scenario stock-rpc-policy ok" << '\n';
    ScenarioJoinerUsesEveryControl();
    std::cout << "scenario joiner-uses-every-control ok" << '\n';
    ScenarioAbuseLeavesBystandersIntact();
    std::cout << "scenario abuse-leaves-bystanders-intact ok" << '\n';
    ScenarioNonHostEventsAcrossTheSaveCut();
    std::cout << "scenario nonhost-events-across-the-save-cut ok" << '\n';
    ScenarioModerateLinkSoak();
    std::cout << "scenario moderate-link-soak ok" << '\n';
    ScenarioHarshLinkSoak();
    std::cout << "scenario harsh-link-soak ok" << '\n';
    ScenarioShortOutageSurvives();
    std::cout << "scenario short-outage-survives ok" << '\n';
    ScenarioLongOutageDropsOnlyThatClient();
    std::cout << "scenario long-outage-drops-only-that-client ok" << '\n';
    ScenarioMalformedSprayLeavesBystandersIntact();
    std::cout << "scenario malformed-spray-leaves-bystanders-intact ok" << '\n';
}
