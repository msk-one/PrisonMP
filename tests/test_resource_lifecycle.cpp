#include "integration_support.h"
#include "test_support.h"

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
#include <stdexcept>
#include <string>
#include <vector>

// Resource lifecycle through the real server process: the operator
// console is driven through the server's stdin pipe, a simulated host
// connector becomes ready, and both sides' public logs show the world_rules
// policy order (speed control before the typed event), stop/start/restart,
// permission denial, the no-ready-world refusal and quit.

namespace {

namespace fs = std::filesystem;

constexpr const char* kListenHost = "127.0.0.1";
constexpr uint16_t kListenPort = 27153;
constexpr uint32_t kWaitMs = 10000;

[[noreturn]] void Fail(const std::string& message) {
    throw std::runtime_error(message);
}

std::string Tail(const std::string& text, size_t maxChars = 1500) {
    return text.size() <= maxChars ? text : text.substr(text.size() - maxChars);
}

void WriteText(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    Check(out.good());
}

void WaitFor(const fs::path& path, const std::string& needle, const char* what) {
    if (!prisonmp::test::WaitForFileContent(path, needle, kWaitMs)) {
        Fail(std::string(what) + ": missing '" + needle + "' in " + path.filename().string() + ":\n" +
             Tail(prisonmp::test::ReadTextFile(path)));
    }
}

void WaitForCount(const fs::path& path, const std::string& needle, size_t count, const char* what) {
    const uint64_t deadline = GetTickCount64() + kWaitMs;
    while (GetTickCount64() <= deadline) {
        if (prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(path), needle) >= count) {
            return;
        }
        Sleep(50);
    }
    Fail(std::string(what) + ": expected " + std::to_string(count) + " x '" + needle + "':\n" +
         Tail(prisonmp::test::ReadTextFile(path)));
}

size_t Count(const fs::path& path, const std::string& needle) {
    return prisonmp::test::CountOccurrences(prisonmp::test::ReadTextFile(path), needle);
}

void SendLine(prisonmp::test::ChildProcess& server, const std::string& line) {
    const std::string bytes = line + "\n";
    DWORD written = 0;
    Check(::WriteFile(static_cast<HANDLE>(server.StdinWrite()), bytes.data(), static_cast<DWORD>(bytes.size()),
                    &written, nullptr) != 0);
    Check(written == bytes.size());
}

void CopyWorldRules(const fs::path& root) {
    const fs::path source = fs::path(PRISONMP_SOURCE_ROOT) / "resources" / "world_rules";
    fs::create_directories(root / "world_rules");
    for (const char* file : {"resource.conf", "server.lua", "client.lua"}) {
        fs::copy_file(source / file, root / "world_rules" / file, fs::copy_options::overwrite_existing);
    }
}

void WriteServerResource(const fs::path& root, const std::string& name, const std::string& permissions,
                         const std::string& source) {
    WriteText(root / name / "resource.conf", "manifest_version=1\nname=" + name +
                                                 "\nversion=1\nserver=server.lua\n" +
                                                 (permissions.empty() ? "" : "permissions=" + permissions + "\n"));
    WriteText(root / name / "server.lua", source);
}

