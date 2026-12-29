#include "test_support.h"

#include "prisonmp/resource_api.h"

#include <set>
#include <string>
#include <utility>

namespace {

using prisonmp::GenerateLuaContract;
using prisonmp::ResourceFunctionRegistry;
using prisonmp::ResourceFunctionSpec;
using prisonmp::ResourceSide;

std::string ExpectedLine(const ResourceFunctionSpec& spec) {
    const std::string name = spec.name;
    const bool function = name.rfind("prisonmp.", 0) == 0;
    const std::string permission = spec.permission[0] == '\0' ? "none" : spec.permission;
    return std::string("--@api side=") + (spec.side == ResourceSide::Server ? "server" : "client") +
           " kind=" + (function ? "function" : "event") + " name=" + name + " args=(" +
           spec.arguments + ") permission=" + permission + "\n";
}

size_t CountOccurrences(const std::string& text, const std::string& needle) {
    size_t count = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
        ++count;
    }
    return count;
}

std::set<std::string> Names(ResourceSide side) {
    std::set<std::string> names;
    for (const ResourceFunctionSpec& spec : ResourceFunctionRegistry()) {
        if (spec.side == side) {
            names.insert(spec.name);
        }
    }
    return names;
}

} // namespace

PRISONMP_TEST(resource_api_registry_has_narrow_surface) {
    const std::set<std::string> kWorldNatives = {
        "prisonmp.spawnObject",       "prisonmp.deleteObject", "prisonmp.getObject",     "prisonmp.getObjectProperty",
        "prisonmp.setObjectProperty", "prisonmp.moveObject",   "prisonmp.navigateObject", "prisonmp.findObjects",
        "prisonmp.getCell",           "prisonmp.setCellMaterial", "prisonmp.getMoney",      "prisonmp.setMoney",
        "prisonmp.getGameTime",       "prisonmp.getObjectPosition", "prisonmp.getResearch",
        "prisonmp.completeResearch",  "prisonmp.completeAllResearch", "prisonmp.findObjectsAt",
        "prisonmp.setTimeOfDay",      "prisonmp.setLockdown", "prisonmp.calmRiot",
        "prisonmp.startRiot",         "prisonmp.finishBuilding", "prisonmp.removePrisoners",
        "prisonmp.removeObjects",     "prisonmp.clearGround",    "prisonmp.getWorldSize",
        "prisonmp.reloadPlayers",     "prisonmp.cancelDeliveries", "prisonmp.removePeople",
        "prisonmp.removeUnknownObjects", "prisonmp.autoWire", "prisonmp.autoWater"};
    const std::set<std::string> server = {
        "prisonmp.log",           "prisonmp.on",             "prisonmp.getConfig",    "prisonmp.emit",
        "prisonmp.setGameSpeed",  "prisonmp.triggerClient",  "prisonmp.trigger",      "prisonmp.setGlobalState",
        "prisonmp.getGameSpeed",
        "prisonmp.getGlobalState", "prisonmp.setPlayerState", "prisonmp.getPlayerState", "prisonmp.getPlayers",
        "prisonmp.setObjectState", "prisonmp.getObjectState",
        "prisonmp.getPlayerName", "prisonmp.worldInfo",      "prisonmp.worldValue",   "prisonmp.worldCount",
        "prisonmp.checkpoint",    "prisonmp.simulatorEval",  "prisonmp.setTimeout",   "prisonmp.setInterval",
        "prisonmp.clearTimer",    "prisonmp.thread",         "prisonmp.wait",         "prisonmp.now",
        "prisonmp.registerCommand", "prisonmp.spawnObject", "prisonmp.deleteObject", "prisonmp.getObject",
        "prisonmp.getObjectProperty", "prisonmp.setObjectProperty", "prisonmp.moveObject", "prisonmp.navigateObject",
        "prisonmp.findObjects", "prisonmp.getCell", "prisonmp.setCellMaterial", "prisonmp.getMoney", "prisonmp.setMoney",
        "prisonmp.getGameTime", "prisonmp.getObjectPosition", "prisonmp.getResearch", "prisonmp.completeResearch",
        "prisonmp.completeAllResearch", "prisonmp.findObjectsAt", "prisonmp.setTimeOfDay", "prisonmp.setLockdown",
        "prisonmp.calmRiot", "prisonmp.startRiot", "prisonmp.finishBuilding", "prisonmp.removePrisoners",
        "prisonmp.removeObjects", "prisonmp.clearGround", "prisonmp.getWorldSize", "prisonmp.reloadPlayers",
        "prisonmp.cancelDeliveries", "prisonmp.removePeople", "prisonmp.removeUnknownObjects",
        "prisonmp.autoWire", "prisonmp.autoWater",
        "prisonmp.export", "prisonmp.callExport",
        "prisonmp.setKvp", "prisonmp.getKvp", "prisonmp.deleteKvp", "prisonmp.getKvpKeys",
        "prisonmp.getPlayerIdentifiers", "prisonmp.isAllowed", "prisonmp.kickPlayer", "prisonmp.banPlayer",
        "prisonmp.setMenuName", "prisonmp.setMenuMessage",
        "resource_start", "resource_stop",         "player_ready",
        "player_left",            "simulator_elected",       "simulator_left",        "checkpoint_saved",
        "chat_message",          "day_changed",             "hour_changed",          "misconduct",
        "deaths_changed",        "lockdown_changed",        "weapons_free_changed",  "bangup_changed",
        "riot_changed",          "prisoner_died",           "staff_died",            "prisoner_released",
        "prisoner_escaped"};
    const std::set<std::string> client = {
        "prisonmp.log",           "prisonmp.on",             "prisonmp.triggerServer", "prisonmp.trigger",
        "prisonmp.getGlobalState", "prisonmp.getPlayerState", "prisonmp.getLocalActor", "prisonmp.gameEval",
        "prisonmp.uiPanel",       "prisonmp.uiRemove",       "prisonmp.notify",       "prisonmp.setTimeout",
        "prisonmp.setInterval",   "prisonmp.clearTimer",     "prisonmp.thread",       "prisonmp.wait",
        "prisonmp.now",           "prisonmp.registerCommand", "prisonmp.getCamera",   "prisonmp.getCursor",
        "prisonmp.setCamera",     "prisonmp.bindKey",        "resource_start",         "resource_stop",           "state_changed",
        "prisonmp.getObjectState", "object_state_changed", "prisonmp.sendNuiMessage", "prisonmp.setNuiFocus",
        "prisonmp.registerNuiCallback", "prisonmp.export", "prisonmp.callExport"};
    Check(Names(ResourceSide::Server) == server);
    Check(Names(ResourceSide::Client) == client);

    std::set<std::pair<std::string, int>> seen;
    for (const ResourceFunctionSpec& spec : ResourceFunctionRegistry()) {
        Check(seen.insert({spec.name, static_cast<int>(spec.side)}).second);
        Check(spec.arguments != nullptr);
        Check(spec.permission != nullptr);
        const std::string permission = spec.permission;
        if (std::string(spec.name) == "prisonmp.setGameSpeed") {
            Check(permission == "game.speed");
            Check(spec.side == ResourceSide::Server);
        } else if (std::string(spec.name) == "prisonmp.checkpoint") {
            Check(permission == "world.checkpoint");
            Check(spec.side == ResourceSide::Server);
        } else if (std::string(spec.name) == "prisonmp.kickPlayer" || std::string(spec.name) == "prisonmp.banPlayer") {
            Check(permission == "players.admin");
            Check(spec.side == ResourceSide::Server);
        } else if (std::string(spec.name) == "prisonmp.simulatorEval" || kWorldNatives.count(spec.name) != 0) {
            Check(permission == "world.edit");
            Check(spec.side == ResourceSide::Server);
        } else {
            Check(permission.empty());
        }
    }
}

