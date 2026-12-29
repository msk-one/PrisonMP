#include "test_support.h"

#include "prisonmp/lua_runtime.h"
#include "prisonmp/resource_api.h"

#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using prisonmp::LuaCallbacks;
using prisonmp::LuaRuntime;
using prisonmp::ResourcePackage;
using prisonmp::ResourceSide;
using prisonmp::ScriptValue;
using prisonmp::ScriptValueType;

struct Captured {
    std::vector<std::string> logs;
    std::vector<std::pair<std::string, ScriptValue>> emits;
    std::vector<int32_t> speeds;
    bool speedResult = true;
    bool throwOnLog = false;
    std::vector<std::pair<std::string, std::string>> evals;
    bool evalResult = true;
    uint64_t clock = 1000;
    std::vector<std::pair<std::string, ScriptValue>> controls;
    bool hasView = true;
};

ScriptValue Int(int64_t value) {
    ScriptValue out;
    out.type = ScriptValueType::Integer;
    out.integerValue = value;
    return out;
}

ScriptValue Bool(bool value) {
    ScriptValue out;
    out.type = ScriptValueType::Bool;
    out.boolValue = value;
    return out;
}

ScriptValue Str(const std::string& value) {
    ScriptValue out;
    out.type = ScriptValueType::String;
    out.stringValue = value;
    return out;
}

struct Options {
    ResourceSide side = ResourceSide::Server;
    std::vector<std::string> permissions;
    std::map<std::string, ScriptValue> config;
};

LuaRuntime MakeRuntime(const std::string& source, Captured& captured, const Options& options = {}) {
    ResourcePackage package;
    package.name = "test";
    package.version = 1;
    package.permissions = options.permissions;
    package.config = options.config;
    if (options.side == ResourceSide::Server) {
        package.serverSource.assign(source.begin(), source.end());
    } else {
        package.clientSource.assign(source.begin(), source.end());
    }
    LuaCallbacks callbacks;
    callbacks.log = [&captured](const std::string& message) {
        if (captured.throwOnLog) {
            throw std::runtime_error("log sink failed");
        }
        captured.logs.push_back(message);
    };
    callbacks.emit = [&captured](const std::string& name, const ScriptValue& value) {
        captured.emits.emplace_back(name, value);
    };
    callbacks.setGameSpeed = [&captured](int32_t speed) {
        captured.speeds.push_back(speed);
        return captured.speedResult;
    };
    callbacks.gameEval = [&captured](const std::string& source, const std::string& resultEvent) {
        captured.evals.emplace_back(source, resultEvent);
        return captured.evalResult;
    };
    callbacks.simulatorEval = callbacks.gameEval;
    callbacks.clockMs = [&captured]() { return captured.clock; };
    callbacks.control = [&captured](const std::string& kind, const ScriptValue& argument) {
        captured.controls.emplace_back(kind, argument);
        return true;
    };
    callbacks.query = [&captured](const std::string& kind, const ScriptValue&, ScriptValue& out) {
        if ((kind != "camera" && kind != "cursor") || !captured.hasView) {
            return false;
        }
        out.type = ScriptValueType::Table;
        out.tableKeys = {Str("x"), Str("y")};
        out.tableValues = {Int(kind == "camera" ? 40 : 12), Int(kind == "camera" ? 50 : 34)};
        return true;
    };
    return LuaRuntime(options.side, std::move(package), std::move(callbacks));
}

// Starts a runtime whose resource_start (or top-level chunk) must fail.
std::string StartError(const std::string& source, const Options& options = {}) {
    Captured captured;
    LuaRuntime runtime = MakeRuntime(source, captured, options);
    std::string error;
    Check(!runtime.Start(error));
    Check(!runtime.Running());
    Check(!error.empty());
    Check(error.size() <= prisonmp::kMaxLuaErrorBytes);
    return error;
}

bool Contains(const std::string& text, const std::string& fragment) {
    return text.find(fragment) != std::string::npos;
}

std::string ApiNames(ResourceSide side) {
    std::set<std::string> names;
    for (const prisonmp::ResourceFunctionSpec& spec : prisonmp::ResourceFunctionRegistry()) {
        const std::string name = spec.name;
        if (spec.side == side && name.rfind("prisonmp.", 0) == 0) {
            names.insert(name.substr(9));
        }
    }
    std::string out;
    for (const std::string& name : names) {
        out += (out.empty() ? "" : ",") + name;
    }
    return out;
}

} // namespace

PRISONMP_TEST(lua_runtime_reports_pinned_version) {
    Check(prisonmp::LuaRuntimeRelease() == "Lua 5.4.9");
    Check(prisonmp::LuaRuntimeVersionNumber() == 504);
    Captured captured;
    LuaRuntime runtime = MakeRuntime("prisonmp.log(_VERSION)", captured);
    std::string error;
    Check(runtime.Start(error));
    Check(captured.logs == std::vector<std::string>{"Lua 5.4"});
}

PRISONMP_TEST(lua_dispatches_lifecycle_and_resource_events) {
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('resource_start', function() prisonmp.log('started') end)\n"
        "prisonmp.on('player_ready', function(actor) prisonmp.log('ready ' .. actor) end)\n"
        "prisonmp.on('player_ready', function(actor) prisonmp.log('second ' .. actor) end)\n",
        captured);
    std::string error;
    Check(runtime.Start(error));
    Check(runtime.Running());
    Check(captured.logs == std::vector<std::string>{"started"});
    Check(runtime.Call("player_ready", {Int(3)}, error));
    Check(captured.logs == (std::vector<std::string>{"started", "ready 3", "second 3"}));
    Check(runtime.Call("resource_stop", {}, error));
    Check(runtime.Running());
}