void ScenarioDeveloperLoop() {
    const fs::path dir = prisonmp::test::MakeTestDir("developer-loop");
    const fs::path root = dir / "resources";
    const fs::path config = dir / "server.conf";
    const fs::path log = dir / "server.log";
    const fs::path hostLog = dir / "host.log";
    WriteServerResource(root, "example", "", "prisonmp.log('original')");
    WriteText(config, "config_version=1\ndeveloper_mode=1\nlisten_host=127.0.0.1\nlisten_port=" +
                      std::to_string(kListenPort) + "\nlog_path=" + log.string() +
                      "\nresource_root=" + root.string() + "\nresources=example\n");
    prisonmp::test::ChildProcess server;
    prisonmp::test::ChildProcess host;
    std::string error;
    Check(server.Start(prisonmp::test::ServerExecutable(), {"--config", config.string()}, dir / "out.log", true, error));
    WaitFor(log, "event=developer-mode", "local watcher active");
    Check(host.Start(prisonmp::test::ConnectorExecutable(),
                     {"--host", "127.0.0.1", "--port", std::to_string(kListenPort), "--seconds", "45", "--name",
                      "builder", "--standalone-host"}, hostLog, false, error));
    WaitFor(log, "event=session-ready", "developer ready");
    WriteText(root / "example/server.lua", "local x = )");
    WaitFor(log, "event=chat-private to=1 text=[Lua] example: example/server.lua:1:", "syntax error in chat");
    WriteText(root / "example/server.lua", "prisonmp.log('saved')");
    WaitFor(log, "message=saved", "save applies to live server");
    Check(Count(log, "event=resource-reload-failed") == 1 && Count(log, "event=resource-reloaded") == 1);
    SendLine(server, "quit");
    uint32_t code = 1;
    Check(server.WaitExit(kWaitMs, code) && code == 0);
    Check(host.WaitExit(kWaitMs, code) && code == 0);
}

