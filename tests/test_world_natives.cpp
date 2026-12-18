#include "test_support.h"

#include "prisonmp/lua_runtime.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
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

// A stand-in for the simulating game's Lua, with the parts of the game's API
// the world natives use. Like the game, it names an object by the two fields
// of the table it is handed ("id-index" and "id-uniqueId"), finds the slot
// and requires both to match; a handle that does not resolve reads nil and
// changes nothing. The world travels as text (the checkpoint); the Lua state
// does not, so a new FakeGame from a checkpoint is the game after a handover.
constexpr char kFakeGameSetup[] = R"lua(
local world = load('return ' .. (...))()
local function handle(i, o)
  return {['id-index'] = i, ['id-uniqueId'] = o.u, Id = {i = i, u = o.u}}
end
local function resolve(h)
  if type(h) ~= 'table' then return nil end
  local i, u = tonumber(h['id-index']), tonumber(h['id-uniqueId'])
  local o = i and world.slots[i]
  if not o or o.u ~= u then return nil end
  return o
end
Object = {
  Spawn = function(kind, x, y)
    world.size = world.size + 1
    world.unique = world.unique + 7
    local o = {u = world.unique, kind = kind, x = x, y = y}
    world.slots[world.size] = o
    return handle(world.size, o)
  end,
  Delete = function(h)
    if resolve(h) then world.slots[h['id-index']] = nil end
  end,
  GetProperty = function(h, name)
    local o = resolve(h)
    if not o then return nil end
    if name == 'Type' then return o.kind end
    if name == 'Pos.x' then return o.x end
    if name == 'Pos.y' then return o.y end
    return o.properties and o.properties[name]
  end,
  SetProperty = function(h, name, value)
    local o = resolve(h)
    if not o then return end
    if name == 'Pos.x' then o.x = value elseif name == 'Pos.y' then o.y = value else
      o.properties = o.properties or {}
      o.properties[name] = value
    end
  end,
  NavigateTo = function(h, x, y)
    local o = resolve(h)
    if o then o.x, o.y = x, y end
  end,
  GetNearbyObjects = function(h, kind, radius)
    local me = resolve(h)
    local found = {}
    if not me then return found end
    for i = 1, world.size do
      local o = world.slots[i]
      if o and o.kind == kind then
        local distance = math.sqrt((o.x - me.x) ^ 2 + (o.y - me.y) ^ 2)
        if distance <= radius then found[handle(i, o)] = distance end
      end
    end
    return found
  end,
}
local function find(id)
  for i = 1, world.size do
    local o = world.slots[i]
    if o and o.u == id then return i, o end
  end
end
PrisonMP = {
  ObjectIndex = function(id) return (find(id)) end,
  ObjectPosition = function(id)
    local _, o = find(id)
    if o then return o.x, o.y end
  end,
}
function FakeCheckpoint()
  local parts = {}
  for i = 1, world.size do
    local o = world.slots[i]
    if o then
      parts[#parts + 1] = string.format('[%d] = {u = %d, kind = %q, x = %.17g, y = %.17g}', i, o.u, o.kind, o.x, o.y)
    end
  end
  return string.format('{size = %d, unique = %d, slots = {%s}}', world.size, world.unique, table.concat(parts, ', '))
end
)lua";

constexpr char kEmptyWorld[] = "{size = 0, unique = 15792664, slots = {}}";

ScriptValue Bool(bool value) {
    ScriptValue out;
    out.type = ScriptValueType::Bool;
    out.boolValue = value;
    return out;
}

class FakeGame {
public:
    explicit FakeGame(const std::string& checkpoint) : lua_(luaL_newstate()) {
        luaL_requiref(lua_, LUA_GNAME, luaopen_base, 1);
        luaL_requiref(lua_, LUA_TABLIBNAME, luaopen_table, 1);
        luaL_requiref(lua_, LUA_STRLIBNAME, luaopen_string, 1);
        luaL_requiref(lua_, LUA_MATHLIBNAME, luaopen_math, 1);
        lua_pop(lua_, 4);
        Check(luaL_loadbuffer(lua_, kFakeGameSetup, sizeof(kFakeGameSetup) - 1, "=fake-game") == LUA_OK);
        lua_pushlstring(lua_, checkpoint.data(), checkpoint.size());
        Check(lua_pcall(lua_, 1, 0, 0) == LUA_OK);
    }
    ~FakeGame() { lua_close(lua_); }
    FakeGame(const FakeGame&) = delete;
    FakeGame& operator=(const FakeGame&) = delete;

    std::string Checkpoint() {
        lua_getglobal(lua_, "FakeCheckpoint");
        Check(lua_pcall(lua_, 0, 1, 0) == LUA_OK);
        const std::string text = lua_tostring(lua_, -1);
        lua_pop(lua_, 1);
        return text;
    }