PRISONMP_TEST(lua_marshals_bool_integer_string) {
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('test:echo', function(b, i, s)\n"
        "  prisonmp.emit('test:bool', b)\n"
        "  prisonmp.emit('test:int', i)\n"
        "  prisonmp.emit('test:str', s)\n"
        "  prisonmp.emit('test:types', math.type(i) .. ',' .. type(b) .. ',' .. type(s) .. ',' .. #s)\n"
        "end)\n",
        captured);
    std::string error;
    Check(runtime.Start(error));
    const std::string withNul("a\0b", 3);
    Check(runtime.Call("test:echo", {Bool(true), Int(-9007199254740993LL), Str(withNul)}, error));
    Check(captured.emits.size() == 4);
    Check(captured.emits[0].first == "test:bool");
    Check(captured.emits[0].second.type == ScriptValueType::Bool && captured.emits[0].second.boolValue);
    Check(captured.emits[1].first == "test:int");
    Check(captured.emits[1].second.type == ScriptValueType::Integer &&
          captured.emits[1].second.integerValue == -9007199254740993LL);
    Check(captured.emits[2].second.type == ScriptValueType::String &&
          captured.emits[2].second.stringValue == withNul);
    Check(captured.emits[3].second.stringValue == "integer,boolean,string,3");

    ScriptValue oversized = Str(std::string(prisonmp::kMaxScriptValueStringBytes + 1, 'x'));
    Check(!runtime.Call("test:echo", {Bool(false), Int(1), oversized}, error));
    Check(!runtime.Running());
}

PRISONMP_TEST(lua_config_access_is_declared_only) {
    Captured captured;
    Options options;
    options.config = {{"speed", Int(2)}, {"label", Str("night")}, {"fast", Bool(true)}};
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('resource_start', function()\n"
        "  prisonmp.emit('test:speed', prisonmp.getConfig('speed'))\n"
        "  prisonmp.emit('test:label', prisonmp.getConfig('label'))\n"
        "  prisonmp.emit('test:fast', prisonmp.getConfig('fast'))\n"
        "  prisonmp.emit('test:missing', prisonmp.getConfig('nope') == nil)\n"
        "end)\n",
        captured, options);
    std::string error;
    Check(runtime.Start(error));
    Check(captured.emits.size() == 4);
    Check(captured.emits[0].second.integerValue == 2);
    Check(captured.emits[1].second.stringValue == "night");
    Check(captured.emits[2].second.type == ScriptValueType::Bool && captured.emits[2].second.boolValue);
    Check(captured.emits[3].second.boolValue);

    Captured clientCaptured;
    Options client;
    client.side = ResourceSide::Client;
    client.config = options.config;
    LuaRuntime clientRuntime = MakeRuntime(
        "prisonmp.log(tostring(prisonmp.getConfig == nil and prisonmp.emit == nil))", clientCaptured, client);
    Check(clientRuntime.Start(error));
    Check(clientCaptured.logs == std::vector<std::string>{"true"});
}

PRISONMP_TEST(lua_log_is_bounded) {
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.log(string.rep('a', 1000))\n"
        "prisonmp.log('line\\nbreak\\0x')\n"
        "print('via', 'print', 7)\n"
        "for i = 1, 40 do prisonmp.log('n' .. i) end\n"
        "prisonmp.on('test:more', function() prisonmp.log('again') end)\n",
        captured);
    std::string error;
    Check(runtime.Start(error));
    Check(captured.logs.size() == prisonmp::kMaxLuaLogsPerInvocation + 1);
    Check(captured.logs[0] == std::string(prisonmp::kMaxLuaLogBytes, 'a'));
    Check(captured.logs[1] == "line?break?x");
    Check(captured.logs[2] == "via print 7");
    Check(captured.logs.back() == "log limit reached");
    Check(runtime.Call("test:more", {}, error));
    Check(captured.logs.back() == "again");
}

PRISONMP_TEST(lua_emit_rejects_invalid_values) {
    for (const char* source : {
             "prisonmp.emit('test:t', {})",
             "prisonmp.emit('test:fn', print)",
             "prisonmp.emit('test:nil')",
             "prisonmp.emit('test:f', 1.5)",
             "prisonmp.emit('test:f', 1.0)",
             "prisonmp.emit('test:s', string.rep('x', 256))",
             "prisonmp.emit('test:' .. string.rep('x', 64), 1)",
             "prisonmp.emit('other:t', 1)",
             "prisonmp.emit('player_ready', 1)",
             "prisonmp.emit('prisonmp.internal', 1)",
             "prisonmp.emit('test:', 1)",
             "prisonmp.emit('test:a b', 1)",
             "for i = 1, 17 do prisonmp.emit('test:n', i) end",
         }) {
        StartError(source);
    }
}