void ScenarioConsoleLifecycle() {
    const fs::path dir = prisonmp::test::MakeTestDir("resource-lifecycle");
    const fs::path root = dir / "resources";
    const fs::path configPath = dir / "server.conf";
    const fs::path log = dir / "server.log";
    const fs::path serverOut = dir / "server-stdout.log";
    const fs::path hostOut = dir / "host.log";
    CopyWorldRules(root);
    WriteServerResource(root, "probe_speed", "game.speed",
                        "prisonmp.on('resource_start', function()\n"
                        "  prisonmp.log('probe applied=' .. tostring(prisonmp.setGameSpeed(1)))\n"
                        "end)\n");
    WriteServerResource(root, "rogue_speed", "",
                        "prisonmp.on('player_ready', function() prisonmp.setGameSpeed(2) end)\n");
    WriteServerResource(root, "pause_speed", "game.speed",
                        "prisonmp.on('player_ready', function() prisonmp.setGameSpeed(0) end)\n");
    // Sandbox failures at runtime: a server entry that never returns, and a
    // client entry that reaches for os.execute.
    WriteServerResource(root, "spin_server", "", "while true do end\n");
    WriteText(root / "bad_client" / "resource.conf",
              "manifest_version=1\nname=bad_client\nversion=1\nserver=server.lua\nclient=client.lua\n");
    WriteText(root / "bad_client" / "server.lua", "prisonmp.log('bad_client server ok')\n");
    WriteText(root / "bad_client" / "client.lua", "os.execute('exit')\n");
    {
        std::ofstream out(configPath, std::ios::trunc);
        out << "config_version=1\nserver_name=PrisonMP-Lifecycle\n";
        out << "listen_host=" << kListenHost << "\nlisten_port=" << kListenPort << "\n";
        out << "max_players=8\nmode=standalone\nlog_path=" << log.string() << "\n";
        out << "resource_root=" << root.string() << "\n";
        out << "resources=world_rules,probe_speed,rogue_speed,pause_speed,spin_server,bad_client\n";
        out << "world_rules.speed=2\n";
        Check(out.good());
    }

    prisonmp::test::ChildProcess server;
    std::string error;
    Check(server.Start(prisonmp::test::ServerExecutable(), {"--config", configPath.string()}, serverOut, true,
                       error));
    WaitFor(log, "event=server-listen", "server listen");
    WaitFor(log, "event=resource-started resource=world_rules", "startup");
    WaitFor(log, "message=world_rules started, speed policy 2", "startup log");
    // No host and no ready world: the request is refused and nothing is sent.
    WaitFor(log, "event=resource-speed-request resource=probe_speed speed=1 applied=0", "no-host refusal");
    WaitFor(log, "message=probe applied=false", "no-host refusal script");
    WaitFor(log, "event=resource-failed resource=spin_server error=spin_server: instruction limit exceeded",
            "server sandbox failure");
    WaitFor(log, "event=resource-started resource=bad_client", "bad_client server entry");

    SendLine(server, "status");
    WaitFor(log, "event=status sessions=0 ready=0 transfer=0 resources=6", "status");
    WaitFor(log, "event=resource-status resource=world_rules state=running", "status world_rules");

    prisonmp::test::ChildProcess host;
    Check(host.Start(prisonmp::test::ConnectorExecutable(),
                     {"--host", kListenHost, "--port", std::to_string(kListenPort), "--seconds", "60", "--name",
                      "lifecycle-host", "--standalone-host", "--expect-actor", "1"},
                     hostOut, false, error));
    WaitFor(log, "event=session-ready", "host ready");
    WaitFor(log, "event=resource-speed-request resource=world_rules speed=2 applied=1", "policy applied");
    WaitFor(log, "message=speed 2 applied for actor 1", "policy log");
    WaitFor(log, "event=resource-failed resource=rogue_speed", "rogue denied");
    WaitFor(log, "permission denied: prisonmp.setGameSpeed requires game.speed", "rogue reason");
    WaitFor(log, "event=resource-failed resource=pause_speed", "pause denied");
    WaitFor(log, "setGameSpeed: speed must be 1 or 2", "pause reason");
    WaitFor(hostOut, "event=resource-client-started resource=world_rules", "client start");
    WaitFor(hostOut, "message=server speed policy 2", "client policy");
    WaitFor(hostOut, "event=resource-client-failed resource=bad_client", "client sandbox failure");
    {
        const std::string text = prisonmp::test::ReadTextFile(hostOut);
        const size_t control = text.find("event=resource-speed-control resource=world_rules speed=2");
        const size_t applied = text.find("event=speed-applied speed=2 simulated=1");
        const size_t policy = text.find("message=server speed policy 2");
        Check(control != std::string::npos && applied != std::string::npos);
        Check(text.find("event=resource-client-started resource=world_rules") < control);
        Check(control < policy && applied < policy);
        Check(text.find("resource=rogue_speed") == std::string::npos);
        Check(text.find("resource=probe_speed") == std::string::npos);
    }
    Check(Count(hostOut, "event=resource-speed-control") == 1);

    SendLine(server, "stop world_rules");
    WaitFor(log, "event=console-command command=stop resource=world_rules result=ok", "stop");
    WaitFor(log, "message=world_rules stopped", "server stop handler");
    WaitFor(hostOut, "event=resource-client-stopped resource=world_rules", "client stop");
    {
        const std::string text = prisonmp::test::ReadTextFile(hostOut);
        Check(text.find("message=world_rules client stopped") <
              text.find("event=resource-client-stopped resource=world_rules"));
    }
    Check(Count(hostOut, "event=resource-speed-control") == 1);
    SendLine(server, "stop world_rules");
    WaitFor(log, "event=console-command command=stop resource=world_rules result=error", "duplicate stop");
    SendLine(server, "restart world_rules");
    WaitFor(log, "event=console-command command=restart resource=world_rules result=error", "restart stopped");

    SendLine(server, "start world_rules");
    WaitFor(log, "event=console-command command=start resource=world_rules result=ok", "start");
    WaitForCount(hostOut, "event=resource-speed-control resource=world_rules speed=2", 2, "start reapplies");
    WaitForCount(hostOut, "event=resource-client-started resource=world_rules", 2, "client restart");
    SendLine(server, "start world_rules");
    WaitFor(log, "event=console-command command=start resource=world_rules result=error", "duplicate start");

    SendLine(server, "restart world_rules");
    WaitFor(log, "event=console-command command=restart resource=world_rules result=ok", "restart");
    WaitFor(log, "last loaded code", "restart explains which code runs");
    WaitForCount(hostOut, "event=resource-client-stopped resource=world_rules", 2, "restart stops client");
    WaitForCount(hostOut, "event=resource-speed-control resource=world_rules speed=2", 3, "restart reapplies");
    WaitForCount(hostOut, "message=server speed policy 2", 3, "restart client policy");

    SendLine(server, "restart rogue_speed");
    WaitFor(log, "event=console-command command=restart resource=rogue_speed result=error", "restart failed");
    SendLine(server, "start nope");
    WaitFor(log, "event=console-command command=start resource=nope result=error error=unknown resource nope",
            "unknown resource");
    WriteText(root / "world_rules" / "server.lua",
              "prisonmp.on('player_ready', function(actor) prisonmp.log('edited for ' .. actor) end)");
    SendLine(server, "reload world_rules");
    WaitFor(log, "event=console-command command=reload resource=world_rules result=ok", "reload");
    WaitFor(log, "message=edited for 1", "reload replays ready players");
    WaitForCount(hostOut, "event=resource-client-started resource=world_rules", 4, "client stays connected");
    SendLine(server, "unknown world_rules");
    WaitFor(log, "event=console-error error=unknown command", "invalid command");
    SendLine(server, std::string(1100, 'x'));
    WaitFor(log, "event=console-error error=line exceeds 1024 bytes", "overlong line");
    SendLine(server, "status");
    WaitFor(log, "event=status sessions=1 ready=1 transfer=0 resources=6", "status with host");
    WaitFor(log, "event=resource-status resource=spin_server state=failed", "status spin");
    WaitFor(log, "event=resource-status resource=rogue_speed state=failed", "status failed");

    WaitFor(hostOut, "event=heartbeat-ack", "host heartbeat");
    SendLine(server, "quit");
    uint32_t exitCode = 1;
    if (!server.WaitExit(kWaitMs, exitCode)) {
        Fail("server did not quit:\n" + Tail(prisonmp::test::ReadTextFile(log)));
    }
    Check(exitCode == 0);
    const std::string serverLog = prisonmp::test::ReadTextFile(log);
    Check(serverLog.find("event=console-quit") < serverLog.find("event=server-stopped"));
    uint32_t hostExit = 1;
    if (!host.WaitExit(kWaitMs, hostExit)) {
        Fail("host connector did not exit after quit:\n" + Tail(prisonmp::test::ReadTextFile(hostOut)));
    }
    if (hostExit != 0) {
        Fail("host connector exit " + std::to_string(hostExit) + ":\n" + Tail(prisonmp::test::ReadTextFile(hostOut)));
    }
    Check(prisonmp::test::ReadTextFile(hostOut).find("event=server-shutdown") != std::string::npos);
}

