#include "prisonmp/lua_runtime.h"

#include "prisonmp/access_control.h"
#include "prisonmp/chat.h"
#include "prisonmp/protocol.h"
#include "prisonmp/server_menu.h"
#include "prisonmp/simulator_eval.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string_view>
#include <utility>

// Lua is built as C, so a Lua error is a longjmp. Every lua_CFunction below
// keeps C++ objects with destructors out of scope while it calls a Lua API
// that can raise; C++ work (and every callback) runs in noexcept helpers.

namespace prisonmp {
namespace detail {

struct LuaRuntimeState {
    ResourceSide side = ResourceSide::Server;
    ResourcePackage package;
    LuaCallbacks callbacks;
    lua_State* lua = nullptr;
    bool running = false;
    bool closing = false;
    bool instructionsExhausted = false;
    size_t memoryUsed = 0;
    size_t logs = 0;
    size_t emits = 0;
    size_t sends = 0;
    std::vector<std::pair<std::string, int>> handlers;
    std::vector<std::pair<std::string, int>> commands;
    // Commands registered as restricted: a player needs command.<name>.
    std::vector<std::string> restrictedCommands;
    std::vector<std::pair<std::string, std::string>> commandDescriptions;
    std::vector<std::pair<std::string, int>> nuiCallbacks;
    std::vector<std::pair<std::string, int>> exports;
    // Calls in progress on this VM; an export into a busy VM is a cycle.
    int depth = 0;
    const std::vector<int>* dispatchRefs = nullptr;
    const std::vector<ScriptValue>* dispatchArgs = nullptr;
    bool* dispatchVetoed = nullptr;
    // Marshalling scratch owned by the state, so a Lua error raised after a
    // conversion never skips a C++ destructor.
    std::string pendingName;
    std::vector<ScriptValue> pendingArgs;
    ScriptValue pendingValue;
    ScriptValue pendingResult;
    std::string pendingError;
    std::string pendingResource;
    std::vector<ScriptValue> pendingResults;
    std::vector<std::string> pendingKeys;
    // Scheduler: timers and threads (coroutines) run from Tick, each run its
    // own invocation. A thread parked on an await has awaitToken set and no
    // due time until the answer arrives.
    struct Timer {
        int64_t id = 0;
        uint64_t dueMs = 0;
        uint64_t intervalMs = 0;
        int ref = LUA_NOREF;
        bool thread = false;
        int64_t awaitToken = 0;
    };
    std::vector<Timer> timers;
    // Awaits answered through a callback: token and function ref.
    std::vector<std::pair<int64_t, int>> awaitCallbacks;
    // Awaits whose answer is reshaped before the script sees it (natives).
    std::vector<std::pair<int64_t, int>> awaitDecoders;
    // The chunk a world native sends to the simulator.
    std::string nativeSource;
    int64_t nextTimerId = 0;
    int64_t nextAwaitToken = 0;
    uint64_t nowMs = 0;
    lua_State* currentThread = nullptr;
    uint64_t yieldWaitMs = 0;
    int64_t yieldAwaitToken = 0;
};

} // namespace detail

namespace {

using State = detail::LuaRuntimeState;

State* StateOf(lua_State* lua) {
    return *static_cast<State**>(lua_getextraspace(lua));
}

void* Allocate(void* userData, void* block, size_t oldSize, size_t newSize) {
    auto* state = static_cast<State*>(userData);
    const size_t previous = block == nullptr ? 0 : oldSize;
    if (newSize == 0) {
        std::free(block);
        state->memoryUsed -= previous;
        return nullptr;
    }
    if (newSize > previous && state->memoryUsed - previous + newSize > kLuaMemoryLimitBytes) {
        return nullptr;
    }
    void* next = std::realloc(block, newSize);
    if (next == nullptr) {
        return newSize <= previous ? block : nullptr;
    }
    state->memoryUsed = state->memoryUsed - previous + newSize;
    return next;
}

void InstructionHook(lua_State* lua, lua_Debug*) {
    StateOf(lua)->instructionsExhausted = true;
    lua_sethook(lua, InstructionHook, LUA_MASKCOUNT, 1);
    luaL_error(lua, "instruction limit exceeded");
}

void BeginInvocation(State& state) {
    state.logs = 0;
    state.emits = 0;
    state.sends = 0;
    lua_sethook(state.lua, InstructionHook, LUA_MASKCOUNT, kLuaInstructionLimit);
}

std::string Sanitize(std::string_view text, size_t limit) {
    std::string out(text.substr(0, limit));
    for (char& c : out) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7f) {
            c = '?';
        }
    }
    return out;
}

std::string Bounded(const State& state, std::string_view message) {
    return Sanitize(state.package.name + ": " + std::string(message), kMaxLuaErrorBytes);
}

bool HasPermission(const State& state, const char* permission) {
    for (const std::string& declared : state.package.permissions) {
        if (declared == permission) {
            return true;
        }
    }
    return false;
}

// Event names whose own part starts with "__" are the runtime's (await
// answers); scripts can neither listen to nor send them.
bool ReservedEventName(std::string_view name) noexcept {
    const size_t colon = name.find(':');
    return colon != std::string_view::npos && name.substr(colon + 1, 2) == "__";
}