PRISONMP_TEST(lua_api_table_matches_registry_per_side) {
    const std::string enumerate =
        "local names = {}\n"
        "for k in pairs(prisonmp) do names[#names + 1] = k end\n"
        "table.sort(names)\n"
        "for i = 1, #names, 8 do prisonmp.log(table.concat(names, ',', i, math.min(i + 7, #names))) end\n";
    const auto joined = [](const std::vector<std::string>& logs) {
        std::string out;
        for (const std::string& line : logs) {
            out += (out.empty() ? "" : ",") + line;
        }
        return out;
    };
    Captured server;
    LuaRuntime serverRuntime = MakeRuntime(enumerate, server);
    std::string error;
    Check(serverRuntime.Start(error));
    Check(joined(server.logs) == ApiNames(ResourceSide::Server));
    Check(joined(server.logs) ==
          "autoWater,autoWire,banPlayer,callExport,calmRiot,cancelDeliveries,checkpoint,clearGround,clearTimer,completeAllResearch,completeResearch,deleteKvp,deleteObject,emit,export,findObjects,findObjectsAt,finishBuilding,getCell,getConfig,getGameSpeed,getGameTime,getGlobalState,"
          "getKvp,getKvpKeys,getMoney,getObject,getObjectPosition,getObjectProperty,getObjectState,getPlayerIdentifiers,getPlayerName,getPlayerState,getPlayers,getResearch,getWorldSize,isAllowed,kickPlayer,log,moveObject,"
          "navigateObject,now,on,registerCommand,reloadPlayers,removeObjects,removePeople,removePrisoners,removeUnknownObjects,setCellMaterial,setGameSpeed,setGlobalState,setInterval,setKvp,setLockdown,setMenuMessage,setMenuName,setMoney,"
          "setObjectProperty,setObjectState,setPlayerState,setTimeOfDay,setTimeout,simulatorEval,spawnObject,startRiot,thread,trigger,triggerClient,wait,"
          "worldCount,worldInfo,worldValue");

    Captured client;
    Options clientOptions;
    clientOptions.side = ResourceSide::Client;
    clientOptions.permissions = {"game.speed"};
    LuaRuntime clientRuntime = MakeRuntime(enumerate, client, clientOptions);
    Check(clientRuntime.Start(error));
    Check(joined(client.logs) == ApiNames(ResourceSide::Client));
    Check(joined(client.logs) == "bindKey,callExport,clearTimer,export,gameEval,getCamera,getCursor,getGlobalState,getLocalActor,"
                                 "getObjectState,getPlayerState,log,notify,now,on,registerCommand,registerNuiCallback,sendNuiMessage,setCamera,setInterval,setNuiFocus,setTimeout,"
                                 "thread,trigger,triggerServer,uiPanel,uiRemove,wait");

    Check(Contains(StartError("prisonmp.setGameSpeed(2)", clientOptions), "setGameSpeed"));
    StartError("prisonmp.on('player_ready', function() end)", clientOptions);
}

// A loop of speed requests must not send one control to every client per
// call, bounded only by the instruction limit. Speed requests share the per-invocation output budget with emits.
PRISONMP_TEST(lua_set_game_speed_shares_the_per_invocation_budget) {
    Options allowed;
    allowed.permissions = {"game.speed"};
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('player_ready', function()\n"
        "  for i = 1, 1000 do prisonmp.setGameSpeed(1) end\n"
        "end)\n",
        captured, allowed);
    std::string error;
    Check(runtime.Start(error));
    Check(!runtime.Call("player_ready", {Int(2)}, error));
    Check(Contains(error, "too many events in one invocation"));
    Check(captured.speeds.size() == prisonmp::kMaxLuaEmitsPerInvocation);

    Captured mixed;
    LuaRuntime both = MakeRuntime(
        "prisonmp.on('player_ready', function()\n"
        "  for i = 1, 10 do prisonmp.emit('test:tick', i) end\n"
        "  for i = 1, 10 do prisonmp.setGameSpeed(2) end\n"
        "end)\n",
        mixed, allowed);
    Check(both.Start(error));
    Check(!both.Call("player_ready", {Int(2)}, error));
    Check(mixed.emits.size() + mixed.speeds.size() == prisonmp::kMaxLuaEmitsPerInvocation);
}

PRISONMP_TEST(lua_set_game_speed_requires_permission_and_range) {
    const std::string request =
        "prisonmp.on('resource_start', function()\n"
        "  prisonmp.emit('test:applied', prisonmp.setGameSpeed(prisonmp.getConfig('speed')))\n"
        "end)\n";
    Options denied;
    denied.config = {{"speed", Int(2)}};
    {
        Captured captured;
        LuaRuntime runtime = MakeRuntime(request, captured, denied);
        std::string error;
        Check(!runtime.Start(error));
        Check(Contains(error, "permission denied"));
        Check(captured.speeds.empty());
    }

    Options allowed = denied;
    allowed.permissions = {"game.speed"};
    for (const int64_t speed : prisonmp::kRoomSpeeds) {
        Captured captured;
        allowed.config["speed"] = Int(speed);
        LuaRuntime runtime = MakeRuntime(request, captured, allowed);
        std::string error;
        Check(runtime.Start(error));
        Check(captured.speeds == std::vector<int32_t>{static_cast<int32_t>(speed)});
        Check(captured.emits.size() == 1 && captured.emits[0].second.boolValue);
    }
    {
        Captured captured;
        captured.speedResult = false;
        allowed.config["speed"] = Int(2);
        LuaRuntime runtime = MakeRuntime(request, captured, allowed);
        std::string error;
        Check(runtime.Start(error));
        Check(captured.emits.size() == 1);
        Check(captured.emits[0].second.type == ScriptValueType::Bool && !captured.emits[0].second.boolValue);
    }
    for (const char* source : {"prisonmp.setGameSpeed(9)", "prisonmp.setGameSpeed(10)",
                               "prisonmp.setGameSpeed(-1)", "prisonmp.setGameSpeed(1.5)",
                               "prisonmp.setGameSpeed('fast')", "prisonmp.setGameSpeed()"}) {
        Captured captured;
        LuaRuntime runtime = MakeRuntime(source, captured, allowed);
        std::string error;
        Check(!runtime.Start(error));
        Check(captured.speeds.empty());
    }
}

