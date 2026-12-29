#include "test_support.h"

#include "resource_manager.h"

#include "prisonmp/lua_runtime.h"
#include "prisonmp/resource_manifest.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <chrono>
#include <thread>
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
    -- The game knows its types by their exact names.
    if kind == 'Nonsense' or kind == 'nonsense' or kind == 'fire' then return nil end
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
    if o[name] ~= nil then return o[name] end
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
World = {
  GetCell = function(x, y)
    world.cells = world.cells or {}
    local key = x .. ',' .. y
    world.cells[key] = world.cells[key] or {Mat = 'Dirt', Ind = false}
    return world.cells[key]
  end,
}
PrisonMP = {
  ObjectIndex = function(id) return (find(id)) end,
  ObjectPosition = function(id)
    local _, o = find(id)
    if o then return o.x, o.y end
  end,
  Balance = function() return world.money end,
  SetBalance = function(money) world.money = money return 1 end,
}
-- The research list, as the game's data files give it: name, required item,
-- offered in this prison. The world keeps progress and orders by name.
local tree = {{'Warden', 0, 1}, {'Security', 1, 1}, {'Cctv', 2, 1}, {'RemoteAccess', 3, 1}, {'Cleaning', 1, 1},
  {'StaffVetting', 2, 0}}
world.research = world.research or {Warden = 1, Cctv = 0.25}
world.queued = world.queued or {Cctv = true}
completions = {}
if not world.old then
  PrisonMP.SetLockdown = function(on)
    if world.stuck == 'lockdown' then return 0 end
    world.lockdown = on == 1
    return 1
  end
  PrisonMP.CalmRiot = function()
    local calmed = world.rioting or 0
    world.rioting = 0
    return calmed
  end
  -- A hundred jobs a call, as the game does. What they uncover (later) waits
  -- once the first are done.
  PrisonMP.FinishBuilding = function()
    world.buildCalls = (world.buildCalls or 0) + 1
    local done = math.min(world.waiting or 0, 100)
    world.waiting = (world.waiting or 0) - done
    if done == 0 and world.later then world.waiting, world.later = world.later, nil end
    return done
  end
  -- What /build put in place and has not called a delivery off for, as the
  -- game counts it: "Bed=3=17" is three beds, type 17.
  local function allowance()
    if not world.allow then
      world.allow = {}
      for name, count, id in (world.installed or ''):gmatch('([%w_]+)=(%d+)=(%d+)') do
        world.allow[tonumber(id)] = {name = name, left = tonumber(count)}
      end
    end
    return world.allow
  end
  PrisonMP.InstalledByBuild = function(forget)
    local parts = {}
    for id, entry in pairs(allowance()) do
      if entry.left > 0 then parts[#parts + 1] = entry.name .. '=' .. entry.left .. '=' .. id end
    end
    if forget == 1 then world.allow, world.installed = {}, '' end
    return table.concat(parts, ',')
  end
  PrisonMP.TakeInstalledByBuild = function(id)
    local entry = allowance()[id]
    if not entry or entry.left <= 0 then return 0 end
    entry.left = entry.left - 1
    return 1
  end
  -- Materials come off the order, and one bed for each bed still on it that
  -- /build put in place.
  PrisonMP.CancelBuildingOrders = function()
    local ordered = world.ordered or 0
    world.ordered = 0
    local beds = allowance()[17]
    local off = math.min(world.bedsOrdered or 0, beds and beds.left or 0)
    if off > 0 then beds.left, world.bedsOrdered = beds.left - off, world.bedsOrdered - off end
    return ordered + off
  end
  PrisonMP.ObjectList = function(what)
    local ids = {}
    for i = 1, world.size do
      local o = world.slots[i]
      local person = o and (o.kind == 'Prisoner' or o.kind == 'Guard')
      if o and ((what == 1 and o.kind == 'Prisoner') or (what == 2 and not person)) then ids[#ids + 1] = o.u end
    end
    return table.concat(ids, ',')
  end
  PrisonMP.ObjectsOf = function(what)
    local ids = {}
    for i = 1, world.size do
      local o = world.slots[i]
      if o and ((what == 3 and o.kind == 'Guard') or (what == 4 and o.kind == '')) then ids[#ids + 1] = o.u end
    end
    return table.concat(ids, ',')
  end
  local function lay(plan, max)
    plan = plan or {left = 0, sources = 0, wanted = 0, unreached = 0}
    local placed = math.min(max, plan.left)
    plan.left = plan.left - placed
    return placed, plan.left, plan.sources, plan.wanted, plan.unreached
  end
  PrisonMP.AutoWire = function(max, without) world.without = without return lay(world.wires, max) end
  PrisonMP.PowerStations = function() return world.stations or '' end
  PrisonMP.PowerUsers = function() return world.users or '' end
  PrisonMP.AutoWater = function(max) return lay(world.pipes, max) end
  PrisonMP.WorldSize = function() return world.width or 0, world.height or 0 end
  PrisonMP.StartRiot = function(count)
    local free = world.free or 40
    local started = count == 0 and free or math.min(count, free)
    world.rioting = (world.rioting or 0) + started
    return started
  end
  PrisonMP.RunClockTo = function(minute)
    if world.paused then return 0 end
    world.clock = minute
    return 1
  end
  PrisonMP.ObjectsNear = function(x, y, radius)
    local found = {}
    for i = 1, world.size do
      local o = world.slots[i]
      local distance = o and math.sqrt((o.x - x) ^ 2 + (o.y - y) ^ 2)
      if o and distance <= radius then found[#found + 1] = {distance, o} end
    end
    table.sort(found, function(a, b) return a[1] < b[1] end)
    for i, f in ipairs(found) do
      found[i] = string.format('%d %d', f[2].u, (f[2].kind == 'Guard' or f[2].kind == 'Prisoner') and 1 or 0)
    end
    return table.concat(found, ',')
  end
  PrisonMP.ResearchItem = function(i)
    local r = tree[i]
    if r then return r[1], world.research[r[1]] or 0, world.queued[r[1]] and 1 or 0, r[2], r[3] end
  end
  PrisonMP.CompleteResearch = function(i)
    local r = tree[i]
    if not r or r[1] == world.stuck then return 0 end
    completions[#completions + 1] = r[1]
    world.research[r[1]], world.queued[r[1]] = 1, nil
    return 1
  end
end
function FakeWorld() return world end
function FakeCheckpoint()
  local parts = {}
  for i = 1, world.size do
    local o = world.slots[i]
    if o then
      parts[#parts + 1] = string.format('[%d] = {u = %d, kind = %q, x = %.17g, y = %.17g}', i, o.u, o.kind, o.x, o.y)
    end
  end
  local research = {}
  for _, r in ipairs(tree) do
    research[#research + 1] = string.format('%s = %.17g', r[1], world.research[r[1]] or 0)
  end
  return string.format('{size = %d, unique = %d, slots = {%s}, research = {%s}, queued = {}}', world.size,
    world.unique, table.concat(parts, ', '), table.concat(research, ', '))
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
    "    prisonmp.log('lost ' .. show(prisonmp.findObjects(id, 'Bed', 200)))\n"
    "    prisonmp.log('again ' .. show(prisonmp.deleteObject(id)))\n"
    "  end)\n"
    "end)\n"
    "local function names(ok, list) return show(ok, type(list) == 'table' and table.concat(list, '+') or list) end\n"
    "prisonmp.on('test:research', function()\n"
    "  prisonmp.thread(function()\n"
    "    local ok, items = prisonmp.getResearch()\n"
    "    if not ok then prisonmp.log('research ' .. show(ok, items)) return end\n"
    "    for _, r in ipairs(items) do\n"
    "      prisonmp.log('item ' .. show(r.name, string.format('%.2f', r.progress), r.done, r.queued, r.requires))\n"
    "    end\n"
    "  end)\n"
    "end)\n"
    "prisonmp.on('test:complete', function(name)\n"
    "  prisonmp.thread(function() prisonmp.log('complete ' .. names(prisonmp.completeResearch(name))) end)\n"
    "end)\n"
    "prisonmp.on('test:complete_all', function()\n"
    "  prisonmp.thread(function() prisonmp.log('all ' .. names(prisonmp.completeAllResearch())) end)\n"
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
    ExpectLogged(probe, "lost false unknown object " + id);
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
    Check(probe.evals.size() == 14);
    for (const auto& request : probe.evals) {
        Check(request.first.find("__pmp_objects") == std::string::npos);
    }
    // No chunk left a global behind in the game's state.
    const std::vector<ScriptValue> globals = game.Run(
        "local names = {} for k in pairs(_G) do names[#names + 1] = tostring(k) end table.sort(names) "
        "return table.concat(names, ',')");
    Check(globals.size() == 2 && globals[1].stringValue.find("__pmp") == std::string::npos);
}

PRISONMP_TEST(research_natives_list_and_complete_with_requirements) {
    Probe probe;
    LuaRuntime runtime = MakeProbe(probe);
    std::string error;
    Check(runtime.Start(error));
    FakeGame game(kEmptyWorld);
    Check(runtime.Call("test:research", {}, error));
    Pump(runtime, probe, game);
    ExpectLogged(probe, "item Warden 1.00 true false nil");
    ExpectLogged(probe, "item Security 0.00 false false Warden");
    ExpectLogged(probe, "item Cctv 0.25 false true Security");
    // An item this prison's research window leaves out is not listed, and
    // neither command touches it.
    Check(Lines(probe).find("StaffVetting") == std::string::npos);

    Check(runtime.Call("test:complete", {prisonmp::ScriptString("Cctv")}, error));
    Pump(runtime, probe, game);
    ExpectLogged(probe, "complete true Security+Cctv");
    Check(runtime.Call("test:complete", {prisonmp::ScriptString("Cctv")}, error));
    Pump(runtime, probe, game);
    ExpectLogged(probe, "complete true ");
    Check(runtime.Call("test:complete", {prisonmp::ScriptString("Nothing")}, error));
    Pump(runtime, probe, game);
    ExpectLogged(probe, "complete false unknown research Nothing");
    Check(runtime.Call("test:complete", {prisonmp::ScriptString("StaffVetting")}, error));
    Pump(runtime, probe, game);
    ExpectLogged(probe, "complete false unknown research StaffVetting");
    Check(runtime.Call("test:complete_all", {}, error));
    Pump(runtime, probe, game);
    ExpectLogged(probe, "all true RemoteAccess+Cleaning");
    // The game's completion ran once for each item, requirements first.
    const std::vector<ScriptValue> order = game.Run("return table.concat(completions, ',')");
    Check(order.size() == 2 && order[1].stringValue == "Security,Cctv,RemoteAccess,Cleaning");

    // Another game goes on from the checkpoint.
    FakeGame next(game.Checkpoint());
    probe.logs.clear();
    Check(runtime.Call("test:research", {}, error));
    Pump(runtime, probe, next);
    ExpectLogged(probe, "item Cctv 1.00 true false Security");
    ExpectLogged(probe, "item RemoteAccess 1.00 true false Cctv");
}

PRISONMP_TEST(research_natives_say_why_they_failed) {
    Probe probe;
    LuaRuntime runtime = MakeProbe(probe);
    std::string error;
    Check(runtime.Start(error));
    FakeGame old("{size = 0, unique = 1, slots = {}, old = true}");
    Check(runtime.Call("test:research", {}, error));
    Pump(runtime, probe, old);
    ExpectLogged(probe, "research false the simulating game needs a newer PrisonMP");
    Check(runtime.Call("test:complete_all", {}, error));
    Pump(runtime, probe, old);
    ExpectLogged(probe, "all false the simulating game needs a newer PrisonMP");
    FakeGame stuck("{size = 0, unique = 1, slots = {}, stuck = 'Cctv'}");
    Check(runtime.Call("test:complete", {prisonmp::ScriptString("RemoteAccess")}, error));
    Pump(runtime, probe, stuck);
    ExpectLogged(probe, "complete false the game did not complete Cctv");
}

// The sample resources/admin_tools, answered by the stand-in game.
struct AdminTools {
    explicit AdminTools(const std::string& world) : game(world) {
        prisonmp::ResourceDescriptor descriptor;
        std::string error;
        Check(prisonmp::ParseResourceDescriptor(Read("resource.conf"), descriptor, error));
        ResourcePackage package;
        package.name = "admin_tools";
        package.version = 1;
        package.permissions = {"world.edit"};
        const std::string source = Read("server.lua");
        package.serverSource.assign(source.begin(), source.end());
        std::vector<ResourcePackage> packages;
        packages.push_back(std::move(package));
        manager = std::make_unique<prisonmp::ResourceManager>(std::move(packages));
        prisonmp::ResourceHostActions actions;
        actions.log = [this](const std::string& line) { logs.push_back(line); };
        actions.readyActors = [] { return std::vector<uint16_t>{1, 2}; };
        actions.sendScriptEvent = [this](int32_t target, const prisonmp::ScriptEvent& event) {
            std::string text = std::to_string(target) + " " + event.name;
            for (const ScriptValue& value : event.args) {
                text += " " + value.stringValue;
                for (const ScriptValue& line : value.tableValues) {
                    text += "|" + line.stringValue;
                }
            }
            sent.push_back(text);
            return true;
        };
        // Player 2 is the admin.
        actions.query = [](const std::string& kind, const ScriptValue& argument, ScriptValue& value) {
            if (kind == "players") {
                value.type = ScriptValueType::Table;
                value.tableKeys = {prisonmp::ScriptInteger(1), prisonmp::ScriptInteger(2)};
                value.tableValues = value.tableKeys;
                return true;
            }
            if (kind == "playerName") {
                value = prisonmp::ScriptString(argument.integerValue == 1 ? "Ada Lovelace" : "Bo");
                return true;
            }
            if (kind != "isAllowed") {
                return false;
            }
            value = Bool(!argument.tableValues.empty() && argument.tableValues[0].integerValue == 2);
            return true;
        };
        actions.simulatorEval = [this](const std::string&, const std::string& source, const std::string& event) {
            evals.emplace_back(source, event);
            return true;
        };
        actions.reloadPlayers = [this](const std::string&) {
            ++reloads;
            return true;
        };
        manager->Attach(actions);
        manager->StartAll();
        Check(manager->State("admin_tools") == prisonmp::ResourceRunState::Running);
    }

    static std::string Read(const std::string& file) {
        std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/resources/admin_tools/" + file, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    // Types a command and returns the last answer sent to a player.
    std::string Type(uint16_t actor, const std::string& line) {
        sent.clear();
        manager->OnCommand(actor, line);
        return Pump();
    }

    // A player's game tells where its mouse or camera is.
    std::string Here(uint16_t actor, const std::string& what, ScriptValue x, ScriptValue y) {
        sent.clear();
        prisonmp::ScriptEvent event;
        event.name = "admin_tools:here";
        event.args = {prisonmp::ScriptString(what), std::move(x), std::move(y)};
        Check(manager->OnClientEvent(actor, event));
        return Pump();
    }

    std::string Pump() {
        manager->Tick();
        while (answered < evals.size()) {
            const auto request = evals[answered++];
            manager->OnSimulatorResult(request.second, game.Run(request.first));
            manager->Tick();
        }
        if (manager->State("admin_tools") != prisonmp::ResourceRunState::Running) {
            std::printf("admin_tools stopped: %s\n", logs.empty() ? "" : logs.back().c_str());
        }
        Check(manager->State("admin_tools") == prisonmp::ResourceRunState::Running);
        return sent.empty() ? "" : sent.back();
    }

    // For a command that pauses between its rounds: waits for the answer.
    void ExpectSoon(uint16_t actor, const std::string& line, const std::string& answer) {
        std::string got = Type(actor, line);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (got != answer && std::chrono::steady_clock::now() < until) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            const std::string next = Pump();
            got = next.empty() ? got : next;
        }
        if (got != answer) {
            std::printf("%s: '%s', expected '%s'\n", line.c_str(), got.c_str(), answer.c_str());
        }
        Check(got == answer);
    }

    void Expect(uint16_t actor, const std::string& line, const std::string& answer) {
        const std::string got = Type(actor, line);
        if (got != answer) {
            std::printf("%s: '%s', expected '%s'\n", line.c_str(), got.c_str(), answer.c_str());
        }
        Check(got == answer);
    }

    FakeGame game;
    std::vector<std::string> logs;
    std::vector<std::string> sent;
    std::vector<std::pair<std::string, std::string>> evals;
    size_t answered = 0;
    int reloads = 0;
    std::unique_ptr<prisonmp::ResourceManager> manager;
};

PRISONMP_TEST(admin_tools_money_answers_the_admin_only) {
    AdminTools tools("{size = 0, unique = 1, slots = {}, money = 25000.4}");
    const std::string to = "2 admin_tools:notice ";
    tools.Expect(2, "money", to + "Balance: $25000");
    // Reading tells nobody else. A change tells the other player who made it.
    Check(tools.sent.size() == 1);
    tools.Expect(2, "money 5000", to + "Balance: $5000 (was $25000)");
    Check(tools.sent.size() == 2 && tools.sent[0] == "1 admin_tools:notice Bo set the balance to $5000 (was $25000)");
    tools.Expect(2, "money +250", to + "Balance: $5250 (was $5000)");
    tools.Expect(2, "money -6000", to + "Balance: $-750 (was $5250)");
    tools.Expect(2, "money 999999999999", to + "Balance: $100000000 (was $-750)");
    for (const char* bad : {"money lots", "money nan", "money 1e999", "money 0x10", "money +"}) {
        tools.Expect(2, bad, to + "Use /money AMOUNT, /money +AMOUNT or /money -AMOUNT");
    }
    tools.Expect(2, "money", to + "Balance: $100000000");

    // Both commands tell /help what they do, and that they are for admins.
    const std::vector<prisonmp::CommandInfo> commands = tools.manager->Commands();
    Check(commands.size() == 13 && commands[0].name == "money" && commands[1].name == "research");
    for (const prisonmp::CommandInfo& command : commands) {
        Check(command.restricted && !command.description.empty());
    }

    // Player 1 may not: nothing reaches the game.
    const size_t before = tools.evals.size();
    tools.Type(1, "money 1");
    tools.Type(1, "research all");
    Check(tools.evals.size() == before);
}

PRISONMP_TEST(admin_tools_research_lists_and_completes) {
    AdminTools tools(kEmptyWorld);
    const std::string to = "2 admin_tools:notice ";
    tools.Expect(2, "research",
                 "2 admin_tools:research |Researched (1): Warden|Left (4): Security Cctv 25% RemoteAccess Cleaning");
    tools.Expect(2, "research nothing", to + "No such research. /research lists the names");
    tools.Expect(2, "research remote access", to + "Researched Security, Cctv, RemoteAccess");
    tools.Expect(2, "research CCTV", to + "Already researched");
    tools.Expect(2, "research all", to + "Researched Cleaning");
    tools.Expect(2, "research list",
                 "2 admin_tools:research |Researched (5): Warden Security Cctv RemoteAccess Cleaning|Left (0):");
    // The console reads the list in the log.
    tools.Expect(0, "research", "");
    bool logged = false;
    for (const std::string& line : tools.logs) {
        logged = logged || line.find("Researched (5): Warden Security") != std::string::npos;
    }
    Check(logged);

    AdminTools old("{size = 0, unique = 1, slots = {}, old = true}");
    old.Expect(2, "research all",
               to + "Reading the research failed: the player whose game runs the prison has to update PrisonMP");
}

PRISONMP_TEST(admin_tools_spawn_and_remove_at_the_mouse) {
    AdminTools tools("{size = 1, unique = 100, slots = {[1] = {u = 90, kind = 'Guard', x = 10, y = 12}}}");
    const std::string to = "2 admin_tools:notice ";
    const auto at = [](int64_t value) { return prisonmp::ScriptInteger(value); };
    tools.Expect(2, "spawn", to + "Use /spawn TYPE, such as /spawn Bed");
    tools.Expect(2, "spawn Bed') os.exit() --", to + "Use /spawn TYPE, such as /spawn Bed");
    // An answer nobody asked for does nothing.
    Check(tools.Here(2, "mouse", at(5), at(5)).empty() && tools.Here(1, "mouse", at(5), at(5)).empty());
    Check(tools.evals.empty());
    tools.Expect(2, "spawn Bed", "2 admin_tools:where mouse");
    Check(tools.Here(1, "mouse", at(5), at(5)).empty());
    Check(tools.Here(2, "mouse", at(10), at(11)) == to + "Spawned Bed at 10, 11");
    Check(tools.Here(2, "mouse", at(10), at(11)).empty());
    tools.Expect(2, "spawn Nonsense", "2 admin_tools:where mouse");
    Check(tools.Here(2, "mouse", at(10), at(11)) ==
          to + "The game has no object called Nonsense. Names are as the game writes them, such as Bed, Fire, "
               "Prisoner or Knife");
    // Typed without its capital, the name is tried with it.
    tools.Expect(2, "spawn fire", "2 admin_tools:where mouse");
    Check(tools.Here(2, "mouse", at(20), at(21)) == to + "Spawned Fire at 20, 21");
    tools.Expect(2, "spawn nonsense", "2 admin_tools:where mouse");
    Check(tools.Here(2, "mouse", at(10), at(11)).find("The game has no object called nonsense.") != std::string::npos);
    tools.Expect(2, "spawn Bed", "2 admin_tools:where mouse");
    Check(tools.Here(2, "mouse", prisonmp::ScriptNil(), prisonmp::ScriptNil()) == to + "Point at the prison with your mouse");
    // The guard is nearer than the bed, and stays.
    tools.Expect(2, "remove", "2 admin_tools:where mouse");
    Check(tools.Here(2, "mouse", at(10), at(12)) == to + "Removed Bed");
    tools.Expect(2, "remove", "2 admin_tools:where mouse");
    Check(tools.Here(2, "mouse", at(10), at(12)) == to + "There is no object under your mouse");
    tools.Expect(0, "remove", "");
    // Player 1 may do none of it.
    const size_t before = tools.evals.size();
    for (const char* line : {"spawn Bed", "remove", "goto Bo", "lockdown on", "calm", "riot", "build", "cleanup prisoners", "cleanup buildings", "time 8"}) {
        tools.Expect(1, line, "");
    }
    Check(tools.evals.size() == before);
}

PRISONMP_TEST(admin_tools_goto_lockdown_calm_and_time) {
    AdminTools tools("{size = 0, unique = 1, slots = {}, rioting = 12}");
    const std::string to = "2 admin_tools:notice ";
    tools.Expect(2, "goto nobody", to + "Use /goto PLAYER with a name or number of somebody here");
    tools.Expect(2, "goto ada lovelace", "1 admin_tools:where camera");
    Check(tools.Here(1, "camera", prisonmp::ScriptInteger(40), prisonmp::ScriptInteger(41)) ==
          to + "Looking where Ada Lovelace looks");
    Check(tools.sent.size() == 2 && tools.sent[0].rfind("2 admin_tools:look", 0) == 0);
    tools.Expect(2, "goto 1", "1 admin_tools:where camera");

    tools.Expect(2, "lockdown", to + "Use /lockdown on or /lockdown off");
    tools.Expect(2, "lockdown on", to + "Lockdown: every door is locked");
    Check(tools.sent.size() == 2 && tools.sent[0] == "1 admin_tools:notice Bo started a lockdown");
    tools.Expect(2, "lockdown off", to + "The lockdown is over");
    tools.Expect(2, "calm", to + "12 prisoners gave up. They may riot again if the cause is still there");
    tools.Expect(2, "calm", to + "Nobody is rioting");
    Check(tools.sent.size() == 1);
    tools.Expect(2, "riot", to + "40 prisoners riot. /calm ends it");
    Check(tools.sent.size() == 2 && tools.sent[0] == "1 admin_tools:notice Bo started a riot of 40 prisoners");
    tools.Expect(2, "riot 5", to + "5 prisoners riot. /calm ends it");
    tools.Expect(2, "riot 1", to + "1 prisoner riots. /calm ends it");
    for (const char* bad : {"riot 0", "riot -3", "riot 10001", "riot soon", "riot 1.5"}) {
        tools.Expect(2, bad, to + "Use /riot for every prisoner or /riot NUMBER for that many");
    }
    tools.Expect(2, "calm", to + "46 prisoners gave up. They may riot again if the cause is still there");
    AdminTools site("{size = 0, unique = 1, slots = {}, waiting = 37}");
    site.ExpectSoon(2, "build", to + "37 building jobs finished");
    Check(site.sent.size() == 2 && site.sent[0] == "1 admin_tools:notice Bo finished everything that waited to be built");
    site.Expect(2, "build", to + "Nothing waits to be built");
    Check(site.sent.size() == 1);
    // A big plan goes a hundred jobs a round, and what the first jobs
    // uncover is finished too: one /build does it all. /ib is its short name.
    AdminTools plan("{size = 0, unique = 1, slots = {}, waiting = 237, later = 5}");
    plan.ExpectSoon(2, "ib", to + "242 building jobs finished");
    const std::vector<ScriptValue> calls = plan.game.Run("return FakeWorld().buildCalls, FakeWorld().waiting");
    Check(calls.size() == 3 && calls[1].integerValue == 10 && calls[2].integerValue == 0);
    // What was ordered for it is called off: the order, the bricks and steel
    // still on a truck, and one delivery for each of the three beds it put in
    // place: the bed still on the order, the boxed bed on the truck and one
    // on the ground. Food on the same truck, bricks a workman carries, bricks
    // on the ground, another boxed bed and a boxed toilet stay.
    AdminTools road(
        "{size = 12, unique = 100, waiting = 3, ordered = 60, bedsOrdered = 1, installed = 'Bed=3=17', slots = {"
        "{u = 11, kind = 'SupplyTruck', x = 1, y = 1}, {u = 12, kind = 'Workman', x = 5, y = 5}, "
        "{u = 13, kind = 'Stack', x = 1, y = 1, Contents = 'Brick', Loaded = true, ['CarrierId.u'] = 11}, "
        "{u = 14, kind = 'Stack', x = 1, y = 1, Contents = 'Steel', Loaded = true, ['CarrierId.u'] = 11}, "
        "{u = 15, kind = 'Stack', x = 1, y = 1, Contents = 'Ingredients', Loaded = true, ['CarrierId.u'] = 11}, "
        "{u = 16, kind = 'Stack', x = 5, y = 5, Contents = 'Brick', Loaded = true, ['CarrierId.u'] = 12}, "
        "{u = 17, kind = 'Stack', x = 8, y = 8, Contents = 'Brick'}, "
        "{u = 18, kind = 'Box', x = 1, y = 1, Contents = 'Bed', Loaded = true, ['CarrierId.u'] = 11}, "
        "{u = 19, kind = 'Box', x = 8, y = 9, Contents = 'Bed'}, "
        "{u = 20, kind = 'Box', x = 8, y = 10, Contents = 'Bed'}, "
        "{u = 21, kind = 'Box', x = 8, y = 11, Contents = 'Toilet'}, "
        "{u = 22, kind = 'Box', x = 5, y = 5, Contents = 'Bed', Loaded = true, ['CarrierId.u'] = 12}}}");
    road.ExpectSoon(2, "build", to + "3 building jobs finished. 4 deliveries for them called off");
    const std::vector<ScriptValue> left = road.game.Run(
        "local w, ids = FakeWorld(), {} for i = 1, w.size do if w.slots[i] then ids[#ids + 1] = w.slots[i].u end end "
        "return table.concat(ids, ' '), w.ordered, w.installed, w.bedsOrdered");
    Check(left.size() == 5 && left[1].stringValue == "11 12 15 16 17 20 21 22" && left[2].integerValue == 0 &&
          left[3].stringValue.empty() && left[4].integerValue == 0);
    AdminTools locked("{size = 0, unique = 1, slots = {}, free = 0}");
    locked.Expect(2, "riot", to + "Nobody is free to start a riot");
    tools.Expect(2, "time 8", to + "The clock runs ahead to 08:00");
    tools.Expect(2, "time 21:30", to + "The clock runs ahead to 21:30");
    const std::vector<ScriptValue> clock = tools.game.Run("return FakeWorld().clock");
    Check(clock.size() == 2 && clock[1].integerValue == 21 * 60 + 30);
    for (const char* bad : {"time", "time 24", "time 8:60", "time noon", "time -1", "time 8:"}) {
        tools.Type(2, bad);
    }
    tools.Expect(2, "time 24", to + "Use /time HH or /time HH:MM");

    AdminTools paused("{size = 0, unique = 1, slots = {}, paused = true, stuck = 'lockdown'}");
    paused.Expect(2, "time 8", to + "The clock failed: the game is paused");
    paused.Expect(2, "lockdown on", to + "The lockdown failed: the game did not change the lockdown");
    AdminTools old("{size = 0, unique = 1, slots = {}, old = true}");
    old.Expect(2, "calm", to + "Calming failed: the player whose game runs the prison has to update PrisonMP");
    old.Expect(2, "riot", to + "The riot failed: the player whose game runs the prison has to update PrisonMP");
    old.Expect(2, "build", to + "Building failed: the player whose game runs the prison has to update PrisonMP");
}

PRISONMP_TEST(admin_tools_cleanup_prisoners_and_buildings) {
    // Three prisoners, a guard, a dog, a truck, a tree, and two things somebody built, on a 3 by 2 prison with one
    // brick cell indoors, one paved and one road.
    const char* prison =
        "{size = 9, unique = 100, width = 3, height = 2, slots = {"
        "{u = 11, kind = 'Prisoner', x = 1, y = 1}, {u = 12, kind = 'Prisoner', x = 1, y = 1}, "
        "{u = 13, kind = 'Guard', x = 1, y = 1}, {u = 14, kind = 'Bed', x = 1, y = 1}, "
        "{u = 15, kind = 'Prisoner', x = 2, y = 1}, {u = 16, kind = 'Dog', x = 2, y = 1}, "
        "{u = 17, kind = 'SupplyTruck', x = 0, y = 0}, {u = 18, kind = 'Tree', x = 2, y = 0}, "
        "{u = 19, kind = 'Toilet', x = 1, y = 1}}, "
        "cells = {['1,1'] = {Mat = 'BrickWall', Ind = true}, ['2,1'] = {Mat = 'PavingStone', Ind = false}, "
        "['0,0'] = {Mat = 'Road', Ind = false}}}";
    AdminTools tools(prison);
    const std::string to = "2 admin_tools:notice ";
    tools.Expect(2, "cleanup", to + "Use /cleanup prisoners, people, unknown, map or buildings");
    tools.Expect(2, "cleanup all", to + "Use /world reset to start the prison over");
    tools.Expect(2, "cleanup prisoners", to + "3 prisoners removed");
    Check(tools.sent.size() == 2 && tools.sent[0] == "1 admin_tools:notice Bo removed every prisoner");
    tools.Expect(2, "cleanup prisoners", to + "There are no prisoners");
    tools.Expect(2, "cleanup buildings", to + "Removed 2 objects and cleared 2 cells. The prison loads again for everyone else");
    Check(tools.sent.size() == 2 && tools.sent[0] == "1 admin_tools:notice Bo removed everything that was built. The prison loads again");
    // The other players loaded the cleared prison again, once.
    Check(tools.reloads == 1);
    tools.Expect(2, "cleanup buildings", to + "Nothing is built here");
    Check(tools.reloads == 1);
    // The guard, the dog, the truck and the tree are still there, and the road is a road.
    const std::vector<ScriptValue> left = tools.game.Run(
        "local w, kinds = FakeWorld(), {} for i = 1, w.size do if w.slots[i] then kinds[#kinds + 1] = w.slots[i].kind end end "
        "return table.concat(kinds, ' '), w.cells['0,0'].Mat, w.cells['1,1'].Mat, tostring(w.cells['1,1'].Ind)");
    Check(left.size() == 5 && left[1].stringValue == "Guard Dog SupplyTruck Tree" && left[2].stringValue == "Road" &&
          left[3].stringValue == "Dirt" && left[4].stringValue == "false");

    // A prison from elsewhere, down to its map: the people go, staff and
    // visitors and dogs too, and the two objects of a mod nobody has here.
    // The bed, the truck and the tree stay.
    AdminTools imported(
        "{size = 9, unique = 100, width = 3, height = 2, slots = {"
        "{u = 11, kind = 'Prisoner', x = 1, y = 1}, {u = 12, kind = '', x = 1, y = 1}, "
        "{u = 13, kind = 'Guard', x = 1, y = 1}, {u = 14, kind = 'Bed', x = 1, y = 1}, "
        "{u = 15, kind = 'Visitor', x = 2, y = 1}, {u = 16, kind = 'Dog', x = 2, y = 1}, "
        "{u = 17, kind = 'SupplyTruck', x = 0, y = 0}, {u = 18, kind = 'Tree', x = 2, y = 0}, "
        "{u = 19, kind = '', x = 1, y = 1}}, cells = {}}");
    imported.Expect(2, "cleanup map", to + "4 people removed");
    Check(imported.sent.size() == 4 && imported.sent[1] == "2 admin_tools:notice 2 unknown objects removed");
    const std::vector<ScriptValue> kept = imported.game.Run(
        "local w, kinds = FakeWorld(), {} for i = 1, w.size do if w.slots[i] then kinds[#kinds + 1] = w.slots[i].kind end end "
        "return table.concat(kinds, ' ')");
    Check(kept.size() == 2 && kept[1].stringValue == "Bed SupplyTruck Tree");
    imported.Expect(2, "cleanup people", to + "There is nobody in the prison");
    imported.Expect(2, "cleanup unknown", to + "Every object in the prison is one the game knows");

    AdminTools huge("{size = 0, unique = 1, slots = {}, width = 2000, height = 300}");
    huge.Expect(2, "cleanup buildings", to + "This prison is too big to clear");
    Check(huge.reloads == 0);

    AdminTools old("{size = 0, unique = 1, slots = {}, old = true}");
    old.Expect(2, "cleanup prisoners", to + "The cleanup failed: the player whose game runs the prison has to update PrisonMP");
    old.Expect(2, "cleanup buildings", to + "The cleanup failed: the player whose game runs the prison has to update PrisonMP");
    old.Expect(2, "cleanup people", to + "The cleanup failed: the player whose game runs the prison has to update PrisonMP");
    old.Expect(2, "cleanup unknown", to + "The cleanup failed: the player whose game runs the prison has to update PrisonMP");
}

// /auto wire and /auto water ask the simulating game round after round and
// say what came of it.
PRISONMP_TEST(admin_tools_auto_wire_and_water) {
    AdminTools tools("{size = 0, unique = 1, slots = {}, wires = {left = 700, sources = 2, wanted = 40, unreached = 3}, "
                     "pipes = {left = 0, sources = 0, wanted = 5, unreached = 5}}");
    const std::string to = "2 admin_tools:notice ";
    tools.Expect(2, "auto", to + "Use /auto wire or /auto water");
    tools.Expect(2, "auto servo", to + "Use /auto wire or /auto water");
    tools.ExpectSoon(2, "auto wire", to + "700 cells of cables laid. 3 could not be reached");
    // Three rounds of 300 at most, and the others heard of it once.
    Check(std::count(tools.sent.begin(), tools.sent.end(),
                     std::string("1 admin_tools:notice Bo laid cables to everything that uses power")) <= 1);
    tools.Expect(2, "auto wire", to + "Everything that uses power has it already. 3 could not be reached");
    tools.Expect(2, "auto water", to + "Build a water pump station first");

    AdminTools none("{size = 0, unique = 1, slots = {}, pipes = {left = 0, sources = 1, wanted = 0, unreached = 0}}");
    none.Expect(2, "auto water", to + "Everything that uses water has it already");

    // The game is asked which objects have no power: the lamp does, the cooker does not. A station that is off
    // stops everything before a cable is laid.
    AdminTools asked("{size = 3, unique = 100, slots = {{u = 11, kind = 'PowerStation', On = true}, "
                     "{u = 12, kind = 'Light', Powered = true}, {u = 13, kind = 'Cooker', Powered = false}}, "
                     "stations = '11', users = '12,13', wires = {left = 5, sources = 1, wanted = 1, unreached = 0}}");
    asked.Expect(2, "auto wire", to + "5 cells of cables laid");
    const std::vector<ScriptValue> without = asked.game.Run("return FakeWorld().without");
    Check(without.size() == 2 && without[1].stringValue == "13");
    AdminTools off("{size = 2, unique = 100, slots = {{u = 11, kind = 'PowerStation', On = false}, "
                   "{u = 12, kind = 'PowerStation', On = true}}, stations = '11,12', users = '', "
                   "wires = {left = 5, sources = 2, wanted = 0, unreached = 0}}");
    off.Expect(2, "auto wire",
               to + "1 of 2 power stations are off or overloaded. Switch them on, or add capacitors, and try again");

    AdminTools old("{size = 0, unique = 1, slots = {}, old = true}");
    old.Expect(2, "auto wire", to + "Laying cables failed: the player whose game runs the prison has to update PrisonMP");
}

// The bridge offers research and orders to the simulator's chunks only.
PRISONMP_TEST(game_bridge_offers_research_to_the_simulator_only) {
    std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/client/src/game_lua.cpp", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t simulator = source.find("if simulator then");
    const size_t client = source.find("else", simulator);
    const size_t end = source.find("end\nfor _, name in ipairs", client);
    Check(simulator != std::string::npos && client != std::string::npos && end != std::string::npos);
    for (const char* name : {"ResearchItem", "CompleteResearch", "SetLockdown", "CalmRiot", "StartRiot", "FinishBuilding", "CancelBuildingOrders", "InstalledByBuild", "TakeInstalledByBuild", "ObjectList", "ObjectsOf", "AutoWire", "AutoWater", "PowerStations", "PowerUsers", "WorldSize", "RunClockTo", "ObjectsNear"}) {
        const std::string text = name;
        Check(source.find("{\"" + text + "\", &Lua" + text + "}") != std::string::npos);
        Check(source.substr(simulator, client - simulator).find(text + " = g.PrisonMP." + text) != std::string::npos);
        Check(source.substr(client, end - client).find(text) == std::string::npos);
    }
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