bool IsOwnResourceEvent(const State& state, std::string_view name) {
    const std::string& resource = state.package.name;
    if (name.size() > kMaxEventNameBytes || name.size() <= resource.size() + 1 ||
        name.substr(0, resource.size()) != resource || name[resource.size()] != ':' || ReservedEventName(name)) {
        return false;
    }
    for (const char c : name.substr(resource.size() + 1)) {
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                             c == '_';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

bool ValidEventName(std::string_view name) noexcept {
    if (ReservedEventName(name)) {
        return false;
    }
    try {
        return IsScriptEventName(std::string(name));
    } catch (...) {
        return false;
    }
}

// Lifecycle and game events of this side, or any resource's event, so
// resources can listen to each other.
bool IsListenableEvent(const State& state, std::string_view name) {
    for (const ResourceFunctionSpec& spec : ResourceFunctionRegistry()) {
        if (spec.side == state.side && !IsResourceApiFunction(spec) && name == spec.name) {
            return true;
        }
    }
    return ValidEventName(name);
}

const ScriptValue* FindConfig(const State& state, std::string_view key) {
    for (const auto& entry : state.package.config) {
        if (entry.first == key) {
            return &entry.second;
        }
    }
    return nullptr;
}

bool AddHandler(State& state, const char* name, size_t size, int ref) noexcept {
    try {
        state.handlers.emplace_back(std::string(name, size), ref);
        return true;
    } catch (...) {
        return false;
    }
}

bool DeliverLog(State& state, const char* text, size_t size) noexcept {
    try {
        const std::string message = Sanitize(std::string_view(text, size), kMaxLuaLogBytes);
        if (state.callbacks.log) {
            state.callbacks.log(message);
        }
        return true;
    } catch (...) {
        return false;
    }
}

struct EmitValue {
    ScriptValueType type = ScriptValueType::Integer;
    bool boolValue = false;
    int64_t integerValue = 0;
    const char* text = nullptr;
    size_t textSize = 0;
};

bool DeliverEmit(State& state, const char* name, size_t nameSize, const EmitValue& value) noexcept {
    try {
        ScriptValue out;
        out.type = value.type;
        out.boolValue = value.boolValue;
        out.integerValue = value.integerValue;
        if (value.type == ScriptValueType::String) {
            out.stringValue.assign(value.text, value.textSize);
        }
        if (state.callbacks.emit) {
            state.callbacks.emit(std::string(name, nameSize), out);
        }
        return true;
    } catch (...) {
        return false;
    }
}

int DeliverSpeed(State& state, int32_t speed) noexcept {
    try {
        if (!state.callbacks.setGameSpeed) {
            return 0;
        }
        return state.callbacks.setGameSpeed(speed) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int WriteLog(lua_State* lua, const char* text, size_t size) {
    State* state = StateOf(lua);
    if (state->logs > kMaxLuaLogsPerInvocation) {
        return 0;
    }
    ++state->logs;
    static constexpr char kLimitNotice[] = "log limit reached";
    const bool delivered = state->logs > kMaxLuaLogsPerInvocation
                               ? DeliverLog(*state, kLimitNotice, sizeof(kLimitNotice) - 1)
                               : DeliverLog(*state, text, size);
    if (!delivered) {
        return luaL_error(lua, "log callback failed");
    }
    return 0;
}

int ApiLog(lua_State* lua) {
    size_t size = 0;
    const char* text = luaL_checklstring(lua, 1, &size);
    return WriteLog(lua, text, size);
}

int SandboxPrint(lua_State* lua) {
    const int count = lua_gettop(lua);
    luaL_Buffer buffer;
    luaL_buffinit(lua, &buffer);
    for (int i = 1; i <= count; ++i) {
        if (i > 1) {
            luaL_addchar(&buffer, ' ');
        }
        luaL_tolstring(lua, i, nullptr);
        luaL_addvalue(&buffer);
    }
    luaL_pushresult(&buffer);
    size_t size = 0;
    const char* text = lua_tolstring(lua, -1, &size);
    return WriteLog(lua, text, size);
}

int ApiOn(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* name = luaL_checklstring(lua, 1, &size);
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    if (!IsListenableEvent(*state, std::string_view(name, size))) {
        return luaL_error(lua, "undeclared event: %s", name);
    }
    if (state->handlers.size() >= kMaxLuaHandlers) {
        return luaL_error(lua, "too many event handlers");
    }
    lua_settop(lua, 2);
    const int ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    if (!AddHandler(*state, name, size, ref)) {
        luaL_unref(lua, LUA_REGISTRYINDEX, ref);
        return luaL_error(lua, "cannot register handler");
    }
    return 0;
}

int ApiGetConfig(lua_State* lua) {
    size_t size = 0;
    const char* key = luaL_checklstring(lua, 1, &size);
    const ScriptValue* value = FindConfig(*StateOf(lua), std::string_view(key, size));
    if (value == nullptr) {
        lua_pushnil(lua);
    } else if (value->type == ScriptValueType::Bool) {
        lua_pushboolean(lua, value->boolValue ? 1 : 0);
    } else if (value->type == ScriptValueType::Integer) {
        lua_pushinteger(lua, static_cast<lua_Integer>(value->integerValue));
    } else {
        lua_pushlstring(lua, value->stringValue.data(), value->stringValue.size());
    }
    return 1;
}

int ApiEmit(lua_State* lua) {
    State* state = StateOf(lua);
    size_t nameSize = 0;
    const char* name = luaL_checklstring(lua, 1, &nameSize);
    if (!IsOwnResourceEvent(*state, std::string_view(name, nameSize))) {
        return luaL_error(lua, "emit: event must be named '%s:<event>'", state->package.name.c_str());
    }
    EmitValue value;
    switch (lua_type(lua, 2)) {
    case LUA_TBOOLEAN:
        value.type = ScriptValueType::Bool;
        value.boolValue = lua_toboolean(lua, 2) != 0;
        break;
    case LUA_TNUMBER:
        if (!lua_isinteger(lua, 2)) {
            return luaL_error(lua, "emit: numbers must be integers");
        }
        value.type = ScriptValueType::Integer;
        value.integerValue = static_cast<int64_t>(lua_tointeger(lua, 2));
        break;
    case LUA_TSTRING:
        value.type = ScriptValueType::String;
        value.text = lua_tolstring(lua, 2, &value.textSize);
        if (value.textSize > kMaxScriptValueStringBytes) {
            return luaL_error(lua, "emit: string value too long");
        }
        break;
    default:
        return luaL_error(lua, "emit: value must be a boolean, integer or string");
    }
    if (state->emits >= kMaxLuaEmitsPerInvocation) {
        return luaL_error(lua, "emit: too many events in one invocation");
    }
    ++state->emits;
    if (!DeliverEmit(*state, name, nameSize, value)) {
        return luaL_error(lua, "emit callback failed");
    }
    return 0;
}

int ApiSetGameSpeed(lua_State* lua) {
    if (!lua_isinteger(lua, 1)) {
        return luaL_error(lua, "setGameSpeed: speed must be an integer");
    }
    const lua_Integer speed = lua_tointeger(lua, 1);
    if (!IsRoomSpeed(speed)) {
        return luaL_error(lua, "setGameSpeed: speed must be 0 (paused), 1, 2 or %d", static_cast<int>(kFastestSpeed));
    }
    State* state = StateOf(lua);
    if (state->emits >= kMaxLuaEmitsPerInvocation) {
        return luaL_error(lua, "setGameSpeed: too many events in one invocation");
    }
    ++state->emits;
    const int applied = DeliverSpeed(*state, static_cast<int32_t>(speed));
    if (applied < 0) {
        return luaL_error(lua, "setGameSpeed callback failed");
    }
    lua_pushboolean(lua, applied);
    return 1;
}

void PushValue(lua_State* lua, const ScriptValue& value);

// Converts the Lua value at index without raising; returns nullptr or a
// static error text.
const char* ReadLuaValue(lua_State* lua, int index, size_t depth, size_t& nodes, ScriptValue& out) noexcept {
    try {
        if (++nodes > kMaxScriptPayloadNodes) {
            return "value too large";
        }
        out = ScriptValue{};
        switch (lua_type(lua, index)) {
        case LUA_TNONE:
        case LUA_TNIL:
            out.type = ScriptValueType::Nil;
            return nullptr;
        case LUA_TBOOLEAN:
            out.type = ScriptValueType::Bool;
            out.boolValue = lua_toboolean(lua, index) != 0;
            return nullptr;
        case LUA_TNUMBER:
            if (lua_isinteger(lua, index)) {
                out.type = ScriptValueType::Integer;
                out.integerValue = static_cast<int64_t>(lua_tointeger(lua, index));
                return nullptr;
            }
            out.type = ScriptValueType::Number;
            out.numberValue = static_cast<double>(lua_tonumber(lua, index));
            return std::isfinite(out.numberValue) ? nullptr : "numbers must be finite";
        case LUA_TSTRING: {
            size_t size = 0;
            const char* text = lua_tolstring(lua, index, &size);
            if (size > kMaxScriptPayloadStringBytes) {
                return "string too long";
            }
            out.type = ScriptValueType::String;
            out.stringValue.assign(text, size);
            return nullptr;
        }
        case LUA_TTABLE: {
            if (depth >= kMaxScriptPayloadDepth || !lua_checkstack(lua, 3)) {
                return "tables nested too deeply";
            }
            const int table = lua_absindex(lua, index);
            out.type = ScriptValueType::Table;
            lua_pushnil(lua);
            while (lua_next(lua, table) != 0) {
                if (out.tableKeys.size() >= kMaxScriptTableEntries) {
                    lua_pop(lua, 2);
                    return "table has too many entries";
                }
                ScriptValue key;
                if (lua_type(lua, -2) == LUA_TNUMBER && lua_isinteger(lua, -2)) {
                    key = ScriptInteger(static_cast<int64_t>(lua_tointeger(lua, -2)));
                } else if (lua_type(lua, -2) == LUA_TSTRING) {
                    size_t size = 0;
                    const char* text = lua_tolstring(lua, -2, &size);
                    if (size > kMaxScriptPayloadStringBytes) {
                        lua_pop(lua, 2);
                        return "string too long";
                    }
                    key = ScriptString(std::string(text, size));
                } else {
                    lua_pop(lua, 2);
                    return "table keys must be integers or strings";
                }
                ScriptValue value;
                if (const char* error = ReadLuaValue(lua, -1, depth + 1, nodes, value)) {
                    lua_pop(lua, 2);
                    return error;
                }
                out.tableKeys.push_back(std::move(key));
                out.tableValues.push_back(std::move(value));
                lua_pop(lua, 1);
            }
            return nullptr;
        }
        default:
            return "values must be nil, booleans, numbers, strings or tables";
        }
    } catch (...) {
        return "out of memory";
    }
}

const char* ReadLuaArgs(lua_State* lua, int first, std::vector<ScriptValue>& out) noexcept {
    try {
        out.clear();
        const int top = lua_gettop(lua);
        if (top >= first && static_cast<size_t>(top - first + 1) > kMaxScriptArgs) {
            return "too many arguments";
        }
        size_t nodes = 0;
        for (int i = first; i <= top; ++i) {
            out.emplace_back();
            if (const char* error = ReadLuaValue(lua, i, 0, nodes, out.back())) {
                return error;
            }
        }
        std::vector<uint8_t> encoded;
        return EncodeScriptArgs(out, encoded) ? nullptr : "arguments too large";
    } catch (...) {
        return "out of memory";
    }
}

const char* ReadLuaSingle(lua_State* lua, int index, ScriptValue& out) noexcept {
    size_t nodes = 0;
    if (const char* error = ReadLuaValue(lua, index, 0, nodes, out)) {
        return error;
    }
    try {
        std::vector<uint8_t> encoded;
        return EncodeScriptArgs({out}, encoded) ? nullptr : "value too large";
    } catch (...) {
        return "out of memory";
    }
}

bool SetPendingName(State& state, const char* name, size_t size) noexcept {
    try {
        state.pendingName.assign(name, size);
        return true;
    } catch (...) {
        return false;
    }
}

bool CountSend(State& state) {
    if (state.sends >= kMaxLuaSendsPerInvocation) {
        return false;
    }
    ++state.sends;
    return true;
}

// -1 on a callback failure, else 0 or 1.
int DeliverTriggerClient(State& state, int32_t target) noexcept {
    try {
        return state.callbacks.triggerClient && state.callbacks.triggerClient(state.pendingName, target, state.pendingArgs) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int DeliverTriggerServer(State& state) noexcept {
    try {
        return state.callbacks.triggerServer && state.callbacks.triggerServer(state.pendingName, state.pendingArgs) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

bool DeliverTriggerLocal(State& state) noexcept {
    try {
        if (state.callbacks.triggerLocal) {
            state.callbacks.triggerLocal(state.pendingName, state.pendingArgs);
        }
        return true;
    } catch (...) {
        return false;
    }
}

int DeliverSetState(State& state, uint16_t bag) noexcept {
    try {
        return state.callbacks.setState && state.callbacks.setState(bag, state.pendingName, state.pendingValue) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int DeliverGetState(State& state, uint16_t bag) noexcept {
    try {
        state.pendingResult = ScriptNil();
        return state.callbacks.getState && state.callbacks.getState(bag, state.pendingName, state.pendingResult) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int DeliverSetObjectState(State& state, int64_t object) noexcept {
    try {
        return state.callbacks.setObjectState &&
                       state.callbacks.setObjectState(object, state.pendingName, state.pendingValue)
                   ? 1
                   : 0;
    } catch (...) {
        return -1;
    }
}

int DeliverGetObjectState(State& state, int64_t object) noexcept {
    try {
        state.pendingResult = ScriptNil();
        return state.callbacks.getObjectState && state.callbacks.getObjectState(object, state.pendingName, state.pendingResult)
                   ? 1
                   : 0;
    } catch (...) {
        return -1;
    }
}

int DeliverQuery(State& state, const char* kind) noexcept {
    try {
        state.pendingResult = ScriptNil();
        return state.callbacks.query && state.callbacks.query(kind, state.pendingValue, state.pendingResult) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int DeliverCheckpoint(State& state) noexcept {
    try {
        return state.callbacks.requestCheckpoint && state.callbacks.requestCheckpoint() ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

const char* CheckEventName(lua_State* lua, int index, State& state, bool own) {
    size_t size = 0;
    const char* name = luaL_checklstring(lua, index, &size);
    const std::string_view view(name, size);
    if (own ? !IsOwnResourceEvent(state, view) : !ValidEventName(view)) {
        return nullptr;
    }
    return SetPendingName(state, name, size) ? name : nullptr;
}

int ApiTriggerClient(lua_State* lua) {
    State* state = StateOf(lua);
    if (CheckEventName(lua, 1, *state, false) == nullptr) {
        return luaL_error(lua, "triggerClient: event must be named '<resource>:<event>'");
    }
    if (!lua_isinteger(lua, 2)) {
        return luaL_error(lua, "triggerClient: target must be an actor or -1");
    }
    const lua_Integer target = lua_tointeger(lua, 2);
    if (target != -1 && (target < 1 || target > static_cast<lua_Integer>(kMaxActorId))) {
        return luaL_error(lua, "triggerClient: target must be an actor or -1");
    }
    if (const char* error = ReadLuaArgs(lua, 3, state->pendingArgs)) {
        return luaL_error(lua, "triggerClient: %s", error);
    }
    if (!CountSend(*state)) {
        return luaL_error(lua, "triggerClient: too many events in one invocation");
    }
    const int sent = DeliverTriggerClient(*state, static_cast<int32_t>(target));
    if (sent < 0) {
        return luaL_error(lua, "triggerClient callback failed");
    }
    lua_pushboolean(lua, sent);
    return 1;
}

int ApiTriggerServer(lua_State* lua) {
    State* state = StateOf(lua);
    if (CheckEventName(lua, 1, *state, true) == nullptr) {
        return luaL_error(lua, "triggerServer: event must be named '%s:<event>'", state->package.name.c_str());
    }
    if (const char* error = ReadLuaArgs(lua, 2, state->pendingArgs)) {
        return luaL_error(lua, "triggerServer: %s", error);
    }
    if (!CountSend(*state)) {
        return luaL_error(lua, "triggerServer: too many events in one invocation");
    }
    const int sent = DeliverTriggerServer(*state);
    if (sent < 0) {
        return luaL_error(lua, "triggerServer callback failed");
    }
    lua_pushboolean(lua, sent);
    return 1;
}

// The answer of an eval: argument index is a result event name, a callback
// function, or nothing inside a thread, which then waits and gets (ok, ...)
// back as the call's results.
enum AnswerMode : int { kAnswerEvent = 0, kAnswerCallback = 1, kAnswerYield = 2 };

bool CanYield(lua_State* lua) {
    return StateOf(lua)->currentThread == lua && lua_isyieldable(lua);
}

size_t PendingAwaits(const State& state) noexcept {
    size_t count = state.awaitCallbacks.size();
    for (const State::Timer& timer : state.timers) {
        count += timer.awaitToken != 0 ? 1 : 0;
    }
    return count;
}

bool SetAwaitName(State& state, int64_t token) noexcept {
    try {
        state.pendingName = state.package.name + ":__await" + std::to_string(token);
        return true;
    } catch (...) {
        return false;
    }
}

bool AddAwaitCallback(State& state, int64_t token, int ref) noexcept {
    try {
        state.awaitCallbacks.emplace_back(token, ref);
        return true;
    } catch (...) {
        return false;
    }
}

int PrepareAnswer(lua_State* lua, int index, State& state, const char* api) {
    if (lua_type(lua, index) == LUA_TSTRING) {
        if (CheckEventName(lua, index, state, true) == nullptr) {
            return luaL_error(lua, "%s: result event must be named '%s:<event>'", api, state.package.name.c_str());
        }
        return kAnswerEvent;
    }
    const bool callback = lua_type(lua, index) == LUA_TFUNCTION;
    if (!callback && !lua_isnoneornil(lua, index)) {
        return luaL_error(lua, "%s: answer must be a result event, a function or nothing", api);
    }
    if (!callback && !CanYield(lua)) {
        return luaL_error(lua, "%s: without a result event or callback it must run inside prisonmp.thread", api);
    }
    if (PendingAwaits(state) >= kMaxLuaAwaits) {
        return luaL_error(lua, "%s: too many answers pending", api);
    }
    if (!SetAwaitName(state, state.nextAwaitToken + 1)) {
        return luaL_error(lua, "%s: out of memory", api);
    }
    return callback ? kAnswerCallback : kAnswerYield;
}

// After the request went out (queued 1) or could not (queued 0).
int FinishAnswer(lua_State* lua, int index, State& state, int mode, int queued) {
    if (mode == kAnswerEvent || (mode == kAnswerCallback && !queued)) {
        lua_pushboolean(lua, queued);
        return 1;
    }
    if (!queued) {
        lua_pushboolean(lua, 0);
        lua_pushliteral(lua, "unavailable");
        return 2;
    }
    const int64_t token = ++state.nextAwaitToken;
    if (mode == kAnswerCallback) {
        lua_pushvalue(lua, index);
        const int ref = luaL_ref(lua, LUA_REGISTRYINDEX);
        if (!AddAwaitCallback(state, token, ref)) {
            luaL_unref(lua, LUA_REGISTRYINDEX, ref);
            return luaL_error(lua, "out of memory");
        }
        lua_pushboolean(lua, 1);
        return 1;
    }
    state.yieldWaitMs = 0;
    state.yieldAwaitToken = token;
    return lua_yield(lua, 0);
}

// -1 on a callback failure, else 0 or 1.
int DeliverGameEval(State& state, const std::string& source) noexcept {
    try {
        return state.callbacks.gameEval && state.callbacks.gameEval(source, state.pendingName) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int ApiGameEval(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* source = luaL_checklstring(lua, 1, &size);
    if (size > kMaxGameEvalSourceBytes) {
        return luaL_error(lua, "gameEval: source is over %d bytes", static_cast<int>(kMaxGameEvalSourceBytes));
    }
    const int mode = PrepareAnswer(lua, 2, *state, "gameEval");
    if (!CountSend(*state)) {
        return luaL_error(lua, "gameEval: too many requests in one invocation");
    }
    int queued = -1;
    try {
        queued = DeliverGameEval(*state, std::string(source, size));
    } catch (...) {
    }
    if (queued < 0) {
        return luaL_error(lua, "gameEval callback failed");
    }
    return FinishAnswer(lua, 2, *state, mode, queued);
}

int DeliverSimulatorEval(State& state, const std::string& source) noexcept {
    try {
        return state.callbacks.simulatorEval && state.callbacks.simulatorEval(source, state.pendingName) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int ApiSimulatorEval(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* source = luaL_checklstring(lua, 1, &size);
    if (size > kMaxSimulatorEvalSourceBytes) {
        return luaL_error(lua, "simulatorEval: source is over %d bytes", static_cast<int>(kMaxSimulatorEvalSourceBytes));
    }
    const int mode = PrepareAnswer(lua, 2, *state, "simulatorEval");
    if (!CountSend(*state)) {
        return luaL_error(lua, "simulatorEval: too many requests in one invocation");
    }
    int queued = -1;
    try {
        queued = DeliverSimulatorEval(*state, std::string(source, size));
    } catch (...) {
    }
    if (queued < 0) {
        return luaL_error(lua, "simulatorEval callback failed");
    }
    return FinishAnswer(lua, 2, *state, mode, queued);
}

// World natives: typed calls that run a fixed chunk on the simulator, with
// the same answers as simulatorEval (a result event, a callback, or the
// results directly inside a thread). Objects are named by the game's unique
// id. Each chunk resolves an id against the world it runs in: the bridge's
// PrisonMP.ObjectIndex gives the object's slot, and the game's Object
// functions take any table that carries the slot and the id in the two
// fields they read. Nothing is kept on the simulator between chunks, so an
// id works on whichever game simulates, for any object in the world.
enum NativeDecode : int { kDecodeNone = 0, kDecodeIdList = 1, kDecodeResearch = 2, kDecodeNames = 3, kDecodeObjects = 4 };

constexpr char kNativePrelude[] =
    "local function uid(o) return type(o) == 'table' and o.Id and o.Id.u or nil end "
    "local function find(id) local index = PrisonMP.ObjectIndex "
    "if not index then error('the simulating game needs a newer PrisonMP', 0) end "
    "local i = index(id) if i then return {['id-index'] = i, ['id-uniqueId'] = id} end end "
    "local function get(id) local o = find(id) if not o then error('unknown object ' .. tostring(id), 0) end "
    "return o end ";

// The research natives' chunk: the game's items by number, whether one counts
// as researched (the game also wants everything it requires), and finish,
// which completes what an item requires first.
constexpr char kResearchPrelude[] =
    "local item, complete = PrisonMP.ResearchItem, PrisonMP.CompleteResearch "
    "if not item or not complete then error('the simulating game needs a newer PrisonMP', 0) end "
    "local items, numbers = {}, {} "
    "for i = 1, 255 do local name, progress, queued, required, offered = item(i) if not name then break end "
    "items[i] = {name = name, progress = progress, queued = queued, required = required, offered = offered == 1} "
    "numbers[name] = i end "
    "if not items[1] then error('the simulating game cannot read its research', 0) end "
    "local function done(i) for _ = 1, 64 do local r = items[i] if not r then return true end "
    "if r.progress < 1 then return false end i = r.required end return false end "
    "local finished = {} "
    "local function finish(i, depth) local r = items[i] if not r or depth > 64 then return end "
    "finish(r.required, depth + 1) if r.progress >= 1 then return end "
    "if complete(i) ~= 1 then error('the game did not complete ' .. r.name, 0) end "
    "r.progress = 1 finished[#finished + 1] = r.name end ";

// The function of the simulating game's PrisonMP table a chunk is about.
constexpr char kOrderPrelude[] =
    "local function order(name) return PrisonMP[name] or "
    "error('the simulating game needs a newer PrisonMP', 0) end ";

bool ValidWord(std::string_view text, bool dots) noexcept {
    if (text.empty() || text.size() > kMaxNativeWordBytes) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [dots](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
               (dots && c == '.');
    });
}

const char* CheckWord(lua_State* lua, int index, bool dots, const char* api, const char* what) {
    size_t size = 0;
    const char* text = luaL_checklstring(lua, index, &size);
    if (!ValidWord(std::string_view(text, size), dots)) {
        luaL_error(lua, "%s: %s must be 1-%d bytes of letters, digits or '_'%s", api, what,
                   static_cast<int>(kMaxNativeWordBytes), dots ? " or '.'" : "");
    }
    return text;
}

double CheckCoordinate(lua_State* lua, int index, const char* api) {
    const lua_Number value = luaL_checknumber(lua, index);
    if (!std::isfinite(value) || value < 0 || value > kMaxNativeCoordinate) {
        luaL_error(lua, "%s: coordinates must be 0 to %d", api, static_cast<int>(kMaxNativeCoordinate));
    }
    return static_cast<double>(value);
}

long long CheckObjectId(lua_State* lua, int index, const char* api) {
    if (!lua_isinteger(lua, index) || lua_tointeger(lua, index) <= 0) {
        luaL_error(lua, "%s: object id must be a positive integer", api);
    }
    return static_cast<long long>(lua_tointeger(lua, index));
}

bool FormatChunk(State& state, const char* prelude, const char* format, va_list args) noexcept {
    char body[2048];
    const int written = std::vsnprintf(body, sizeof(body), format, args);
    if (written < 0 || static_cast<size_t>(written) >= sizeof(body)) {
        return false;
    }
    try {
        state.nativeSource.assign(prelude);
        state.nativeSource.append(body, static_cast<size_t>(written));
        return true;
    } catch (...) {
        return false;
    }
}

bool FormatNative(State& state, const char* format, ...) noexcept {
    va_list args;
    va_start(args, format);
    const bool ok = FormatChunk(state, kNativePrelude, format, args);
    va_end(args);
    return ok;
}

bool FormatResearch(State& state, const char* format, ...) noexcept {
    va_list args;
    va_start(args, format);
    const bool ok = FormatChunk(state, kResearchPrelude, format, args);
    va_end(args);
    return ok;
}

bool AddDecoder(State& state, int64_t token, int decode) noexcept {
    try {
        state.awaitDecoders.emplace_back(token, decode);
        return true;
    } catch (...) {
        return false;
    }
}

int SendNative(lua_State* lua, State& state, int answerIndex, int decode, const char* api) {
    const int mode = PrepareAnswer(lua, answerIndex, state, api);
    if (!CountSend(state)) {
        return luaL_error(lua, "%s: too many requests in one invocation", api);
    }
    const int queued = DeliverSimulatorEval(state, state.nativeSource);
    if (queued < 0) {
        return luaL_error(lua, "%s callback failed", api);
    }
    if (queued && mode != kAnswerEvent && decode != kDecodeNone && !AddDecoder(state, state.nextAwaitToken + 1, decode)) {
        return luaL_error(lua, "%s: out of memory", api);
    }
    return FinishAnswer(lua, answerIndex, state, mode, queued);
}

int ApiSpawnObject(lua_State* lua) {
    State* state = StateOf(lua);
    const char* type = CheckWord(lua, 1, false, "spawnObject", "type");
    const double x = CheckCoordinate(lua, 2, "spawnObject");
    const double y = CheckCoordinate(lua, 3, "spawnObject");
    if (!FormatNative(*state, "return uid(Object.Spawn('%s', %.17g, %.17g))", type, x, y)) {
        return luaL_error(lua, "spawnObject: out of memory");
    }
    return SendNative(lua, *state, 4, kDecodeNone, "spawnObject");
}

int ApiDeleteObject(lua_State* lua) {
    State* state = StateOf(lua);
    const long long id = CheckObjectId(lua, 1, "deleteObject");
    if (!FormatNative(*state, "local o = find(%lld) if not o then return false end Object.Delete(o) return true", id)) {
        return luaL_error(lua, "deleteObject: out of memory");
    }
    return SendNative(lua, *state, 2, kDecodeNone, "deleteObject");
}

int ApiGetObject(lua_State* lua) {
    State* state = StateOf(lua);
    const long long id = CheckObjectId(lua, 1, "getObject");
    if (!FormatNative(*state,
                      "local o = get(%lld) return Object.GetProperty(o, 'Type'), Object.GetProperty(o, 'Pos.x'), "
                      "Object.GetProperty(o, 'Pos.y')",
                      id)) {
        return luaL_error(lua, "getObject: out of memory");
    }
    return SendNative(lua, *state, 2, kDecodeNone, "getObject");
}

int ApiGetObjectProperty(lua_State* lua) {
    State* state = StateOf(lua);
    const long long id = CheckObjectId(lua, 1, "getObjectProperty");
    const char* name = CheckWord(lua, 2, true, "getObjectProperty", "property");
    if (!FormatNative(*state, "return Object.GetProperty(get(%lld), '%s')", id, name)) {
        return luaL_error(lua, "getObjectProperty: out of memory");
    }
    return SendNative(lua, *state, 3, kDecodeNone, "getObjectProperty");
}

int ApiSetObjectProperty(lua_State* lua) {
    State* state = StateOf(lua);
    const long long id = CheckObjectId(lua, 1, "setObjectProperty");
    const char* name = CheckWord(lua, 2, true, "setObjectProperty", "property");
    char value[80] = {};
    switch (lua_type(lua, 3)) {
    case LUA_TBOOLEAN:
        std::snprintf(value, sizeof(value), "%s", lua_toboolean(lua, 3) ? "true" : "false");
        break;
    case LUA_TNUMBER: {
        const lua_Number number = lua_tonumber(lua, 3);
        if (!std::isfinite(number)) {
            return luaL_error(lua, "setObjectProperty: value must be finite");
        }
        std::snprintf(value, sizeof(value), "%.17g", static_cast<double>(number));
        break;
    }
    case LUA_TSTRING:
        std::snprintf(value, sizeof(value), "'%s'", CheckWord(lua, 3, true, "setObjectProperty", "string value"));
        break;
    default:
        return luaL_error(lua, "setObjectProperty: value must be a boolean, number or word");
    }
    if (!FormatNative(*state, "Object.SetProperty(get(%lld), '%s', %s) return true", id, name, value)) {
        return luaL_error(lua, "setObjectProperty: out of memory");
    }
    return SendNative(lua, *state, 4, kDecodeNone, "setObjectProperty");
}

int ApiMoveObject(lua_State* lua) {
    State* state = StateOf(lua);
    const long long id = CheckObjectId(lua, 1, "moveObject");
    const double x = CheckCoordinate(lua, 2, "moveObject");
    const double y = CheckCoordinate(lua, 3, "moveObject");
    if (!FormatNative(*state,
                      "local o = get(%lld) Object.SetProperty(o, 'Pos.x', %.17g) Object.SetProperty(o, 'Pos.y', %.17g) "
                      "return true",
                      id, x, y)) {
        return luaL_error(lua, "moveObject: out of memory");
    }
    return SendNative(lua, *state, 4, kDecodeNone, "moveObject");
}

int ApiNavigateObject(lua_State* lua) {
    State* state = StateOf(lua);
    const long long id = CheckObjectId(lua, 1, "navigateObject");
    const double x = CheckCoordinate(lua, 2, "navigateObject");
    const double y = CheckCoordinate(lua, 3, "navigateObject");
    if (!FormatNative(*state, "Object.NavigateTo(get(%lld), %.17g, %.17g) return true", id, x, y)) {
        return luaL_error(lua, "navigateObject: out of memory");
    }
    return SendNative(lua, *state, 4, kDecodeNone, "navigateObject");
}

int ApiFindObjects(lua_State* lua) {
    State* state = StateOf(lua);
    const long long id = CheckObjectId(lua, 1, "findObjects");
    const char* type = CheckWord(lua, 2, false, "findObjects", "type");
    const lua_Number radius = luaL_checknumber(lua, 3);
    if (!std::isfinite(radius) || radius <= 0 || radius > kMaxNativeRadius) {
        return luaL_error(lua, "findObjects: radius must be above 0 and at most %d", static_cast<int>(kMaxNativeRadius));
    }
    if (!FormatNative(*state,
                      "local me = get(%lld) local out = {} for o in pairs(Object.GetNearbyObjects(me, '%s', %.17g) or "
                      "{}) do local id = uid(o) if id and id ~= %lld and #out < %d then out[#out + 1] = id end end "
                      "return table.concat(out, ',')",
                      id, type, static_cast<double>(radius), id, static_cast<int>(kMaxNativeFoundObjects))) {
        return luaL_error(lua, "findObjects: out of memory");
    }
    return SendNative(lua, *state, 4, kDecodeIdList, "findObjects");
}

int ApiGetCell(lua_State* lua) {
    State* state = StateOf(lua);
    const int x = static_cast<int>(CheckCoordinate(lua, 1, "getCell"));
    const int y = static_cast<int>(CheckCoordinate(lua, 2, "getCell"));
    if (!FormatNative(*state, "local c = World.GetCell(%d, %d) if not c then return nil end return c.Mat, c.Con, c.Ind",
                      x, y)) {
        return luaL_error(lua, "getCell: out of memory");
    }
    return SendNative(lua, *state, 3, kDecodeNone, "getCell");
}

int ApiSetCellMaterial(lua_State* lua) {
    State* state = StateOf(lua);
    const int x = static_cast<int>(CheckCoordinate(lua, 1, "setCellMaterial"));
    const int y = static_cast<int>(CheckCoordinate(lua, 2, "setCellMaterial"));
    const char* material = CheckWord(lua, 3, false, "setCellMaterial", "material");
    if (!FormatNative(*state,
                      "local c = World.GetCell(%d, %d) if not c then return nil end c.Mat = '%s' "
                      "return World.GetCell(%d, %d).Mat",
                      x, y, material, x, y)) {
        return luaL_error(lua, "setCellMaterial: out of memory");
    }
    return SendNative(lua, *state, 4, kDecodeNone, "setCellMaterial");
}

int ApiGetObjectPosition(lua_State* lua) {
    State* state = StateOf(lua);
    const long long id = CheckObjectId(lua, 1, "getObjectPosition");
    if (!FormatNative(*state, "return PrisonMP.ObjectPosition(%lld)", id)) {
        return luaL_error(lua, "getObjectPosition: out of memory");
    }
    return SendNative(lua, *state, 2, kDecodeNone, "getObjectPosition");
}

int ApiGetMoney(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatNative(*state, "return PrisonMP.Balance()")) {
        return luaL_error(lua, "getMoney: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "getMoney");
}

int ApiSetMoney(lua_State* lua) {
    State* state = StateOf(lua);
    const lua_Number amount = luaL_checknumber(lua, 1);
    if (!std::isfinite(amount) || std::fabs(amount) > kMaxNativeMoney) {
        return luaL_error(lua, "setMoney: amount must be within %d", static_cast<int>(kMaxNativeMoney));
    }
    if (!FormatNative(*state, "return PrisonMP.SetBalance(%.17g) == 1", static_cast<double>(amount))) {
        return luaL_error(lua, "setMoney: out of memory");
    }
    return SendNative(lua, *state, 2, kDecodeNone, "setMoney");
}

bool FormatOrder(State& state, const char* format, ...) noexcept {
    va_list args;
    va_start(args, format);
    const bool ok = FormatChunk(state, kOrderPrelude, format, args);
    va_end(args);
    return ok;
}

int ApiSetTimeOfDay(lua_State* lua) {
    State* state = StateOf(lua);
    const lua_Integer hour = luaL_checkinteger(lua, 1);
    const lua_Integer minute = luaL_checkinteger(lua, 2);
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return luaL_error(lua, "setTimeOfDay: hour must be 0 to 23 and minute 0 to 59");
    }
    if (!FormatOrder(*state,
                     "if order('RunClockTo')(%d) ~= 1 then error('the game is paused', 0) end return true",
                     static_cast<int>(hour * 60 + minute))) {
        return luaL_error(lua, "setTimeOfDay: out of memory");
    }
    return SendNative(lua, *state, 3, kDecodeNone, "setTimeOfDay");
}

int ApiSetLockdown(lua_State* lua) {
    State* state = StateOf(lua);
    luaL_checktype(lua, 1, LUA_TBOOLEAN);
    const bool on = lua_toboolean(lua, 1) != 0;
    if (!FormatOrder(*state,
                     "if order('SetLockdown')(%d) ~= 1 then error('the game did not change the lockdown', 0) end "
                     "return true",
                     on ? 1 : 0)) {
        return luaL_error(lua, "setLockdown: out of memory");
    }
    return SendNative(lua, *state, 2, kDecodeNone, "setLockdown");
}

int ApiCalmRiot(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatOrder(*state,
                     "local calmed = order('CalmRiot')() "
                     "if calmed < 0 then error('the simulating game cannot calm a riot', 0) end return calmed")) {
        return luaL_error(lua, "calmRiot: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "calmRiot");
}

int ApiFinishBuilding(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatOrder(*state,
                     "local finished = order('FinishBuilding')() "
                     "if finished < 0 then error('the simulating game cannot finish building', 0) end return finished")) {
        return luaL_error(lua, "finishBuilding: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "finishBuilding");
}

// What one chunk deletes at most. The simulating game tells the server about
// every object that goes, and the server takes about a thousand messages a
// second from it before it turns the game away: a caller with more to delete
// calls again after a moment.
constexpr int kMaxNativeDeletes = 300;
// The cells one clearGround may cover. A chunk that runs into the game's
// instruction limit halfway leaves the simulating game with cells the other
// games never hear of, so a box stays well below what one chunk can do (a
// box of 1600 cells went through, one of 4096 did not).
constexpr int kMaxNativeCells = 900;

// Prisoners leave the world through the game's own Object.Delete. Answers how
// many went and whether there are more.
int ApiRemovePrisoners(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatNative(*state,
                      "local list = PrisonMP.ObjectList "
                      "if not list then error('the simulating game needs a newer PrisonMP', 0) end "
                      "local n = 0 for id in list(1):gmatch('%%d+') do local o = find(tonumber(id)) "
                      "if o then if n >= %d then return n, true end Object.Delete(o) n = n + 1 end end return n, false",
                      kMaxNativeDeletes)) {
        return luaL_error(lua, "removePrisoners: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "removePrisoners");
}

// Everyone leaves the world through the game's own Object.Delete: prisoners,
// staff, and those the game counts as neither: the warden and the other
// administrators, visitors, teachers, dogs. The crews of vehicles and of
// emergency calls stay, they leave with what brought them. Answers how many
// went and whether there are more.
int ApiRemovePeople(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatNative(*state,
                      "local list, of = PrisonMP.ObjectList, PrisonMP.ObjectsOf "
                      "if not list or not of then error('the simulating game needs a newer PrisonMP', 0) end "
                      "local people = {} for name in ('Visitor Teacher Dog ParoleOfficer ParoleLawyer SpiritualLeader "
                      "AppealsLawyer AppealsMagistrate ExecutionWitness Warden Chief Foreman Psychologist Psychiatrist "
                      "Accountant Lawyer Sniper Farmer TherapyAnimal AnimalTherapist RestaurantCustomer "
                      "RehabilitatedPrisoner CivilianChild GymInstructor PestControlTeacher FireSafetyTeacher "
                      "Zombie ZombieChum BountyHunter'):gmatch('%%a+') do people[name] = true end "
                      "local n = 0 for _, ids in ipairs({list(1), of(3), list(2)}) do "
                      "local others = ids ~= nil and _ == 3 "
                      "for id in ids:gmatch('%%d+') do local o = find(tonumber(id)) "
                      "if o and (not others or people[Object.GetProperty(o, 'Type')]) then "
                      "if n >= %d then return n, true end Object.Delete(o) n = n + 1 end end end return n, false",
                      kMaxNativeDeletes)) {
        return luaL_error(lua, "removePeople: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "removePeople");
}

// Objects without a type go: what a prison's mods would have been on a
// server that does not run them. Answers how many went and whether there
// are more.
int ApiRemoveUnknownObjects(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatNative(*state,
                      "local of = PrisonMP.ObjectsOf "
                      "if not of then error('the simulating game needs a newer PrisonMP', 0) end "
                      "local n = 0 for id in of(4):gmatch('%%d+') do local o = find(tonumber(id)) "
                      "if o then if n >= %d then return n, true end Object.Delete(o) n = n + 1 end end return n, false",
                      kMaxNativeDeletes)) {
        return luaL_error(lua, "removeUnknownObjects: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "removeUnknownObjects");
}

// One round of cables or pipes, as many cells as the server takes from the
// simulating game in one go. Answers the cells laid, the cells still to
// lay, the power stations or pumps, the objects that want it and how many of
// those cannot be reached.
int AutoUtility(lua_State* lua, const char* function, const char* name) {
    State* state = StateOf(lua);
    if (!FormatNative(*state,
                      "local auto = PrisonMP.%s "
                      "if not auto then error('the simulating game needs a newer PrisonMP', 0) end "
                      "local placed, left, sources, wanted, unreached = auto(%d) "
                      "if placed < 0 then error('the simulating game cannot do that', 0) end "
                      "return placed, left, sources, wanted, unreached",
                      function, kMaxNativeDeletes)) {
        return luaL_error(lua, "%s: out of memory", name);
    }
    return SendNative(lua, *state, 1, kDecodeNone, name);
}

// Cables go to what has no power, and the game itself says what that is: an
// object's Powered. A power station that is off, switched off or tripped by
// too much load, leaves everything on it without power, and more cable would
// not help: then nothing is laid, and the answer ends with how many are off.
int ApiAutoWire(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatNative(*state,
                      "local auto, stations, users = PrisonMP.AutoWire, PrisonMP.PowerStations, PrisonMP.PowerUsers "
                      "if not auto or not stations or not users then "
                      "error('the simulating game needs a newer PrisonMP', 0) end "
                      "local sources, off = 0, 0 for id in stations():gmatch('%%d+') do sources = sources + 1 "
                      "local o = find(tonumber(id)) if o and Object.GetProperty(o, 'On') ~= true then off = off + 1 end end "
                      "if off > 0 then return 0, 0, sources, 0, 0, off end "
                      "local without = {} for id in users():gmatch('%%d+') do local o = find(tonumber(id)) "
                      "if o and Object.GetProperty(o, 'Powered') == false then without[#without + 1] = id end end "
                      "local placed, left, found, wanted, unreached = auto(%d, table.concat(without, ',')) "
                      "if placed < 0 then error('the simulating game cannot do that', 0) end "
                      "return placed, left, found, wanted, unreached, 0",
                      kMaxNativeDeletes)) {
        return luaL_error(lua, "autoWire: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "autoWire");
}

int ApiAutoWater(lua_State* lua) {
    return AutoUtility(lua, "AutoWater", "autoWater");
}

// What was ordered for building and has not arrived is called off: the
// concrete, bricks and steel on the prison's order and the stacks of them
// still on a truck, and for every object finishBuilding put in place the one
// that was ordered for it, on the order, on a truck or in its box on the
// ground (a game of 0.3.1 or newer knows the order and those objects).
// Answers how many stacks and boxes went, whether there are more, and how
// much came off the order.
int ApiCancelDeliveries(lua_State* lua) {
    State* state = StateOf(lua);
    // The game keeps count of what may still be called off for each type, so
    // an object on the order and a box are never both taken for one object,
    // and a second call goes on where the first stopped.
    if (!FormatNative(*state,
                      "local list = PrisonMP.ObjectList "
                      "if not list then error('the simulating game needs a newer PrisonMP', 0) end "
                      "local cancel, built, take = PrisonMP.CancelBuildingOrders, PrisonMP.InstalledByBuild, "
                      "PrisonMP.TakeInstalledByBuild "
                      "local ordered = math.max(cancel and cancel() or 0, 0) local types = {} "
                      "for name, id in (built and take and built(0) or ''):gmatch('([%%w_]+)=%%d+=(%%d+)') do "
                      "types[name] = tonumber(id) end "
                      "local building = {Concrete = true, Brick = true, Steel = true} local n = 0 "
                      "local function onTruck(o) local carrier = tonumber(Object.GetProperty(o, 'CarrierId.u')) "
                      "local truck = carrier and carrier > 0 and find(carrier) "
                      "return truck and tostring(Object.GetProperty(truck, 'Type')):find('Truck', 1, true) end "
                      "for id in list(2):gmatch('%%d+') do if n >= %d then return n, true, ordered end "
                      "local o = find(tonumber(id)) local kind = o and Object.GetProperty(o, 'Type') "
                      "if kind == 'Stack' or kind == 'Box' then local go "
                      "local what, loaded = tostring(Object.GetProperty(o, 'Contents')), Object.GetProperty(o, 'Loaded') "
                      "if kind == 'Stack' then go = building[what] and loaded and onTruck(o) "
                      "else go = types[what] and (not loaded or onTruck(o)) and take(types[what]) == 1 end "
                      "if go then Object.Delete(o) n = n + 1 end "
                      "end end if built then built(1) end return n, false, ordered",
                      kMaxNativeDeletes)) {
        return luaL_error(lua, "cancelDeliveries: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "cancelDeliveries");
}

// Everything players put into the prison goes: each object that is not a
// person, an animal, a vehicle or a tree. Answers how many went and whether
// there are more.
int ApiRemoveObjects(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatNative(*state,
                      "local list = PrisonMP.ObjectList "
                      "if not list then error('the simulating game needs a newer PrisonMP', 0) end "
                      "local keep = {Tree = true, Dog = true, Visitor = true, Teacher = true, TruckDriver = true, "
                      "Avatar = true, Actor = true, ParoleOfficer = true, ParoleLawyer = true, SpiritualLeader = true, "
                      "AppealsLawyer = true, AppealsMagistrate = true, ExecutionWitness = true} "
                      "local wheels = {'Truck', 'Van', 'Bus', 'Engine', 'Hearse', 'Limo', 'Ambulance'} "
                      "local n, more = 0, false for id in list(2):gmatch('%%d+') do local o = find(tonumber(id)) "
                      "local kind = o and Object.GetProperty(o, 'Type') if kind then "
                      "if keep[kind] == nil then local stay = false for _, word in ipairs(wheels) do "
                      "if tostring(kind):find(word, 1, true) then stay = true end end keep[kind] = stay end "
                      "if not keep[kind] then if n >= %d then more = true break end Object.Delete(o) n = n + 1 end "
                      "end end return n, more",
                      kMaxNativeDeletes)) {
        return luaL_error(lua, "removeObjects: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "removeObjects");
}

// The cells of a box that are indoors, or anything but bare ground, water or
// road, become dirt under the open sky. Answers how many changed.
int ApiClearGround(lua_State* lua) {
    State* state = StateOf(lua);
    const int x0 = static_cast<int>(CheckCoordinate(lua, 1, "clearGround"));
    const int y0 = static_cast<int>(CheckCoordinate(lua, 2, "clearGround"));
    const int x1 = static_cast<int>(CheckCoordinate(lua, 3, "clearGround"));
    const int y1 = static_cast<int>(CheckCoordinate(lua, 4, "clearGround"));
    if (x1 < x0 || y1 < y0 || (x1 - x0 + 1) * (y1 - y0 + 1) > kMaxNativeCells) {
        return luaL_error(lua, "clearGround: a box of 1 to %d cells, from its lowest corner to its highest",
                          kMaxNativeCells);
    }
    if (!FormatNative(*state,
                      "local size = PrisonMP.WorldSize "
                      "if not size then error('the simulating game needs a newer PrisonMP', 0) end "
                      "local ground = {Dirt = 1, Grass = 1, LongGrass = 1, Sand = 1, Water = 1, Road = 1, "
                      "RoadMarkings = 1, RoadMarkingsLeft = 1, RoadMarkingsRight = 1} "
                      "local width, height = size() local n = 0 "
                      "for x = %d, math.min(%d, width - 1) do for y = %d, math.min(%d, height - 1) do "
                      "local c = World.GetCell(x, y) "
                      "if c and (c.Ind or not ground[c.Mat]) then c.Mat = 'Dirt' c.Ind = false n = n + 1 end "
                      "end end return n",
                      x0, x1, y0, y1)) {
        return luaL_error(lua, "clearGround: out of memory");
    }
    return SendNative(lua, *state, 5, kDecodeNone, "clearGround");
}

int ApiGetWorldSize(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatNative(*state, "local size = PrisonMP.WorldSize "
                              "if not size then error('the simulating game needs a newer PrisonMP', 0) end "
                              "return size()")) {
        return luaL_error(lua, "getWorldSize: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "getWorldSize");
}

int ApiStartRiot(lua_State* lua) {
    State* state = StateOf(lua);
    const lua_Integer count = luaL_checkinteger(lua, 1);
    if (count < 0 || count > 10000) {
        return luaL_error(lua, "startRiot: count must be 0 to 10000");
    }
    if (!FormatOrder(*state,
                     "local started = order('StartRiot')(%d) "
                     "if started < 0 then error('the simulating game cannot start a riot', 0) end return started",
                     static_cast<int>(count))) {
        return luaL_error(lua, "startRiot: out of memory");
    }
    return SendNative(lua, *state, 2, kDecodeNone, "startRiot");
}

int ApiFindObjectsAt(lua_State* lua) {
    State* state = StateOf(lua);
    const double x = CheckCoordinate(lua, 1, "findObjectsAt");
    const double y = CheckCoordinate(lua, 2, "findObjectsAt");
    const lua_Number radius = luaL_checknumber(lua, 3);
    if (!std::isfinite(radius) || radius <= 0 || radius > kMaxNativeNearRadius) {
        return luaL_error(lua, "findObjectsAt: radius must be above 0 and at most %d",
                          static_cast<int>(kMaxNativeNearRadius));
    }
    if (!FormatNative(*state,
                      "local near = PrisonMP.ObjectsNear "
                      "if not near then error('the simulating game needs a newer PrisonMP', 0) end "
                      "local out = {} for id, person in near(%.17g, %.17g, %.17g):gmatch('(%%d+) (%%d)') do "
                      "local o = find(tonumber(id)) local kind = o and Object.GetProperty(o, 'Type') "
                      "if kind then out[#out + 1] = id .. ' ' .. person .. ' ' .. tostring(kind) end end "
                      "return table.concat(out, ',')",
                      x, y, static_cast<double>(radius))) {
        return luaL_error(lua, "findObjectsAt: out of memory");
    }
    return SendNative(lua, *state, 4, kDecodeObjects, "findObjectsAt");
}

int ApiGetResearch(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatResearch(*state,
                        "local out = {} for i, r in ipairs(items) do if r.offered then "
                        "local required = items[r.required] "
                        "out[#out + 1] = string.format('%%s %%.4f %%d %%d %%s', r.name, r.progress, done(i) and 1 or 0, "
                        "r.queued, required and required.name or '-') end end "
                        "local text = table.concat(out, ',') "
                        "if #text > %d then error('too many research items', 0) end return text",
                        static_cast<int>(kMaxScriptPayloadStringBytes))) {
        return luaL_error(lua, "getResearch: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeResearch, "getResearch");
}

int ApiCompleteResearch(lua_State* lua) {
    State* state = StateOf(lua);
    const char* name = CheckWord(lua, 1, false, "completeResearch", "name");
    if (!FormatResearch(*state,
                        "local i = numbers['%s'] "
                        "if not i or not items[i].offered then error('unknown research %s', 0) end "
                        "finish(i, 0) return table.concat(finished, ',')",
                        name, name)) {
        return luaL_error(lua, "completeResearch: out of memory");
    }
    return SendNative(lua, *state, 2, kDecodeNames, "completeResearch");
}

int ApiCompleteAllResearch(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatResearch(*state,
                        "for i, r in ipairs(items) do if r.offered then finish(i, 0) end end "
                        "return table.concat(finished, ',')")) {
        return luaL_error(lua, "completeAllResearch: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNames, "completeAllResearch");
}

int ApiGetGameTime(lua_State* lua) {
    State* state = StateOf(lua);
    if (!FormatNative(*state, "return PrisonMP.TimeIndex()")) {
        return luaL_error(lua, "getGameTime: out of memory");
    }
    return SendNative(lua, *state, 1, kDecodeNone, "getGameTime");
}

// UI calls return 1 when done, 0 with pendingError for a bad request, 2
// when this side has no UI, -1 when the callback threw.
template <typename Call>
int DeliverUi(State& state, bool available, Call call) noexcept {
    try {
        state.pendingError.clear();
        if (!available) {
            return 2;
        }
        return call() ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int FinishUi(lua_State* lua, State& state, const char* name, int result) {
    if (result < 0) {
        return luaL_error(lua, "%s callback failed", name);
    }
    if (result == 0) {
        return luaL_error(lua, "%s: %s", name, state.pendingError.c_str());
    }
    lua_pushboolean(lua, result == 1);
    return 1;
}

int ApiUiPanel(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* id = luaL_checklstring(lua, 1, &size);
    luaL_checktype(lua, 2, LUA_TTABLE);
    if (const char* error = ReadLuaSingle(lua, 2, state->pendingValue)) {
        return luaL_error(lua, "uiPanel: %s", error);
    }
    if (!CountSend(*state)) {
        return luaL_error(lua, "uiPanel: too many requests in one invocation");
    }
    state->pendingName.assign(id, size);
    const int result = DeliverUi(*state, static_cast<bool>(state->callbacks.uiPanel), [state] {
        return state->callbacks.uiPanel(state->pendingName, state->pendingValue, state->pendingError);
    });
    return FinishUi(lua, *state, "uiPanel", result);
}

int ApiUiRemove(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* id = luaL_checklstring(lua, 1, &size);
    state->pendingName.assign(id, size);
    const int result = DeliverUi(*state, static_cast<bool>(state->callbacks.uiRemove), [state] {
        if (!state->callbacks.uiRemove(state->pendingName)) {
            state->pendingError = "no panel '" + state->pendingName + "'";
            return false;
        }
        return true;
    });
    if (result == 0) {
        lua_pushboolean(lua, 0);
        return 1;
    }
    return FinishUi(lua, *state, "uiRemove", result);
}

int ApiNotify(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* text = luaL_checklstring(lua, 1, &size);
    const lua_Integer seconds = luaL_optinteger(lua, 2, kDefaultNoticeSeconds);
    if (!CountSend(*state)) {
        return luaL_error(lua, "notify: too many requests in one invocation");
    }
    state->pendingName.assign(text, size);
    const auto clamped = static_cast<int32_t>(std::clamp<lua_Integer>(seconds, -1, 3600));
    const int result = DeliverUi(*state, static_cast<bool>(state->callbacks.notify), [state, clamped] {
        return state->callbacks.notify(state->pendingName, clamped, state->pendingError);
    });
    return FinishUi(lua, *state, "notify", result);
}

int ApiTrigger(lua_State* lua) {
    State* state = StateOf(lua);
    if (CheckEventName(lua, 1, *state, false) == nullptr) {
        return luaL_error(lua, "trigger: event must be named '<resource>:<event>'");
    }
    if (const char* error = ReadLuaArgs(lua, 2, state->pendingArgs)) {
        return luaL_error(lua, "trigger: %s", error);
    }
    if (!CountSend(*state)) {
        return luaL_error(lua, "trigger: too many events in one invocation");
    }
    if (!DeliverTriggerLocal(*state)) {
        return luaL_error(lua, "trigger callback failed");
    }
    return 0;
}

bool ValidStateKey(const char* key, size_t size) noexcept {
    if (size == 0 || size > kMaxStateKeyBytes) {
        return false;
    }
    for (size_t i = 0; i < size; ++i) {
        const auto byte = static_cast<unsigned char>(key[i]);
        if (byte < 0x20 || byte == 0x7f) {
            return false;
        }
    }
    return true;
}

// Bag argument for the player functions: an actor 1..kMaxActorId.
bool ReadActor(lua_State* lua, int index, uint16_t& actor) {
    if (!lua_isinteger(lua, index)) {
        return false;
    }
    const lua_Integer value = lua_tointeger(lua, index);
    if (value < 1 || value > static_cast<lua_Integer>(kMaxActorId)) {
        return false;
    }
    actor = static_cast<uint16_t>(value);
    return true;
}

int SetStateAt(lua_State* lua, uint16_t bag, int keyIndex) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* key = luaL_checklstring(lua, keyIndex, &size);
    if (!ValidStateKey(key, size) || !SetPendingName(*state, key, size)) {
        return luaL_error(lua, "state keys are 1 to %d printable bytes", static_cast<int>(kMaxStateKeyBytes));
    }
    if (IsServerStateKey(std::string_view(key, size))) {
        return luaL_error(lua, "state keys starting with prisonmp: belong to the server");
    }
    if (const char* error = ReadLuaSingle(lua, keyIndex + 1, state->pendingValue)) {
        return luaL_error(lua, "state value: %s", error);
    }
    if (!CountSend(*state)) {
        return luaL_error(lua, "state: too many changes in one invocation");
    }
    const int stored = DeliverSetState(*state, bag);
    if (stored < 0) {
        return luaL_error(lua, "state callback failed");
    }
    lua_pushboolean(lua, stored);
    return 1;
}

int GetStateAt(lua_State* lua, uint16_t bag, int keyIndex) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* key = luaL_checklstring(lua, keyIndex, &size);
    if (!ValidStateKey(key, size) || !SetPendingName(*state, key, size)) {
        return luaL_error(lua, "state keys are 1 to %d printable bytes", static_cast<int>(kMaxStateKeyBytes));
    }
    const int found = DeliverGetState(*state, bag);
    if (found < 0) {
        return luaL_error(lua, "state callback failed");
    }
    if (found == 0) {
        lua_pushnil(lua);
    } else {
        PushValue(lua, state->pendingResult);
    }
    return 1;
}

int64_t CheckStateObject(lua_State* lua, const char* api) {
    if (!lua_isinteger(lua, 1) || lua_tointeger(lua, 1) <= 0 || lua_tointeger(lua, 1) > kMaxStateObjectId) {
        luaL_error(lua, "%s: object id must be 1 to %d", api, static_cast<int>(kMaxStateObjectId));
    }
    return static_cast<int64_t>(lua_tointeger(lua, 1));
}

int ApiSetObjectState(lua_State* lua) {
    State* state = StateOf(lua);
    const int64_t object = CheckStateObject(lua, "setObjectState");
    size_t size = 0;
    const char* key = luaL_checklstring(lua, 2, &size);
    if (!ValidStateKey(key, size) || !SetPendingName(*state, key, size)) {
        return luaL_error(lua, "state keys are 1 to %d printable bytes", static_cast<int>(kMaxStateKeyBytes));
    }
    if (const char* error = ReadLuaSingle(lua, 3, state->pendingValue)) {
        return luaL_error(lua, "state value: %s", error);
    }
    if (!CountSend(*state)) {
        return luaL_error(lua, "state: too many changes in one invocation");
    }
    const int stored = DeliverSetObjectState(*state, object);
    if (stored < 0) {
        return luaL_error(lua, "state callback failed");
    }
    lua_pushboolean(lua, stored);
    return 1;
}

int ApiGetObjectState(lua_State* lua) {
    State* state = StateOf(lua);
    const int64_t object = CheckStateObject(lua, "getObjectState");
    size_t size = 0;
    const char* key = luaL_checklstring(lua, 2, &size);
    if (!ValidStateKey(key, size) || !SetPendingName(*state, key, size)) {
        return luaL_error(lua, "state keys are 1 to %d printable bytes", static_cast<int>(kMaxStateKeyBytes));
    }
    const int found = DeliverGetObjectState(*state, object);
    if (found < 0) {
        return luaL_error(lua, "state callback failed");
    }
    if (found == 0) {
        lua_pushnil(lua);
    } else {
        PushValue(lua, state->pendingResult);
    }
    return 1;
}

int ApiSetGlobalState(lua_State* lua) {
    return SetStateAt(lua, 0, 1);
}

int ApiGetGlobalState(lua_State* lua) {
    return GetStateAt(lua, 0, 1);
}

int ApiSetPlayerState(lua_State* lua) {
    uint16_t actor = 0;
    if (!ReadActor(lua, 1, actor)) {
        return luaL_error(lua, "setPlayerState: actor must be 1 to %d", static_cast<int>(kMaxActorId));
    }
    return SetStateAt(lua, actor, 2);
}

int ApiGetPlayerState(lua_State* lua) {
    uint16_t actor = 0;
    if (!ReadActor(lua, 1, actor)) {
        return luaL_error(lua, "getPlayerState: actor must be 1 to %d", static_cast<int>(kMaxActorId));
    }
    return GetStateAt(lua, actor, 2);
}

// Runs a query whose argument is the Lua value at index (or nil).
int QueryWith(lua_State* lua, const char* kind, int index) {
    State* state = StateOf(lua);
    if (const char* error = ReadLuaSingle(lua, index, state->pendingValue)) {
        return luaL_error(lua, "%s: %s", kind, error);
    }
    const int found = DeliverQuery(*state, kind);
    if (found < 0) {
        return luaL_error(lua, "%s callback failed", kind);
    }
    if (found == 0) {
        lua_pushnil(lua);
    } else {
        PushValue(lua, state->pendingResult);
    }
    return 1;
}

int ApiGetPlayers(lua_State* lua) {
    lua_settop(lua, 0);
    return QueryWith(lua, "players", 1);
}

int ApiGetPlayerName(lua_State* lua) {
    uint16_t actor = 0;
    if (!ReadActor(lua, 1, actor)) {
        return luaL_error(lua, "getPlayerName: actor must be 1 to %d", static_cast<int>(kMaxActorId));
    }
    lua_settop(lua, 1);
    return QueryWith(lua, "playerName", 1);
}

bool SetActorText(State& state, int64_t actor, const char* key, const char* text, size_t size) noexcept {
    try {
        ScriptValue table;
        table.type = ScriptValueType::Table;
        table.tableKeys = {ScriptString("actor"), ScriptString(key)};
        table.tableValues = {ScriptInteger(actor), ScriptString(std::string(text, size))};
        state.pendingValue = std::move(table);
        return true;
    } catch (...) {
        return false;
    }
}

int ApiGetPlayerIdentifiers(lua_State* lua) {
    uint16_t actor = 0;
    if (!ReadActor(lua, 1, actor)) {
        return luaL_error(lua, "getPlayerIdentifiers: actor must be 1 to %d", static_cast<int>(kMaxActorId));
    }
    lua_settop(lua, 1);
    return QueryWith(lua, "playerIdentifiers", 1);
}

int ApiIsAllowed(lua_State* lua) {
    State* state = StateOf(lua);
    const lua_Integer actor = luaL_checkinteger(lua, 1);
    if (actor < 0 || actor > static_cast<lua_Integer>(kMaxActorId)) {
        return luaL_error(lua, "isAllowed: actor must be 0 (the console) to %d", static_cast<int>(kMaxActorId));
    }
    size_t size = 0;
    const char* object = luaL_checklstring(lua, 2, &size);
    if (!ValidAceObject(std::string_view(object, size))) {
        return luaL_error(lua, "isAllowed: objects are words of letters, digits, '_' or '-' joined by '.'");
    }
    if (!SetActorText(*state, actor, "object", object, size)) {
        return luaL_error(lua, "isAllowed: out of memory");
    }
    const int found = DeliverQuery(*state, "isAllowed");
    if (found < 0) {
        return luaL_error(lua, "isAllowed callback failed");
    }
    lua_pushboolean(lua, found == 1 && state->pendingResult.type == ScriptValueType::Bool &&
                             state->pendingResult.boolValue);
    return 1;
}

int ApiGetGameSpeed(lua_State* lua) {
    lua_settop(lua, 0);
    return QueryWith(lua, "gameSpeed", 1);
}

int ApiGetLocalActor(lua_State* lua) {
    lua_settop(lua, 0);
    return QueryWith(lua, "localActor", 1);
}

int ApiGetCamera(lua_State* lua) {
    lua_settop(lua, 0);
    return QueryWith(lua, "camera", 1);
}

int ApiGetCursor(lua_State* lua) {
    lua_settop(lua, 0);
    return QueryWith(lua, "cursor", 1);
}

// -1 on a callback failure, else 0 or 1.
int DeliverControl(State& state, const char* kind) noexcept {
    try {
        return state.callbacks.control && state.callbacks.control(kind, state.pendingValue) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int FinishControl(lua_State* lua, State& state, const char* kind) {
    const int done = DeliverControl(state, kind);
    if (done < 0) {
        return luaL_error(lua, "%s callback failed", kind);
    }
    lua_pushboolean(lua, done);
    return 1;
}

int RemovePlayerApi(lua_State* lua, const char* kind) {
    State* state = StateOf(lua);
    uint16_t actor = 0;
    if (!ReadActor(lua, 1, actor)) {
        return luaL_error(lua, "%s: actor must be 1 to %d", kind, static_cast<int>(kMaxActorId));
    }
    size_t size = 0;
    const char* reason = luaL_checklstring(lua, 2, &size);
    if (!ValidReason(std::string_view(reason, size))) {
        return luaL_error(lua, "%s: a reason is 1-%d bytes of printable text", kind,
                          static_cast<int>(kMaxBanReasonBytes));
    }
    if (!SetActorText(*state, actor, "reason", reason, size)) {
        return luaL_error(lua, "%s: out of memory", kind);
    }
    return FinishControl(lua, *state, kind);
}

int ApiKickPlayer(lua_State* lua) {
    return RemovePlayerApi(lua, "kickPlayer");
}

int ApiBanPlayer(lua_State* lua) {
    return RemovePlayerApi(lua, "banPlayer");
}

int SetMenuText(lua_State* lua, const char* kind, bool (*valid)(std::string_view), int maxBytes) {
    State* state = StateOf(lua);
    if (!lua_isnoneornil(lua, 1)) {
        size_t size = 0;
        const char* text = luaL_checklstring(lua, 1, &size);
        if (!valid(std::string_view(text, size))) {
            return luaL_error(lua, "%s: up to %d bytes of plain UTF-8 text, or nil for the one in server.conf", kind,
                              maxBytes);
        }
    }
    lua_settop(lua, 1);
    if (const char* error = ReadLuaSingle(lua, 1, state->pendingValue)) {
        return luaL_error(lua, "%s: %s", kind, error);
    }
    if (!CountSend(*state)) {
        return luaL_error(lua, "%s: too many changes in one invocation", kind);
    }
    return FinishControl(lua, *state, kind);
}

int ApiSetMenuName(lua_State* lua) {
    return SetMenuText(lua, "setMenuName", ValidMenuName, static_cast<int>(kMaxMenuNameBytes));
}

int ApiSetMenuMessage(lua_State* lua) {
    return SetMenuText(lua, "setMenuMessage", ValidMenuMessage, static_cast<int>(kMaxMenuMessageBytes));
}

bool SetPair(State& state, const char* firstKey, ScriptValue first, const char* secondKey, ScriptValue second) noexcept {
    try {
        ScriptValue table;
        table.type = ScriptValueType::Table;
        table.tableKeys = {ScriptString(firstKey), ScriptString(secondKey)};
        table.tableValues = {std::move(first), std::move(second)};
        state.pendingValue = std::move(table);
        return true;
    } catch (...) {
        return false;
    }
}

ScriptValue NumberValue(double number) noexcept {
    ScriptValue value;
    value.type = ScriptValueType::Number;
    value.numberValue = number;
    return value;
}

int ApiSetCamera(lua_State* lua) {
    State* state = StateOf(lua);
    const double x = CheckCoordinate(lua, 1, "setCamera");
    const double y = CheckCoordinate(lua, 2, "setCamera");
    if (!SetPair(*state, "x", NumberValue(x), "y", NumberValue(y))) {
        return luaL_error(lua, "setCamera: out of memory");
    }
    return FinishControl(lua, *state, "setCamera");
}

bool ValidKeyName(std::string_view key) noexcept {
    if (key.size() == 1) {
        return (key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= '0' && key[0] <= '9');
    }
    if (key.size() < 2 || key.size() > 3 || key[0] != 'F') {
        return false;
    }
    int number = 0;
    for (const char c : key.substr(1)) {
        if (c < '0' || c > '9') {
            return false;
        }
        number = number * 10 + (c - '0');
    }
    return number >= 1 && number <= 12 && key[1] != '0';
}

bool ValidCommandName(std::string_view name) noexcept;

bool SetKeyBinding(State& state, const char* key, size_t keySize, const char* line, size_t lineSize) noexcept {
    try {
        return SetPair(state, "key", ScriptString(std::string(key, keySize)), "command",
                       ScriptString(std::string(line, lineSize)));
    } catch (...) {
        return false;
    }
}

bool ValidBoundCommand(std::string_view line) noexcept {
    if (line.empty() || line.size() > kMaxBoundCommandBytes) {
        return false;
    }
    for (const char c : line) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
            return false;
        }
    }
    return ValidCommandName(line.substr(0, line.find(' ')));
}

int ApiBindKey(lua_State* lua) {
    State* state = StateOf(lua);
    size_t keySize = 0;
    const char* key = luaL_checklstring(lua, 1, &keySize);
    size_t lineSize = 0;
    const char* line = luaL_checklstring(lua, 2, &lineSize);
    if (!ValidKeyName(std::string_view(key, keySize))) {
        return luaL_error(lua, "bindKey: key must be F1-F12, A-Z or 0-9");
    }
    if (!ValidBoundCommand(std::string_view(line, lineSize))) {
        return luaL_error(lua, "bindKey: command must be a command name and arguments, up to %d bytes",
                          static_cast<int>(kMaxBoundCommandBytes));
    }
    if (!SetKeyBinding(*state, key, keySize, line, lineSize)) {
        return luaL_error(lua, "bindKey: out of memory");
    }
    return FinishControl(lua, *state, "bindKey");
}

int ApiWorldInfo(lua_State* lua) {
    luaL_checkstring(lua, 1);
    lua_settop(lua, 1);
    return QueryWith(lua, "worldInfo", 1);
}

int ApiWorldValue(lua_State* lua) {
    luaL_checkstring(lua, 1);
    lua_settop(lua, 1);
    return QueryWith(lua, "worldValue", 1);
}

int ApiWorldCount(lua_State* lua) {
    luaL_checkstring(lua, 1);
    lua_settop(lua, 1);
    return QueryWith(lua, "worldCount", 1);
}

int ApiCheckpoint(lua_State* lua) {
    State* state = StateOf(lua);
    if (!CountSend(*state)) {
        return luaL_error(lua, "checkpoint: too many requests in one invocation");
    }
    const int started = DeliverCheckpoint(*state);
    if (started < 0) {
        return luaL_error(lua, "checkpoint callback failed");
    }
    lua_pushboolean(lua, started);
    return 1;
}

// After a change too big for the game to pass on piece by piece, the other
// players load the simulating game's prison again, as after a land purchase.
int ApiReloadPlayers(lua_State* lua) {
    State* state = StateOf(lua);
    if (!CountSend(*state)) {
        return luaL_error(lua, "reloadPlayers: too many requests in one invocation");
    }
    bool started = false;
    try {
        started = state->callbacks.reloadPlayers && state->callbacks.reloadPlayers();
    } catch (...) {
        return luaL_error(lua, "reloadPlayers callback failed");
    }
    lua_pushboolean(lua, started);
    return 1;
}

uint64_t ClockMs(const State& state) noexcept {
    try {
        if (state.callbacks.clockMs) {
            return state.callbacks.clockMs();
        }
    } catch (...) {
    }
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

bool AddTimer(State& state, const State::Timer& timer) noexcept {
    try {
        state.timers.push_back(timer);
        return true;
    } catch (...) {
        return false;
    }
}

lua_Integer CheckDelay(lua_State* lua, int index, lua_Integer minimum, const char* api) {
    const lua_Integer ms = luaL_checkinteger(lua, index);
    if (ms < minimum || ms > static_cast<lua_Integer>(kMaxLuaTimerMs)) {
        return luaL_error(lua, "%s: milliseconds must be %d to %d", api, static_cast<int>(minimum),
                          static_cast<int>(kMaxLuaTimerMs));
    }
    return ms;
}

// Pops the function or thread on top into a new timer and pushes its id.
int PushNewTimer(lua_State* lua, State& state, uint64_t delayMs, uint64_t intervalMs, bool thread,
                 const char* api) {
    if (state.timers.size() >= kMaxLuaTimers) {
        return luaL_error(lua, "%s: too many timers and threads (%d)", api, static_cast<int>(kMaxLuaTimers));
    }
    const int ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    State::Timer timer;
    timer.id = ++state.nextTimerId;
    timer.dueMs = ClockMs(state) + delayMs;
    timer.intervalMs = intervalMs;
    timer.ref = ref;
    timer.thread = thread;
    if (!AddTimer(state, timer)) {
        luaL_unref(lua, LUA_REGISTRYINDEX, ref);
        return luaL_error(lua, "out of memory");
    }
    lua_pushinteger(lua, static_cast<lua_Integer>(timer.id));
    return 1;
}

int ApiSetTimeout(lua_State* lua) {
    const lua_Integer ms = CheckDelay(lua, 1, 0, "setTimeout");
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    lua_settop(lua, 2);
    return PushNewTimer(lua, *StateOf(lua), static_cast<uint64_t>(ms), 0, false, "setTimeout");
}

int ApiSetInterval(lua_State* lua) {
    const lua_Integer ms = CheckDelay(lua, 1, static_cast<lua_Integer>(kMinLuaIntervalMs), "setInterval");
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    lua_settop(lua, 2);
    return PushNewTimer(lua, *StateOf(lua), static_cast<uint64_t>(ms), static_cast<uint64_t>(ms), false,
                        "setInterval");
}

int ApiThread(lua_State* lua) {
    luaL_checktype(lua, 1, LUA_TFUNCTION);
    lua_settop(lua, 1);
    lua_State* thread = lua_newthread(lua);
    lua_pushvalue(lua, 1);
    lua_xmove(lua, thread, 1);
    return PushNewTimer(lua, *StateOf(lua), 0, 0, true, "thread");
}

int ApiClearTimer(lua_State* lua) {
    State* state = StateOf(lua);
    const lua_Integer id = luaL_checkinteger(lua, 1);
    for (size_t i = 0; i < state->timers.size(); ++i) {
        if (state->timers[i].id == id) {
            const int ref = state->timers[i].ref;
            state->timers.erase(state->timers.begin() + static_cast<std::ptrdiff_t>(i));
            luaL_unref(lua, LUA_REGISTRYINDEX, ref);
            lua_pushboolean(lua, 1);
            return 1;
        }
    }
    lua_pushboolean(lua, 0);
    return 1;
}

int ApiWait(lua_State* lua) {
    const lua_Integer ms = lua_isnoneornil(lua, 1) ? 0 : CheckDelay(lua, 1, 0, "wait");
    if (!CanYield(lua)) {
        return luaL_error(lua, "wait: only inside prisonmp.thread");
    }
    State* state = StateOf(lua);
    state->yieldWaitMs = static_cast<uint64_t>(ms);
    state->yieldAwaitToken = 0;
    return lua_yield(lua, 0);
}

bool ValidCommandName(std::string_view name) noexcept {
    if (name.empty() || name.size() > kMaxLuaCommandNameBytes) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

bool SetCommand(State& state, const char* name, size_t size, int ref, bool restricted, const char* description,
                int& previous) noexcept {
    try {
        const std::string_view view(name, size);
        auto& descriptions = state.commandDescriptions;
        descriptions.erase(std::remove_if(descriptions.begin(), descriptions.end(),
                                          [view](const auto& entry) { return entry.first == view; }),
                           descriptions.end());
        if (description != nullptr) {
            descriptions.emplace_back(std::string(view), description);
        }
        auto& restrictedList = state.restrictedCommands;
        restrictedList.erase(std::remove(restrictedList.begin(), restrictedList.end(), view), restrictedList.end());
        if (restricted) {
            restrictedList.emplace_back(view);
        }
        previous = LUA_NOREF;
        for (auto& command : state.commands) {
            if (command.first == view) {
                previous = command.second;
                command.second = ref;
                return true;
            }
        }
        state.commands.emplace_back(std::string(view), ref);
        return true;
    } catch (...) {
        return false;
    }
}

int ApiRegisterCommand(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* name = luaL_checklstring(lua, 1, &size);
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    if (!ValidCommandName(std::string_view(name, size))) {
        return luaL_error(lua, "registerCommand: name must be 1-%d bytes of a-z, 0-9, '_' or '-'",
                          static_cast<int>(kMaxLuaCommandNameBytes));
    }
    if (state->commands.size() >= kMaxLuaCommands) {
        return luaL_error(lua, "registerCommand: too many commands (%d)", static_cast<int>(kMaxLuaCommands));
    }
    const bool restricted = lua_toboolean(lua, 3) != 0;
    if (restricted && state->side != ResourceSide::Server) {
        return luaL_error(lua, "registerCommand: only server commands can be restricted");
    }
    size_t descriptionSize = 0;
    const char* description = luaL_optlstring(lua, 4, nullptr, &descriptionSize);
    if (description != nullptr && (descriptionSize > kMaxLuaCommandDescriptionBytes ||
                                   !ValidChatText(std::string_view(description, descriptionSize)))) {
        return luaL_error(lua, "registerCommand: the description must be one line of 1-%d bytes",
                          static_cast<int>(kMaxLuaCommandDescriptionBytes));
    }
    // The handler goes to the registry; the strings stay on the stack.
    lua_pushvalue(lua, 2);
    const int ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    int previous = LUA_NOREF;
    if (!SetCommand(*state, name, size, ref, restricted, description, previous)) {
        luaL_unref(lua, LUA_REGISTRYINDEX, ref);
        return luaL_error(lua, "registerCommand: out of memory");
    }
    luaL_unref(lua, LUA_REGISTRYINDEX, previous);
    return 0;
}

int ApiSendNuiMessage(lua_State* lua) {
    State* state = StateOf(lua);
    luaL_checktype(lua, 1, LUA_TTABLE);
    if (const char* error = ReadLuaSingle(lua, 1, state->pendingValue)) {
        return luaL_error(lua, "sendNuiMessage: %s", error);
    }
    if (!CountSend(*state)) {
        return luaL_error(lua, "sendNuiMessage: too many messages in one invocation");
    }
    return FinishControl(lua, *state, "sendNuiMessage");
}

bool SetFocusPair(State& state, bool focus, bool cursor) noexcept {
    try {
        ScriptValue first;
        first.type = ScriptValueType::Bool;
        first.boolValue = focus;
        ScriptValue second = first;
        second.boolValue = cursor;
        return SetPair(state, "focus", std::move(first), "cursor", std::move(second));
    } catch (...) {
        return false;
    }
}

int ApiSetNuiFocus(lua_State* lua) {
    State* state = StateOf(lua);
    luaL_checktype(lua, 1, LUA_TBOOLEAN);
    const bool focus = lua_toboolean(lua, 1) != 0;
    bool cursor = focus;
    if (!lua_isnoneornil(lua, 2)) {
        luaL_checktype(lua, 2, LUA_TBOOLEAN);
        cursor = lua_toboolean(lua, 2) != 0;
    }
    if (!SetFocusPair(*state, focus, cursor)) {
        return luaL_error(lua, "setNuiFocus: out of memory");
    }
    return FinishControl(lua, *state, "setNuiFocus");
}

bool ValidNuiCallbackName(std::string_view name) noexcept {
    if (name.empty() || name.size() > kMaxNuiCallbackNameBytes) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
               c == '-' || c == '.' || c == ':';
    });
}

// 1 when stored (previous set to a replaced ref), 0 when full, -1 on memory.
int SetNuiCallback(State& state, const char* name, size_t size, int ref, int& previous) noexcept {
    try {
        previous = LUA_NOREF;
        for (auto& callback : state.nuiCallbacks) {
            if (callback.first == std::string_view(name, size)) {
                previous = callback.second;
                callback.second = ref;
                return 1;
            }
        }
        if (state.nuiCallbacks.size() >= kMaxLuaNuiCallbacks) {
            return 0;
        }
        state.nuiCallbacks.emplace_back(std::string(name, size), ref);
        return 1;
    } catch (...) {
        return -1;
    }
}

int ApiRegisterNuiCallback(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* name = luaL_checklstring(lua, 1, &size);
    if (!ValidNuiCallbackName(std::string_view(name, size))) {
        return luaL_error(lua, "registerNuiCallback: names are 1 to %d letters, digits, '_', '-', '.' or ':'",
                          static_cast<int>(kMaxNuiCallbackNameBytes));
    }
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    lua_settop(lua, 2);
    const int ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    int previous = LUA_NOREF;
    const int stored = SetNuiCallback(*state, name, size, ref, previous);
    if (stored <= 0) {
        luaL_unref(lua, LUA_REGISTRYINDEX, ref);
        return stored == 0 ? luaL_error(lua, "registerNuiCallback: too many callbacks (%d)",
                                        static_cast<int>(kMaxLuaNuiCallbacks))
                           : luaL_error(lua, "registerNuiCallback: out of memory");
    }
    luaL_unref(lua, LUA_REGISTRYINDEX, previous);
    return 0;
}

bool SetNuiReply(State& state, int64_t id) noexcept {
    try {
        return SetPair(state, "id", ScriptInteger(id), "data", std::move(state.pendingResult));
    } catch (...) {
        return false;
    }
}

// The cb a NUI callback handler gets: upvalue 1 is the request id, upvalue 2
// whether it already answered (only the first answer counts). C++ objects
// stay in the state's scratch, so a Lua error never skips a destructor.
int NuiReply(lua_State* lua) {
    State* state = StateOf(lua);
    if (lua_toboolean(lua, lua_upvalueindex(2))) {
        lua_pushboolean(lua, 0);
        return 1;
    }
    lua_pushboolean(lua, 1);
    lua_replace(lua, lua_upvalueindex(2));
    if (lua_isnoneornil(lua, 1)) {
        lua_settop(lua, 0);
        lua_newtable(lua);
    }
    if (const char* error = ReadLuaSingle(lua, 1, state->pendingResult)) {
        return luaL_error(lua, "nui callback reply: %s", error);
    }
    if (!SetNuiReply(*state, static_cast<int64_t>(lua_tointeger(lua, lua_upvalueindex(1))))) {
        return luaL_error(lua, "nui callback reply: out of memory");
    }
    return FinishControl(lua, *state, "nuiReply");
}

int DispatchNui(lua_State* lua) {
    State* state = StateOf(lua);
    lua_rawgeti(lua, LUA_REGISTRYINDEX, (*state->dispatchRefs)[0]);
    PushValue(lua, (*state->dispatchArgs)[0]);
    lua_pushinteger(lua, static_cast<lua_Integer>((*state->dispatchArgs)[1].integerValue));
    lua_pushboolean(lua, 0);
    lua_pushcclosure(lua, NuiReply, 2);
    lua_call(lua, 2, 0);
    return 0;
}

int DispatchExport(lua_State* lua) {
    State* state = StateOf(lua);
    const std::vector<ScriptValue>& args = *state->dispatchArgs;
    lua_rawgeti(lua, LUA_REGISTRYINDEX, (*state->dispatchRefs)[0]);
    luaL_checkstack(lua, static_cast<int>(args.size()) + 1, "too many export arguments");
    for (const ScriptValue& value : args) {
        PushValue(lua, value);
    }
    lua_call(lua, static_cast<int>(args.size()), LUA_MULTRET);
    return lua_gettop(lua);
}

int ApiNow(lua_State* lua) {
    lua_pushinteger(lua, static_cast<lua_Integer>(ClockMs(*StateOf(lua))));
    return 1;
}

bool ValidExportName(std::string_view name) noexcept {
    if (name.empty() || name.size() > kMaxExportNameBytes) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    });
}

// 1 when stored (previous set to a replaced ref), 0 when full, -1 on memory.
int SetExport(State& state, const char* name, size_t size, int ref, int& previous) noexcept {
    try {
        previous = LUA_NOREF;
        for (auto& entry : state.exports) {
            if (entry.first == std::string_view(name, size)) {
                previous = entry.second;
                entry.second = ref;
                return 1;
            }
        }
        if (state.exports.size() >= kMaxLuaExports) {
            return 0;
        }
        state.exports.emplace_back(std::string(name, size), ref);
        return 1;
    } catch (...) {
        return -1;
    }
}

int ApiExport(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* name = luaL_checklstring(lua, 1, &size);
    if (!ValidExportName(std::string_view(name, size))) {
        return luaL_error(lua, "export: names are 1 to %d letters, digits or '_'", static_cast<int>(kMaxExportNameBytes));
    }
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    lua_settop(lua, 2);
    const int ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    int previous = LUA_NOREF;
    const int stored = SetExport(*state, name, size, ref, previous);
    if (stored <= 0) {
        luaL_unref(lua, LUA_REGISTRYINDEX, ref);
        return stored == 0 ? luaL_error(lua, "export: too many exports (%d)", static_cast<int>(kMaxLuaExports))
                           : luaL_error(lua, "export: out of memory");
    }
    luaL_unref(lua, LUA_REGISTRYINDEX, previous);
    return 0;
}

// 1 with the results in pendingResults, 0 with the reason in pendingError.
int DeliverCallExport(State& state) noexcept {
    try {
        state.pendingResults.clear();
        state.pendingError.clear();
        if (!state.callbacks.callExport) {
            state.pendingError = "exports are not available here";
            return 0;
        }
        if (state.callbacks.callExport(state.pendingResource, state.pendingName, state.pendingArgs,
                                       state.pendingResults, state.pendingError)) {
            return 1;
        }
        if (state.pendingError.empty()) {
            state.pendingError = "export call failed";
        }
        return 0;
    } catch (...) {
        state.pendingError = "out of memory";
        return 0;
    }
}

bool SetPendingResource(State& state, const char* name, size_t size) noexcept {
    try {
        state.pendingResource.assign(name, size);
        return true;
    } catch (...) {
        return false;
    }
}

int ApiCallExport(lua_State* lua) {
    State* state = StateOf(lua);
    size_t resourceSize = 0;
    const char* resource = luaL_checklstring(lua, 1, &resourceSize);
    size_t nameSize = 0;
    const char* name = luaL_checklstring(lua, 2, &nameSize);
    if (!ValidExportName(std::string_view(name, nameSize))) {
        return luaL_error(lua, "callExport: names are 1 to %d letters, digits or '_'",
                          static_cast<int>(kMaxExportNameBytes));
    }
    if (!SetPendingResource(*state, resource, resourceSize) || !SetPendingName(*state, name, nameSize)) {
        return luaL_error(lua, "callExport: out of memory");
    }
    if (const char* error = ReadLuaArgs(lua, 3, state->pendingArgs)) {
        return luaL_error(lua, "callExport: %s", error);
    }
    if (DeliverCallExport(*state) == 0) {
        lua_pushlstring(lua, state->pendingError.data(), state->pendingError.size());
        return lua_error(lua);
    }
    const int count = static_cast<int>(state->pendingResults.size());
    luaL_checkstack(lua, count + 1, "too many export results");
    for (const ScriptValue& value : state->pendingResults) {
        PushValue(lua, value);
    }
    return count;
}

bool ValidKvpKey(std::string_view key) noexcept {
    if (key.empty() || key.size() > kMaxKvpKeyBytes) {
        return false;
    }
    return std::all_of(key.begin(), key.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
               c == '.' || c == ':' || c == '/';
    });
}

const char* CheckKvpKey(lua_State* lua, int index, State& state, const char* api) {
    size_t size = 0;
    const char* key = luaL_checklstring(lua, index, &size);
    if (!ValidKvpKey(std::string_view(key, size))) {
        luaL_error(lua, "%s: keys are 1 to %d letters, digits, '_', '-', '.', ':' or '/'", api,
                   static_cast<int>(kMaxKvpKeyBytes));
        return nullptr;
    }
    if (!SetPendingName(state, key, size)) {
        luaL_error(lua, "%s: out of memory", api);
        return nullptr;
    }
    return key;
}

// 1 stored, 0 refused (reason in pendingError), -1 on a callback failure.
int DeliverKvpSet(State& state) noexcept {
    try {
        state.pendingError.clear();
        if (!state.callbacks.kvpSet) {
            state.pendingError = "storage is not available";
            return 0;
        }
        if (state.callbacks.kvpSet(state.pendingName, state.pendingValue, state.pendingError)) {
            return 1;
        }
        if (state.pendingError.empty()) {
            state.pendingError = "storage refused the value";
        }
        return 0;
    } catch (...) {
        return -1;
    }
}

int DeliverKvpGet(State& state) noexcept {
    try {
        state.pendingResult = ScriptNil();
        return state.callbacks.kvpGet && state.callbacks.kvpGet(state.pendingName, state.pendingResult) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int DeliverKvpKeys(State& state) noexcept {
    try {
        state.pendingKeys.clear();
        return state.callbacks.kvpKeys && state.callbacks.kvpKeys(state.pendingName, state.pendingKeys) ? 1 : 0;
    } catch (...) {
        return -1;
    }
}

int ApiSetKvp(lua_State* lua) {
    State* state = StateOf(lua);
    CheckKvpKey(lua, 1, *state, "setKvp");
    if (lua_type(lua, 2) == LUA_TFUNCTION) {
        return luaL_error(lua, "setKvp: values must be nil, booleans, numbers, strings or tables");
    }
    if (const char* error = ReadLuaSingle(lua, 2, state->pendingValue)) {
        return luaL_error(lua, "setKvp: %s", error);
    }
    const int stored = DeliverKvpSet(*state);
    if (stored < 0) {
        return luaL_error(lua, "setKvp: callback failed");
    }
    if (stored == 0) {
        return luaL_error(lua, "setKvp: %s", state->pendingError.c_str());
    }
    return 0;
}

int ApiDeleteKvp(lua_State* lua) {
    State* state = StateOf(lua);
    CheckKvpKey(lua, 1, *state, "deleteKvp");
    const int found = DeliverKvpGet(*state);
    if (found < 0) {
        return luaL_error(lua, "deleteKvp: callback failed");
    }
    state->pendingValue = ScriptNil();
    if (found == 1 && DeliverKvpSet(*state) != 1) {
        return luaL_error(lua, "deleteKvp: callback failed");
    }
    lua_pushboolean(lua, found);
    return 1;
}

int ApiGetKvp(lua_State* lua) {
    State* state = StateOf(lua);
    CheckKvpKey(lua, 1, *state, "getKvp");
    const int found = DeliverKvpGet(*state);
    if (found < 0) {
        return luaL_error(lua, "getKvp: callback failed");
    }
    if (found == 0) {
        lua_pushnil(lua);
        return 1;
    }
    PushValue(lua, state->pendingResult);
    return 1;
}

int ApiGetKvpKeys(lua_State* lua) {
    State* state = StateOf(lua);
    size_t size = 0;
    const char* prefix = luaL_optlstring(lua, 1, "", &size);
    if (size > kMaxKvpKeyBytes || !SetPendingName(*state, prefix, size)) {
        return luaL_error(lua, "getKvpKeys: prefix too long");
    }
    if (DeliverKvpKeys(*state) < 0) {
        return luaL_error(lua, "getKvpKeys: callback failed");
    }
    lua_createtable(lua, static_cast<int>(state->pendingKeys.size()), 0);
    for (size_t i = 0; i < state->pendingKeys.size(); ++i) {
        lua_pushlstring(lua, state->pendingKeys[i].data(), state->pendingKeys[i].size());
        lua_rawseti(lua, -2, static_cast<lua_Integer>(i) + 1);
    }
    return 1;
}

struct ApiImplementation {
    const char* name;
    lua_CFunction function;
};

constexpr ApiImplementation kApiImplementations[] = {
    {"prisonmp.log", ApiLog},
    {"prisonmp.on", ApiOn},
    {"prisonmp.getConfig", ApiGetConfig},
    {"prisonmp.emit", ApiEmit},
    {"prisonmp.setGameSpeed", ApiSetGameSpeed},
    {"prisonmp.getGameSpeed", ApiGetGameSpeed},
    {"prisonmp.triggerClient", ApiTriggerClient},
    {"prisonmp.triggerServer", ApiTriggerServer},
    {"prisonmp.trigger", ApiTrigger},
    {"prisonmp.setGlobalState", ApiSetGlobalState},
    {"prisonmp.getGlobalState", ApiGetGlobalState},
    {"prisonmp.setObjectState", ApiSetObjectState},
    {"prisonmp.getObjectState", ApiGetObjectState},
    {"prisonmp.setPlayerState", ApiSetPlayerState},
    {"prisonmp.getPlayerState", ApiGetPlayerState},
    {"prisonmp.getPlayers", ApiGetPlayers},
    {"prisonmp.getPlayerName", ApiGetPlayerName},
    {"prisonmp.getPlayerIdentifiers", ApiGetPlayerIdentifiers},
    {"prisonmp.isAllowed", ApiIsAllowed},
    {"prisonmp.kickPlayer", ApiKickPlayer},
    {"prisonmp.banPlayer", ApiBanPlayer},
    {"prisonmp.setMenuName", ApiSetMenuName},
    {"prisonmp.setMenuMessage", ApiSetMenuMessage},
    {"prisonmp.getLocalActor", ApiGetLocalActor},
    {"prisonmp.gameEval", ApiGameEval},
    {"prisonmp.simulatorEval", ApiSimulatorEval},
    {"prisonmp.uiPanel", ApiUiPanel},
    {"prisonmp.uiRemove", ApiUiRemove},
    {"prisonmp.notify", ApiNotify},
    {"prisonmp.worldInfo", ApiWorldInfo},
    {"prisonmp.worldValue", ApiWorldValue},
    {"prisonmp.worldCount", ApiWorldCount},
    {"prisonmp.checkpoint", ApiCheckpoint},
    {"prisonmp.setTimeout", ApiSetTimeout},
    {"prisonmp.setInterval", ApiSetInterval},
    {"prisonmp.clearTimer", ApiClearTimer},
    {"prisonmp.thread", ApiThread},
    {"prisonmp.wait", ApiWait},
    {"prisonmp.now", ApiNow},
    {"prisonmp.registerCommand", ApiRegisterCommand},
    {"prisonmp.spawnObject", ApiSpawnObject},
    {"prisonmp.deleteObject", ApiDeleteObject},
    {"prisonmp.getObject", ApiGetObject},
    {"prisonmp.getObjectProperty", ApiGetObjectProperty},
    {"prisonmp.getObjectPosition", ApiGetObjectPosition},
    {"prisonmp.setObjectProperty", ApiSetObjectProperty},
    {"prisonmp.moveObject", ApiMoveObject},
    {"prisonmp.navigateObject", ApiNavigateObject},
    {"prisonmp.findObjects", ApiFindObjects},
    {"prisonmp.getCell", ApiGetCell},
    {"prisonmp.setCellMaterial", ApiSetCellMaterial},
    {"prisonmp.getMoney", ApiGetMoney},
    {"prisonmp.setMoney", ApiSetMoney},
    {"prisonmp.getGameTime", ApiGetGameTime},
    {"prisonmp.getResearch", ApiGetResearch},
    {"prisonmp.completeResearch", ApiCompleteResearch},
    {"prisonmp.completeAllResearch", ApiCompleteAllResearch},
    {"prisonmp.findObjectsAt", ApiFindObjectsAt},
    {"prisonmp.setTimeOfDay", ApiSetTimeOfDay},
    {"prisonmp.setLockdown", ApiSetLockdown},
    {"prisonmp.calmRiot", ApiCalmRiot},
    {"prisonmp.startRiot", ApiStartRiot},
    {"prisonmp.finishBuilding", ApiFinishBuilding},
    {"prisonmp.removePrisoners", ApiRemovePrisoners},
    {"prisonmp.removeObjects", ApiRemoveObjects},
    {"prisonmp.removePeople", ApiRemovePeople},
    {"prisonmp.removeUnknownObjects", ApiRemoveUnknownObjects},
    {"prisonmp.autoWire", ApiAutoWire},
    {"prisonmp.autoWater", ApiAutoWater},
    {"prisonmp.cancelDeliveries", ApiCancelDeliveries},
    {"prisonmp.clearGround", ApiClearGround},
    {"prisonmp.getWorldSize", ApiGetWorldSize},
    {"prisonmp.reloadPlayers", ApiReloadPlayers},
    {"prisonmp.getCamera", ApiGetCamera},
    {"prisonmp.getCursor", ApiGetCursor},
    {"prisonmp.setCamera", ApiSetCamera},
    {"prisonmp.bindKey", ApiBindKey},
    {"prisonmp.sendNuiMessage", ApiSendNuiMessage},
    {"prisonmp.setNuiFocus", ApiSetNuiFocus},
    {"prisonmp.registerNuiCallback", ApiRegisterNuiCallback},
    {"prisonmp.export", ApiExport},
    {"prisonmp.callExport", ApiCallExport},
    {"prisonmp.setKvp", ApiSetKvp},
    {"prisonmp.getKvp", ApiGetKvp},
    {"prisonmp.deleteKvp", ApiDeleteKvp},
    {"prisonmp.getKvpKeys", ApiGetKvpKeys},
};

lua_CFunction FindImplementation(const char* name) {
    for (const ApiImplementation& implementation : kApiImplementations) {
        if (std::strcmp(implementation.name, name) == 0) {
            return implementation.function;
        }
    }
    return nullptr;
}

// Every prisonmp.* function is this closure: upvalue 1 is the registry index,
// upvalue 2 the implementation. Permissions come only from the registry.
int ApiTrampoline(lua_State* lua) {
    State* state = StateOf(lua);
    const auto index = static_cast<size_t>(lua_tointeger(lua, lua_upvalueindex(1)));
    const ResourceFunctionSpec& spec = ResourceFunctionRegistry()[index];
    const lua_CFunction implementation = lua_tocfunction(lua, lua_upvalueindex(2));
    if (state->closing) {
        return luaL_error(lua, "%s: resource is stopping", spec.name);
    }
    if (spec.permission[0] != '\0' && !HasPermission(*state, spec.permission)) {
        return luaL_error(lua, "permission denied: %s requires %s", spec.name, spec.permission);
    }
    return implementation(lua);
}

// Memory and instruction-limit errors pass through script-level pcall/xpcall
// so a script cannot catch them and keep running.
int FinishProtected(lua_State* lua, int status, int extra) {
    if (status == LUA_ERRMEM || StateOf(lua)->instructionsExhausted) {
        return lua_error(lua);
    }
    if (status != LUA_OK) {
        lua_pushboolean(lua, 0);
        lua_pushvalue(lua, -2);
        return 2;
    }
    return lua_gettop(lua) - extra;
}

// Continuation after a wait inside a protected call in a thread.
int ContinueProtected(lua_State* lua, int status, lua_KContext extra) {
    return FinishProtected(lua, status == LUA_YIELD ? LUA_OK : status, static_cast<int>(extra));
}

int SandboxPcall(lua_State* lua) {
    luaL_checkany(lua, 1);
    lua_pushboolean(lua, 1);
    lua_insert(lua, 1);
    const int status = lua_pcallk(lua, lua_gettop(lua) - 2, LUA_MULTRET, 0, 0, ContinueProtected);
    return FinishProtected(lua, status, 0);
}

int SandboxXpcall(lua_State* lua) {
    const int count = lua_gettop(lua);
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    lua_pushboolean(lua, 1);
    lua_pushvalue(lua, 1);
    lua_rotate(lua, 3, 2);
    const int status = lua_pcallk(lua, count - 2, LUA_MULTRET, 2, 2, ContinueProtected);
    return FinishProtected(lua, status, 2);
}

// Text-only load from a string, bounded like an entry point, always in the
// resource's own global environment.
int SandboxLoad(lua_State* lua) {
    size_t size = 0;
    const char* chunk = luaL_checklstring(lua, 1, &size);
    const char* chunkName = luaL_optstring(lua, 2, "=(load)");
    const char* mode = luaL_optstring(lua, 3, "t");
    if (std::strcmp(mode, "t") != 0) {
        return luaL_error(lua, "load: only text chunks are allowed");
    }
    if (!lua_isnoneornil(lua, 4)) {
        return luaL_error(lua, "load: custom environments are not allowed");
    }
    if (size > kMaxResourceEntryBytes) {
        return luaL_error(lua, "load: chunk too large");
    }
    const int status = luaL_loadbufferx(lua, chunk, size, chunkName, "t");
    if (status == LUA_OK) {
        return 1;
    }
    if (status == LUA_ERRMEM) {
        return lua_error(lua);
    }
    lua_pushnil(lua);
    lua_insert(lua, -2);
    return 2;
}

int OpenSandbox(lua_State* lua) {
    State* state = StateOf(lua);
    luaL_requiref(lua, LUA_GNAME, luaopen_base, 1);
    luaL_requiref(lua, LUA_TABLIBNAME, luaopen_table, 1);
    luaL_requiref(lua, LUA_STRLIBNAME, luaopen_string, 1);
    luaL_requiref(lua, LUA_MATHLIBNAME, luaopen_math, 1);
    luaL_requiref(lua, LUA_UTF8LIBNAME, luaopen_utf8, 1);
    lua_settop(lua, 0);

    for (const char* name : {"dofile", "loadfile", "collectgarbage", "warn"}) {
        lua_pushnil(lua);
        lua_setglobal(lua, name);
    }
    lua_pushcfunction(lua, SandboxLoad);
    lua_setglobal(lua, "load");
    lua_pushcfunction(lua, SandboxPrint);
    lua_setglobal(lua, "print");
    lua_pushcfunction(lua, SandboxPcall);
    lua_setglobal(lua, "pcall");
    lua_pushcfunction(lua, SandboxXpcall);
    lua_setglobal(lua, "xpcall");
    lua_getglobal(lua, LUA_STRLIBNAME);
    lua_pushnil(lua);
    lua_setfield(lua, -2, "dump");
    lua_pop(lua, 1);

    lua_newtable(lua);
    const std::vector<ResourceFunctionSpec>& registry = ResourceFunctionRegistry();
    for (size_t i = 0; i < registry.size(); ++i) {
        const ResourceFunctionSpec& spec = registry[i];
        if (spec.side != state->side || !IsResourceApiFunction(spec)) {
            continue;
        }
        const lua_CFunction implementation = FindImplementation(spec.name);
        if (implementation == nullptr) {
            return luaL_error(lua, "unimplemented api: %s", spec.name);
        }
        lua_pushinteger(lua, static_cast<lua_Integer>(i));
        lua_pushcfunction(lua, implementation);
        lua_pushcclosure(lua, ApiTrampoline, 2);
        lua_setfield(lua, -2, spec.name + kResourceApiFunctionPrefix.size());
    }
    lua_setglobal(lua, "prisonmp");
    return 0;
}

void PushValue(lua_State* lua, const ScriptValue& value) {
    luaL_checkstack(lua, 3, "event value nested too deeply");
    switch (value.type) {
    case ScriptValueType::Bool:
        lua_pushboolean(lua, value.boolValue ? 1 : 0);
        return;
    case ScriptValueType::Integer:
        lua_pushinteger(lua, static_cast<lua_Integer>(value.integerValue));
        return;
    case ScriptValueType::String:
        lua_pushlstring(lua, value.stringValue.data(), value.stringValue.size());
        return;
    case ScriptValueType::Number:
        lua_pushnumber(lua, static_cast<lua_Number>(value.numberValue));
        return;
    case ScriptValueType::Table: {
        lua_createtable(lua, 0, static_cast<int>(value.tableKeys.size()));
        const size_t count = (std::min)(value.tableKeys.size(), value.tableValues.size());
        for (size_t i = 0; i < count; ++i) {
            PushValue(lua, value.tableKeys[i]);
            PushValue(lua, value.tableValues[i]);
            lua_rawset(lua, -3);
        }
        return;
    }
    case ScriptValueType::Nil:
    default:
        lua_pushnil(lua);
        return;
    }
}

// Plain Lua on top of the API: GlobalState.key, Player(actor).state.key and
// Entity(object).state.key. Writes go through the setters where this side has them.
constexpr char kLuaPrelude[] = R"lua(
local api = prisonmp
local function bag(get, set)
    return setmetatable({}, {
        __index = function(_, key) return get(key) end,
        __newindex = function(_, key, value)
            if not set then error('state bags are read-only on this side', 2) end
            set(key, value)
        end,
    })
end
GlobalState = bag(api.getGlobalState, api.setGlobalState)
function Player(actor)
    local set = nil
    if api.setPlayerState then
        set = function(key, value) api.setPlayerState(actor, key, value) end
    end
    return { state = bag(function(key) return api.getPlayerState(actor, key) end, set) }
end
function Entity(object)
    local set = nil
    if api.setObjectState then
        set = function(key, value) api.setObjectState(object, key, value) end
    end
    return { state = bag(function(key) return api.getObjectState(object, key) end, set) }
end
-- exports.<resource>:<name>(...) or exports.<resource>.<name>(...).
exports = setmetatable({}, {
    __index = function(_, resource)
        local proxy = {}
        return setmetatable(proxy, {
            __index = function(_, name)
                return function(first, ...)
                    if first == proxy then
                        return api.callExport(resource, name, ...)
                    end
                    return api.callExport(resource, name, first, ...)
                end
            end,
        })
    end,
})
)lua";

int DispatchEvent(lua_State* lua) {
    State* state = StateOf(lua);
    const std::vector<int>& refs = *state->dispatchRefs;
    const std::vector<ScriptValue>& args = *state->dispatchArgs;
    for (size_t i = 0; i < refs.size(); ++i) {
        lua_rawgeti(lua, LUA_REGISTRYINDEX, refs[i]);
        luaL_checkstack(lua, static_cast<int>(args.size()), "too many event arguments");
        for (size_t a = 0; a < args.size(); ++a) {
            PushValue(lua, args[a]);
        }
        lua_call(lua, static_cast<int>(args.size()), 1);
        if (state->dispatchVetoed != nullptr && lua_isboolean(lua, -1) && !lua_toboolean(lua, -1)) {
            *state->dispatchVetoed = true;
        }
        lua_pop(lua, 1);
    }
    return 0;
}

std::string ErrorText(const State& state, int status) {
    if (state.instructionsExhausted) {
        return Bounded(state, "instruction limit exceeded");
    }
    if (status == LUA_ERRMEM) {
        return Bounded(state, "memory limit exceeded");
    }
    if (lua_type(state.lua, -1) != LUA_TSTRING) {
        return Bounded(state, "script raised a non-string error value");
    }
    size_t size = 0;
    const char* text = lua_tolstring(state.lua, -1, &size);
    return Bounded(state, std::string_view(text, size));
}

void Close(State& state) {
    if (state.lua != nullptr) {
        state.closing = true;
        lua_sethook(state.lua, InstructionHook, LUA_MASKCOUNT, kLuaInstructionLimit);
        lua_close(state.lua);
        state.lua = nullptr;
    }
    state.handlers.clear();
    state.commands.clear();
    state.restrictedCommands.clear();
    state.commandDescriptions.clear();
    state.nuiCallbacks.clear();
    state.exports.clear();
    state.timers.clear();
    state.awaitCallbacks.clear();
    state.awaitDecoders.clear();
    state.currentThread = nullptr;
    state.running = false;
    state.closing = false;
    state.instructionsExhausted = false;
    state.memoryUsed = 0;
}

bool Fail(State& state, int status, std::string& error) {
    error = ErrorText(state, status);
    Close(state);
    return false;
}

int PushDispatchArgs(lua_State* lua) {
    const std::vector<ScriptValue>& args = *StateOf(lua)->dispatchArgs;
    luaL_checkstack(lua, static_cast<int>(args.size()) + 1, "too many arguments");
    for (const ScriptValue& value : args) {
        PushValue(lua, value);
    }
    return static_cast<int>(args.size());
}

ptrdiff_t FindTimer(const State& state, int64_t id) noexcept {
    for (size_t i = 0; i < state.timers.size(); ++i) {
        if (state.timers[i].id == id) {
            return static_cast<ptrdiff_t>(i);
        }
    }
    return -1;
}

void DropTimer(State& state, int64_t id) noexcept {
    const ptrdiff_t index = FindTimer(state, id);
    if (index >= 0) {
        const int ref = state.timers[static_cast<size_t>(index)].ref;
        state.timers.erase(state.timers.begin() + index);
        luaL_unref(state.lua, LUA_REGISTRYINDEX, ref);
    }
}

// Resumes a thread timer with args (or none) as one invocation. The thread
// stays on the main stack while it runs so a clearTimer from inside it
// cannot free it.
bool ResumeThread(State& state, int64_t id, const std::vector<ScriptValue>* args, std::string& error) {
    const ptrdiff_t index = FindTimer(state, id);
    if (index < 0) {
        return true;
    }
    lua_State* main = state.lua;
    lua_settop(main, 0);
    BeginInvocation(state);
    lua_rawgeti(main, LUA_REGISTRYINDEX, state.timers[static_cast<size_t>(index)].ref);
    lua_State* thread = lua_tothread(main, -1);
    int count = 0;
    if (args != nullptr && !args->empty()) {
        state.dispatchArgs = args;
        lua_pushcfunction(main, PushDispatchArgs);
        const int pushed = lua_pcall(main, 0, LUA_MULTRET, 0);
        state.dispatchArgs = nullptr;
        if (pushed != LUA_OK) {
            return Fail(state, pushed, error);
        }
        count = lua_gettop(main) - 1;
        if (!lua_checkstack(thread, count + LUA_MINSTACK)) {
            error = Bounded(state, "thread stack overflow");
            Close(state);
            return false;
        }
        lua_xmove(main, thread, count);
    }
    state.currentThread = thread;
    state.yieldWaitMs = 0;
    state.yieldAwaitToken = 0;
    lua_sethook(thread, InstructionHook, LUA_MASKCOUNT, kLuaInstructionLimit);
    int results = 0;
    const int status = lua_resume(thread, main, count, &results);
    state.currentThread = nullptr;
    if ((status != LUA_OK && status != LUA_YIELD) || state.instructionsExhausted) {
        if (status != LUA_OK && status != LUA_YIELD) {
            lua_xmove(thread, main, 1);
        }
        return Fail(state, status == LUA_YIELD ? LUA_ERRRUN : status, error);
    }
    lua_pop(thread, results);
    if (status == LUA_OK) {
        DropTimer(state, id);
    } else if (const ptrdiff_t again = FindTimer(state, id); again >= 0) {
        State::Timer& timer = state.timers[static_cast<size_t>(again)];
        timer.awaitToken = state.yieldAwaitToken;
        timer.dueMs = ClockMs(state) + state.yieldWaitMs;
    }
    lua_settop(main, 0);
    return true;
}

bool RunTimer(State& state, int64_t id, std::string& error) {
    const ptrdiff_t index = FindTimer(state, id);
    if (index < 0) {
        return true;
    }
    State::Timer& timer = state.timers[static_cast<size_t>(index)];
    if (timer.thread) {
        return ResumeThread(state, id, nullptr, error);
    }
    lua_settop(state.lua, 0);
    BeginInvocation(state);
    lua_rawgeti(state.lua, LUA_REGISTRYINDEX, timer.ref);
    if (timer.intervalMs != 0) {
        timer.dueMs = ClockMs(state) + timer.intervalMs;
    } else {
        DropTimer(state, id);
    }
    const int status = lua_pcall(state.lua, 0, 0, 0);
    if (status != LUA_OK || state.instructionsExhausted) {
        return Fail(state, status, error);
    }
    lua_settop(state.lua, 0);
    return true;
}

ScriptValue ScriptBool(bool value) {
    ScriptValue out;
    out.type = ScriptValueType::Bool;
    out.boolValue = value;
    return out;
}

// "NAME PROGRESS DONE QUEUED REQUIRES" to a table; REQUIRES is - for none.
bool DecodeResearchItem(const std::string& text, ScriptValue& out) {
    std::istringstream in(text);
    std::string name;
    std::string required;
    double progress = 0;
    int done = 0;
    int queued = 0;
    if (!(in >> name >> progress >> done >> queued >> required)) {
        return false;
    }
    out.type = ScriptValueType::Table;
    const auto set = [&out](const char* key, ScriptValue value) {
        out.tableKeys.push_back(ScriptString(key));
        out.tableValues.push_back(std::move(value));
    };
    ScriptValue progressValue;
    progressValue.type = ScriptValueType::Number;
    progressValue.numberValue = progress;
    set("name", ScriptString(name));
    set("progress", progressValue);
    set("done", ScriptBool(done != 0));
    set("queued", ScriptBool(queued != 0));
    if (required != "-") {
        set("requires", ScriptString(required));
    }
    return true;
}

// "ID PERSON TYPE" to a table.
bool DecodeObject(const std::string& text, ScriptValue& out) {
    std::istringstream in(text);
    int64_t id = 0;
    int person = 0;
    std::string type;
    if (!(in >> id >> person >> type) || id <= 0) {
        return false;
    }
    out.type = ScriptValueType::Table;
    out.tableKeys = {ScriptString("id"), ScriptString("type"), ScriptString("person")};
    out.tableValues = {ScriptInteger(id), ScriptString(type), ScriptBool(person != 0)};
    return true;
}

bool DecodeNativeItem(int decode, const std::string& text, ScriptValue& out) {
    if (decode == kDecodeObjects) {
        return DecodeObject(text, out);
    }
    if (decode == kDecodeResearch) {
        return DecodeResearchItem(text, out);
    }
    if (decode == kDecodeNames) {
        out = ScriptString(text);
        return !text.empty();
    }
    const long long id = std::strtoll(text.c_str(), nullptr, 10);
    out = ScriptInteger(id);
    return id > 0;
}

// A comma separated first result to a list.
std::vector<ScriptValue> DecodeNativeList(int decode, const std::vector<ScriptValue>& args) {
    std::vector<ScriptValue> out = args;
    if (out.size() < 2 || !out[0].boolValue || out[1].type != ScriptValueType::String) {
        return out;
    }
    ScriptValue list;
    list.type = ScriptValueType::Table;
    const std::string text = out[1].stringValue;
    size_t start = 0;
    while (start < text.size() && list.tableValues.size() < kMaxNativeFoundObjects) {
        const size_t end = text.find(',', start);
        ScriptValue item;
        if (DecodeNativeItem(decode, text.substr(start, end == std::string::npos ? std::string::npos : end - start),
                             item)) {
            list.tableKeys.push_back(ScriptInteger(static_cast<int64_t>(list.tableValues.size()) + 1));
            list.tableValues.push_back(std::move(item));
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    out[1] = std::move(list);
    return out;
}

// An await answer: calls the waiting callback or resumes the parked thread.
bool Answer(State& state, int64_t token, const std::vector<ScriptValue>& raw, std::string& error) {
    std::vector<ScriptValue> args = raw;
    for (size_t i = 0; i < state.awaitDecoders.size(); ++i) {
        if (state.awaitDecoders[i].first == token) {
            args = DecodeNativeList(state.awaitDecoders[i].second, raw);
            state.awaitDecoders.erase(state.awaitDecoders.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    for (size_t i = 0; i < state.awaitCallbacks.size(); ++i) {
        if (state.awaitCallbacks[i].first != token) {
            continue;
        }
        const std::vector<int> refs = {state.awaitCallbacks[i].second};
        state.awaitCallbacks.erase(state.awaitCallbacks.begin() + static_cast<std::ptrdiff_t>(i));
        state.dispatchRefs = &refs;
        state.dispatchArgs = &args;
        BeginInvocation(state);
        lua_settop(state.lua, 0);
        lua_pushcfunction(state.lua, DispatchEvent);
        const int status = lua_pcall(state.lua, 0, 0, 0);
        state.dispatchRefs = nullptr;
        state.dispatchArgs = nullptr;
        if (status != LUA_OK || state.instructionsExhausted) {
            return Fail(state, status, error);
        }
        luaL_unref(state.lua, LUA_REGISTRYINDEX, refs[0]);
        lua_settop(state.lua, 0);
        return true;
    }
    for (State::Timer& timer : state.timers) {
        if (timer.awaitToken == token) {
            timer.awaitToken = 0;
            return ResumeThread(state, timer.id, &args, error);
        }
    }
    return true;
}

struct BusyScope {
    explicit BusyScope(State& state) : state(state) { ++state.depth; }
    ~BusyScope() { --state.depth; }
    BusyScope(const BusyScope&) = delete;
    BusyScope& operator=(const BusyScope&) = delete;
    State& state;
};

bool ValidArguments(const std::vector<ScriptValue>& args) {
    std::vector<uint8_t> encoded;
    return EncodeScriptArgs(args, encoded);
}

} // namespace

LuaRuntime::LuaRuntime(ResourceSide side, ResourcePackage package, LuaCallbacks callbacks)
    : state_(std::make_unique<detail::LuaRuntimeState>()) {
    state_->side = side;
    state_->package = std::move(package);
    state_->callbacks = std::move(callbacks);
}

LuaRuntime::~LuaRuntime() {
    Stop();
}

LuaRuntime::LuaRuntime(LuaRuntime&& other) noexcept = default;

LuaRuntime& LuaRuntime::operator=(LuaRuntime&& other) noexcept {
    if (this != &other) {
        Stop();
        state_ = std::move(other.state_);
    }
    return *this;
}

bool LuaRuntime::Start(std::string& error) {
    if (!state_) {
        error = "resource runtime is empty";
        return false;
    }
    State& state = *state_;
    if (state.running) {
        error = Bounded(state, "already running");
        return false;
    }
    Close(state);
    BusyScope busy(state);
    const bool server = state.side == ResourceSide::Server;
    const std::vector<uint8_t>& source = server ? state.package.serverSource : state.package.clientSource;
    if (source.empty()) {
        error = Bounded(state, server ? "no server entry point" : "no client entry point");
        return false;
    }
    if (source.size() > kMaxResourceEntryBytes) {
        error = Bounded(state, "entry point too large");
        return false;
    }
    const std::string chunkName = "=" + state.package.name + (server ? "/server.lua" : "/client.lua");

    state.lua = lua_newstate(Allocate, &state);
    if (state.lua == nullptr) {
        error = Bounded(state, "cannot create Lua state");
        return false;
    }
    *static_cast<State**>(lua_getextraspace(state.lua)) = &state;

    BeginInvocation(state);
    lua_pushcfunction(state.lua, OpenSandbox);
    int status = lua_pcall(state.lua, 0, 0, 0);
    if (status != LUA_OK) {
        return Fail(state, status, error);
    }
    BeginInvocation(state);
    status = luaL_loadbufferx(state.lua, kLuaPrelude, sizeof(kLuaPrelude) - 1, "=prelude", "t");
    if (status == LUA_OK) {
        status = lua_pcall(state.lua, 0, 0, 0);
    }
    if (status != LUA_OK) {
        return Fail(state, status, error);
    }
    BeginInvocation(state);
    status = luaL_loadbufferx(state.lua, reinterpret_cast<const char*>(source.data()), source.size(),
                              chunkName.c_str(), "t");
    if (status == LUA_OK) {
        status = lua_pcall(state.lua, 0, 0, 0);
    }
    if (status != LUA_OK || state.instructionsExhausted) {
        return Fail(state, status, error);
    }
    state.running = true;
    return Call("resource_start", {}, error);
}

bool LuaRuntime::Call(const std::string& event, const std::vector<ScriptValue>& args, std::string& error,
                      bool* vetoed) {
    if (!state_ || !state_->running) {
        error = state_ ? Bounded(*state_, "resource not running") : "resource runtime is empty";
        return false;
    }
    State& state = *state_;
    BusyScope busy(state);
    if (!ValidArguments(args)) {
        error = Bounded(state, "invalid event argument for " + event);
        Close(state);
        return false;
    }
    const std::string awaitPrefix = state.package.name + ":__await";
    if (event.size() > awaitPrefix.size() && event.compare(0, awaitPrefix.size(), awaitPrefix) == 0) {
        return Answer(state, std::strtoll(event.c_str() + awaitPrefix.size(), nullptr, 10), args, error);
    }
    std::vector<int> refs;
    for (const auto& handler : state.handlers) {
        if (handler.first == event) {
            refs.push_back(handler.second);
        }
    }
    if (refs.empty()) {
        return true;
    }
    state.dispatchRefs = &refs;
    state.dispatchArgs = &args;
    state.dispatchVetoed = vetoed;
    BeginInvocation(state);
    lua_pushcfunction(state.lua, DispatchEvent);
    const int status = lua_pcall(state.lua, 0, 0, 0);
    state.dispatchRefs = nullptr;
    state.dispatchArgs = nullptr;
    state.dispatchVetoed = nullptr;
    if (status != LUA_OK || state.instructionsExhausted) {
        return Fail(state, status, error);
    }
    lua_settop(state.lua, 0);
    return true;
}

std::vector<CommandInfo> LuaRuntime::Commands() const {
    std::vector<CommandInfo> out;
    if (!state_ || !state_->running) {
        return out;
    }
    for (const auto& command : state_->commands) {
        CommandInfo info;
        info.name = command.first;
        info.restricted = std::find(state_->restrictedCommands.begin(), state_->restrictedCommands.end(),
                                    command.first) != state_->restrictedCommands.end();
        for (const auto& entry : state_->commandDescriptions) {
            if (entry.first == command.first) {
                info.description = entry.second;
            }
        }
        out.push_back(std::move(info));
    }
    return out;
}

bool LuaRuntime::RunCommand(const std::string& line, int32_t source, bool& handled, std::string& error) {
    handled = false;
    if (!state_ || !state_->running) {
        return true;
    }
    State& state = *state_;
    const size_t space = line.find(' ');
    const std::string name = line.substr(0, space);
    const std::string raw = space == std::string::npos ? std::string() : line.substr(space + 1);
    int ref = LUA_NOREF;
    for (const auto& command : state.commands) {
        if (command.first == name) {
            ref = command.second;
        }
    }
    if (ref == LUA_NOREF) {
        return true;
    }
    handled = true;
    if (source != 0 &&
        std::find(state.restrictedCommands.begin(), state.restrictedCommands.end(), name) !=
            state.restrictedCommands.end()) {
        ScriptValue request;
        request.type = ScriptValueType::Table;
        request.tableKeys = {ScriptString("actor"), ScriptString("object")};
        request.tableValues = {ScriptInteger(source), ScriptString("command." + name)};
        ScriptValue allowed;
        if (!state.callbacks.query || !state.callbacks.query("isAllowed", request, allowed) ||
            allowed.type != ScriptValueType::Bool || !allowed.boolValue) {
            if (state.callbacks.log) {
                state.callbacks.log("command " + name + " denied for actor " + std::to_string(source) +
                                    " (needs command." + name + ")");
            }
            return true;
        }
    }
    BusyScope busy(state);
    ScriptValue words;
    words.type = ScriptValueType::Table;
    size_t start = 0;
    while (start < raw.size() && words.tableValues.size() < kMaxLuaCommandArgs) {
        const size_t end = raw.find(' ', start);
        const std::string word = raw.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!word.empty()) {
            words.tableKeys.push_back(ScriptInteger(static_cast<int64_t>(words.tableValues.size()) + 1));
            words.tableValues.push_back(ScriptString(word));
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    std::vector<ScriptValue> args;
    if (state.side == ResourceSide::Server) {
        args.push_back(ScriptInteger(source));
    }
    args.push_back(std::move(words));
    args.push_back(ScriptString(raw));
    const std::vector<int> refs = {ref};
    state.dispatchRefs = &refs;
    state.dispatchArgs = &args;
    BeginInvocation(state);
    lua_settop(state.lua, 0);
    lua_pushcfunction(state.lua, DispatchEvent);
    const int status = lua_pcall(state.lua, 0, 0, 0);
    state.dispatchRefs = nullptr;
    state.dispatchArgs = nullptr;
    if (status != LUA_OK || state.instructionsExhausted) {
        return Fail(state, status, error);
    }
    lua_settop(state.lua, 0);
    return true;
}

bool LuaRuntime::RunNuiCallback(const std::string& name, const ScriptValue& data, int64_t id, bool& handled,
                                std::string& error) {
    handled = false;
    if (!state_ || !state_->running) {
        return true;
    }
    State& state = *state_;
    int ref = LUA_NOREF;
    for (const auto& callback : state.nuiCallbacks) {
        if (callback.first == name) {
            ref = callback.second;
        }
    }
    if (ref == LUA_NOREF) {
        return true;
    }
    handled = true;
    BusyScope busy(state);
    const std::vector<int> refs = {ref};
    const std::vector<ScriptValue> args = {data, ScriptInteger(id)};
    state.dispatchRefs = &refs;
    state.dispatchArgs = &args;
    BeginInvocation(state);
    lua_settop(state.lua, 0);
    lua_pushcfunction(state.lua, DispatchNui);
    const int status = lua_pcall(state.lua, 0, 0, 0);
    state.dispatchRefs = nullptr;
    state.dispatchArgs = nullptr;
    if (status != LUA_OK || state.instructionsExhausted) {
        return Fail(state, status, error);
    }
    lua_settop(state.lua, 0);
    return true;
}

bool LuaRuntime::Tick(std::string& error) {
    if (!state_ || !state_->running) {
        return true;
    }
    State& state = *state_;
    BusyScope busy(state);
    const uint64_t now = ClockMs(state);
    std::vector<std::pair<uint64_t, int64_t>> due;
    for (const State::Timer& timer : state.timers) {
        if (timer.awaitToken == 0 && timer.dueMs <= now) {
            due.emplace_back(timer.dueMs, timer.id);
        }
    }
    std::sort(due.begin(), due.end());
    for (const auto& entry : due) {
        if (!state.running) {
            break;
        }
        if (!RunTimer(state, entry.second, error)) {
            return false;
        }
    }
    return true;
}

bool LuaRuntime::CallExport(const std::string& name, const std::vector<ScriptValue>& args,
                            std::vector<ScriptValue>& results, std::string& error, bool& closed) {
    closed = false;
    results.clear();
    if (!state_ || !state_->running) {
        error = state_ ? Bounded(*state_, "resource not running") : "resource runtime is empty";
        return false;
    }
    State& state = *state_;
    if (state.depth > 0) {
        error = Bounded(state, "export call cycle: this resource is already running a call");
        return false;
    }
    int ref = LUA_NOREF;
    for (const auto& entry : state.exports) {
        if (entry.first == name) {
            ref = entry.second;
        }
    }
    if (ref == LUA_NOREF) {
        error = Bounded(state, "no export named " + name);
        return false;
    }
    if (!ValidArguments(args)) {
        error = Bounded(state, "invalid export argument for " + name);
        return false;
    }
    BusyScope busy(state);
    const std::vector<int> refs = {ref};
    state.dispatchRefs = &refs;
    state.dispatchArgs = &args;
    BeginInvocation(state);
    lua_settop(state.lua, 0);
    lua_pushcfunction(state.lua, DispatchExport);
    const int status = lua_pcall(state.lua, 0, LUA_MULTRET, 0);
    state.dispatchRefs = nullptr;
    state.dispatchArgs = nullptr;
    if (status == LUA_ERRMEM || state.instructionsExhausted) {
        closed = true;
        return Fail(state, status, error);
    }
    if (status != LUA_OK) {
        error = ErrorText(state, status);
        lua_settop(state.lua, 0);
        return false;
    }
    const int count = lua_gettop(state.lua);
    if (static_cast<size_t>(count) > kMaxScriptArgs) {
        error = Bounded(state, "export " + name + " returned too many values");
        lua_settop(state.lua, 0);
        return false;
    }
    size_t nodes = 0;
    for (int i = 1; i <= count; ++i) {
        results.emplace_back();
        if (const char* problem = ReadLuaValue(state.lua, i, 0, nodes, results.back())) {
            error = Bounded(state, "export " + name + " result: " + problem);
            results.clear();
            lua_settop(state.lua, 0);
            return false;
        }
    }
    lua_settop(state.lua, 0);
    if (!ValidArguments(results)) {
        error = Bounded(state, "export " + name + " results too large");
        results.clear();
        return false;
    }
    return true;
}

bool LuaRuntime::Busy() const {
    return state_ && state_->depth > 0;
}

void LuaRuntime::Stop() {
    if (state_) {
        Close(*state_);
    }
}

bool LuaRuntime::Running() const {
    return state_ && state_->running;
}

std::string LuaRuntimeRelease() {
    return LUA_RELEASE;
}

int LuaRuntimeVersionNumber() {
    return static_cast<int>(lua_version(nullptr));
}

} // namespace prisonmp