PRISONMP_TEST(lua_blocks_filesystem_and_processes) {
    Captured captured;
    LuaRuntime runtime =
        MakeRuntime("prisonmp.on('resource_start', function() os.execute('exit') end)", captured);
    std::string error;
    Check(!runtime.Start(error));
    Check(!runtime.Running());
}

PRISONMP_TEST(lua_blocks_unsafe_facilities) {
    for (const char* source : {
             "io.open('prisonmp-sandbox.txt', 'w')",
             "os.exit(1)",
             "require('socket')",
             "dofile('x.lua')",
             "loadfile('x.lua')",
             "package.loadlib('x.dll', 'luaopen_x')",
             "debug.getinfo(1)",
             "string.dump(print)",
             "(''):dump()",
             "collectgarbage('stop')",
             "coroutine.create(print)",
             "warn('@on')",
             "assert(load('\\27LuaT\\0\\25\\147\\r\\n\\26\\n'))",
             "assert(load(function() return nil end))",
             "assert(load('return 1', 'x', 'b'))",
             "rawget(_G, 'os').execute('exit')",
         }) {
        StartError(source);
    }

    Captured captured;
    LuaRuntime runtime =
        MakeRuntime("local f = assert(load('return 40 + 2')) prisonmp.emit('test:v', f())", captured);
    std::string error;
    Check(runtime.Start(error));
    Check(captured.emits.size() == 1 && captured.emits[0].second.integerValue == 42);
}

PRISONMP_TEST(lua_instruction_limit_stops_infinite_loops) {
    Check(prisonmp::kLuaInstructionLimit == 100000);
    Check(Contains(StartError("while true do end"), "instruction limit"));
    Check(Contains(StartError("while true do pcall(function() while true do end end) end"),
                   "instruction limit"));
    Check(Contains(StartError("pcall(function() while true do end end) prisonmp.log('escaped')"),
                   "instruction limit"));

    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "local n = 0 for i = 1, 1000 do n = n + i end prisonmp.emit('test:sum', n)\n"
        "prisonmp.on('test:spin', function() while true do end end)\n",
        captured);
    std::string error;
    Check(runtime.Start(error));
    Check(captured.emits.size() == 1 && captured.emits[0].second.integerValue == 500500);
    Check(!runtime.Call("test:spin", {}, error));
    Check(Contains(error, "instruction limit"));
    Check(!runtime.Running());
}

PRISONMP_TEST(lua_memory_limit_stops_exhaustion) {
    Check(prisonmp::kLuaMemoryLimitBytes == 4u * 1024u * 1024u);
    Check(Contains(StartError("local s = 'x' for i = 1, 30 do s = s .. s end"), "memory"));
    Check(Contains(StartError("string.rep('x', 8 * 1024 * 1024)"), "memory"));
    Check(Contains(StartError("pcall(string.rep, 'x', 8 * 1024 * 1024) prisonmp.log('survived')"),
                   "memory"));

    Captured captured;
    LuaRuntime runtime = MakeRuntime("local s = string.rep('x', 1024 * 1024) prisonmp.emit('test:n', #s)",
                                     captured);
    std::string error;
    Check(runtime.Start(error));
    Check(captured.emits.size() == 1 && captured.emits[0].second.integerValue == 1024 * 1024);
}

PRISONMP_TEST(lua_script_errors_disable_resource) {
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('test:boom', function() error(string.rep('e', 2000)) end)\n"
        "prisonmp.on('test:table', function() error({}) end)\n",
        captured);
    std::string error;
    Check(runtime.Start(error));
    Check(!runtime.Call("test:boom", {}, error));
    Check(!error.empty() && error.size() <= prisonmp::kMaxLuaErrorBytes);
    Check(!runtime.Running());
    Check(!runtime.Call("test:boom", {}, error));
    Check(Contains(error, "not running"));

    Check(runtime.Start(error));
    Check(runtime.Running());
    Check(!runtime.Call("test:table", {}, error));
    Check(Contains(error, "non-string error"));
}

PRISONMP_TEST(lua_stop_is_idempotent) {
    Captured captured;
    LuaRuntime runtime = MakeRuntime("prisonmp.on('test:x', function() end)", captured);
    std::string error;
    Check(runtime.Start(error));
    Check(!runtime.Start(error));
    Check(Contains(error, "already running"));
    runtime.Stop();
    runtime.Stop();
    Check(!runtime.Running());
    Check(!runtime.Call("test:x", {}, error));
}

PRISONMP_TEST(lua_rejects_undeclared_events) {
    StartError("prisonmp.on('bogus', function() end)");
    StartError("prisonmp.on('test:', function() end)");
    StartError("prisonmp.on('other:a b', function() end)");
    StartError("prisonmp.on('resource_start', 5)");
    Options client;
    client.side = ResourceSide::Client;
    StartError("prisonmp.on('player_ready', function() end)", client);

    Captured captured;
    LuaRuntime runtime = MakeRuntime("prisonmp.on('test:speed', function(v) prisonmp.log('speed ' .. v) end)",
                                     captured, client);
    std::string error;
    Check(runtime.Start(error));
    Check(runtime.Call("test:speed", {Int(2)}, error));
    Check(captured.logs == std::vector<std::string>{"speed 2"});
}