    // Runs one chunk the way the game bridge does: ok, then the results, or
    // false and the error message.
    std::vector<ScriptValue> Run(const std::string& source) {
        std::vector<ScriptValue> out;
        const int top = lua_gettop(lua_);
        if (luaL_loadbuffer(lua_, source.data(), source.size(), "=prisonmp") != LUA_OK ||
            lua_pcall(lua_, 0, LUA_MULTRET, 0) != LUA_OK) {
            out = {Bool(false), prisonmp::ScriptString(lua_tostring(lua_, -1))};
            lua_settop(lua_, top);
            return out;
        }
        out.push_back(Bool(true));
        for (int i = top + 1; i <= lua_gettop(lua_); ++i) {
            switch (lua_type(lua_, i)) {
            case LUA_TBOOLEAN:
                out.push_back(Bool(lua_toboolean(lua_, i) != 0));
                break;
            case LUA_TNUMBER: {
                const double number = lua_tonumber(lua_, i);
                if (std::floor(number) == number) {
                    out.push_back(prisonmp::ScriptInteger(static_cast<int64_t>(number)));
                } else {
                    ScriptValue value;
                    value.type = ScriptValueType::Number;
                    value.numberValue = number;
                    out.push_back(value);
                }
                break;
            }
            case LUA_TSTRING:
                out.push_back(prisonmp::ScriptString(lua_tostring(lua_, i)));
                break;
            default:
                out.push_back(prisonmp::ScriptNil());
                break;
            }
        }
        lua_settop(lua_, top);
        return out;
    }

private:
    lua_State* lua_;
};

struct Probe {
    std::vector<std::string> logs;
    std::vector<std::pair<std::string, std::string>> evals;
    size_t answered = 0;
};

constexpr char kProbeSource[] =
    "local function show(...)\n"
    "  local parts = {}\n"
    "  for i = 1, select('#', ...) do parts[i] = tostring((select(i, ...))) end\n"
    "  return table.concat(parts, ' ')\n"
    "end\n"
    "prisonmp.on('test:spawn', function(x, y)\n"
    "  prisonmp.thread(function() prisonmp.log('spawn ' .. show(prisonmp.spawnObject('Bed', x, y))) end)\n"
    "end)\n"
    "prisonmp.on('test:use', function(id)\n"
    "  prisonmp.thread(function()\n"
    "    prisonmp.log('get ' .. show(prisonmp.getObject(id)))\n"
    "    prisonmp.log('type ' .. show(prisonmp.getObjectProperty(id, 'Type')))\n"
    "    prisonmp.log('set ' .. show(prisonmp.setObjectProperty(id, 'Damage', 0.5)))\n"
    "    prisonmp.log('damage ' .. show(prisonmp.getObjectProperty(id, 'Damage')))\n"
    "    prisonmp.log('move ' .. show(prisonmp.moveObject(id, 50, 51)))\n"
    "    prisonmp.log('moved ' .. show(prisonmp.getObjectPosition(id)))\n"
    "    prisonmp.log('navigate ' .. show(prisonmp.navigateObject(id, 60, 61)))\n"
    "    prisonmp.log('navigated ' .. show(prisonmp.getObject(id)))\n"
    "    local ok, ids = prisonmp.findObjects(id, 'Bed', 200)\n"
    "    prisonmp.log('find ' .. show(ok, table.concat(ids, ',')))\n"
    "    prisonmp.log('delete ' .. show(prisonmp.deleteObject(id)))\n"
    "    prisonmp.log('gone ' .. show(prisonmp.getObject(id)))\n"
    "    prisonmp.log('again ' .. show(prisonmp.deleteObject(id)))\n"
    "  end)\n"
    "end)\n";

LuaRuntime MakeProbe(Probe& probe) {
    ResourcePackage package;
    package.name = "test";
    package.version = 1;
    package.permissions = {"world.edit"};
    const std::string source = kProbeSource;
    package.serverSource.assign(source.begin(), source.end());
    LuaCallbacks callbacks;
    callbacks.log = [&probe](const std::string& message) { probe.logs.push_back(message); };
    callbacks.simulatorEval = [&probe](const std::string& chunk, const std::string& resultEvent) {
        probe.evals.emplace_back(chunk, resultEvent);
        return true;
    };
    callbacks.clockMs = [] { return uint64_t{1000}; };
    return LuaRuntime(ResourceSide::Server, std::move(package), std::move(callbacks));
}

// Answers every chunk the resource sent, in order, from the given game, until
// the resource stops asking.
void Pump(LuaRuntime& runtime, Probe& probe, FakeGame& game) {
    std::string error;
    Check(runtime.Tick(error));
    while (probe.answered < probe.evals.size()) {
        const auto request = probe.evals[probe.answered++];
        Check(runtime.Call(request.second, game.Run(request.first), error));
        Check(runtime.Tick(error));
    }
}

bool Logged(const Probe& probe, const std::string& line) {
    for (const std::string& entry : probe.logs) {
        if (entry == line) {
            return true;
        }
    }
    return false;
}

std::string Lines(const Probe& probe) {
    std::string out;
    for (const std::string& entry : probe.logs) {
        out += entry + "\n";
    }
    return out;
}

void ExpectLogged(const Probe& probe, const std::string& line) {
    if (!Logged(probe, line)) {
        std::printf("missing '%s' in:\n%s", line.c_str(), Lines(probe).c_str());
    }
    Check(Logged(probe, line));
}