std::vector<std::string> ConnectorArgs(uint32_t seconds, const std::string& name) {
    return {"--host", kListenHost, "--port", std::to_string(kListenPort), "--seconds", std::to_string(seconds),
            "--name", name};
}

void ExpectExit(prisonmp::test::ChildProcess& process, const fs::path& out, const char* what) {
    uint32_t exitCode = 1;
    if (!process.WaitExit(kWaitMs * 3, exitCode)) {
        Fail(std::string(what) + " did not exit:\n" + Tail(prisonmp::test::ReadTextFile(out)));
    }
    if (exitCode != 0) {
        Fail(std::string(what) + " exit " + std::to_string(exitCode) + ":\n" + Tail(prisonmp::test::ReadTextFile(out)));
    }
}

void RequireOrder(const std::string& text, const std::vector<std::string>& steps, const char* what) {
    size_t at = 0;
    for (const std::string& step : steps) {
        const size_t found = text.find(step, at);
        if (found == std::string::npos) {
            Fail(std::string(what) + ": '" + step + "' missing or out of order:\n" + Tail(text));
        }
        at = found + step.size();
    }
}

// Scenario: the whole loopback path with a valid world_rules config.
// A simulated host (actor 1) and two simulated snapshot joiners (actors 2 and
// 3) each become ready; the policy reaches every ready session only after the
// transfer completed, the speed control always precedes the typed event, the
// host's applied speed survives each pause/resume, and quit shuts all down.
void ScenarioWorldRulesWithSnapshotJoiners() {
    const fs::path dir = prisonmp::test::MakeTestDir("world-rules-e2e");
    const fs::path root = dir / "resources";
    const fs::path configPath = dir / "server.conf";
    const fs::path log = dir / "server.log";
    CopyWorldRules(root);
    {
        std::ofstream out(configPath, std::ios::trunc);
        out << "config_version=1\nserver_name=PrisonMP-E2E\n";
        out << "listen_host=" << kListenHost << "\nlisten_port=" << kListenPort << "\n";
        out << "max_players=8\nmode=standalone\nlog_path=" << log.string() << "\n";
        out << "resource_root=" << root.string() << "\nresources=world_rules\nworld_rules.speed=2\n";
        Check(out.good());
    }
    prisonmp::test::ChildProcess server;
    std::string error;
    Check(server.Start(prisonmp::test::ServerExecutable(), {"--config", configPath.string()}, dir / "server-stdout.log",
                       true, error));
    WaitFor(log, "event=resource-started resource=world_rules", "startup");

    const fs::path hostOut = dir / "host.log";
    std::vector<std::string> hostArgs = ConnectorArgs(90, "e2e-host");
    hostArgs.insert(hostArgs.end(), {"--standalone-host", "--expect-actor", "1", "--snapshot-sim-host"});
    prisonmp::test::ChildProcess host;
    Check(host.Start(prisonmp::test::ConnectorExecutable(), hostArgs, hostOut, false, error));
    WaitFor(hostOut, "event=speed-applied speed=2 simulated=1", "host policy");

    const fs::path joinerOut[2] = {dir / "joiner2.log", dir / "joiner3.log"};
    prisonmp::test::ChildProcess joiners[2];
    for (int i = 0; i < 2; ++i) {
        const std::string actor = std::to_string(i + 2);
        std::vector<std::string> args = ConnectorArgs(75, "e2e-joiner" + actor);
        args.insert(args.end(), {"--standalone-connect", "--expect-actor", actor, "--stock-auth-target", "1",
                                 "--snapshot-sim-joiner"});
        Check(joiners[i].Start(prisonmp::test::ConnectorExecutable(), args, joinerOut[i], false, error));
        WaitFor(log, "event=snapshot-complete transfer=" + std::to_string(i + 1) + " actor=" + actor, "joiner ready");
        WaitFor(joinerOut[i], "message=server speed policy 2", "joiner policy");
        WaitForCount(hostOut, "event=speed-applied speed=2 simulated=1", static_cast<size_t>(i + 2), "host reapply");
    }
    WaitForCount(joinerOut[0], "message=server speed policy 2", 2, "joiner 2 sees joiner 3's policy");
    for (const fs::path& out : {hostOut, joinerOut[0], joinerOut[1]}) {
        WaitFor(out, "event=heartbeat-ack", "heartbeat");
    }

    SendLine(server, "quit");
    uint32_t exitCode = 1;
    if (!server.WaitExit(kWaitMs, exitCode)) {
        Fail("server did not quit:\n" + Tail(prisonmp::test::ReadTextFile(log)));
    }
    Check(exitCode == 0);
    ExpectExit(host, hostOut, "host");
    ExpectExit(joiners[0], joinerOut[0], "joiner 2");
    ExpectExit(joiners[1], joinerOut[1], "joiner 3");

    const std::string serverLog = prisonmp::test::ReadTextFile(log);
    RequireOrder(serverLog,
                 {"event=session-ready session=1 actor=1", "event=resource-speed-sent resource=world_rules speed=2",
                  "event=snapshot-begin transfer=1", "event=snapshot-paused transfer=1 ",
                  "event=snapshot-resume-sent transfer=1 actor=1 prev-speed=2", "event=snapshot-complete transfer=1 actor=2",
                  "event=resource-speed-sent resource=world_rules speed=2", "event=snapshot-begin transfer=2",
                  "event=snapshot-paused transfer=2 ", "event=snapshot-complete transfer=2 actor=3",
                  "event=resource-speed-sent resource=world_rules speed=2", "event=console-quit",
                  "event=server-stopped"},
                 "server");
    Check(prisonmp::test::CountOccurrences(serverLog, "event=resource-speed-sent") == 3);
    for (const char* transfer : {"1", "2"}) {
        const size_t at = serverLog.find(std::string("event=snapshot-paused transfer=") + transfer + " ");
        Check(at != std::string::npos);
        const std::string line = serverLog.substr(at, serverLog.find('\n', at) - at);
        Check(line.find(" prev-speed=2 ") != std::string::npos);
    }
    Check(serverLog.find("event=resource-speed-refused") == std::string::npos);
    for (int i = 0; i < 2; ++i) {
        const std::string transfer = std::to_string(i + 1);
        RequireOrder(prisonmp::test::ReadTextFile(joinerOut[i]),
                     {"event=resource-set-verified", "event=snapshot-resume transfer=" + transfer + " prev-speed=2",
                      "event=session-ready-sent transfer-id=" + transfer,
                      "event=resource-client-started resource=world_rules",
                      "event=resource-speed-control resource=world_rules speed=2",
                      "message=server speed policy 2", "event=server-shutdown"},
                     "joiner");
    }
    RequireOrder(prisonmp::test::ReadTextFile(hostOut),
                 {"event=resource-client-started resource=world_rules",
                  "event=resource-speed-control resource=world_rules speed=2", "message=server speed policy 2",
                  "event=snapshot-pause transfer=1", "event=snapshot-resume transfer=1 prev-speed=2",
                  "event=resource-speed-control resource=world_rules speed=2", "message=server speed policy 2",
                  "event=snapshot-pause transfer=2", "event=resource-speed-control resource=world_rules speed=2",
                  "event=server-shutdown"},
                 "host");
}