PRISONMP_TEST(lua_rejects_bad_entry_points) {
    StartError(std::string("\x1bLuaT\0\x19\x93\r\n\x1a\n", 12));
    StartError("this is not lua");
    StartError("");
    Options client;
    client.side = ResourceSide::Client;
    StartError("", client);
}

PRISONMP_TEST(lua_entry_points_are_side_specific) {
    ResourcePackage package;
    package.name = "test";
    package.version = 1;
    const std::string serverSource = "prisonmp.log('server entry')";
    const std::string clientSource = "prisonmp.log('client entry')";
    package.serverSource.assign(serverSource.begin(), serverSource.end());
    package.clientSource.assign(clientSource.begin(), clientSource.end());
    std::vector<std::string> logs;
    LuaCallbacks callbacks;
    callbacks.log = [&logs](const std::string& message) { logs.push_back(message); };
    callbacks.emit = [](const std::string&, const ScriptValue&) {};
    callbacks.setGameSpeed = [](int32_t) { return false; };
    LuaRuntime server(ResourceSide::Server, package, callbacks);
    LuaRuntime client(ResourceSide::Client, package, callbacks);
    std::string error;
    Check(server.Start(error));
    Check(client.Start(error));
    Check(logs == (std::vector<std::string>{"server entry", "client entry"}));
}

PRISONMP_TEST(lua_callback_exceptions_do_not_escape) {
    Captured captured;
    captured.throwOnLog = true;
    LuaRuntime runtime = MakeRuntime("prisonmp.log('boom')", captured);
    std::string error;
    Check(!runtime.Start(error));
    Check(!runtime.Running());
    Check(!error.empty() && error.size() <= prisonmp::kMaxLuaErrorBytes);
}

PRISONMP_TEST(lua_client_game_eval_queues_with_own_result_event) {
    Options options;
    options.side = ResourceSide::Client;
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.on('resource_start', function()\n"
        "  prisonmp.log(tostring(prisonmp.gameEval('return Game.Time()', 'test:time')))\n"
        "end)\n",
        captured, options);
    std::string error;
    Check(runtime.Start(error));
    Check(captured.evals.size() == 1);
    Check(captured.evals[0].first == "return Game.Time()");
    Check(captured.evals[0].second == "test:time");
    Check(captured.logs.size() == 1 && captured.logs[0] == "true");

    Captured refused;
    refused.evalResult = false;
    LuaRuntime full = MakeRuntime("prisonmp.log(tostring(prisonmp.gameEval('return 1', 'test:one')))", refused, options);
    Check(full.Start(error));
    Check(refused.logs.size() == 1 && refused.logs[0] == "false");

    Check(Contains(StartError("prisonmp.gameEval('return 1', 'other:one')", options), "test:<event>"));
    Check(Contains(StartError("prisonmp.gameEval(string.rep('x', 16385), 'test:big')", options), "16384"));
    Check(Contains(StartError("prisonmp.gameEval('return 1', 'test:one')"), "gameEval"));
}


PRISONMP_TEST(lua_timers_run_in_due_order_and_repeat) {
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "local n = 0\n"
        "prisonmp.setTimeout(100, function() prisonmp.log('a') end)\n"
        "local i\n"
        "i = prisonmp.setInterval(50, function()\n"
        "  n = n + 1\n"
        "  prisonmp.log('i' .. n)\n"
        "  if n == 3 then prisonmp.log(tostring(prisonmp.clearTimer(i))) end\n"
        "end)\n"
        "prisonmp.setTimeout(0, function() prisonmp.log('z ' .. prisonmp.now()) end)\n",
        captured);
    std::string error;
    Check(runtime.Start(error));
    Check(captured.logs.empty());
    Check(runtime.Tick(error));
    Check((captured.logs == std::vector<std::string>{"z 1000"}));
    captured.clock = 1049;
    Check(runtime.Tick(error));
    Check(captured.logs.size() == 1);
    captured.clock = 1100;
    Check(runtime.Tick(error));
    Check((captured.logs == std::vector<std::string>{"z 1000", "i1", "a"}));
    captured.clock = 1150;
    Check(runtime.Tick(error));
    captured.clock = 1200;
    Check(runtime.Tick(error));
    captured.clock = 1250;
    Check(runtime.Tick(error));
    Check((captured.logs == std::vector<std::string>{"z 1000", "i1", "a", "i2", "i3", "true"}));

    Check(Contains(StartError("prisonmp.setInterval(5, function() end)"), "milliseconds"));
    Check(Contains(StartError("prisonmp.setTimeout(-1, function() end)"), "milliseconds"));
    Check(Contains(StartError("for i = 1, 200 do prisonmp.setTimeout(10, function() end) end"), "too many timers"));
}

