#include "resource_trial.h"

#include "resource_manager.h"
#include "prisonmp/chat.h"
#include "prisonmp/script_json.h"

#include <algorithm>
#include <iostream>

namespace prisonmp {

bool TryResources(const ServerConfig& config, unsigned players, const std::vector<std::string>& chat,
                  std::ostream& out) {
    if (players == 0 || players > kMaxActorId || config.resources.empty()) {
        out << "Choose at least one resource and 1 to 8 players.\n";
        return false;
    }
    std::vector<ResourcePackage> packages;
    std::string error;
    if (!LoadResourcePackages(config, packages, error)) {
        out << error << '\n';
        return false;
    }
    ResourceManager manager(std::move(packages));
    std::vector<uint16_t> ready;
    bool failed = false;
    ResourceHostActions actions;
    actions.log = [&](const std::string& line) {
        out << line << '\n';
        if (line.rfind("event=resource-stop-handler-failed ", 0) == 0) {
            failed = true;
        }
    };
    actions.scriptError = [&](const std::string&, const std::string& text) { failed = failed || !text.empty(); };
    actions.readyActors = [&] { return ready; };
    actions.query = [&](const std::string& kind, const ScriptValue& argument, ScriptValue& value) {
        if (kind == "players") {
            value.type = ScriptValueType::Table;
            for (uint16_t actor : ready) {
                value.tableKeys.push_back(ScriptInteger(actor));
                value.tableValues.push_back(ScriptInteger(actor));
            }
            return true;
        }
        if (kind == "playerName" && std::find(ready.begin(), ready.end(), argument.integerValue) != ready.end()) {
            const auto id = argument.integerValue;
            value = ScriptString(id == 1 ? "Ada" : id == 2 ? "Bo" : "Player " + std::to_string(id));
            return true;
        }
        return false;
    };
    actions.sendScriptEvent = [&](int32_t target, const ScriptEvent& event) {
        const bool sent = target == -1 ? !ready.empty() : std::find(ready.begin(), ready.end(), target) != ready.end();
        out << (sent ? "delivered" : "not-ready") << " target=" << target << " event=" << event.name;
        for (const auto& arg : event.args) {
            std::string json;
            out << ' ' << (ScriptValueToJson(arg, json) ? json : "<value>");
        }
        out << '\n';
        return sent;
    };
    manager.Attach(std::move(actions));
    manager.StartAll();
    for (uint16_t actor = 1; actor <= players && !failed; ++actor) {
        ready.push_back(actor);
        out << "event=player_ready actor=" << actor << '\n';
        manager.OnPlayerReady(actor);
        manager.Tick();
    }
    for (const auto& text : chat) {
        if (failed) {
            break;
        }
        if (!ValidChatText(text)) {
            out << "Invalid chat message.\n";
            failed = true;
        } else if (text.front() == '/') {
            const auto line = text.substr(1);
            const bool handled = manager.OnCommand(1, line);
            out << "event=command actor=1 name=" << line.substr(0, line.find(' ')) << " handled=" << handled << '\n';
            if (!handled) {
                failed = true;
            }
        } else {
            const bool accepted = manager.OnChatMessage(1, text);
            out << (accepted ? "event=chat" : "event=chat-cancelled") << " actor=1\n";
        }
        manager.Tick();
    }
    while (!ready.empty()) {
        const auto actor = ready.back();
        ready.pop_back();
        manager.OnPlayerLeft(actor);
    }
    manager.StopAll();
    return !failed;
}

int RunResourceTrial(int argc, char** argv) {
    ServerConfig config;
    std::string error;
    if (std::string(argv[1]) == "--try-config") {
        if (!LoadServerConfig(argv[2], config, error)) {
            std::cerr << error << '\n';
            return 1;
        }
    } else {
        config.resourceRoot = "resources";
        config.resources = {argv[2]};
    }
    unsigned players = 1;
    std::vector<std::string> chat;
    for (int i = 3; i < argc; i += 2) {
        const std::string arg = argv[i];
        if (i + 1 < argc && arg == "--chat") {
            chat.emplace_back(argv[i + 1]);
        } else if (i + 1 < argc && arg == "--players" && std::string(argv[i + 1]).size() == 1 &&
                   argv[i + 1][0] >= '1' && argv[i + 1][0] <= '8') {
            players = static_cast<unsigned>(argv[i + 1][0] - '0');
        } else {
            std::cerr << "Expected --players 1..8 or --chat TEXT.\n";
            return 1;
        }
    }
    std::cout << "Server Lua only. Simulated players, no game or network, storage in memory.\n";
    return TryResources(config, players, chat, std::cout) ? 0 : 1;
}

}
