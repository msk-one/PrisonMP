#include "test_support.h"

#include "game_resources.h"
#include "resource_manager.h"

#include "prisonmp/lua_runtime.h"
#include "prisonmp/protocol.h"
#include "prisonmp/script_value.h"
#include "prisonmp/simulator_eval.h"

#include <cmath>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

// Scripting basics: table payloads, script events both ways, state bags,
// game events and world reads, from the codec up to the server's resource
// manager and the client resource host.

namespace {

using prisonmp::ClientResourceActions;
using prisonmp::ClientResourceHost;
using prisonmp::LuaCallbacks;
using prisonmp::LuaRuntime;
using prisonmp::ResourceHostActions;
using prisonmp::ResourceManager;
using prisonmp::ResourcePackage;
using prisonmp::ResourceSide;
using prisonmp::ScriptEvent;
using prisonmp::kMaxScriptArgs;
using prisonmp::kMaxSimulatorEvalSourceBytes;
using prisonmp::kSimulatorEvalName;
using prisonmp::MakeSimulatorEval;
using prisonmp::MakeSimulatorResult;
using prisonmp::ParseSimulatorEval;
using prisonmp::ParseSimulatorResult;
using prisonmp::ScriptValue;
using prisonmp::ScriptValueType;
using prisonmp::StateBagChange;
using prisonmp::ScriptInteger;
using prisonmp::ScriptNil;
using prisonmp::ScriptString;

ScriptValue Number(double value) {
    ScriptValue out;
    out.type = ScriptValueType::Number;
    out.numberValue = value;
    return out;
}

ScriptValue Bool(bool value) {
    ScriptValue out;
    out.type = ScriptValueType::Bool;
    out.boolValue = value;
    return out;
}

ScriptValue Table(std::vector<std::pair<ScriptValue, ScriptValue>> entries) {
    ScriptValue out;
    out.type = ScriptValueType::Table;
    for (auto& entry : entries) {
        out.tableKeys.push_back(std::move(entry.first));
        out.tableValues.push_back(std::move(entry.second));
    }
    return out;
}

const ScriptValue* Field(const ScriptValue& table, const ScriptValue& key) {
    for (size_t i = 0; i < table.tableKeys.size(); ++i) {
        const ScriptValue& candidate = table.tableKeys[i];
        if (candidate.type == key.type && candidate.integerValue == key.integerValue &&
            candidate.stringValue == key.stringValue) {
            return &table.tableValues[i];
        }
    }
    return nullptr;
}

bool SameValue(const ScriptValue& a, const ScriptValue& b) {
    if (a.type != b.type) {
        return false;
    }
    switch (a.type) {
    case ScriptValueType::Bool:
        return a.boolValue == b.boolValue;
    case ScriptValueType::Integer:
        return a.integerValue == b.integerValue;
    case ScriptValueType::Number:
        return a.numberValue == b.numberValue;
    case ScriptValueType::String:
        return a.stringValue == b.stringValue;
    case ScriptValueType::Nil:
        return true;
    case ScriptValueType::Table:
        if (a.tableKeys.size() != b.tableKeys.size()) {
            return false;
        }
        for (size_t i = 0; i < a.tableKeys.size(); ++i) {
            const ScriptValue* other = Field(b, a.tableKeys[i]);
            if (other == nullptr || !SameValue(a.tableValues[i], *other)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

ScriptValue Nested(size_t depth) {
    ScriptValue value = ScriptInteger(1);
    for (size_t i = 0; i < depth; ++i) {
        value = Table({{ScriptInteger(1), value}});
    }
    return value;
}

std::vector<uint8_t> Bytes(const std::string& text) {
    return std::vector<uint8_t>(text.begin(), text.end());
}

// Records everything a runtime asks of its host; state is one shared map.
struct Host {
    std::vector<std::string> logs;
    std::vector<std::pair<std::string, int32_t>> clientEvents;
    std::vector<std::vector<ScriptValue>> clientArgs;
    std::vector<std::string> serverEvents;
    std::vector<std::vector<ScriptValue>> serverArgs;
    std::vector<std::string> localEvents;
    std::map<std::pair<uint16_t, std::string>, ScriptValue> state;
    int checkpoints = 0;
    ScriptValue worldValue = Number(50035.0);
    std::vector<std::pair<std::string, std::string>> simulatorEvals;
    std::vector<std::string> ui;
};

LuaRuntime MakeRuntime(const std::string& source, Host& host, ResourceSide side,
                       std::vector<std::string> permissions = {}) {
    ResourcePackage package;
    package.name = "test";
    package.version = 1;
    package.permissions = std::move(permissions);
    if (side == ResourceSide::Server) {
        package.serverSource = Bytes(source);
    } else {
        package.clientSource = Bytes(source);
    }
    LuaCallbacks callbacks;
    callbacks.log = [&host](const std::string& message) { host.logs.push_back(message); };
    callbacks.triggerClient = [&host](const std::string& name, int32_t target, const std::vector<ScriptValue>& args) {
        host.clientEvents.emplace_back(name, target);
        host.clientArgs.push_back(args);
        return true;
    };
    callbacks.triggerServer = [&host](const std::string& name, const std::vector<ScriptValue>& args) {
        host.serverEvents.push_back(name);
        host.serverArgs.push_back(args);
        return true;
    };
    callbacks.triggerLocal = [&host](const std::string& name, const std::vector<ScriptValue>&) {
        host.localEvents.push_back(name);
    };
    callbacks.setState = [&host](uint16_t bag, const std::string& key, const ScriptValue& value) {
        if (value.type == ScriptValueType::Nil) {
            host.state.erase({bag, key});
        } else {
            host.state[{bag, key}] = value;
        }
        return true;
    };
    callbacks.getState = [&host](uint16_t bag, const std::string& key, ScriptValue& out) {
        const auto it = host.state.find({bag, key});
        if (it == host.state.end()) {
            return false;
        }
        out = it->second;
        return true;
    };
    callbacks.query = [&host](const std::string& kind, const ScriptValue& argument, ScriptValue& out) {
        if (kind == "players") {
            out = Table({{ScriptInteger(1), ScriptInteger(1)}, {ScriptInteger(2), ScriptInteger(3)}});
            return true;
        }
        if (kind == "worldValue" && argument.type == ScriptValueType::String &&
            argument.stringValue == "Finance.Balance") {
            out = host.worldValue;
            return true;
        }
        return false;
    };
    callbacks.requestCheckpoint = [&host]() {
        ++host.checkpoints;
        return true;
    };
    callbacks.simulatorEval = [&host](const std::string& source, const std::string& resultEvent) {
        host.simulatorEvals.emplace_back(source, resultEvent);
        return true;
    };
    if (side == ResourceSide::Client) {
        callbacks.uiPanel = [&host](const std::string& id, const ScriptValue& spec, std::string& error) {
            if (id == "bad") {
                error = "bad panel";
                return false;
            }
            host.ui.push_back("panel " + id + " " + std::to_string(spec.tableKeys.size()));
            return true;
        };
        callbacks.uiRemove = [&host](const std::string& id) {
            host.ui.push_back("remove " + id);
            return id == "main";
        };
        callbacks.notify = [&host](const std::string& text, int32_t seconds, std::string&) {
            host.ui.push_back("notify " + text + " " + std::to_string(seconds));
            return true;
        };
    }
    return LuaRuntime(side, std::move(package), std::move(callbacks));
}

std::string StartError(const std::string& source, ResourceSide side, std::vector<std::string> permissions = {}) {
    Host host;
    LuaRuntime runtime = MakeRuntime(source, host, side, std::move(permissions));
    std::string error;
    Check(!runtime.Start(error));
    return error;
}

bool Contains(const std::string& text, const std::string& fragment) {
    return text.find(fragment) != std::string::npos;
}

ResourcePackage Package(const std::string& name, const std::string& server, const std::string& client = {}) {
    ResourcePackage package;
    package.name = name;
    package.version = 1;
    package.serverSource = Bytes(server);
    package.clientSource = Bytes(client);
    return package;
}

} // namespace

PRISONMP_TEST(script_args_round_trip_nested_tables) {
    const std::vector<ScriptValue> args = {
        Table({{ScriptString("name"), ScriptString("warden")},
               {ScriptString("list"), Table({{ScriptInteger(1), ScriptInteger(10)}, {ScriptInteger(2), Bool(true)}})},
               {ScriptString("rate"), Number(2.5)}}),
        ScriptNil(),
        ScriptInteger(-7),
    };
    std::vector<uint8_t> encoded;
    Check(prisonmp::EncodeScriptArgs(args, encoded));
    std::vector<ScriptValue> decoded;
    Check(prisonmp::DecodeScriptArgs(encoded.data(), encoded.size(), decoded));
    Check(decoded.size() == args.size());
    for (size_t i = 0; i < args.size(); ++i) {
        Check(SameValue(args[i], decoded[i]));
    }
    Check(!prisonmp::DecodeScriptArgs(encoded.data(), encoded.size() - 1, decoded));
    std::vector<uint8_t> trailing = encoded;
    trailing.push_back(0);
    Check(!prisonmp::DecodeScriptArgs(trailing.data(), trailing.size(), decoded));
}

PRISONMP_TEST(script_args_enforce_bounds) {
    std::vector<uint8_t> encoded;
    Check(prisonmp::EncodeScriptArgs({Nested(prisonmp::kMaxScriptPayloadDepth)}, encoded));
    Check(!prisonmp::EncodeScriptArgs({Nested(prisonmp::kMaxScriptPayloadDepth + 1)}, encoded));
    Check(!prisonmp::EncodeScriptArgs(std::vector<ScriptValue>(prisonmp::kMaxScriptArgs + 1, ScriptInteger(1)), encoded));
    Check(prisonmp::EncodeScriptArgs({ScriptString(std::string(prisonmp::kMaxScriptPayloadStringBytes, 'a'))}, encoded));
    Check(!prisonmp::EncodeScriptArgs({ScriptString(std::string(prisonmp::kMaxScriptPayloadStringBytes + 1, 'a'))},
                                      encoded));
    Check(!prisonmp::EncodeScriptArgs({Number(std::numeric_limits<double>::quiet_NaN())}, encoded));
    Check(!prisonmp::EncodeScriptArgs({Number(std::numeric_limits<double>::infinity())}, encoded));
    Check(!prisonmp::EncodeScriptArgs({Table({{Bool(true), ScriptInteger(1)}})}, encoded));
    std::vector<std::pair<ScriptValue, ScriptValue>> wide;
    for (int64_t i = 0; i <= static_cast<int64_t>(prisonmp::kMaxScriptTableEntries); ++i) {
        wide.emplace_back(ScriptInteger(i), ScriptInteger(i));
    }
    Check(!prisonmp::EncodeScriptArgs({Table(wide)}, encoded));
    std::vector<ScriptValue> big;
    for (int i = 0; i < 4; ++i) {
        big.push_back(ScriptString(std::string(prisonmp::kMaxScriptPayloadStringBytes, 'b')));
    }
    Check(!prisonmp::EncodeScriptArgs(big, encoded));
    // Config and legacy values never carry the new types.
    std::vector<uint8_t> legacy;
    Check(!prisonmp::EncodeScriptValue(Number(1.0), legacy));
    Check(!prisonmp::EncodeScriptValue(ScriptNil(), legacy));
}

PRISONMP_TEST(script_event_and_state_messages_round_trip) {
    for (const char* good : {"a:b", "my-res.v2:evt_1", "world_rules:speed"}) {
        Check(prisonmp::IsScriptEventName(good));
    }
    for (const char* bad : {"ab", ":b", "a:", "a:b c", "res:ev-t", "a:b:c"}) {
        Check(!prisonmp::IsScriptEventName(bad));
    }
    ScriptEvent event;
    event.actorId = 3;
    event.name = "shop:buy";
    event.args = {ScriptString("bed"), Table({{ScriptString("count"), ScriptInteger(2)}})};
    const std::vector<uint8_t> bytes = prisonmp::EncodeScriptEvent(event);
    Check(!bytes.empty() && bytes[0] == 26);
    ScriptEvent decoded;
    Check(prisonmp::DecodeScriptEvent(bytes.data(), bytes.size(), decoded));
    Check(decoded.actorId == 3 && decoded.name == "shop:buy" && decoded.args.size() == 2);
    Check(SameValue(decoded.args[1], event.args[1]));
    Check(!prisonmp::DecodeScriptEvent(bytes.data(), bytes.size() - 1, decoded));
    event.name = "nobody";
    Check(prisonmp::EncodeScriptEvent(event).empty());

    StateBagChange change;
    change.bag = 2;
    change.key = "role";
    change.present = true;
    change.value = ScriptString("guard");
    const std::vector<uint8_t> stateBytes = prisonmp::EncodeStateBagChange(change);
    Check(!stateBytes.empty() && stateBytes[0] == 27);
    StateBagChange decodedChange;
    Check(prisonmp::DecodeStateBagChange(stateBytes.data(), stateBytes.size(), decodedChange));
    Check(decodedChange.bag == 2 && decodedChange.key == "role" && decodedChange.present &&
          decodedChange.value.stringValue == "guard");
    StateBagChange clear;
    clear.bag = 2;
    const std::vector<uint8_t> clearBytes = prisonmp::EncodeStateBagChange(clear);
    Check(prisonmp::DecodeStateBagChange(clearBytes.data(), clearBytes.size(), decodedChange));
    Check(decodedChange.key.empty() && !decodedChange.present);
    clear.present = true;
    Check(prisonmp::EncodeStateBagChange(clear).empty());
    change.bag = prisonmp::kMaxActorId + 1;
    Check(prisonmp::EncodeStateBagChange(change).empty());
    change.bag = 0;
    change.value = ScriptNil();
    const std::vector<uint8_t> nilBytes = prisonmp::EncodeStateBagChange(change);
    Check(nilBytes.empty() || !prisonmp::DecodeStateBagChange(nilBytes.data(), nilBytes.size(), decodedChange));
}

PRISONMP_TEST(lua_trigger_client_marshals_tables_and_targets) {
    Host host;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('resource_start', function()\n"
        "  prisonmp.triggerClient('test:go', 2, {a = 1, b = {true, 'x'}}, 1.5)\n"
        "  prisonmp.triggerClient('other:all', -1)\n"
        "end)\n",
        host, ResourceSide::Server);
    std::string error;
    Check(runtime.Start(error));
    Check(host.clientEvents.size() == 2);
    Check(host.clientEvents[0].first == "test:go" && host.clientEvents[0].second == 2);
    Check(host.clientEvents[1].first == "other:all" && host.clientEvents[1].second == -1);
    const std::vector<ScriptValue>& args = host.clientArgs[0];
    Check(args.size() == 2 && args[0].type == ScriptValueType::Table && args[1].type == ScriptValueType::Number);
    const ScriptValue* b = Field(args[0], ScriptString("b"));
    Check(b != nullptr && b->type == ScriptValueType::Table);
    const ScriptValue* second = Field(*b, ScriptInteger(2));
    Check(second != nullptr && second->stringValue == "x");

    for (const char* source : {"prisonmp.triggerClient('test:go', 0)", "prisonmp.triggerClient('test:go', 9)",
                               "prisonmp.triggerClient('bad', 1)", "prisonmp.triggerClient('test:go', 1, print)",
                               "local t = {} t[1.5] = 1 prisonmp.triggerClient('test:go', 1, t)",
                               "for i = 1, 65 do prisonmp.triggerClient('test:go', 1) end"}) {
        StartError(source, ResourceSide::Server);
    }
}

PRISONMP_TEST(lua_handlers_receive_tables_and_can_veto) {
    Host host;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('test:evt', function(actor, data) prisonmp.log(actor .. ' ' .. data.item .. ' ' .. #data.list) end)\n"
        "prisonmp.on('chat_message', function(actor, text) if text == 'blocked' then return false end end)\n",
        host, ResourceSide::Server);
    std::string error;
    Check(runtime.Start(error));
    const ScriptValue data = Table({{ScriptString("item"), ScriptString("bed")},
                                    {ScriptString("list"), Table({{ScriptInteger(1), ScriptInteger(4)},
                                                                  {ScriptInteger(2), ScriptInteger(5)}})}});
    Check(runtime.Call("test:evt", {ScriptInteger(3), data}, error));
    Check(host.logs == std::vector<std::string>{"3 bed 2"});
    bool vetoed = false;
    Check(runtime.Call("chat_message", {ScriptInteger(1), ScriptString("hello")}, error, &vetoed));
    Check(!vetoed);
    Check(runtime.Call("chat_message", {ScriptInteger(1), ScriptString("blocked")}, error, &vetoed));
    Check(vetoed);
}

PRISONMP_TEST(lua_client_events_stay_in_their_resource) {
    Host host;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('resource_start', function() prisonmp.triggerServer('test:hello', {n = 1}, 'x') end)\n",
        host, ResourceSide::Client);
    std::string error;
    Check(runtime.Start(error));
    Check(host.serverEvents == std::vector<std::string>{"test:hello"});
    Check(host.serverArgs[0].size() == 2 && host.serverArgs[0][1].stringValue == "x");
    Check(Contains(StartError("prisonmp.triggerServer('other:hello')", ResourceSide::Client), "test:<event>"));
    StartError("prisonmp.triggerClient('test:x', 1)", ResourceSide::Client);
    StartError("prisonmp.triggerServer('test:x')", ResourceSide::Server);
}

PRISONMP_TEST(lua_state_bags_use_entity_state) {
    Host host;
    LuaRuntime server = MakeRuntime(
        "prisonmp.on('resource_start', function()\n"
        "  GlobalState.round = 3\n"
        "  Player(2).state.role = 'guard'\n"
        "  prisonmp.log(GlobalState.round .. ' ' .. Player(2).state.role .. ' ' .. tostring(GlobalState.none))\n"
        "  GlobalState.round = nil\n"
        "end)\n",
        host, ResourceSide::Server);
    std::string error;
    Check(server.Start(error));
    Check(host.logs == std::vector<std::string>{"3 guard nil"});
    Check(host.state.count({static_cast<uint16_t>(0), std::string("round")}) == 0);
    Check(host.state.count({static_cast<uint16_t>(2), std::string("role")}) == 1);

    LuaRuntime client = MakeRuntime(
        "prisonmp.on('resource_start', function() prisonmp.log(Player(2).state.role) end)\n", host,
        ResourceSide::Client);
    Check(client.Start(error));
    Check(host.logs.back() == "guard");
    Check(Contains(StartError("GlobalState.round = 1", ResourceSide::Client), "read-only"));
    StartError("prisonmp.setPlayerState(0, 'k', 1)", ResourceSide::Server);
    StartError("prisonmp.setGlobalState('', 1)", ResourceSide::Server);
    StartError("prisonmp.setGlobalState('k', function() end)", ResourceSide::Server);
}

PRISONMP_TEST(lua_world_reads_queries_and_checkpoint_permission) {
    Host host;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('resource_start', function()\n"
        "  local players = prisonmp.getPlayers()\n"
        "  prisonmp.log(#players .. ' ' .. players[2])\n"
        "  prisonmp.log(tostring(prisonmp.worldValue('Finance.Balance')))\n"
        "  prisonmp.log(tostring(prisonmp.worldValue('Nope')))\n"
        "  prisonmp.log(tostring(prisonmp.checkpoint()))\n"
        "end)\n",
        host, ResourceSide::Server, {"world.checkpoint"});
    std::string error;
    Check(runtime.Start(error));
    Check(host.logs == std::vector<std::string>({"2 3", "50035.0", "nil", "true"}));
    Check(host.checkpoints == 1);
    Check(Contains(StartError("prisonmp.checkpoint()", ResourceSide::Server), "world.checkpoint"));
}

PRISONMP_TEST(lua_client_ui_calls_reach_the_host) {
    Host host;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('resource_start', function()\n"
        "  prisonmp.log(tostring(prisonmp.uiPanel('main', {title = 'Shop', lines = {'a'}})))\n"
        "  prisonmp.log(tostring(prisonmp.uiRemove('main')) .. ' ' .. tostring(prisonmp.uiRemove('gone')))\n"
        "  prisonmp.log(tostring(prisonmp.notify('Hi')) .. ' ' .. tostring(prisonmp.notify('Long', 12)))\n"
        "end)\n",
        host, ResourceSide::Client);
    std::string error;
    Check(runtime.Start(error));
    Check(host.logs == std::vector<std::string>({"true", "true false", "true true"}));
    Check(host.ui == std::vector<std::string>({"panel main 2", "remove main", "remove gone", "notify Hi 5",
                                               "notify Long 12"}));
    Check(Contains(StartError("prisonmp.uiPanel('bad', {title = 'x'})", ResourceSide::Client), "bad panel"));
    Check(Contains(StartError("prisonmp.uiPanel('main', 'x')", ResourceSide::Client), "table"));
    Check(Contains(StartError("prisonmp.uiPanel('main', {title = 'x'})", ResourceSide::Server), "nil"));
}

PRISONMP_TEST(simulator_eval_wire_round_trip_and_bounds) {
    const std::string source(5000, 'x');
    ScriptEvent request;
    Check(MakeSimulatorEval(7, source, request));
    Check(request.name == kSimulatorEvalName && request.args.size() == 3);
    Check(!EncodeScriptEvent(request).empty());
    uint32_t id = 0;
    std::string parsed;
    Check(ParseSimulatorEval(request, id, parsed) && id == 7 && parsed == source);
    Check(!MakeSimulatorEval(0, "return 1", request));
    Check(!MakeSimulatorEval(1, "", request));
    Check(!MakeSimulatorEval(1, std::string(kMaxSimulatorEvalSourceBytes + 1, 'x'), request));
    Check(MakeSimulatorEval(1, std::string(kMaxSimulatorEvalSourceBytes, 'x'), request));
    Check(!EncodeScriptEvent(request).empty());
    ScriptEvent bad = request;
    bad.args[1] = ScriptInteger(3);
    Check(!ParseSimulatorEval(bad, id, parsed));
    bad = request;
    bad.args[0] = ScriptInteger(0);
    Check(!ParseSimulatorEval(bad, id, parsed));

    ScriptValue ok;
    ok.type = ScriptValueType::Bool;
    ok.boolValue = true;
    std::vector<ScriptValue> values{ok};
    for (int i = 0; i < 15; ++i) {
        values.push_back(ScriptString(std::string(4000, static_cast<char>('a' + i))));
    }
    const ScriptEvent result = MakeSimulatorResult(9, values);
    Check(result.args.size() >= 4 && result.args.size() <= kMaxScriptArgs);
    Check(!EncodeScriptEvent(result).empty());
    std::vector<ScriptValue> back;
    Check(ParseSimulatorResult(result, id, back) && id == 9);
    Check(back[0].type == ScriptValueType::Bool && back[0].boolValue);
    Check(back[1].stringValue == values[1].stringValue);
    const ScriptEvent failure = MakeSimulatorResult(4, {});
    Check(ParseSimulatorResult(failure, id, back) && id == 4 && back.size() == 1 && !back[0].boolValue);
    bad = result;
    bad.args[1] = ScriptInteger(1);
    Check(!ParseSimulatorResult(bad, id, back));
    bad = result;
    bad.name = kSimulatorEvalName;
    Check(!ParseSimulatorResult(bad, id, back));

    prisonmp::ResourceDescriptor descriptor;
    std::string error;
    Check(!prisonmp::ParseResourceDescriptor("manifest_version=1\nname=prisonmp\nversion=1\nserver=server.lua\n",
                                             descriptor, error));
    Check(Contains(error, "reserved"));
}

PRISONMP_TEST(lua_simulator_eval_needs_world_edit_and_own_result_event) {
    Host host;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('resource_start', function()\n"
        "  prisonmp.log(tostring(prisonmp.simulatorEval('return Object.Spawn', 'test:done')))\n"
        "end)\n",
        host, ResourceSide::Server, {"world.edit"});
    std::string error;
    Check(runtime.Start(error));
    Check(host.logs == std::vector<std::string>({"true"}));
    Check(host.simulatorEvals.size() == 1);
    Check(host.simulatorEvals[0].first == "return Object.Spawn" && host.simulatorEvals[0].second == "test:done");
    Check(Contains(StartError("prisonmp.simulatorEval('return 1', 'test:done')", ResourceSide::Server), "world.edit"));
    Check(Contains(StartError("prisonmp.simulatorEval('return 1', 'other:done')", ResourceSide::Server, {"world.edit"}),
                   "test:<event>"));
    Check(Contains(StartError("prisonmp.simulatorEval(string.rep('x', 8193), 'test:done')", ResourceSide::Server,
                              {"world.edit"}),
                   "over 8192 bytes"));
    Check(Contains(StartError("prisonmp.simulatorEval('return 1', 'test:done')", ResourceSide::Client), "nil"));
}

PRISONMP_TEST(resource_manager_routes_events_state_and_game_events) {
    std::vector<std::pair<int32_t, ScriptEvent>> sent;
    std::vector<StateBagChange> changes;
    std::vector<std::string> logs;
    std::vector<uint16_t> ready = {1, 2};
    ResourceManager manager({
        Package("shop",
                "prisonmp.on('shop:buy', function(actor, item)\n"
                "  Player(actor).state.item = item\n"
                "  GlobalState.sales = (GlobalState.sales or 0) + 1\n"
                "  prisonmp.trigger('audit:sale', actor, item)\n"
                "  prisonmp.triggerClient('shop:bought', actor, {item = item})\n"
                "end)\n"
                "prisonmp.on('chat_message', function(actor, text) return text ~= 'spam' end)\n"),
        Package("audit",
                "prisonmp.on('audit:sale', function(actor, item) prisonmp.log('sale ' .. actor .. ' ' .. item) end)\n"
                "prisonmp.on('player_left', function(actor) prisonmp.log('left ' .. actor) end)\n"
                "prisonmp.on('simulator_elected', function(actor) prisonmp.log('elected ' .. actor) end)\n"),
    });
    ResourceHostActions actions;
    actions.log = [&logs](const std::string& line) { logs.push_back(line); };
    actions.readyActors = [&ready] { return ready; };
    actions.sendScriptEvent = [&sent](int32_t target, const ScriptEvent& event) {
        sent.emplace_back(target, event);
        return true;
    };
    actions.sendStateChange = [&changes](const StateBagChange& change) { changes.push_back(change); };
    manager.Attach(std::move(actions));
    manager.StartAll();

    ScriptEvent buy;
    buy.name = "shop:buy";
    buy.args = {ScriptString("bed")};
    Check(manager.OnClientEvent(2, buy));
    ScriptEvent unknown;
    unknown.name = "ghost:buy";
    Check(!manager.OnClientEvent(2, unknown));

    Check(sent.size() == 1 && sent[0].first == 2 && sent[0].second.name == "shop:bought");
    Check(changes.size() == 2 && changes[0].bag == 2 && changes[0].key == "item" && changes[1].bag == 0);
    const auto has = [&logs](const std::string& fragment) {
        for (const std::string& line : logs) {
            if (Contains(line, fragment)) {
                return true;
            }
        }
        return false;
    };
    Check(has("message=sale 2 bed"));

    const std::vector<StateBagChange> snapshot = manager.StateSnapshot();
    Check(snapshot.size() == 2);

    Check(manager.OnChatMessage(1, "hello"));
    Check(!manager.OnChatMessage(1, "spam"));

    manager.OnGameEvent("simulator_elected", {ScriptInteger(1)});
    Check(has("message=elected 1"));

    manager.OnPlayerLeft(2);
    Check(has("message=left 2"));
    Check(changes.back().bag == 2 && changes.back().key.empty() && !changes.back().present);
    Check(manager.StateSnapshot().size() == 1);

    ready = {1};
    ScriptEvent late;
    late.name = "shop:buy";
    late.args = {ScriptString("desk")};
    Check(manager.OnClientEvent(2, late));
    Check(has("resource-failed") == false);
    manager.StopAll();
}

PRISONMP_TEST(object_state_is_kept_sent_and_snapshotted) {
    std::vector<std::pair<int32_t, ScriptEvent>> sent;
    std::vector<std::string> logs;
    ResourceManager manager({
        Package("tags",
                "prisonmp.on('resource_start', function()\n"
                "  Entity(4748136).state.wanted = true\n"
                "  prisonmp.setObjectState(4748136, 'gang', 'red')\n"
                "  prisonmp.log('read ' .. tostring(Entity(4748136).state.gang) .. ' ' .. tostring(prisonmp.getObjectState(1, 'gang')))\n"
                "  prisonmp.setObjectState(4748136, 'wanted', nil)\n"
                "  prisonmp.log('bad ' .. tostring(pcall(prisonmp.setObjectState, 0, 'k', 1)))\n"
                "end)\n"),
    });
    ResourceHostActions actions;
    actions.log = [&logs](const std::string& line) { logs.push_back(line); };
    actions.readyActors = [] { return std::vector<uint16_t>{1}; };
    actions.sendScriptEvent = [&sent](int32_t target, const ScriptEvent& event) {
        sent.emplace_back(target, event);
        return true;
    };
    manager.Attach(std::move(actions));
    manager.StartAll();
    const auto has = [&logs](const std::string& fragment) {
        for (const std::string& line : logs) {
            if (Contains(line, fragment)) {
                return true;
            }
        }
        return false;
    };
    Check(has("message=read red nil"));
    Check(has("message=bad false"));
    Check(sent.size() == 3);
    int64_t object = 0;
    std::string key;
    ScriptValue value;
    Check(sent[0].first == -1 && prisonmp::ParseObjectStateEvent(sent[0].second, object, key, value));
    Check(object == 4748136 && key == "wanted" && value.type == ScriptValueType::Bool);
    Check(prisonmp::ParseObjectStateEvent(sent[2].second, object, key, value) && key == "wanted" &&
          value.type == ScriptValueType::Nil);
    const std::vector<ScriptEvent> snapshot = manager.ObjectStateSnapshot();
    Check(snapshot.size() == 1 && prisonmp::ParseObjectStateEvent(snapshot[0], object, key, value) && key == "gang" &&
          value.stringValue == "red");
    std::vector<uint8_t> wire = prisonmp::EncodeScriptEvent(snapshot[0]);
    ScriptEvent decoded;
    Check(prisonmp::DecodeScriptEvent(wire.data(), wire.size(), decoded) &&
          prisonmp::ParseObjectStateEvent(decoded, object, key, value) && value.stringValue == "red");
    ScriptEvent forged = prisonmp::MakeObjectStateEvent(0, "gang", ScriptString("red"));
    Check(!prisonmp::ParseObjectStateEvent(forged, object, key, value));
    manager.StopAll();
}

PRISONMP_TEST(client_resource_host_applies_state_and_script_events) {
    std::vector<std::string> logs;
    std::vector<ScriptEvent> outgoing;
    ClientResourceHost host(ClientResourceActions{
        [&logs](const std::string& line) { logs.push_back(line); },
        [](int32_t) {},
        [&outgoing](const ScriptEvent& event) {
            outgoing.push_back(event);
            return true;
        },
        []() { return static_cast<uint16_t>(3); },
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr});
    prisonmp::VerifiedResource resource;
    resource.name = "shop";
    resource.version = 1;
    const std::string client =
        "prisonmp.on('resource_start', function() prisonmp.triggerServer('shop:hello', prisonmp.getLocalActor()) end)\n"
        "prisonmp.on('shop:bought', function(data) prisonmp.log('bought ' .. data.item) end)\n"
        "prisonmp.on('state_changed', function(bag, key, value) prisonmp.log('state ' .. bag .. ' ' .. key .. ' ' .. tostring(value)) end)\n"
        "prisonmp.on('object_state_changed', function(object, key, value) prisonmp.log('object ' .. object .. ' ' .. key .. ' ' .. tostring(value) .. ' ' .. tostring(Entity(object).state[key])) end)\n";
    resource.clientSource = Bytes(client);
    host.SetResources({resource});
    prisonmp::ResourceEvent start;
    start.resource = "shop";
    start.kind = prisonmp::ResourceEventKind::Start;
    std::string error;
    Check(host.OnEvent(start, error));
    Check(outgoing.size() == 1 && outgoing[0].name == "shop:hello" && outgoing[0].args[0].integerValue == 3);

    ScriptEvent bought;
    bought.name = "shop:bought";
    bought.args = {Table({{ScriptString("item"), ScriptString("bed")}})};
    host.OnScriptEvent(bought);

    StateBagChange change;
    change.bag = 0;
    change.key = "sales";
    change.present = true;
    change.value = ScriptInteger(4);
    host.OnStateChange(change);
    StateBagChange clear;
    clear.bag = 0;
    host.OnStateChange(clear);

    const auto has = [&logs](const std::string& fragment) {
        for (const std::string& line : logs) {
            if (Contains(line, fragment)) {
                return true;
            }
        }
        return false;
    };
    Check(has("message=bought bed"));
    Check(has("message=state 0 sales 4"));
    Check(has("message=state 0 sales nil"));

    host.OnScriptEvent(prisonmp::MakeObjectStateEvent(4748136, "gang", ScriptString("red")));
    Check(has("message=object 4748136 gang red red"));
    host.OnScriptEvent(prisonmp::MakeObjectStateEvent(4748136, "gang", prisonmp::ScriptNil()));
    Check(has("message=object 4748136 gang nil nil"));
}

PRISONMP_TEST(simulator_game_events_round_trip_and_reject_unknown) {
    prisonmp::ScriptEvent event =
        prisonmp::MakeSimulatorGameEvent("hour_changed", {prisonmp::ScriptInteger(3), prisonmp::ScriptInteger(14)});
    std::string name;
    std::vector<prisonmp::ScriptValue> values;
    Check(prisonmp::ParseSimulatorGameEvent(event, name, values));
    Check(name == "hour_changed" && values.size() == 2 && values[1].integerValue == 14);
    std::vector<uint8_t> wire = prisonmp::EncodeScriptEvent(event);
    prisonmp::ScriptEvent decoded;
    Check(prisonmp::DecodeScriptEvent(wire.data(), wire.size(), decoded));
    Check(prisonmp::ParseSimulatorGameEvent(decoded, name, values));
    Check(prisonmp::IsSimulatorGameEvent("day_changed"));
    Check(!prisonmp::IsSimulatorGameEvent("chat_message"));
    Check(!prisonmp::ParseSimulatorGameEvent(prisonmp::MakeSimulatorGameEvent("chat_message", {}), name, values));
    Check(!prisonmp::ParseSimulatorGameEvent(prisonmp::MakeSimulatorGameEvent("day_changed", {}), name, values));
    Check(!prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("day_changed", {prisonmp::ScriptString("2")}), name, values));
    Check(!prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("day_changed", {prisonmp::ScriptInteger(-1)}), name, values));
    prisonmp::ScriptValue quantity;
    quantity.type = prisonmp::ScriptValueType::Number;
    quantity.numberValue = 2.5;
    Check(prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("misconduct", {prisonmp::ScriptInteger(123000),
                                                        prisonmp::ScriptString("EscapeAttempt"), quantity,
                                                        quantity, prisonmp::ScriptInteger(-1)}),
        name, values));
    Check(name == "misconduct" && values[1].stringValue == "EscapeAttempt" && values.size() == 5);
    Check(!prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("misconduct", {prisonmp::ScriptInteger(1),
                                                        prisonmp::ScriptString("Escape Attempt"), quantity,
                                                        quantity, quantity}),
        name, values));
    Check(!prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("misconduct", {prisonmp::ScriptInteger(1),
                                                        prisonmp::ScriptString("Murder"), quantity}),
        name, values));
    quantity.numberValue = std::numeric_limits<double>::infinity();
    Check(!prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("misconduct", {prisonmp::ScriptInteger(1),
                                                        prisonmp::ScriptString("Murder"), quantity, quantity,
                                                        quantity}),
        name, values));
    Check(prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("deaths_changed", {prisonmp::ScriptInteger(4)}), name, values));
    prisonmp::ScriptValue active;
    active.type = prisonmp::ScriptValueType::Bool;
    active.boolValue = true;
    Check(prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("riot_changed", {active, prisonmp::ScriptInteger(12)}), name, values));
    Check(name == "riot_changed" && values[0].boolValue && values[1].integerValue == 12);
    Check(!prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("lockdown_changed", {prisonmp::ScriptInteger(1)}), name, values));
    Check(prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("lockdown_changed", {active}), name, values));
    quantity.numberValue = 12.5;
    Check(prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("prisoner_escaped", {prisonmp::ScriptInteger(4748136), quantity, quantity}),
        name, values));
    Check(!prisonmp::ParseSimulatorGameEvent(
        prisonmp::MakeSimulatorGameEvent("prisoner_escaped", {active, quantity, quantity}), name, values));
}
