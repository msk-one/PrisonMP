#include "game_lua.h"

#include "game_orders.h"
#include "game_utilities.h"
#include "game_research.h"
#include "game_view.h"

#include <windows.h>
#include <intrin.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string_view>

namespace prisonmp::game_lua {

namespace {

// Lua 5.1 as the game builds it (x64, lua_Number is double). A stack slot is
// a TValue: the value, then its type tag.
struct GameTValue {
    uint64_t value;
    int32_t type;
    int32_t padding;
};
static_assert(sizeof(GameTValue) == 16);

// lua_State fields (lstate.h): top, base, ci, stack; CallInfo.top.
constexpr size_t kStateTop = 0x10;
constexpr size_t kStateBase = 0x18;
constexpr size_t kStateCallInfo = 0x28;
constexpr size_t kStateStack = 0x40;
constexpr size_t kCallInfoTop = 0x10;
// lua_State hook fields (as lua_newthread copies them at 0x800BEB) and the
// global_State allocator and byte count (as luaL_newstate fills them).
constexpr size_t kStateGlobal = 0x20;
constexpr size_t kStateHookMask = 0x64;
constexpr size_t kStateBaseHookCount = 0x68;
constexpr size_t kStateHookCount = 0x6C;
constexpr size_t kStateHook = 0x70;
constexpr uint8_t kHookMaskCount = 8;
constexpr size_t kGlobalAlloc = 0x10;
constexpr size_t kGlobalAllocData = 0x18;
constexpr size_t kGlobalTotalBytes = 0x78;
// TString: length after the common header, characters after the struct.
constexpr size_t kStringLength = 0x10;
constexpr size_t kStringData = 0x18;
constexpr int32_t kTypeNil = 0;
constexpr int32_t kTypeBoolean = 1;
constexpr int32_t kTypeNumber = 3;
constexpr int32_t kTypeString = 4;
constexpr const char* kTypeNames[] = {"nil",   "boolean",  "lightuserdata", "number", "string",
                                      "table", "function", "userdata",      "thread"};
constexpr int kMultipleResults = -1;
constexpr int kMaxResults = static_cast<int>(kMaxScriptArgs) - 1;

// ScriptSystemInit (0x46D0D0): the Game table's luaL_Reg names Game.Time
// (lea rax at +0x229), then luaL_register (+0x24A), luaL_loadbuffer
// (+0x266) and the protected call of "print = Game.DebugOut": lea rdx,
// f_call (+0x292) and luaD_pcall (+0x29C), the inlined lua_pcall.
constexpr uint32_t kInitTimeLea = 0x229;
constexpr uint32_t kInitRegisterCall = 0x24A;
constexpr uint32_t kInitLoadBufferCall = 0x266;
constexpr uint32_t kInitCallLea = 0x292;
constexpr uint32_t kInitProtectedCall = 0x29C;
// Game.Time (0x46D620) pushes its result with lua_pushnumber at +0x45.
constexpr uint32_t kTimePushNumberCall = 0x45;
// The scripted-object setup (0x7BFBC0, "World-%s") builds a 0x48-byte
// ScriptSystem (constructor called at 0x7BFD9E with a name), initialises it
// (0x7BFE21), then runs three registration functors, each called through
// slot 0 of its vtable with (functor, lua_State*): World (lea at 0x7BFE29,
// GetCell, ObjectIds), the campaign and grant API in Game and friends (lea
// at 0x7BFE89: Spawn, SpawnPrisoners, Delivery, CamMove, GetObject, ...) and
// Object (lea at 0x7BFEEB). The bridge builds its own state the same way.
constexpr uint32_t kObjectScriptsConstructCall = 0x7BFD9E;
constexpr uint32_t kObjectScriptsInitCall = 0x7BFE21;
constexpr uint32_t kRegistrationLeas[] = {0x7BFE29, 0x7BFE89, 0x7BFEEB};
constexpr size_t kScriptSystemBytes = 0x48;
// lua_pushlstring is called by Object.GetMaterial (0x469600) at 0x4696CD;
// lua_error ends the base library's error() (0x80D420) at 0x80D51F.
constexpr uint32_t kPushStringCall = 0x4696CD;
constexpr uint32_t kErrorCall = 0x80D51F;

using ScriptSystemInitFn = void(__fastcall*)(void* scriptSystem);
using ScriptSystemConstructFn = void*(__fastcall*)(void* scriptSystem, const void* name, int flags);
using RegistrationFn = void(__fastcall*)(void* functor, void* lua);
using LuaCFunction = int(__cdecl*)(void* lua);
struct LuaReg {
    const char* name;
    LuaCFunction function;
};
using RegisterFn = void(__fastcall*)(void* lua, const char* name, const LuaReg* functions);
using LoadBufferFn = int(__fastcall*)(void* lua, const char* buffer, size_t size, const char* name);
using ProtectedCallFn = int(__fastcall*)(void* lua, void* function, void* data, ptrdiff_t oldTop,
                                         ptrdiff_t errorFunction);
using PushNumberFn = void(__fastcall*)(void* lua, double value);
using PushStringFn = void(__fastcall*)(void* lua, const char* text, size_t size);
using ErrorFn = int(__fastcall*)(void* lua);
using AllocFn = void*(__cdecl*)(void* data, void* block, size_t oldSize, size_t newSize);
using HookFn = void(__cdecl*)(void* lua, void* debug);

ScriptSystemInitFn g_scriptSystemInit = nullptr;
ScriptSystemConstructFn g_scriptSystemConstruct = nullptr;
void* g_registrations[std::size(kRegistrationLeas)] = {};
bool (*g_mapLoaded)() = nullptr;
RegisterFn g_register = nullptr;
LoadBufferFn g_loadBuffer = nullptr;
ProtectedCallFn g_protectedCall = nullptr;
void* g_callFunction = nullptr;
PushNumberFn g_pushNumber = nullptr;
PushStringFn g_pushString = nullptr;
ErrorFn g_error = nullptr;
bool g_installed = false;
LogFn g_log = nullptr;
uint16_t (*g_localActor)() = nullptr;

struct BridgeAllocator {
    AllocFn original;
    void* data;
    const void* global;
};

// Game thread only: one of the bridge's own ScriptSystems, built on first use
// and kept for the process (its functions read the current world when
// called). The client one is read-only; the simulator one runs server
// resources' chunks with the game's whole API.
struct Bridge {
    const char* name;
    void* lua;
    BridgeAllocator allocator;
    alignas(8) uint8_t scripts[kScriptSystemBytes];
    bool simulator;
    bool failed;
};
Bridge g_clientBridge{"PrisonMP", nullptr, {}, {}, false, false};
Bridge g_simulatorBridge{"PrisonMPSim", nullptr, {}, {}, true, false};

struct EvalRequest {
    std::string source;
    std::string resultEvent;
    bool simulator;
    uint32_t id;
};
std::mutex g_queueLock;
std::deque<EvalRequest> g_evals;
std::vector<LocalEvent> g_events;
std::vector<SimulatorResult> g_simulatorResults;
size_t g_droppedEvents = 0;

void Logf(const char* format, ...) {
    if (g_log == nullptr) {
        return;
    }
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g_log(line);
}

uint8_t* RelativeTarget(uint8_t* instruction, size_t opcodeBytes) {
    int32_t displacement = 0;
    std::memcpy(&displacement, instruction + opcodeBytes, sizeof(displacement));
    return instruction + opcodeBytes + 4 + displacement;
}

template <typename T>
T Field(const void* base, size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

template <typename T>
void SetField(void* base, size_t offset, T value) {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(value));
}

GameTValue* StackBase(void* lua) {
    return Field<GameTValue*>(lua, kStateBase);
}

int GetTop(void* lua) {
    return static_cast<int>(Field<GameTValue*>(lua, kStateTop) - StackBase(lua));
}

// Only ever shrinks the stack back to a height it had.
void SetTop(void* lua, int top) {
    SetField(lua, kStateTop, StackBase(lua) + top);
}

const GameTValue* Arg(void* lua, int index) {
    return StackBase(lua) + (index - 1);
}

ScriptValue Bool(bool value) {
    ScriptValue out;
    out.type = ScriptValueType::Bool;
    out.boolValue = value;
    return out;
}

std::string_view StringOf(const GameTValue& value) {
    const auto* string = reinterpret_cast<const uint8_t*>(value.value);
    return std::string_view(reinterpret_cast<const char*>(string + kStringData), Field<size_t>(string, kStringLength));
}

// Nil, boolean, number and string cross as themselves; anything else as its
// type name in angle brackets.
ScriptValue ReadValue(const GameTValue& value) {
    switch (value.type) {
    case kTypeNil:
        return ScriptNil();
    case kTypeBoolean:
        return Bool(static_cast<int32_t>(value.value) != 0);
    case kTypeNumber: {
        double number = 0;
        std::memcpy(&number, &value.value, sizeof(number));
        if (std::isfinite(number) && std::floor(number) == number && std::fabs(number) < 9007199254740992.0) {
            return ScriptInteger(static_cast<int64_t>(number));
        }
        ScriptValue out;
        out.type = ScriptValueType::Number;
        out.numberValue = std::isfinite(number) ? number : 0.0;
        return out;
    }
    case kTypeString: {
        const std::string_view text = StringOf(value);
        return ScriptString(std::string(text.substr(0, kMaxScriptPayloadStringBytes)));
    }
    default: {
        const bool known = value.type >= 0 && value.type < static_cast<int32_t>(std::size(kTypeNames));
        return ScriptString(std::string("<") + (known ? kTypeNames[value.type] : "unknown") + ">");
    }
    }
}

bool ValidEventName(std::string_view name) {
    const size_t colon = name.find(':');
    if (name.size() > 64 || colon == std::string_view::npos || colon == 0 || colon + 1 == name.size()) {
        return false;
    }
    for (size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                             c == '_' || c == '-' || (c == ':' && i == colon);
        if (!allowed) {
            return false;
        }
    }
    return true;
}

void PostEvent(LocalEvent event) {
    std::lock_guard<std::mutex> guard(g_queueLock);
    if (g_events.size() >= kMaxQueuedGameEvents) {
        ++g_droppedEvents;
        return;
    }
    g_events.push_back(std::move(event));
}

// PrisonMP.Trigger(name, ...): a local event for the client resources, with
// up to 15 nil, boolean, number or string arguments. Called by the game's
// Lua on the game thread; never raises a Lua error.
int __cdecl LuaTrigger(void* lua) {
    try {
        const int count = GetTop(lua);
        if (count < 1 || Arg(lua, 1)->type != kTypeString) {
            return 0;
        }
        const std::string_view name = StringOf(*Arg(lua, 1));
        if (!ValidEventName(name)) {
            return 0;
        }
        LocalEvent event;
        event.name.assign(name);
        for (int i = 2; i <= count && i <= kMaxResults + 1; ++i) {
            event.args.push_back(ReadValue(*Arg(lua, i)));
        }
        PostEvent(std::move(event));
    } catch (...) {
    }
    return 0;
}

// PrisonMP.LocalActor(): this game's actor, 0 without a session.
int __cdecl LuaLocalActor(void* lua) {
    g_pushNumber(lua, g_localActor != nullptr ? static_cast<double>(g_localActor()) : 0.0);
    return 1;
}

// PrisonMP.Balance() and PrisonMP.TimeIndex(): the world's money and clock,
// nil without a world.
int __cdecl LuaBalance(void* lua) {
    double time = 0;
    float balance = 0;
    if (!game_view::ReadWorld(time, balance)) {
        return 0;
    }
    g_pushNumber(lua, static_cast<double>(balance));
    return 1;
}

int __cdecl LuaTimeIndex(void* lua) {
    double time = 0;
    float balance = 0;
    if (!game_view::ReadWorld(time, balance)) {
        return 0;
    }
    g_pushNumber(lua, time);
    return 1;
}

// PrisonMP.SetBalance(n): sets the world's money; true when it was set.
// Only the simulator state keeps it.
int __cdecl LuaSetBalance(void* lua) {
    if (GetTop(lua) < 1 || Arg(lua, 1)->type != kTypeNumber) {
        return 0;
    }
    double value = 0;
    std::memcpy(&value, &Arg(lua, 1)->value, sizeof(value));
    if (!std::isfinite(value) || std::fabs(value) > 1e9) {
        return 0;
    }
    g_pushNumber(lua, game_view::SetBalance(static_cast<float>(value)) ? 1.0 : 0.0);
    return 1;
}

// PrisonMP.ObjectPosition(id): x, y of the object with that unique id, read
// from the world's object list; nil when there is none.
int __cdecl LuaObjectPosition(void* lua) {
    if (GetTop(lua) < 1 || Arg(lua, 1)->type != kTypeNumber) {
        return 0;
    }
    double id = 0;
    std::memcpy(&id, &Arg(lua, 1)->value, sizeof(id));
    float x = 0;
    float y = 0;
    if (!std::isfinite(id) || id < 1 || id > 2147483647.0 ||
        !game_view::ObjectPosition(static_cast<int64_t>(id), -1, x, y)) {
        return 0;
    }
    g_pushNumber(lua, static_cast<double>(x));
    g_pushNumber(lua, static_cast<double>(y));
    return 2;
}

// PrisonMP.ObjectIndex(id): the slot of the object with that unique id in
// the world's object list; nil when there is none. With the id it is all the
// game's Object functions need to find the object.
int __cdecl LuaObjectIndex(void* lua) {
    if (GetTop(lua) < 1 || Arg(lua, 1)->type != kTypeNumber) {
        return 0;
    }
    double id = 0;
    std::memcpy(&id, &Arg(lua, 1)->value, sizeof(id));
    if (!std::isfinite(id) || id < 1 || id > 2147483647.0 || std::floor(id) != id) {
        return 0;
    }
    const int32_t index = game_view::ObjectIndex(static_cast<int64_t>(id));
    if (index < 0) {
        return 0;
    }
    g_pushNumber(lua, static_cast<double>(index));
    return 1;
}

// The research item number a function was handed, 0 when it is none.
int32_t ResearchIndex(void* lua) {
    if (GetTop(lua) < 1 || Arg(lua, 1)->type != kTypeNumber) {
        return 0;
    }
    double index = 0;
    std::memcpy(&index, &Arg(lua, 1)->value, sizeof(index));
    return index >= 1 && index <= 65535 ? static_cast<int32_t>(index) : 0;
}

// PrisonMP.ResearchItem(n): name, progress, queued, required item, offered
// (0 or 1 each for queued and offered); nothing past the last item.
int __cdecl LuaResearchItem(void* lua) {
    game_research::Item item;
    if (!game_research::Read(ResearchIndex(lua), item)) {
        return 0;
    }
    g_pushString(lua, item.name, std::strlen(item.name));
    g_pushNumber(lua, static_cast<double>(item.progress));
    g_pushNumber(lua, item.queued ? 1.0 : 0.0);
    g_pushNumber(lua, static_cast<double>(item.required));
    g_pushNumber(lua, item.offered ? 1.0 : 0.0);
    return 5;
}

// PrisonMP.CompleteResearch(n): 1 when the item is researched now. Only the
// simulator state keeps it.
int __cdecl LuaCompleteResearch(void* lua) {
    g_pushNumber(lua, game_research::Complete(ResearchIndex(lua)) ? 1.0 : 0.0);
    return 1;
}

// Number argument index, or fallback when it is none.
double NumberArg(void* lua, int index, double fallback) {
    if (GetTop(lua) < index || Arg(lua, index)->type != kTypeNumber) {
        return fallback;
    }
    double value = 0;
    std::memcpy(&value, &Arg(lua, index)->value, sizeof(value));
    return std::isfinite(value) ? value : fallback;
}

std::string StringArg(void* lua, int index) {
    return GetTop(lua) >= index && Arg(lua, index)->type == kTypeString ? std::string(StringOf(*Arg(lua, index)))
                                                                         : std::string();
}

// PrisonMP.SetLockdown(0 or 1): 1 when the prison is in that state now.
int __cdecl LuaSetLockdown(void* lua) {
    g_pushNumber(lua, game_orders::SetLockdown(NumberArg(lua, 1, 0) != 0) ? 1.0 : 0.0);
    return 1;
}

// PrisonMP.CancelBuildingOrders(): how much concrete, brick and steel came
// off the prison's order, -1 when unavailable.
int __cdecl LuaCancelBuildingOrders(void* lua) {
    g_pushNumber(lua, static_cast<double>(game_orders::CancelBuildingOrders()));
    return 1;
}

// PrisonMP.TakeInstalledByBuild(type): 1 when a delivery of that type may be
// called off for an object FinishBuilding put in place, and counts it.
int __cdecl LuaTakeInstalledByBuild(void* lua) {
    const double type = NumberArg(lua, 1, -1);
    g_pushNumber(lua, type >= 0 && type < 100000 && game_orders::TakeInstalledByBuild(static_cast<int32_t>(type)) ? 1.0 : 0.0);
    return 1;
}

// PrisonMP.InstalledByBuild(forget): the objects FinishBuilding put in place
// whose delivery is not called off yet, as "Bed=3=17,Toilet=3=42" (name,
// count, type number); with forget 1 the count starts over.
int __cdecl LuaInstalledByBuild(void* lua) {
    const std::string list = game_orders::InstalledByBuild(NumberArg(lua, 1, 0) != 0);
    g_pushString(lua, list.data(), list.size());
    return 1;
}

// PrisonMP.CalmRiot(): how many prisoners gave up, -1 when unavailable.
int __cdecl LuaCalmRiot(void* lua) {
    g_pushNumber(lua, static_cast<double>(game_orders::CalmRiot()));
    return 1;
}

// PrisonMP.FinishBuilding(): how many building jobs were finished, at most
// 100 a call, -1 when unavailable.
int __cdecl LuaFinishBuilding(void* lua) {
    g_pushNumber(lua, static_cast<double>(game_orders::FinishBuilding()));
    return 1;
}

// PrisonMP.ObjectList(what): "ID,ID,..." of the prisoners for 1, of every
// object that is neither a prisoner nor staff for 2.
int __cdecl LuaObjectList(void* lua) {
    const std::string ids = game_orders::ObjectList(NumberArg(lua, 1, 0) == 1);
    g_pushString(lua, ids.data(), ids.size());
    return 1;
}

// PrisonMP.ObjectsOf(what): "ID,ID,..." of the staff for 3, of the objects
// without a type for 4, nothing for any other number. Its own function, so
// that a game from before it says so instead of answering with another list.
int __cdecl LuaObjectsOf(void* lua) {
    const double what = NumberArg(lua, 1, 0);
    const std::string ids = what == 3   ? game_orders::ObjectsOf(game_orders::ObjectKind::Staff)
                            : what == 4 ? game_orders::ObjectsOf(game_orders::ObjectKind::Typeless)
                                        : std::string();
    g_pushString(lua, ids.data(), ids.size());
    return 1;
}

// PrisonMP.AutoWire(max) and PrisonMP.AutoWater(max): lay up to max cells of
// cable or pipe towards everything that wants them. Cells laid (-1 when
// unavailable), cells still to lay, power stations or pumps, the objects
// that want it and how many of those the plan does not reach.
int PushUtilities(void* lua, const game_utilities::Result& result) {
    for (const int32_t value : {result.placed, result.left, result.sources, result.wanted, result.unreached}) {
        g_pushNumber(lua, static_cast<double>(value));
    }
    return 5;
}

// PrisonMP.AutoWire(max, "ID,ID,..."): the ids are the objects without
// power, read when a plan is made.
int __cdecl LuaAutoWire(void* lua) {
    const double max = NumberArg(lua, 1, 0);
    return PushUtilities(lua, max >= 1 && max <= 1000
                                  ? game_utilities::AutoWire(static_cast<int32_t>(max), StringArg(lua, 2))
                                  : game_utilities::Result{});
}

// PrisonMP.PowerStations() and PrisonMP.PowerUsers(): "ID,ID,...".
int __cdecl LuaPowerStations(void* lua) {
    const std::string ids = game_utilities::PowerStations();
    g_pushString(lua, ids.data(), ids.size());
    return 1;
}

int __cdecl LuaPowerUsers(void* lua) {
    const std::string ids = game_utilities::PowerUsers();
    g_pushString(lua, ids.data(), ids.size());
    return 1;
}

int __cdecl LuaAutoWater(void* lua) {
    const double max = NumberArg(lua, 1, 0);
    return PushUtilities(lua, max >= 1 && max <= 1000 ? game_utilities::AutoWater(static_cast<int32_t>(max))
                                                       : game_utilities::Result{});
}

// PrisonMP.WorldSize(): the world's width and height in cells, 0 and 0
// without one.
int __cdecl LuaWorldSize(void* lua) {
    int32_t width = 0;
    int32_t height = 0;
    if (!game_orders::WorldSize(width, height)) {
        width = 0;
        height = 0;
    }
    g_pushNumber(lua, static_cast<double>(width));
    g_pushNumber(lua, static_cast<double>(height));
    return 2;
}

// PrisonMP.StartRiot(count): how many prisoners started a riot, everyone who
// can for 0. -1 when unavailable.
int __cdecl LuaStartRiot(void* lua) {
    const double count = NumberArg(lua, 1, 0);
    g_pushNumber(lua, count >= 0 && count <= 10000 ? static_cast<double>(game_orders::StartRiot(static_cast<int32_t>(count)))
                                                   : -1.0);
    return 1;
}

// PrisonMP.RunClockTo(minute of the day): 1 when the clock is on its way.
int __cdecl LuaRunClockTo(void* lua) {
    const double minute = NumberArg(lua, 1, -1);
    g_pushNumber(lua, minute >= 0 && minute < 1440 && game_orders::RunClockTo(static_cast<int32_t>(minute)) ? 1.0 : 0.0);
    return 1;
}

// PrisonMP.ObjectsNear(x, y, radius): "ID PERSON,..." nearest first, PERSON 0
// or 1, at most 32.
int __cdecl LuaObjectsNear(void* lua) {
    game_orders::NearObject found[32];
    const size_t count = game_orders::ObjectsNear(
        static_cast<float>(NumberArg(lua, 1, -1)), static_cast<float>(NumberArg(lua, 2, -1)),
        static_cast<float>(NumberArg(lua, 3, 0)), found, std::size(found));
    char text[32 * 16];
    size_t size = 0;
    for (size_t i = 0; i < count; ++i) {
        size += static_cast<size_t>(std::snprintf(text + size, sizeof(text) - size, "%s%d %d", i == 0 ? "" : ",",
                                                  found[i].id, found[i].person ? 1 : 0));
    }
    g_pushString(lua, text, size);
    return 1;
}

constexpr LuaReg kPrisonMpFunctions[] = {
    {"Trigger", &LuaTrigger},
    {"LocalActor", &LuaLocalActor},
    {"Balance", &LuaBalance},
    {"TimeIndex", &LuaTimeIndex},
    {"SetBalance", &LuaSetBalance},
    {"ObjectPosition", &LuaObjectPosition},
    {"ObjectIndex", &LuaObjectIndex},
    {"ResearchItem", &LuaResearchItem},
    {"CompleteResearch", &LuaCompleteResearch},
    {"SetLockdown", &LuaSetLockdown},
    {"CalmRiot", &LuaCalmRiot},
    {"StartRiot", &LuaStartRiot},
    {"FinishBuilding", &LuaFinishBuilding},
    {"CancelBuildingOrders", &LuaCancelBuildingOrders},
    {"InstalledByBuild", &LuaInstalledByBuild},
    {"TakeInstalledByBuild", &LuaTakeInstalledByBuild},
    {"ObjectList", &LuaObjectList},
    {"ObjectsOf", &LuaObjectsOf},
    {"AutoWire", &LuaAutoWire},
    {"PowerStations", &LuaPowerStations},
    {"PowerUsers", &LuaPowerUsers},
    {"AutoWater", &LuaAutoWater},
    {"WorldSize", &LuaWorldSize},
    {"RunClockTo", &LuaRunClockTo},
    {"ObjectsNear", &LuaObjectsNear},
    {nullptr, nullptr},
};

// The bridge state's allocator: growth past kMaxBridgeMemoryBytes fails,
// which Lua turns into a memory error for the running chunk.
void* __cdecl LimitedAlloc(void* data, void* block, size_t oldSize, size_t newSize) {
    auto* allocator = static_cast<BridgeAllocator*>(data);
    if (newSize > oldSize &&
        Field<size_t>(allocator->global, kGlobalTotalBytes) + (newSize - oldSize) > kMaxBridgeMemoryBytes) {
        return nullptr;
    }
    return allocator->original(allocator->data, block, oldSize, newSize);
}

// Count hook: once a chunk used its instructions it fails, and keeps failing
// on every instruction so a script-level pcall cannot carry on.
void __cdecl InstructionLimitHook(void* lua, void*) {
    SetField<int32_t>(lua, kStateBaseHookCount, 1);
    SetField<int32_t>(lua, kStateHookCount, 1);
    static constexpr char kMessage[] = "instruction limit exceeded";
    g_pushString(lua, kMessage, sizeof(kMessage) - 1);
    g_error(lua);
}

void SetInstructionLimit(void* lua, int32_t count) {
    SetField<uint8_t>(lua, kStateHookMask, count > 0 ? kHookMaskCount : 0);
    SetField<int32_t>(lua, kStateBaseHookCount, count);
    SetField<int32_t>(lua, kStateHookCount, count);
    SetField<HookFn>(lua, kStateHook, count > 0 ? &InstructionLimitHook : nullptr);
}

// Loads and runs a chunk with lua_pcall(L, 0, LUA_MULTRET, 0) as the game
// inlines it, under the instruction limit. Returns the Lua status; the
// results or the error message are left above the old top.
int RunChunk(void* lua, const char* source, size_t size, const char* name) {
    int status = g_loadBuffer(lua, source, size, name);
    if (status != 0) {
        return status;
    }
    struct CallData {
        GameTValue* function;
        int results;
    } call{Field<GameTValue*>(lua, kStateTop) - 1, kMultipleResults};
    const auto* stack = Field<const uint8_t*>(lua, kStateStack);
    SetInstructionLimit(lua, kEvalInstructionLimit);
    status = g_protectedCall(lua, g_callFunction, &call, reinterpret_cast<const uint8_t*>(call.function) - stack, 0);
    SetInstructionLimit(lua, 0);
    if (status == 0) {
        void* callInfo = Field<void*>(lua, kStateCallInfo);
        GameTValue* now = Field<GameTValue*>(lua, kStateTop);
        if (now >= Field<GameTValue*>(callInfo, kCallInfoTop)) {
            SetField(callInfo, kCallInfoTop, now);
        }
    }
    return status;
}

// Cuts the bridge state's globals down. The simulator state (the chunk is
// prefixed with "local simulator = true") keeps the game's Object and World
// tables whole and only Game.Time: the rest of Game (and Objective and
// Trigger) is the campaign's API, which acts on named campaign entities, and
// Game.Spawn outside a campaign took the game down live. A cell's getters and setters
// look the cell up through the global the game parks it in, so those
// globals stay until the chunk ends (kCellGlobalsCleanup). The client state
// keeps only what client scripts may use, so
// they read the world and never change it. The game's tables are live views:
// cells, rooms and linked objects carry metatables with setters (cell.Mat =
// ... writes the world), and World.GetCell parks each cell in a global
// (WorldCellX%dY%d) that is never freed. So scripts only get wrappers that
// return plain copies: scalars read through the getter tables (never a
// cell's StaffDir and PrisonDir, whose game getters always fail), nested tables
// copied raw and bounded, functions and userdata dropped, and any global a
// game call adds removed again. The standard library keeps no files, OS,
// debug, loading or environments; string, table and math are copies, with a
// bounded string.rep, and the string metatable points at the copy.
constexpr char kSandboxChunk[] = R"lua(
local pairs, ipairs, next, type, error, pcall, select, unpack, rawget, rawset, getmetatable, setmetatable =
  pairs, ipairs, next, type, error, pcall, select, unpack, rawget, rawset, getmetatable, setmetatable
local floor = math.floor
local g = _G
local function need(name, f)
  local t = g[name]
  if type(t) ~= "table" or type(t[f]) ~= "function" then error("missing " .. name .. "." .. f) end
  return t[f]
end
local raw = {
  Time = need("Game", "Time"),
  GetCell = need("World", "GetCell"),
  GetProperty = need("Object", "GetProperty"),
  GetMaterial = need("Object", "GetMaterial"),
  GetNearbyObjects = need("Object", "GetNearbyObjects"),
  Trigger = need("PrisonMP", "Trigger"),
  LocalActor = need("PrisonMP", "LocalActor"),
}

local function plain(v, depth, budget)
  local t = type(v)
  if t == "table" then
    if depth >= 4 then return nil end
    local copy = {}
    for k, item in next, v do
      budget[1] = budget[1] - 1
      if budget[1] < 0 then break end
      local key = plain(k, depth + 1, budget)
      if key ~= nil then copy[key] = plain(item, depth + 1, budget) end
    end
    return copy
  elseif t == "function" or t == "userdata" or t == "thread" then
    return nil
  end
  return v
end

local function pack(...) return {n = select("#", ...), ...} end

local function native(fn)
  return function(...)
    local before = {}
    for k in next, g do before[k] = true end
    local r = pack(pcall(fn, ...))
    for k in next, g do
      if not before[k] then g[k] = nil end
    end
    if not r[1] then error(r[2], 2) end
    local budget = {4096}
    for i = 2, r.n do r[i] = plain(r[i], 0, budget) end
    return unpack(r, 2, r.n)
  end
end

local function scalar(ok, v)
  local tv = type(v)
  if ok and (tv == "number" or tv == "string" or tv == "boolean") then return v end
  return nil
end

local function getters(t, list, skip)
  local snap = {}
  local meta = type(t) == "table" and getmetatable(t)
  local functions = type(meta) == "table" and rawget(meta, list)
  if type(functions) ~= "table" then return snap end
  for k, fn in next, functions do
    if k ~= "defaultGetter" and type(fn) == "function" and not (skip and skip[k]) then
      snap[k] = scalar(pcall(fn, t, k))
    end
  end
  return snap
end

-- The game's getters for these fail on every cell ("PropertyId"), and
-- raising that error costs about 55 ms each: never called.
local failingCellGetters = {StaffDir = true, PrisonDir = true}

local function getCell(x, y)
  if type(x) ~= "number" or type(y) ~= "number" then error("World.GetCell needs numbers x, y", 2) end
  x, y = floor(x), floor(y)
  local cell = raw.GetCell(x, y)
  if type(cell) ~= "table" then return nil end
  local snap = getters(cell, "CellGetterTable", failingCellGetters)
  snap.x, snap.y = x, y
  snap.Room = getters(rawget(cell, "Room"), "RoomGetterTable")
  snap.LinkedObj = getters(rawget(cell, "LinkedObj"), "LinkedObjGetterTable")
  local ok, ids = pcall(function()
    local f = cell.ObjectIds
    return type(f) == "function" and f() or nil
  end)
  snap.ObjectIds = ok and type(ids) == "table" and ids or {}
  return snap
end

local out
local worldGetCell = native(getCell)

if simulator then
  out = {Game = {Time = raw.Time}, Object = g.Object, World = g.World,
    PrisonMP = {Balance = g.PrisonMP.Balance, SetBalance = g.PrisonMP.SetBalance, TimeIndex = g.PrisonMP.TimeIndex,
      ObjectPosition = g.PrisonMP.ObjectPosition, ObjectIndex = g.PrisonMP.ObjectIndex,
      ResearchItem = g.PrisonMP.ResearchItem, CompleteResearch = g.PrisonMP.CompleteResearch,
      SetLockdown = g.PrisonMP.SetLockdown, CalmRiot = g.PrisonMP.CalmRiot, StartRiot = g.PrisonMP.StartRiot, FinishBuilding = g.PrisonMP.FinishBuilding,
      CancelBuildingOrders = g.PrisonMP.CancelBuildingOrders, InstalledByBuild = g.PrisonMP.InstalledByBuild,
      TakeInstalledByBuild = g.PrisonMP.TakeInstalledByBuild,
      ObjectList = g.PrisonMP.ObjectList, ObjectsOf = g.PrisonMP.ObjectsOf, WorldSize = g.PrisonMP.WorldSize,
      AutoWire = g.PrisonMP.AutoWire, AutoWater = g.PrisonMP.AutoWater,
      PowerStations = g.PrisonMP.PowerStations, PowerUsers = g.PrisonMP.PowerUsers,
      RunClockTo = g.PrisonMP.RunClockTo,
      ObjectsNear = g.PrisonMP.ObjectsNear}}
else
  out = {
    Game = {Time = raw.Time},
    World = {GetCell = worldGetCell},
    Object = {
      GetProperty = native(raw.GetProperty),
      GetMaterial = native(raw.GetMaterial),
      GetNearbyObjects = native(raw.GetNearbyObjects),
    },
    PrisonMP = {Trigger = raw.Trigger, LocalActor = raw.LocalActor, Balance = g.PrisonMP.Balance,
      TimeIndex = g.PrisonMP.TimeIndex, ObjectPosition = g.PrisonMP.ObjectPosition},
  }
end
for _, name in ipairs({"assert", "error", "ipairs", "next", "pairs", "pcall", "select", "tonumber", "tostring",
    "type", "unpack", "xpcall", "rawequal", "rawget", "rawset", "setmetatable", "getmetatable"}) do
  out[name] = g[name]
end
for _, name in ipairs({"string", "table", "math"}) do
  local copy = {}
  for k, v in pairs(g[name] or {}) do copy[k] = v end
  out[name] = copy
end
local rep = out.string.rep
if rep then
  out.string.rep = function(text, count)
    if type(text) == "string" and type(count) == "number" and #text * count > 1048576 then
      error("string.rep result too large", 2)
    end
    return rep(text, count)
  end
end
out.string.dump = nil
local meta = getmetatable("")
if meta then meta.__index = out.string end
for k in pairs(g) do g[k] = nil end
for k, v in pairs(out) do g[k] = v end
g._G = g
)lua";

// After each simulator chunk: drops the globals World.GetCell parked cells
// in, which the game never frees.
constexpr char kCellGlobalsCleanup[] = R"lua(
for k in next, _G do
  if type(k) == "string" and k:sub(1, 9) == "WorldCell" then _G[k] = nil end
end
)lua";

