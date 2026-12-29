#include "test_support.h"

#include "game_resources.h"
#include "operator_console.h"
#include "resource_manager.h"

#include "prisonmp/chat.h"
#include "prisonmp/resource_manifest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// Lifecycle units: the server-side resource manager (VM ownership,
// start/stop/restart, readiness replay, speed policy), operator command
// parsing and bounded line assembly, and the client resource host shared by
// the connector and the game proxy.

namespace {

using prisonmp::ClientResourceActions;
using prisonmp::ClientResourceHost;
using prisonmp::OperatorCommand;
using prisonmp::OperatorCommandKind;
using prisonmp::OperatorInput;
using prisonmp::OperatorLineBuffer;
using prisonmp::ResourceEvent;
using prisonmp::ResourceEventKind;
using prisonmp::ResourceHostActions;
using prisonmp::ResourceManager;
using prisonmp::ResourcePackage;
using prisonmp::ResourceRunState;
using prisonmp::ScriptValue;
using prisonmp::ScriptValueType;
using prisonmp::VerifiedResource;

namespace fs = std::filesystem;

ScriptValue Int(int64_t value) {
    ScriptValue out;
    out.type = ScriptValueType::Integer;
    out.integerValue = value;
    return out;
}

std::string ReadSource(const std::string& relative) {
    std::ifstream in(fs::path(PRISONMP_SOURCE_ROOT) / relative, std::ios::binary);
    Check(in.good());
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::vector<uint8_t> Bytes(const std::string& text) {
    return std::vector<uint8_t>(text.begin(), text.end());
}

ResourcePackage WorldRules(int64_t speed) {
    ResourcePackage package;
    package.name = "world_rules";
    package.version = 1;
    package.permissions = {"game.speed"};
    package.config = {{"speed", Int(speed)}};
    package.serverSource = Bytes(ReadSource("resources/world_rules/server.lua"));
    package.clientSource = Bytes(ReadSource("resources/world_rules/client.lua"));
    return package;
}

ResourcePackage ServerOnly(const std::string& name, const std::string& source,
                           std::vector<std::string> permissions = {}) {
    ResourcePackage package;
    package.name = name;
    package.version = 1;
    package.permissions = std::move(permissions);
    package.serverSource = Bytes(source);
    return package;
}

struct Recorder {
    std::vector<std::string> logs;
    std::vector<ResourceEvent> sent;
    std::vector<std::pair<std::string, int32_t>> speeds;
    std::vector<uint16_t> ready;
    bool speedAllowed = true;
};

ResourceHostActions ActionsFor(Recorder& recorder) {
    ResourceHostActions actions;
    actions.log = [&recorder](const std::string& line) { recorder.logs.push_back(line); };
    actions.sendToReadyClients = [&recorder](const ResourceEvent& event) { recorder.sent.push_back(event); };
    actions.requestGameSpeed = [&recorder](const std::string& resource, int32_t speed) {
        recorder.speeds.emplace_back(resource, speed);
        return recorder.speedAllowed;
    };
    actions.readyActors = [&recorder] { return recorder.ready; };
    return actions;
}

bool AnyLogContains(const std::vector<std::string>& logs, const std::string& fragment) {
    return std::any_of(logs.begin(), logs.end(),
                       [&](const std::string& line) { return line.find(fragment) != std::string::npos; });
}

size_t IndexOfLog(const std::vector<std::string>& logs, const std::string& fragment) {
    for (size_t i = 0; i < logs.size(); ++i) {
        if (logs[i].find(fragment) != std::string::npos) {
            return i;
        }
    }
    return logs.size();
}

bool IsEvent(const ResourceEvent& event, ResourceEventKind kind, const std::string& name = "") {
    return event.resource == "world_rules" && event.kind == kind && event.name == name;
}

} // namespace

PRISONMP_TEST(world_rules_descriptor_matches_plan) {
    prisonmp::ResourceDescriptor descriptor;
    std::string error;
    Check(prisonmp::ParseResourceDescriptor(ReadSource("resources/world_rules/resource.conf"), descriptor, error));
    Check(descriptor.name == "world_rules");
    Check(descriptor.version == 1);
    Check(descriptor.serverEntry == "server.lua");
    Check(descriptor.clientEntry == "client.lua");
    Check(descriptor.permissions == std::vector<std::string>{"game.speed"});
    Check(descriptor.config.size() == 1 && descriptor.config[0].key == "speed" &&
          descriptor.config[0].type == ScriptValueType::Integer);
}

PRISONMP_TEST(resource_manager_world_rules_lifecycle) {
    Recorder recorder;
    std::vector<ResourcePackage> packages;
    packages.push_back(WorldRules(2));
    ResourceManager manager(std::move(packages));
    manager.Attach(ActionsFor(recorder));
    manager.StartAll();
    Check(manager.State("world_rules") == ResourceRunState::Running);
    Check(AnyLogContains(recorder.logs, "world_rules started, speed policy 2"));
    Check(recorder.speeds.empty());

    recorder.ready = {1};
    recorder.sent.clear();
    manager.OnPlayerReady(1);
    Check(recorder.speeds == (std::vector<std::pair<std::string, int32_t>>{{"world_rules", 2}}));
    Check(recorder.sent.size() == 1 && IsEvent(recorder.sent[0], ResourceEventKind::Custom, "world_rules:speed"));
    Check(recorder.sent[0].value.integerValue == 2);

    // Stop runs resource_stop, tells clients, and prevents future policy.
    std::string error;
    recorder.sent.clear();
    Check(manager.Stop("world_rules", error));
    Check(manager.State("world_rules") == ResourceRunState::Stopped);
    Check(AnyLogContains(recorder.logs, "world_rules stopped"));
    Check(recorder.sent.size() == 1 && IsEvent(recorder.sent[0], ResourceEventKind::Stop));
    recorder.ready = {1, 2};
    manager.OnPlayerReady(2);
    Check(recorder.speeds.size() == 1);
    Check(!manager.Stop("world_rules", error));
    Check(error.find("not running") != std::string::npos);
    Check(!manager.Restart("world_rules", error));
    Check(error.find("not running") != std::string::npos);

    // Start replays readiness for every ready actor after the client start,
    // and the first of them settles the speed.
    recorder.sent.clear();
    Check(manager.Start("world_rules", error));
    Check(recorder.speeds.size() == 2);
    Check(recorder.sent.size() == 2);
    Check(IsEvent(recorder.sent[0], ResourceEventKind::Start));
    Check(IsEvent(recorder.sent[1], ResourceEventKind::Custom, "world_rules:speed"));
    Check(!manager.Start("world_rules", error));
    Check(error.find("already running") != std::string::npos);

    // Restart recreates the VM and reapplies the configured policy.
    recorder.ready = {1};
    recorder.sent.clear();
    Check(manager.Restart("world_rules", error));
    Check(manager.State("world_rules") == ResourceRunState::Running);
    Check(recorder.speeds.size() == 3);
    Check(recorder.sent.size() == 3);
    Check(IsEvent(recorder.sent[0], ResourceEventKind::Stop));
    Check(IsEvent(recorder.sent[1], ResourceEventKind::Start));
    Check(IsEvent(recorder.sent[2], ResourceEventKind::Custom, "world_rules:speed"));

    // No ready world: the request is refused, no speed event is emitted, and
    // the next player settles it.
    recorder.speedAllowed = false;
    Check(manager.Restart("world_rules", error));
    Check(recorder.speeds.size() == 4);
    Check(AnyLogContains(recorder.logs, "speed not applied"));
    recorder.speedAllowed = true;
    recorder.sent.clear();
    manager.OnPlayerReady(1);
    Check(recorder.speeds.size() == 5);
    Check(recorder.sent.size() == 1 && IsEvent(recorder.sent[0], ResourceEventKind::Custom, "world_rules:speed"));
    Check(manager.State("world_rules") == ResourceRunState::Running);

    Check(!manager.Start("nope", error));
    Check(error.find("unknown resource") != std::string::npos);
    Check(!manager.Stop("nope", error));
    Check(!manager.Restart("nope", error));
    Check(manager.State("nope") == ResourceRunState::Unknown);
}

// The sample gives a server the speed it starts with. What somebody chose since
// is not its to change: not when a player joins, not when a handover brings
// everyone back, and not when a restarted server still has the speed or the
// pause from before.
PRISONMP_TEST(resource_manager_world_rules_leaves_a_chosen_speed_alone) {
    const auto start = [](Recorder& recorder, int64_t& roomSpeed, int64_t policy) {
        ResourceHostActions actions = ActionsFor(recorder);
        actions.query = [&roomSpeed](const std::string& kind, const ScriptValue&, ScriptValue& out) {
            out = Int(roomSpeed);
            return kind == "gameSpeed";
        };
        actions.requestGameSpeed = [&recorder, &roomSpeed](const std::string& resource, int32_t speed) {
            recorder.speeds.emplace_back(resource, speed);
            roomSpeed = speed;
            return true;
        };
        std::vector<ResourcePackage> packages;
        packages.push_back(WorldRules(policy));
        auto manager = std::make_unique<ResourceManager>(std::move(packages));
        manager->Attach(std::move(actions));
        manager->StartAll();
        return manager;
    };
    // A fresh server: the first player settles it, later ones change nothing.
    for (const int64_t chosen : {0, 1, 2, 3}) {
        Recorder recorder;
        int64_t roomSpeed = 1;
        const auto manager = start(recorder, roomSpeed, 1);
        recorder.ready = {1};
        manager->OnPlayerReady(1);
        Check(recorder.speeds.size() == 1 && roomSpeed == 1);
        roomSpeed = chosen;
        recorder.ready = {1, 2};
        manager->OnPlayerReady(2);
        manager->OnPlayerLeft(1);
        manager->OnPlayerReady(1);
        Check(recorder.speeds.size() == 1 && roomSpeed == chosen);
    }
    // A restarted server that kept its speed.
    for (const int64_t kept : {0, 2, 3}) {
        Recorder recorder;
        int64_t roomSpeed = kept;
        const auto manager = start(recorder, roomSpeed, 1);
        recorder.ready = {1};
        manager->OnPlayerReady(1);
        Check(recorder.speeds.empty() && roomSpeed == kept);
        Check(AnyLogContains(recorder.logs, "not applied: the room is at " + std::to_string(kept)));
        // Resuming at 1x is a choice too.
        roomSpeed = 1;
        manager->OnPlayerReady(2);
        Check(recorder.speeds.empty());
    }
    // A server that is set up to start faster.
    Recorder recorder;
    int64_t roomSpeed = 1;
    const auto manager = start(recorder, roomSpeed, 2);
    recorder.ready = {1};
    manager->OnPlayerReady(1);
    Check(roomSpeed == 2 && recorder.speeds.size() == 1);
}

PRISONMP_TEST(resource_manager_denies_unsafe_speed_requests) {
    const std::string request = "prisonmp.on('player_ready', function() prisonmp.setGameSpeed(%) end)";
    auto withSpeed = [&](const std::string& value) {
        std::string source = request;
        source.replace(source.find('%'), 1, value);
        return source;
    };
    Recorder recorder;
    recorder.ready = {1};
    std::vector<ResourcePackage> packages;
    packages.push_back(ServerOnly("rogue_speed", withSpeed("2")));
    packages.push_back(ServerOnly("negative_speed", withSpeed("-1"), {"game.speed"}));
    packages.push_back(ServerOnly("invalid_speed", withSpeed("9"), {"game.speed"}));
    ResourceManager manager(std::move(packages));
    manager.Attach(ActionsFor(recorder));
    manager.StartAll();
    Check(manager.State("rogue_speed") == ResourceRunState::Failed);
    Check(manager.State("negative_speed") == ResourceRunState::Failed);
    Check(manager.State("invalid_speed") == ResourceRunState::Failed);
    Check(recorder.speeds.empty());
    Check(AnyLogContains(recorder.logs, "event=resource-failed resource=rogue_speed"));
    Check(AnyLogContains(recorder.logs, "permission denied"));
    Check(AnyLogContains(recorder.logs, "speed must be 0 (paused), 1, 2 or "));
    Check(recorder.sent.empty());

    std::string error;
    Check(!manager.Restart("rogue_speed", error));
    Check(!manager.Start("rogue_speed", error));
    Check(error.find("permission denied") != std::string::npos);
    Check(manager.State("rogue_speed") == ResourceRunState::Failed);
    Check(recorder.speeds.empty());
}

PRISONMP_TEST(resource_manager_status_and_client_starts) {
    Recorder recorder;
    std::vector<ResourcePackage> packages;
    packages.push_back(WorldRules(1));
    packages.push_back(ServerOnly("server_only", "prisonmp.log('quiet')"));
    ResourceManager manager(std::move(packages));
    manager.Attach(ActionsFor(recorder));
    manager.StartAll();
    const auto status = manager.Status();
    Check(status.size() == 2);
    Check(status[0].first == "world_rules" && status[0].second == ResourceRunState::Running);
    Check(status[1].first == "server_only" && status[1].second == ResourceRunState::Running);
    const auto starts = manager.ClientStartEvents();
    Check(starts.size() == 1 && IsEvent(starts[0], ResourceEventKind::Start));
    std::string error;
    Check(manager.Stop("world_rules", error));
    Check(manager.ClientStartEvents().empty());
    Check(std::string(prisonmp::ResourceRunStateName(ResourceRunState::Running)) == "running");
    Check(std::string(prisonmp::ResourceRunStateName(ResourceRunState::Failed)) == "failed");
    manager.StopAll();
    Check(manager.State("server_only") == ResourceRunState::Stopped);
}

PRISONMP_TEST(operator_command_parsing_is_exact) {
    OperatorCommand command;
    std::string error;
    Check(prisonmp::ParseOperatorCommand("status", command, error) && command.kind == OperatorCommandKind::Status);
    Check(prisonmp::ParseOperatorCommand("quit\r", command, error) && command.kind == OperatorCommandKind::Quit);
    Check(prisonmp::ParseOperatorCommand("start world_rules", command, error) &&
          command.kind == OperatorCommandKind::Start && command.resource == "world_rules");
    Check(prisonmp::ParseOperatorCommand("  stop world_rules  ", command, error) &&
          command.kind == OperatorCommandKind::Stop && command.resource == "world_rules");
    Check(prisonmp::ParseOperatorCommand("restart world_rules", command, error) &&
          command.kind == OperatorCommandKind::Restart);
    for (const char* bad : {"", "   ", "start", "stop", "restart now x", "status now", "quit now", "Status",
                            "start a b", "stop  world_rules", "reload world_rules", "start world_rules\tx"}) {
        Check(!prisonmp::ParseOperatorCommand(bad, command, error));
        Check(!error.empty());
    }
    Check(!prisonmp::ParseOperatorCommand("start " + std::string(64, 'a'), command, error));
}

PRISONMP_TEST(operator_players_and_say_commands) {
    OperatorCommand command;
    std::string error;
    Check(prisonmp::ParseOperatorCommand("players", command, error) && command.kind == OperatorCommandKind::Players);
    Check(prisonmp::ParseOperatorCommand("say lights out at 10", command, error) &&
          command.kind == OperatorCommandKind::Say && command.text == "lights out at 10" && command.resource.empty());
    Check(prisonmp::ParseOperatorCommand("say \xC3\xA9t\xC3\xA9\r", command, error) && command.text == "\xC3\xA9t\xC3\xA9");
    Check(prisonmp::ParseOperatorCommand("say " + std::string(prisonmp::kMaxChatBytes, 'a'), command, error));
    for (const std::string& bad : {std::string("say"), std::string("say "), std::string("say \x1b[2J"),
                                  std::string("players now"), std::string("Say hi"),
                                  "say " + std::string(prisonmp::kMaxChatBytes + 1, 'a')}) {
        Check(!prisonmp::ParseOperatorCommand(bad, command, error));
        Check(!error.empty());
    }
}

PRISONMP_TEST(operator_line_buffer_is_bounded) {
    OperatorLineBuffer buffer;
    std::vector<OperatorInput> inputs;
    buffer.Feed("status\nsta", inputs);
    Check(inputs.size() == 1 && inputs[0].line == "status" && !inputs[0].overlong);
    buffer.Feed("rt x\r\n", inputs);
    Check(inputs.size() == 2 && inputs[1].line == "start x\r");
    std::string longLine(prisonmp::kMaxOperatorLineBytes + 76, 'a');
    buffer.Feed(longLine.substr(0, 600), inputs);
    buffer.Feed(longLine.substr(600) + "\nquit\n", inputs);
    Check(inputs.size() == 4);
    Check(inputs[2].overlong && inputs[2].line.empty());
    Check(inputs[3].line == "quit" && !inputs[3].overlong);
    buffer.Feed(std::string(prisonmp::kMaxOperatorLineBytes, 'b') + "\n", inputs);
    Check(inputs.size() == 5 && !inputs[4].overlong);
}

// A wrapper that pipes stdin may start the stream with a UTF-8 byte order
// mark. It is dropped from the first line only.
PRISONMP_TEST(operator_line_buffer_drops_a_leading_byte_order_mark) {
    OperatorCommand command;
    std::string error;
    {
        OperatorLineBuffer buffer;
        std::vector<OperatorInput> inputs;
        buffer.Feed("\xEF\xBB\xBFstatus\nplayers\n", inputs);
        Check(inputs.size() == 2 && inputs[0].line == "status" && inputs[1].line == "players");
        Check(prisonmp::ParseOperatorCommand(inputs[0].line, command, error) &&
              command.kind == OperatorCommandKind::Status);
    }
    {
        OperatorLineBuffer buffer;
        std::vector<OperatorInput> inputs;
        buffer.Feed("\xEF", inputs);
        buffer.Feed("\xBB\xBF", inputs);
        buffer.Feed("quit\r\n", inputs);
        Check(inputs.size() == 1 && inputs[0].line == "quit\r");
    }
    {
        OperatorLineBuffer buffer;
        std::vector<OperatorInput> inputs;
        buffer.Feed("\xEF\xBB\xBF\n\xEF\xBB\xBFstatus\n", inputs);
        Check(inputs.size() == 2 && inputs[0].line.empty() && inputs[1].line == "\xEF\xBB\xBFstatus");
        Check(!prisonmp::ParseOperatorCommand(inputs[1].line, command, error));
    }
    {
        OperatorLineBuffer buffer;
        std::vector<OperatorInput> inputs;
        buffer.Feed("\xEF\xBBstatus\nsay \xEF\xBB\xBFhi\n", inputs);
        Check(inputs.size() == 2 && inputs[0].line == "\xEF\xBBstatus" && inputs[1].line == "say \xEF\xBB\xBFhi");
    }
}

PRISONMP_TEST(client_resource_host_runs_client_entries) {
    std::vector<std::string> logs;
    std::vector<int32_t> applied;
    ClientResourceActions actions;
    actions.log = [&logs](const std::string& line) { logs.push_back(line); };
    actions.applySpeed = [&applied](int32_t speed) { applied.push_back(speed); };
    ClientResourceHost host(actions);

    ResourceEvent start;
    start.resource = "world_rules";
    start.kind = ResourceEventKind::Start;
    std::string error;
    Check(!host.OnEvent(start, error));

    VerifiedResource world;
    world.name = "world_rules";
    world.version = 1;
    world.clientSource = Bytes(ReadSource("resources/world_rules/client.lua"));
    VerifiedResource serverOnly;
    serverOnly.name = "server_only";
    serverOnly.version = 2;
    host.SetResources({world, serverOnly});

    Check(host.OnEvent(start, error));
    Check(host.Running("world_rules"));
    Check(AnyLogContains(logs, "event=resource-client-started resource=world_rules"));

    ResourceEvent speed;
    speed.resource = "world_rules";
    speed.kind = ResourceEventKind::Custom;
    speed.name = prisonmp::kResourceSpeedControlName;
    speed.value = Int(2);
    Check(host.OnEvent(speed, error));
    Check(applied == std::vector<int32_t>{2});

    ResourceEvent policy = speed;
    policy.name = "world_rules:speed";
    Check(host.OnEvent(policy, error));
    Check(AnyLogContains(logs, "side=client message=server speed policy 2"));

    ResourceEvent stop = start;
    stop.kind = ResourceEventKind::Stop;
    Check(host.OnEvent(stop, error));
    Check(!host.Running("world_rules"));
    Check(IndexOfLog(logs, "world_rules client stopped") < IndexOfLog(logs, "event=resource-client-stopped"));
    const size_t before = logs.size();
    Check(host.OnEvent(policy, error));
    Check(AnyLogContains(std::vector<std::string>(logs.begin() + static_cast<long>(before), logs.end()),
                         "event=resource-client-event-dropped"));

    ResourceEvent serverOnlyStart = start;
    serverOnlyStart.resource = "server_only";
    Check(host.OnEvent(serverOnlyStart, error));
    Check(!host.Running("server_only"));

    ResourceEvent unknown = start;
    unknown.resource = "nope";
    Check(!host.OnEvent(unknown, error));
    for (const int64_t value : {9, 10, -1}) {
        ResourceEvent bad = speed;
        bad.value = Int(value);
        Check(!host.OnEvent(bad, error));
    }
    ResourceEvent textSpeed = speed;
    textSpeed.value.type = ScriptValueType::String;
    textSpeed.value.stringValue = "2";
    Check(!host.OnEvent(textSpeed, error));
    ResourceEvent foreign = policy;
    foreign.name = "other:speed";
    Check(!host.OnEvent(foreign, error));
    Check(applied == std::vector<int32_t>{2});

    // The server's own speed carries no resource; only a room's speeds apply,
    // 0 as the pause, and other events without a resource stay rejected.
    ResourceEvent serverSpeed = speed;
    serverSpeed.resource.clear();
    serverSpeed.value = Int(1);
    Check(host.OnEvent(serverSpeed, error));
    Check((applied == std::vector<int32_t>{2, 1}));
    Check(AnyLogContains(logs, "event=server-speed-control speed=1"));
    serverSpeed.value = Int(0);
    Check(host.OnEvent(serverSpeed, error));
    Check((applied == std::vector<int32_t>{2, 1, 0}));
    serverSpeed.value = Int(9);
    Check(!host.OnEvent(serverSpeed, error));
    ResourceEvent serverOther = serverSpeed;
    serverOther.name = "world_rules:speed";
    serverOther.value = Int(1);
    Check(!host.OnEvent(serverOther, error));
    Check((applied == std::vector<int32_t>{2, 1, 0}));

    Check(host.OnEvent(start, error));
    host.StopAll();
    Check(!host.Running("world_rules"));
}

// Reset on a new session request stops every running client VM; each stop
// names its own resource in the log and the UI it clears.
PRISONMP_TEST(client_resource_host_reset_names_each_stopped_resource) {
    std::vector<std::string> logs;
    std::vector<std::string> cleared;
    ClientResourceActions actions;
    actions.log = [&logs](const std::string& line) { logs.push_back(line); };
    actions.uiClear = [&cleared](const std::string& resource) { cleared.push_back(resource); };
    ClientResourceHost host(actions);

    const std::vector<std::string> names = {"a_client_resource_with_a_long_name", "b_rules"};
    std::vector<VerifiedResource> resources;
    for (const std::string& name : names) {
        VerifiedResource resource;
        resource.name = name;
        resource.version = 1;
        resource.clientSource = Bytes("prisonmp.on('resource_stop', function() prisonmp.log('stopping') end)\n");
        resources.push_back(resource);
    }
    host.SetResources(resources);
    std::string error;
    for (const std::string& name : names) {
        ResourceEvent start;
        start.resource = name;
        start.kind = ResourceEventKind::Start;
        Check(host.OnEvent(start, error));
        Check(host.Running(name));
    }

    host.Reset();
    for (const std::string& name : names) {
        Check(!host.Running(name));
        Check(AnyLogContains(logs, "event=resource-client-stopped resource=" + name));
        Check(std::count(cleared.begin(), cleared.end(), name) == 1);
    }
    Check(cleared.size() == names.size());
}