void ExpectEveryNativeWorks(const Probe& probe, const std::string& id, const std::string& other) {
    ExpectLogged(probe, "get true Bed 40 41.5");
    ExpectLogged(probe, "type true Bed");
    ExpectLogged(probe, "set true true");
    ExpectLogged(probe, "damage true 0.5");
    ExpectLogged(probe, "move true true");
    ExpectLogged(probe, "moved true 50 51");
    ExpectLogged(probe, "navigate true true");
    ExpectLogged(probe, "navigated true Bed 60 61");
    ExpectLogged(probe, "find true " + other);
    ExpectLogged(probe, "delete true true");
    ExpectLogged(probe, "gone false unknown object " + id);
    ExpectLogged(probe, "again true false");
}

PRISONMP_TEST(world_natives_reach_an_object_spawned_before_a_handover) {
    Probe probe;
    LuaRuntime runtime = MakeProbe(probe);
    std::string error;
    Check(runtime.Start(error));

    FakeGame first(kEmptyWorld);
    ScriptValue y;
    y.type = ScriptValueType::Number;
    y.numberValue = 41.5;
    Check(runtime.Call("test:spawn", {prisonmp::ScriptInteger(40), y}, error));
    Pump(runtime, probe, first);
    ExpectLogged(probe, "spawn true 15792671");
    Check(runtime.Call("test:spawn", {prisonmp::ScriptInteger(44), prisonmp::ScriptInteger(44)}, error));
    Pump(runtime, probe, first);
    ExpectLogged(probe, "spawn true 15792678");

    // The simulator leaves: the world goes on from the checkpoint in another
    // game, whose Lua state has never seen these objects.
    FakeGame second(first.Checkpoint());
    Check(runtime.Call("test:use", {prisonmp::ScriptInteger(15792671)}, error));
    Pump(runtime, probe, second);
    ExpectEveryNativeWorks(probe, "15792671", "15792678");
}

PRISONMP_TEST(world_natives_reach_an_object_after_a_server_restart) {
    std::string checkpoint;
    {
        Probe probe;
        LuaRuntime runtime = MakeProbe(probe);
        std::string error;
        Check(runtime.Start(error));
        FakeGame game(kEmptyWorld);
        ScriptValue y;
        y.type = ScriptValueType::Number;
        y.numberValue = 41.5;
        Check(runtime.Call("test:spawn", {prisonmp::ScriptInteger(40), y}, error));
        Pump(runtime, probe, game);
        Check(runtime.Call("test:spawn", {prisonmp::ScriptInteger(44), prisonmp::ScriptInteger(44)}, error));
        Pump(runtime, probe, game);
        checkpoint = game.Checkpoint();
    }
    // A new server process, a new resource VM and a new game: only the id
    // (kept by the resource) and the checkpoint remain.
    Probe probe;
    LuaRuntime runtime = MakeProbe(probe);
    std::string error;
    Check(runtime.Start(error));
    FakeGame game(checkpoint);
    Check(runtime.Call("test:use", {prisonmp::ScriptInteger(15792671)}, error));
    Pump(runtime, probe, game);
    ExpectEveryNativeWorks(probe, "15792671", "15792678");
}

PRISONMP_TEST(world_natives_keep_no_table_on_the_simulator) {
    Probe probe;
    LuaRuntime runtime = MakeProbe(probe);
    std::string error;
    Check(runtime.Start(error));
    FakeGame game(kEmptyWorld);
    Check(runtime.Call("test:spawn", {prisonmp::ScriptInteger(40), prisonmp::ScriptInteger(41)}, error));
    Pump(runtime, probe, game);
    Check(runtime.Call("test:use", {prisonmp::ScriptInteger(15792671)}, error));
    Pump(runtime, probe, game);
    Check(probe.evals.size() == 13);
    for (const auto& request : probe.evals) {
        Check(request.first.find("__pmp_objects") == std::string::npos);
    }
    // No chunk left a global behind in the game's state.
    const std::vector<ScriptValue> globals = game.Run(
        "local names = {} for k in pairs(_G) do names[#names + 1] = tostring(k) end table.sort(names) "
        "return table.concat(names, ',')");
    Check(globals.size() == 2 && globals[1].stringValue.find("__pmp") == std::string::npos);
}

// The game bridge gives the simulator's chunks PrisonMP.ObjectIndex (the
// world natives resolve ids through it); client chunks stay without it.
PRISONMP_TEST(game_bridge_offers_object_index_to_the_simulator_only) {
    std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/client/src/game_lua.cpp", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Check(source.find("{\"ObjectIndex\", &LuaObjectIndex}") != std::string::npos);
    const size_t simulator = source.find("if simulator then");
    const size_t client = source.find("else", simulator);
    const size_t end = source.find("end\nfor _, name in ipairs", client);
    Check(simulator != std::string::npos && client != std::string::npos && end != std::string::npos);
    Check(source.substr(simulator, client - simulator).find("ObjectIndex = g.PrisonMP.ObjectIndex") !=
          std::string::npos);
    Check(source.substr(client, end - client).find("ObjectIndex") == std::string::npos);
}

} // namespace