// The game's std::string, inline (names up to 15 characters).
struct GameShortString {
    char text[16];
    uint64_t size;
    uint64_t capacity;
};

void* BridgeState(Bridge& bridge) {
    if (bridge.lua != nullptr || bridge.failed) {
        return bridge.lua;
    }
    GameShortString name{};
    const size_t nameSize = (std::min)(std::strlen(bridge.name), sizeof(name.text) - 1);
    std::memcpy(name.text, bridge.name, nameSize);
    name.size = nameSize;
    name.capacity = sizeof(name.text) - 1;
    g_scriptSystemConstruct(bridge.scripts, &name, 0);
    g_scriptSystemInit(bridge.scripts);
    void* lua = Field<void*>(bridge.scripts, 0);
    if (lua == nullptr) {
        bridge.failed = true;
        Logf("event=game-lua-unavailable state=%s reason=state", bridge.name);
        return nullptr;
    }
    auto* global = Field<uint8_t*>(lua, kStateGlobal);
    bridge.allocator = {Field<AllocFn>(global, kGlobalAlloc), Field<void*>(global, kGlobalAllocData), global};
    SetField<AllocFn>(global, kGlobalAlloc, &LimitedAlloc);
    SetField<void*>(global, kGlobalAllocData, &bridge.allocator);
    for (void* functor : g_registrations) {
        const auto* table = Field<void* const*>(functor, 0);
        reinterpret_cast<RegistrationFn>(table[0])(functor, lua);
        SetTop(lua, 0);
    }
    g_register(lua, "PrisonMP", kPrisonMpFunctions);
    SetTop(lua, 0);
    const std::string sandbox =
        std::string(bridge.simulator ? "local simulator = true\n" : "local simulator = false\n") + kSandboxChunk;
    if (RunChunk(lua, sandbox.data(), sandbox.size(), "=prisonmp-sandbox") != 0) {
        const int top = GetTop(lua);
        Logf("event=game-lua-unavailable state=%s reason=sandbox error=%.200s", bridge.name,
             top > 0 && Arg(lua, top)->type == kTypeString ? std::string(StringOf(*Arg(lua, top))).c_str() : "?");
        SetTop(lua, 0);
        bridge.failed = true;
        return nullptr;
    }
    SetTop(lua, 0);
    bridge.lua = lua;
    Logf("event=game-lua-ready state=%s lua=%p", bridge.name, lua);
    return lua;
}