PRISONMP_TEST(lua_threads_wait_and_await_answers) {
    Options options;
    options.side = ResourceSide::Client;
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.thread(function()\n"
        "  prisonmp.log('start')\n"
        "  prisonmp.wait(100)\n"
        "  prisonmp.log('after wait')\n"
        "  local ok, v = prisonmp.gameEval('return 7')\n"
        "  prisonmp.log('answer ' .. tostring(ok) .. ' ' .. tostring(v))\n"
        "  local caught = pcall(function() prisonmp.wait(10) error('boom') end)\n"
        "  prisonmp.log('pcall ' .. tostring(caught))\n"
        "end)\n"
        "prisonmp.on('test:go', function()\n"
        "  prisonmp.log(tostring(prisonmp.gameEval('return 1', function(ok, v) prisonmp.log('cb ' .. v) end)))\n"
        "end)\n",
        captured, options);
    std::string error;
    Check(runtime.Start(error));
    Check(runtime.Tick(error));
    Check((captured.logs == std::vector<std::string>{"start"}));
    captured.clock = 1099;
    Check(runtime.Tick(error));
    Check(captured.logs.size() == 1);
    captured.clock = 1100;
    Check(runtime.Tick(error));
    Check(captured.logs.size() == 2 && captured.logs[1] == "after wait");
    Check(captured.evals.size() == 1 && captured.evals[0].first == "return 7");
    Check(captured.evals[0].second == "test:__await1");
    Check(runtime.Call("test:__await1", {Bool(true), Int(7)}, error));
    Check(captured.logs.size() == 3 && captured.logs[2] == "answer true 7");
    Check(runtime.Call("test:__await1", {Bool(true), Int(7)}, error));
    Check(captured.logs.size() == 3);
    captured.clock = 1110;
    Check(runtime.Tick(error));
    Check(captured.logs.size() == 4 && captured.logs[3] == "pcall false");

    Check(runtime.Call("test:go", {}, error));
    Check(captured.evals.size() == 2 && captured.evals[1].second == "test:__await2");
    Check(captured.logs.back() == "true");
    Check(runtime.Call("test:__await2", {Bool(true), Int(5)}, error));
    Check(captured.logs.back() == "cb 5");
    Check(runtime.Running());

    Check(Contains(StartError("prisonmp.gameEval('return 1')", options), "inside prisonmp.thread"));
    Check(Contains(StartError("prisonmp.wait(10)", options), "inside prisonmp.thread"));
    Check(Contains(StartError("prisonmp.on('test:__await1', function() end)", options), "undeclared event"));
    Check(Contains(StartError("prisonmp.gameEval('return 1', 'test:__await9')", options), "test:<event>"));
}

PRISONMP_TEST(lua_thread_budget_is_per_resume_and_failures_stop_the_resource) {
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.thread(function()\n"
        "  local total = 0\n"
        "  while true do\n"
        "    for i = 1, 2000 do total = total + i end\n"
        "    prisonmp.wait(0)\n"
        "  end\n"
        "end)\n",
        captured);
    std::string error;
    Check(runtime.Start(error));
    for (int i = 0; i < 200; ++i) {
        Check(runtime.Tick(error));
    }
    Check(runtime.Running());

    Captured looping;
    LuaRuntime spin = MakeRuntime("prisonmp.thread(function() while true do end end)", looping);
    Check(spin.Start(error));
    Check(!spin.Tick(error));
    Check(Contains(error, "instruction limit exceeded"));
    Check(!spin.Running());

    Captured failing;
    LuaRuntime raise = MakeRuntime("prisonmp.setTimeout(0, function() error('late failure') end)", failing);
    Check(raise.Start(error));
    Check(!raise.Tick(error));
    Check(Contains(error, "late failure"));
    Check(!raise.Running());

    Captured unavailable;
    unavailable.evalResult = false;
    LuaRuntime refused = MakeRuntime(
        "prisonmp.thread(function()\n"
        "  local ok, why = prisonmp.simulatorEval('return 1')\n"
        "  prisonmp.log(tostring(ok) .. ' ' .. why)\n"
        "end)\n",
        unavailable, Options{ResourceSide::Server, {"world.edit"}, {}});
    Check(refused.Start(error));
    Check(refused.Tick(error));
    Check((unavailable.logs == std::vector<std::string>{"false unavailable"}));
}

PRISONMP_TEST(lua_commands_run_with_source_and_args) {
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.registerCommand('spawn', function(source, args, raw)\n"
        "  prisonmp.log(source .. ' ' .. #args .. ' ' .. table.concat(args, '|') .. ' [' .. raw .. ']')\n"
        "end)\n"
        "prisonmp.registerCommand('boom', function() error('bad command') end)\n",
        captured);
    std::string error;
    Check(runtime.Start(error));
    bool handled = false;
    Check(runtime.RunCommand("spawn Bed  12 40", 3, handled, error));
    Check(handled);
    Check((captured.logs == std::vector<std::string>{"3 3 Bed|12|40 [Bed  12 40]"}));
    Check(runtime.RunCommand("spawn", 0, handled, error));
    Check(handled && captured.logs.back() == "0 0  []");
    Check(runtime.RunCommand("other thing", 1, handled, error));
    Check(!handled);
    Check(!runtime.RunCommand("boom", 1, handled, error));
    Check(handled && Contains(error, "bad command"));
    Check(!runtime.Running());

    Options client;
    client.side = ResourceSide::Client;
    Captured local;
    LuaRuntime clientRuntime = MakeRuntime(
        "prisonmp.registerCommand('hud', function(args, raw) prisonmp.log(args[1] .. ' ' .. raw) end)", local, client);
    Check(clientRuntime.Start(error));
    Check(clientRuntime.RunCommand("hud off now", 0, handled, error));
    Check(handled && local.logs.back() == "off off now");

    Captured listed;
    LuaRuntime described = MakeRuntime(
        "prisonmp.registerCommand('warp', function() end, true, 'go somewhere')\n"
        "prisonmp.registerCommand('visits', function() end)\n"
        "prisonmp.registerCommand('wave', function() end, false, 'old')\n"
        "prisonmp.registerCommand('wave', function() end, false, 'say hello')\n",
        listed);
    Check(described.Commands().empty());
    Check(described.Start(error));
    const std::vector<prisonmp::CommandInfo> commands = described.Commands();
    Check(commands.size() == 3);
    Check(commands[0].name == "warp" && commands[0].description == "go somewhere" && commands[0].restricted);
    Check(commands[1].name == "visits" && commands[1].description.empty() && !commands[1].restricted);
    Check(commands[2].name == "wave" && commands[2].description == "say hello");
    Check(described.RunCommand("wave", 1, handled, error) && handled);
    for (const char* bad : {"''", "'two\\nlines'", "string.rep('x', 121)"}) {
        Check(Contains(StartError(std::string("prisonmp.registerCommand('a', function() end, false, ") + bad + ")"),
                       "description"));
    }

    Check(Contains(StartError("prisonmp.registerCommand('Bad Name', function() end)"), "registerCommand"));
    Check(Contains(StartError("for i = 1, 40 do prisonmp.registerCommand('c' .. i, function() end) end"),
                   "too many commands"));
}

