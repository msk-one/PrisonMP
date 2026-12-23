#include "test_support.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

namespace {

// The client sandbox chunk from game_lua.cpp, run in a stand-in for the
// game's Lua. The game's World.GetCell parks the cell in a global and its
// getters find the cell through that global, so a getter called without it
// fails, as in the game. StaffDir and PrisonDir stand for the two getters
// that walk the prison (about 45 ms each on Iron Fort); the stand-in counts
// their calls.
constexpr char kFakeGame[] = R"lua(
unpack = table.unpack
calls = {StaffDir = 0, PrisonDir = 0, Mat = 0}
local function getter(name, value)
  return function(cell, key)
    if rawget(_G, 'WorldCellX' .. cell.cx .. 'Y' .. cell.cy) ~= cell then error('cell not parked') end
    if calls[name] then calls[name] = calls[name] + 1 end
    return value
  end
end
local cellMeta = {CellGetterTable = {
  Mat = getter('Mat', 'Concrete'), Con = getter('Con', 1), Ind = getter('Ind', false),
  StaffDir = getter('StaffDir', 3), PrisonDir = getter('PrisonDir', 5),
  defaultGetter = function() error('default') end}}
local roomMeta = {RoomGetterTable = {Id = function() return 7 end}}
Game = {Time = function() return 1 end}
World = {GetCell = function(x, y)
  local cell = setmetatable({cx = x, cy = y, Room = setmetatable({}, roomMeta), LinkedObj = {},
    ObjectIds = function() return {11, 12} end}, cellMeta)
  _G['WorldCellX' .. x .. 'Y' .. y] = cell
  return cell
end}
Object = {GetProperty = function() end, GetMaterial = function() end, GetNearbyObjects = function() end}
PrisonMP = {Trigger = function() end, LocalActor = function() return 2 end, Balance = function() end,
  TimeIndex = function() end, ObjectPosition = function() end}
)lua";

std::string SandboxChunk() {
    std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/client/src/game_lua.cpp", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string open = "constexpr char kSandboxChunk[] = R\"lua(";
    const size_t begin = source.find(open);
    const size_t end = source.find(")lua\";", begin);
    Check(begin != std::string::npos && end != std::string::npos);
    return "local simulator = false\n" + source.substr(begin + open.size(), end - begin - open.size());
}

bool Run(lua_State* lua, const std::string& chunk, const char* name) {
    if (luaL_loadbuffer(lua, chunk.data(), chunk.size(), name) != LUA_OK || lua_pcall(lua, 0, 0, 0) != LUA_OK) {
        std::printf("    lua error: %s\n", lua_tostring(lua, -1));
        lua_pop(lua, 1);
        return false;
    }
    return true;
}

} // namespace

// World.GetCell answers a plain copy right away without the two slow
// getters; reading StaffDir or PrisonDir looks the cell up again for that
// one value. No cell global is left behind either way.
PRISONMP_TEST(client_get_cell_reads_slow_getters_only_when_asked) {
    lua_State* lua = luaL_newstate();
    luaL_requiref(lua, LUA_GNAME, luaopen_base, 1);
    luaL_requiref(lua, LUA_TABLIBNAME, luaopen_table, 1);
    luaL_requiref(lua, LUA_STRLIBNAME, luaopen_string, 1);
    luaL_requiref(lua, LUA_MATHLIBNAME, luaopen_math, 1);
    lua_settop(lua, 0);
    Check(Run(lua, kFakeGame, "=fake"));
    // The chunk empties the globals; keep the counters where a script can
    // still reach them.
    Check(Run(lua, "local c = calls\n" + SandboxChunk() + "\ncalls = c\n", "=sandbox"));
    Check(Run(lua,
              "local c = World.GetCell(4.7, 9)\n"
              "assert(c.x == 4 and c.y == 9, 'coordinates')\n"
              "assert(c.Mat == 'Concrete' and c.Con == 1 and c.Ind == false, 'cheap getters')\n"
              "assert(c.Room.Id == 7 and c.ObjectIds[2] == 12, 'room and objects')\n"
              "assert(calls.StaffDir == 0 and calls.PrisonDir == 0, 'slow getters read eagerly')\n"
              "assert(rawget(c, 'StaffDir') == nil, 'slow getter in the copy')\n"
              "assert(c.StaffDir == 3 and calls.StaffDir == 1 and calls.PrisonDir == 0, 'StaffDir on demand')\n"
              "assert(c.StaffDir == 3 and calls.StaffDir == 1, 'StaffDir read once')\n"
              "assert(c.PrisonDir == 5 and calls.PrisonDir == 1, 'PrisonDir on demand')\n"
              "assert(c.Nothing == nil, 'unknown key')\n"
              "for k in pairs(_G) do assert(type(k) ~= 'string' or k:sub(1, 9) ~= 'WorldCell', 'parked ' .. k) end\n"
              "local many = 0\n"
              "for i = 1, 50 do many = many + World.GetCell(i, i).Con end\n"
              "assert(many == 50 and calls.StaffDir == 1 and calls.PrisonDir == 1, 'bulk reads')\n",
              "=script"));
    lua_close(lua);
}