void RunEval(const EvalRequest& request) {
    Bridge& bridge = request.simulator ? g_simulatorBridge : g_clientBridge;
    std::vector<ScriptValue> args;
    void* lua = g_mapLoaded != nullptr && g_mapLoaded() ? BridgeState(bridge) : nullptr;
    int status = -1;
    if (lua == nullptr) {
        args = {Bool(false), ScriptString(bridge.failed ? "the game's Lua is unavailable" : "no world is loaded")};
    } else {
        const int top = GetTop(lua);
        status = RunChunk(lua, request.source.data(), request.source.size(), "=prisonmp");
        const int now = GetTop(lua);
        if (status == 0) {
            args.push_back(Bool(true));
            for (int i = top + 1; i <= now && i <= top + kMaxResults; ++i) {
                args.push_back(ReadValue(*Arg(lua, i)));
            }
        } else {
            args.push_back(Bool(false));
            args.push_back(now > top && Arg(lua, now)->type == kTypeString
                               ? ScriptString(std::string(StringOf(*Arg(lua, now)).substr(0, 512)))
                               : ScriptString("error"));
        }
        SetTop(lua, top);
        if (request.simulator &&
            RunChunk(lua, kCellGlobalsCleanup, sizeof(kCellGlobalsCleanup) - 1, "=prisonmp-cleanup") != 0) {
            Logf("event=game-lua-cleanup-failed state=%s", bridge.name);
        }
        SetTop(lua, top);
    }
    Logf("event=game-lua-eval state=%s id=%u ok=%d results=%zu bytes=%zu", bridge.name, request.id,
         status == 0 ? 1 : 0, args.size() - 1, request.source.size());
    if (request.simulator) {
        std::lock_guard<std::mutex> guard(g_queueLock);
        g_simulatorResults.push_back(SimulatorResult{request.id, std::move(args)});
        return;
    }
    PostEvent(LocalEvent{request.resultEvent, std::move(args)});
}

} // namespace

