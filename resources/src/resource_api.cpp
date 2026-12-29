#include "prisonmp/resource_api.h"

#include "prisonmp/lua_runtime.h"

namespace prisonmp {

const std::vector<ResourceFunctionSpec>& ResourceFunctionRegistry() {
    static const std::vector<ResourceFunctionSpec> registry = {
        {"prisonmp.log", ResourceSide::Server, "message: string", ""},
        {"prisonmp.on", ResourceSide::Server, "event: string, handler: function", ""},
        {"prisonmp.getConfig", ResourceSide::Server, "key: string", ""},
        {"prisonmp.emit", ResourceSide::Server, "event: string, value: boolean|integer|string", ""},
        {"prisonmp.setGameSpeed", ResourceSide::Server, "speed: integer", "game.speed"},
        {"prisonmp.getGameSpeed", ResourceSide::Server, "", ""},
        {"prisonmp.triggerClient", ResourceSide::Server, "event: string, target: integer, ...: value", ""},
        {"prisonmp.trigger", ResourceSide::Server, "event: string, ...: value", ""},
        {"prisonmp.setGlobalState", ResourceSide::Server, "key: string, value: value", ""},
        {"prisonmp.setObjectState", ResourceSide::Server, "object: integer, key: string, value: value", ""},
        {"prisonmp.getObjectState", ResourceSide::Server, "object: integer, key: string", ""},
        {"prisonmp.getGlobalState", ResourceSide::Server, "key: string", ""},
        {"prisonmp.setPlayerState", ResourceSide::Server, "actor: integer, key: string, value: value", ""},
        {"prisonmp.getPlayerState", ResourceSide::Server, "actor: integer, key: string", ""},
        {"prisonmp.getPlayers", ResourceSide::Server, "", ""},
        {"prisonmp.getPlayerName", ResourceSide::Server, "actor: integer", ""},
        {"prisonmp.getPlayerIdentifiers", ResourceSide::Server, "actor: integer", ""},
        {"prisonmp.isAllowed", ResourceSide::Server, "actor: integer, object: string", ""},
        {"prisonmp.kickPlayer", ResourceSide::Server, "actor: integer, reason: string", "players.admin"},
        {"prisonmp.banPlayer", ResourceSide::Server, "actor: integer, reason: string", "players.admin"},
        {"prisonmp.setMenuName", ResourceSide::Server, "name: string|nil", ""},
        {"prisonmp.setMenuMessage", ResourceSide::Server, "message: string|nil", ""},
        {"prisonmp.worldInfo", ResourceSide::Server, "key: string", ""},
        {"prisonmp.worldValue", ResourceSide::Server, "path: string", ""},
        {"prisonmp.worldCount", ResourceSide::Server, "path: string", ""},
        {"prisonmp.checkpoint", ResourceSide::Server, "", "world.checkpoint"},
        {"prisonmp.simulatorEval", ResourceSide::Server, "source: string, answer: string|function|nil", "world.edit"},
        {"prisonmp.setTimeout", ResourceSide::Server, "ms: integer, fn: function", ""},
        {"prisonmp.setInterval", ResourceSide::Server, "ms: integer, fn: function", ""},
        {"prisonmp.clearTimer", ResourceSide::Server, "id: integer", ""},
        {"prisonmp.thread", ResourceSide::Server, "fn: function", ""},
        {"prisonmp.wait", ResourceSide::Server, "ms: integer?", ""},
        {"prisonmp.now", ResourceSide::Server, "", ""},
        {"prisonmp.registerCommand", ResourceSide::Server,
         "name: string, handler: function(source, args, raw), restricted: boolean?, description: string?", ""},
        {"prisonmp.spawnObject", ResourceSide::Server, "type: string, x: number, y: number, answer?", "world.edit"},
        {"prisonmp.deleteObject", ResourceSide::Server, "id: integer, answer?", "world.edit"},
        {"prisonmp.getObject", ResourceSide::Server, "id: integer, answer?", "world.edit"},
        {"prisonmp.getObjectProperty", ResourceSide::Server, "id: integer, name: string, answer?", "world.edit"},
        {"prisonmp.getObjectPosition", ResourceSide::Server, "id: integer, answer?", "world.edit"},
        {"prisonmp.setObjectProperty", ResourceSide::Server, "id: integer, name: string, value: boolean|number|string, answer?",
         "world.edit"},
        {"prisonmp.moveObject", ResourceSide::Server, "id: integer, x: number, y: number, answer?", "world.edit"},
        {"prisonmp.navigateObject", ResourceSide::Server, "id: integer, x: number, y: number, answer?", "world.edit"},
        {"prisonmp.findObjects", ResourceSide::Server, "id: integer, type: string, radius: number, answer?", "world.edit"},
        {"prisonmp.getCell", ResourceSide::Server, "x: integer, y: integer, answer?", "world.edit"},
        {"prisonmp.setCellMaterial", ResourceSide::Server, "x: integer, y: integer, material: string, answer?", "world.edit"},
        {"prisonmp.getMoney", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.setMoney", ResourceSide::Server, "amount: number, answer?", "world.edit"},
        {"prisonmp.getGameTime", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.getResearch", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.completeResearch", ResourceSide::Server, "name: string, answer?", "world.edit"},
        {"prisonmp.completeAllResearch", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.findObjectsAt", ResourceSide::Server, "x: number, y: number, radius: number, answer?", "world.edit"},
        {"prisonmp.setTimeOfDay", ResourceSide::Server, "hour: integer, minute: integer, answer?", "world.edit"},
        {"prisonmp.setLockdown", ResourceSide::Server, "on: boolean, answer?", "world.edit"},
        {"prisonmp.calmRiot", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.startRiot", ResourceSide::Server, "count: integer, answer?", "world.edit"},
        {"prisonmp.finishBuilding", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.removePrisoners", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.removeObjects", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.removePeople", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.removeUnknownObjects", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.autoWire", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.autoWater", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.cancelDeliveries", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.clearGround", ResourceSide::Server, "x0: integer, y0: integer, x1: integer, y1: integer, answer?", "world.edit"},
        {"prisonmp.getWorldSize", ResourceSide::Server, "answer?", "world.edit"},
        {"prisonmp.reloadPlayers", ResourceSide::Server, "", "world.edit"},
        {"prisonmp.export", ResourceSide::Server, "name: string, fn: function", ""},
        {"prisonmp.callExport", ResourceSide::Server, "resource: string, name: string, ...: value", ""},
        {"prisonmp.setKvp", ResourceSide::Server, "key: string, value: value", ""},
        {"prisonmp.getKvp", ResourceSide::Server, "key: string", ""},
        {"prisonmp.deleteKvp", ResourceSide::Server, "key: string", ""},
        {"prisonmp.getKvpKeys", ResourceSide::Server, "prefix: string?", ""},
        {"resource_start", ResourceSide::Server, "", ""},
        {"resource_stop", ResourceSide::Server, "", ""},
        {"player_ready", ResourceSide::Server, "actor: integer", ""},
        {"player_left", ResourceSide::Server, "actor: integer", ""},
        {"simulator_elected", ResourceSide::Server, "actor: integer", ""},
        {"simulator_left", ResourceSide::Server, "actor: integer", ""},
        {"checkpoint_saved", ResourceSide::Server, "trigger: string", ""},
        {"chat_message", ResourceSide::Server, "actor: integer, text: string", ""},
        {"day_changed", ResourceSide::Server, "day: integer", ""},
        {"hour_changed", ResourceSide::Server, "day: integer, hour: integer", ""},
        {"misconduct", ResourceSide::Server, "prisoner: integer, type: string, quantity: number, x: number, y: number", ""},
        {"deaths_changed", ResourceSide::Server, "total: integer", ""},
        {"lockdown_changed", ResourceSide::Server, "active: boolean", ""},
        {"weapons_free_changed", ResourceSide::Server, "active: boolean", ""},
        {"bangup_changed", ResourceSide::Server, "active: boolean", ""},
        {"riot_changed", ResourceSide::Server, "active: boolean, prisoners: integer", ""},
        {"prisoner_died", ResourceSide::Server, "prisoner: integer, x: number, y: number", ""},
        {"staff_died", ResourceSide::Server, "staff: integer, x: number, y: number", ""},
        {"prisoner_released", ResourceSide::Server, "prisoner: integer, x: number, y: number", ""},
        {"prisoner_escaped", ResourceSide::Server, "prisoner: integer, x: number, y: number", ""},
        {"prisonmp.log", ResourceSide::Client, "message: string", ""},
        {"prisonmp.on", ResourceSide::Client, "event: string, handler: function", ""},
        {"prisonmp.triggerServer", ResourceSide::Client, "event: string, ...: value", ""},
        {"prisonmp.trigger", ResourceSide::Client, "event: string, ...: value", ""},
        {"prisonmp.getGlobalState", ResourceSide::Client, "key: string", ""},
        {"prisonmp.getPlayerState", ResourceSide::Client, "actor: integer, key: string", ""},
        {"prisonmp.getObjectState", ResourceSide::Client, "object: integer, key: string", ""},
        {"prisonmp.getLocalActor", ResourceSide::Client, "", ""},
        {"prisonmp.gameEval", ResourceSide::Client, "source: string, answer: string|function|nil", ""},
        {"prisonmp.setTimeout", ResourceSide::Client, "ms: integer, fn: function", ""},
        {"prisonmp.setInterval", ResourceSide::Client, "ms: integer, fn: function", ""},
        {"prisonmp.clearTimer", ResourceSide::Client, "id: integer", ""},
        {"prisonmp.thread", ResourceSide::Client, "fn: function", ""},
        {"prisonmp.wait", ResourceSide::Client, "ms: integer?", ""},
        {"prisonmp.now", ResourceSide::Client, "", ""},
        {"prisonmp.registerCommand", ResourceSide::Client,
         "name: string, handler: function(args, raw), restricted: false?, description: string?", ""},
        {"prisonmp.getCamera", ResourceSide::Client, "", ""},
        {"prisonmp.getCursor", ResourceSide::Client, "", ""},
        {"prisonmp.setCamera", ResourceSide::Client, "x: number, y: number", ""},
        {"prisonmp.bindKey", ResourceSide::Client, "key: string, command: string", ""},
        {"prisonmp.sendNuiMessage", ResourceSide::Client, "message: table", ""},
        {"prisonmp.setNuiFocus", ResourceSide::Client, "focus: boolean, cursor: boolean?", ""},
        {"prisonmp.registerNuiCallback", ResourceSide::Client, "name: string, handler: function(data, cb)", ""},
        {"prisonmp.uiPanel", ResourceSide::Client, "id: string, spec: table", ""},
        {"prisonmp.uiRemove", ResourceSide::Client, "id: string", ""},
        {"prisonmp.notify", ResourceSide::Client, "text: string, seconds: integer?", ""},
        {"prisonmp.export", ResourceSide::Client, "name: string, fn: function", ""},
        {"prisonmp.callExport", ResourceSide::Client, "resource: string, name: string, ...: value", ""},
        {"resource_start", ResourceSide::Client, "", ""},
        {"resource_stop", ResourceSide::Client, "", ""},
        {"state_changed", ResourceSide::Client, "bag: integer, key: string, value: value", ""},
        {"object_state_changed", ResourceSide::Client, "object: integer, key: string, value: value", ""},
    };
    return registry;
}

bool IsResourceApiFunction(const ResourceFunctionSpec& spec) {
    return std::string_view(spec.name).substr(0, kResourceApiFunctionPrefix.size()) ==
           kResourceApiFunctionPrefix;
}

const char* ResourceSideName(ResourceSide side) {
    return side == ResourceSide::Server ? "server" : "client";
}

std::string GenerateLuaContract() {
    std::string out =
        "-- PrisonMP resource API contract v1. Generated from ResourceFunctionRegistry; do not edit.\n"
        "-- Sandbox limits: " +
        std::to_string(kLuaMemoryLimitBytes / (1024 * 1024)) + " MiB Lua memory and " +
        std::to_string(kLuaInstructionLimit) +
        " instructions per invocation.\n"
        "-- Resource events are named '<resource>:<event>' and carry up to " +
        std::to_string(kMaxScriptArgs) +
        " values: nil, boolean, integer, number, string or table.\n\n";
    for (const ResourceFunctionSpec& spec : ResourceFunctionRegistry()) {
        out += "--@api side=";
        out += ResourceSideName(spec.side);
        out += IsResourceApiFunction(spec) ? " kind=function" : " kind=event";
        out += " name=";
        out += spec.name;
        out += " args=(";
        out += spec.arguments;
        out += ") permission=";
        out += spec.permission[0] == '\0' ? "none" : spec.permission;
        out += "\n";
    }
    return out;
}

} // namespace prisonmp