PRISONMP_TEST(lua_world_natives_send_fixed_chunks_and_decode_answers) {
    Captured captured;
    Options options;
    options.permissions = {"world.edit"};
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.thread(function()\n"
        "  local ok, id = prisonmp.spawnObject('Bed', 40, 41.5)\n"
        "  prisonmp.log('spawned ' .. tostring(ok) .. ' ' .. tostring(id))\n"
        "  local found, ids = prisonmp.findObjects(id, 'Bed', 10)\n"
        "  prisonmp.log('found ' .. #ids .. ' ' .. ids[1] .. ' ' .. ids[2] .. ' ' .. math.type(ids[1]))\n"
        "  prisonmp.setObjectProperty(id, 'Pos.x', 44)\n"
        "  prisonmp.setCellMaterial(3, 4, 'ConcreteTiles', function() end)\n"
        "  prisonmp.setMoney(25000.5, 'test:money')\n"
        "  prisonmp.getObjectPosition(10262065, 'test:pos')\n"
        "end)\n",
        captured, options);
    std::string error;
    Check(runtime.Start(error));
    Check(runtime.Tick(error));
    Check(captured.evals.size() == 1);
    Check(Contains(captured.evals[0].first, "return uid(Object.Spawn('Bed', 40, 41.5))"));
    Check(Contains(captured.evals[0].first, "PrisonMP.ObjectIndex"));
    Check(runtime.Call(captured.evals[0].second, {Bool(true), Int(15792671)}, error));
    Check(captured.logs.back() == "spawned true 15792671");
    Check(captured.evals.size() == 2);
    Check(Contains(captured.evals[1].first, "Object.GetNearbyObjects(me, 'Bed', 10)"));
    Check(runtime.Call(captured.evals[1].second, {Bool(true), Str("17,23")}, error));
    Check(captured.logs.back() == "found 2 17 23 integer");
    Check(captured.evals.size() == 3);
    Check(Contains(captured.evals[2].first, "Object.SetProperty(get(15792671), 'Pos.x', 44)"));
    Check(runtime.Call(captured.evals[2].second, {Bool(true), Bool(true)}, error));
    Check(captured.evals.size() == 6);
    Check(Contains(captured.evals[3].first, "c.Mat = 'ConcreteTiles'"));
    Check(Contains(captured.evals[4].first, "PrisonMP.SetBalance(25000.5) == 1"));
    Check(captured.evals[4].second == "test:money");
    Check(Contains(captured.evals[5].first, "return PrisonMP.ObjectPosition(10262065)"));
    Check(captured.evals[5].second == "test:pos");
    Check(runtime.Running());

    Check(Contains(StartError("prisonmp.spawnObject('Bed', 1, 1, 'test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.spawnObject(\"Bed') os.exit() --\", 1, 1, 'test:x')", options), "type"));
    Check(Contains(StartError("prisonmp.spawnObject('Bed', -1, 1, 'test:x')", options), "coordinates"));
    Check(Contains(StartError("prisonmp.setObjectProperty(5, 'Name', \"x' .. y\", 'test:x')", options), "string value"));
    Check(Contains(StartError("prisonmp.deleteObject(1.5, 'test:x')", options), "object id"));
    Check(Contains(StartError("prisonmp.getObjectPosition('1; os.exit()', 'test:x')", options), "object id"));
    Check(Contains(StartError("prisonmp.findObjects(1, 'Bed', 1000, 'test:x')", options), "radius"));
    Check(Contains(StartError("prisonmp.getCell(1, 1)", options), "inside prisonmp.thread"));
    Check(Contains(StartError("prisonmp.setMoney(1e12, 'test:x')", options), "amount"));
    Check(Contains(StartError("prisonmp.getResearch('test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.completeResearch('Cctv', 'test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.completeAllResearch('test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.completeResearch(\"x'] os.exit() --\", 'test:x')", options), "name"));
    Check(Contains(StartError("prisonmp.completeResearch('', 'test:x')", options), "name"));
    Check(Contains(StartError("prisonmp.completeResearch(nil, 'test:x')", options), "string expected"));
    Check(Contains(StartError("prisonmp.setLockdown(true, 'test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.setLockdown('on', 'test:x')", options), "boolean expected"));
    Check(Contains(StartError("prisonmp.calmRiot('test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.startRiot(20, 'test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.finishBuilding('test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.removePrisoners('test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.removeObjects('test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.getWorldSize('test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.reloadPlayers()"), "world.edit"));
    Check(Contains(StartError("prisonmp.clearGround(0, 0, 30, 29, 'test:x')", options), "900"));
    Check(Contains(StartError("prisonmp.clearGround(5, 0, 4, 0, 'test:x')", options), "900"));
    Check(Contains(StartError("prisonmp.startRiot(-1, 'test:x')", options), "count"));
    Check(Contains(StartError("prisonmp.startRiot(10001, 'test:x')", options), "count"));
    Check(Contains(StartError("prisonmp.setTimeOfDay(8, 0, 'test:x')"), "world.edit"));
    Check(Contains(StartError("prisonmp.setTimeOfDay(24, 0, 'test:x')", options), "hour"));
    Check(Contains(StartError("prisonmp.setTimeOfDay(8, 60, 'test:x')", options), "minute"));
    Check(Contains(StartError("prisonmp.findObjectsAt(1, 1, 17, 'test:x')", options), "radius"));
    Check(Contains(StartError("prisonmp.findObjectsAt(-1, 1, 1, 'test:x')", options), "coordinates"));
}