bool Install(uint8_t* module, uint8_t* init, bool (*mapLoaded)(), LogFn log) {
    g_log = log;
    g_mapLoaded = mapLoaded;
    auto call = [](uint8_t* at) { return at[0] == 0xE8; };
    auto leaRip = [](uint8_t* at, uint8_t reg) { return at[0] == 0x48 && at[1] == 0x8D && at[2] == reg; };
    uint8_t* initCall = module + kObjectScriptsInitCall;
    uint8_t* constructCall = module + kObjectScriptsConstructCall;
    bool ok = init != nullptr && leaRip(init + kInitTimeLea, 0x05) && call(init + kInitRegisterCall) &&
              call(init + kInitLoadBufferCall) && leaRip(init + kInitCallLea, 0x15) &&
              call(init + kInitProtectedCall) && call(initCall) && RelativeTarget(initCall, 1) == init &&
              call(constructCall) && call(module + kPushStringCall) && call(module + kErrorCall);
    for (const uint32_t lea : kRegistrationLeas) {
        ok = ok && leaRip(module + lea, 0x0D);
    }
    uint8_t* time = ok ? RelativeTarget(init + kInitTimeLea, 3) : nullptr;
    if (!ok || !call(time + kTimePushNumberCall)) {
        Logf("event=game-lua-unavailable reason=call-sites");
        return false;
    }
    g_scriptSystemInit = reinterpret_cast<ScriptSystemInitFn>(init);
    g_scriptSystemConstruct = reinterpret_cast<ScriptSystemConstructFn>(RelativeTarget(constructCall, 1));
    for (size_t i = 0; i < std::size(kRegistrationLeas); ++i) {
        g_registrations[i] = RelativeTarget(module + kRegistrationLeas[i], 3);
    }
    g_register = reinterpret_cast<RegisterFn>(RelativeTarget(init + kInitRegisterCall, 1));
    g_loadBuffer = reinterpret_cast<LoadBufferFn>(RelativeTarget(init + kInitLoadBufferCall, 1));
    g_callFunction = RelativeTarget(init + kInitCallLea, 3);
    g_protectedCall = reinterpret_cast<ProtectedCallFn>(RelativeTarget(init + kInitProtectedCall, 1));
    g_pushNumber = reinterpret_cast<PushNumberFn>(RelativeTarget(time + kTimePushNumberCall, 1));
    g_pushString = reinterpret_cast<PushStringFn>(RelativeTarget(module + kPushStringCall, 1));
    g_error = reinterpret_cast<ErrorFn>(RelativeTarget(module + kErrorCall, 1));
    g_installed = true;
    Logf("event=game-lua-armed");
    return true;
}