// Scenario: the log of a run is still there after the next start. Each start
// appends to log_path behind a start marker line instead of emptying it.
void ScenarioLogAppendsAcrossStarts() {
    const fs::path dir = prisonmp::test::MakeTestDir("log-append");
    const fs::path configPath = dir / "server.conf";
    const fs::path log = dir / "server.log";
    WriteText(log, "ts=2026-03-01T18:04:05.123Z event=server-stopped earlier=1\n");
    {
        std::ofstream out(configPath, std::ios::trunc);
        out << "config_version=1\nserver_name=PrisonMP-Log\n";
        out << "listen_host=" << kListenHost << "\nlisten_port=" << kListenPort << "\n";
        out << "max_players=8\nmode=standalone\nlog_path=" << log.string() << "\n";
        Check(out.good());
    }
    for (int run = 1; run <= 2; ++run) {
        const fs::path serverOut = dir / ("server-stdout-" + std::to_string(run) + ".log");
        prisonmp::test::ChildProcess server;
        std::string error;
        Check(server.Start(prisonmp::test::ServerExecutable(), {"--config", configPath.string()}, serverOut, true,
                           error));
        WaitForCount(log, "event=server-listen", static_cast<size_t>(run), "listen");
        SendLine(server, "quit");
        uint32_t exitCode = 1;
        if (!server.WaitExit(kWaitMs, exitCode)) {
            Fail("server did not quit:\n" + Tail(prisonmp::test::ReadTextFile(log)));
        }
        Check(exitCode == 0);
    }
    const std::string text = prisonmp::test::ReadTextFile(log);
    Check(text.rfind("ts=2026-03-01T18:04:05.123Z event=server-stopped earlier=1\n", 0) == 0);
    Check(prisonmp::test::CountOccurrences(text, "event=server-start ") == 2);
    RequireOrder(text,
                 {"earlier=1", "event=server-start pid=", "event=server-listen", "event=server-stopped",
                  "event=server-start pid=", "event=server-listen", "event=server-stopped"},
                 "log");
}

} // namespace

PRISONMP_TEST(resource_lifecycle_suite) {
    ScenarioDeveloperLoop();
    ScenarioLogAppendsAcrossStarts();
    ScenarioConsoleLifecycle();
    ScenarioWorldRulesWithSnapshotJoiners();
}