PRISONMP_TEST(lua_client_view_and_key_bindings_reach_the_host) {
    Options options;
    options.side = ResourceSide::Client;
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "local cam, cur = prisonmp.getCamera(), prisonmp.getCursor()\n"
        "prisonmp.log(cam.x .. ',' .. cam.y .. ' ' .. cur.x .. ',' .. cur.y)\n"
        "prisonmp.log(tostring(prisonmp.setCamera(20.5, 30)))\n"
        "prisonmp.log(tostring(prisonmp.bindKey('F5', 'hud toggle')))\n"
        "prisonmp.bindKey('Q', 'hud')\n",
        captured, options);
    std::string error;
    Check(runtime.Start(error));
    Check((captured.logs == std::vector<std::string>{"40,50 12,34", "true", "true"}));
    Check(captured.controls.size() == 3);
    Check(captured.controls[0].first == "setCamera");
    Check(captured.controls[0].second.tableValues.size() == 2);
    Check(captured.controls[0].second.tableValues[0].numberValue == 20.5);
    Check(captured.controls[1].first == "bindKey");
    Check(captured.controls[1].second.tableValues[0].stringValue == "F5");
    Check(captured.controls[1].second.tableValues[1].stringValue == "hud toggle");

    Captured empty;
    empty.hasView = false;
    LuaRuntime noView = MakeRuntime("prisonmp.log(tostring(prisonmp.getCamera()))", empty, options);
    Check(noView.Start(error));
    Check((empty.logs == std::vector<std::string>{"nil"}));

    Check(Contains(StartError("prisonmp.bindKey('F13', 'hud')", options), "F1-F12"));
    Check(Contains(StartError("prisonmp.bindKey('f5', 'hud')", options), "F1-F12"));
    Check(Contains(StartError("prisonmp.bindKey('F5', 'Bad Name')", options), "command"));
    Check(Contains(StartError("prisonmp.setCamera(-5, 1)", options), "coordinates"));
    Check(Contains(StartError("prisonmp.getCamera()"), "getCamera"));
}

PRISONMP_TEST(lua_client_nui_messages_focus_and_callbacks) {
    Options options;
    options.side = ResourceSide::Client;
    Captured captured;
    LuaRuntime runtime = MakeRuntime(
        "prisonmp.registerNuiCallback('close', function(data, cb)\n"
        "  prisonmp.log('close ' .. data.reason)\n"
        "  prisonmp.log(tostring(cb({ok = true})))\n"
        "  prisonmp.log(tostring(cb({ok = false})))\n"
        "end)\n"
        "prisonmp.registerNuiCallback('bare', function(data, cb) cb() end)\n"
        "prisonmp.sendNuiMessage({type = 'open', items = {1, 2}})\n"
        "prisonmp.setNuiFocus(true)\n"
        "prisonmp.setNuiFocus(true, false)\n",
        captured, options);
    std::string error;
    Check(runtime.Start(error));
    Check(captured.controls.size() == 3);
    Check(captured.controls[0].first == "sendNuiMessage");
    Check(captured.controls[0].second.type == prisonmp::ScriptValueType::Table);
    Check(captured.controls[1].first == "setNuiFocus");
    Check(captured.controls[1].second.tableValues[0].boolValue && captured.controls[1].second.tableValues[1].boolValue);
    Check(captured.controls[2].second.tableValues[0].boolValue && !captured.controls[2].second.tableValues[1].boolValue);

    prisonmp::ScriptValue data;
    data.type = prisonmp::ScriptValueType::Table;
    data.tableKeys = {prisonmp::ScriptString("reason")};
    data.tableValues = {prisonmp::ScriptString("esc")};
    bool handled = false;
    Check(runtime.RunNuiCallback("close", data, 7, handled, error) && handled);
    Check((captured.logs == std::vector<std::string>{"close esc", "true", "false"}));
    Check(captured.controls.size() == 4 && captured.controls[3].first == "nuiReply");
    Check(captured.controls[3].second.tableValues[0].integerValue == 7);
    Check(captured.controls[3].second.tableValues[1].tableValues[0].boolValue);
    Check(runtime.RunNuiCallback("bare", data, 8, handled, error) && handled);
    Check(captured.controls.size() == 5 && captured.controls[4].second.tableValues[1].tableKeys.empty());
    Check(runtime.RunNuiCallback("nope", data, 9, handled, error) && !handled);

    Check(Contains(StartError("prisonmp.sendNuiMessage('x')", options), "table expected"));
    Check(Contains(StartError("prisonmp.registerNuiCallback('bad name', function() end)", options), "names are"));
    Check(Contains(StartError("prisonmp.setNuiFocus('yes')", options), "boolean expected"));
    Check(Contains(StartError("prisonmp.sendNuiMessage({})"), "sendNuiMessage"));
}