void SetLocalActorSource(uint16_t (*localActor)()) {
    g_localActor = localActor;
}

void OnFrame() {
    if (!g_installed) {
        return;
    }
    for (size_t i = 0; i < kMaxEvalsPerFrame; ++i) {
        EvalRequest request;
        {
            std::lock_guard<std::mutex> guard(g_queueLock);
            if (g_evals.empty()) {
                return;
            }
            request = std::move(g_evals.front());
            g_evals.pop_front();
        }
        RunEval(request);
    }
}

bool QueueEval(const std::string& source, const std::string& resultEvent) {
    if (!g_installed || source.size() > kMaxEvalSourceBytes) {
        return false;
    }
    std::lock_guard<std::mutex> guard(g_queueLock);
    if (g_evals.size() >= kMaxQueuedEvals) {
        return false;
    }
    g_evals.push_back(EvalRequest{source, resultEvent, false, 0});
    return true;
}

bool QueueSimulatorEval(uint32_t id, const std::string& source) {
    if (!g_installed || source.size() > kMaxEvalSourceBytes) {
        return false;
    }
    std::lock_guard<std::mutex> guard(g_queueLock);
    if (g_evals.size() >= kMaxQueuedEvals) {
        return false;
    }
    g_evals.push_back(EvalRequest{source, std::string(), true, id});
    return true;
}

std::vector<SimulatorResult> DrainSimulatorResults() {
    std::lock_guard<std::mutex> guard(g_queueLock);
    std::vector<SimulatorResult> results;
    results.swap(g_simulatorResults);
    return results;
}

std::vector<LocalEvent> DrainEvents() {
    std::lock_guard<std::mutex> guard(g_queueLock);
    if (g_droppedEvents != 0) {
        Logf("event=game-lua-events-dropped count=%zu", g_droppedEvents);
        g_droppedEvents = 0;
    }
    std::vector<LocalEvent> events;
    events.swap(g_events);
    return events;
}

} // namespace prisonmp::game_lua