PRISONMP_TEST(resource_api_contract_lists_every_entry_once) {
    const std::string contract = GenerateLuaContract();
    Check(contract == GenerateLuaContract());
    for (const ResourceFunctionSpec& spec : ResourceFunctionRegistry()) {
        Check(CountOccurrences(contract, ExpectedLine(spec)) == 1);
    }
    Check(CountOccurrences(contract, "--@api ") == ResourceFunctionRegistry().size());
    Check(contract.find(
              "--@api side=server kind=function name=prisonmp.setGameSpeed args=(speed: integer) "
              "permission=game.speed\n") != std::string::npos);
    Check(contract.find("side=client kind=function name=prisonmp.setGameSpeed") == std::string::npos);
}

PRISONMP_TEST(resource_api_contract_has_no_unregistered_api) {
    const std::string contract = GenerateLuaContract();
    for (const char* banned : {"os.", "io.", "require", "dofile", "loadfile", "package", "debug",
                               "collectgarbage", "string.dump"}) {
        Check(contract.find(banned) == std::string::npos);
    }
    size_t lineStart = 0;
    while (lineStart < contract.size()) {
        const size_t lineEnd = contract.find('\n', lineStart);
        Check(lineEnd != std::string::npos);
        const std::string line = contract.substr(lineStart, lineEnd - lineStart);
        Check(line.empty() || line.rfind("--", 0) == 0);
        lineStart = lineEnd + 1;
    }
}
