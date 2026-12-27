#pragma once

#include "prisonmp/resource_api.h"
#include "prisonmp/resource_manifest.h"
#include "prisonmp/script_value.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace prisonmp {

constexpr size_t kLuaMemoryLimitBytes = 4 * 1024 * 1024;
constexpr int kLuaInstructionLimit = 100000;
constexpr size_t kMaxLuaLogBytes = 256;
constexpr size_t kMaxLuaLogsPerInvocation = 32;
// Shared by emit and setGameSpeed: each sends a message to every client.
constexpr size_t kMaxLuaEmitsPerInvocation = 16;
constexpr size_t kMaxLuaHandlers = 64;
constexpr size_t kMaxLuaErrorBytes = 256;

// Script events, local events and state writes, together per invocation.
constexpr size_t kMaxLuaSendsPerInvocation = 64;
// Client: a chunk for the game's own Lua (prisonmp.gameEval).
constexpr size_t kMaxGameEvalSourceBytes = 16 * 1024;
// Client: prisonmp.notify without seconds.
constexpr int kDefaultNoticeSeconds = 5;
// Scheduler: setTimeout, setInterval and thread entries together; each run
// of one is its own invocation with the instruction limit.
constexpr size_t kMaxLuaTimers = 128;
constexpr uint64_t kMinLuaIntervalMs = 10;
constexpr uint64_t kMaxLuaTimerMs = 24ull * 60 * 60 * 1000;
// Eval answers waited on by a callback or a parked thread.
constexpr size_t kMaxLuaAwaits = 64;
// Chat and console commands (prisonmp.registerCommand).
constexpr size_t kMaxLuaCommands = 32;
constexpr size_t kMaxLuaCommandNameBytes = 32;
constexpr size_t kMaxLuaCommandArgs = 32;
constexpr size_t kMaxLuaCommandDescriptionBytes = 120;
// A command as /help lists it.
struct CommandInfo {
    std::string name;
    std::string description;
    // Only for players allowed command.<name>.
    bool restricted = false;
};
// Server world natives (prisonmp.spawnObject and friends).
constexpr size_t kMaxNativeWordBytes = 64;
constexpr double kMaxNativeCoordinate = 1024;
constexpr double kMaxNativeRadius = 256;
constexpr double kMaxNativeNearRadius = 16;
constexpr size_t kMaxNativeFoundObjects = 256;
constexpr double kMaxNativeMoney = 100000000;
// Client key bindings (prisonmp.bindKey): a command line per key.
constexpr size_t kMaxBoundCommandBytes = 64;
constexpr size_t kMaxKeyBindingsPerResource = 16;
// Client NUI callbacks (prisonmp.registerNuiCallback).
constexpr size_t kMaxLuaNuiCallbacks = 32;
constexpr size_t kMaxNuiCallbackNameBytes = 64;
// Exports (prisonmp.export, exports.<resource>:<name>()).
constexpr size_t kMaxLuaExports = 64;
constexpr size_t kMaxExportNameBytes = 64;
// Exports calling exports, deepest chain.
constexpr int kMaxExportDepth = 8;
// Server key/value storage per resource (prisonmp.setKvp and friends).
constexpr size_t kMaxKvpKeyBytes = 128;
constexpr size_t kMaxKvpKeysPerResource = 1024;
constexpr size_t kMaxKvpBytesPerResource = 1024 * 1024;

struct LuaCallbacks {
    std::function<void(const std::string&)> log;
    std::function<void(const std::string&, const ScriptValue&)> emit;
    std::function<bool(int32_t)> setGameSpeed;
    // Server: a network event to one actor's game, or every ready game for
    // target -1. Returns false when nobody can receive it.
    std::function<bool(const std::string& name, int32_t target, const std::vector<ScriptValue>& args)> triggerClient;
    // Client: a network event to the server's resources.
    std::function<bool(const std::string& name, const std::vector<ScriptValue>& args)> triggerServer;
    // A local event for every resource on this side, delivered after the
    // current invocation returns.
    std::function<void(const std::string& name, const std::vector<ScriptValue>& args)> triggerLocal;
    // State bags: bag 0 is global, 1..8 a player's. A Nil value removes the
    // key. setState returns false when the bag cannot take it.
    std::function<bool(uint16_t bag, const std::string& key, const ScriptValue& value)> setState;
    std::function<bool(uint16_t bag, const std::string& key, ScriptValue& out)> getState;
    // Object state: one bag per object unique id, set by the server and read
    // on both sides. A Nil value removes the key.
    std::function<bool(int64_t object, const std::string& key, const ScriptValue& value)> setObjectState;
    std::function<bool(int64_t object, const std::string& key, ScriptValue& out)> getObjectState;
    // Read-only host facts: "players", "playerName", "localActor",
    // "worldInfo", "worldValue", "worldCount", and on a client "camera"
    // ({x, y, zoom}) and "cursor" ({x, y}, the world position under the
    // mouse). False leaves the result nil.
    std::function<bool(const std::string& kind, const ScriptValue& argument, ScriptValue& out)> query;
    std::function<bool()> requestCheckpoint;
    // Server: every player but the one whose game runs the prison loads the
    // prison again in place. False without such a game.
    std::function<bool()> reloadPlayers;
    // Client: runs source in the game's own Lua on the game thread; the
    // result comes back as the local event resultEvent(ok, ...). False when
    // it cannot be queued.
    std::function<bool(const std::string& source, const std::string& resultEvent)> gameEval;
    // Server: runs source in the simulator's game Lua (the game's whole API);
    // the result comes back as the local event resultEvent(ok, ...). False
    // when no simulator can take it.
    std::function<bool(const std::string& source, const std::string& resultEvent)> simulatorEval;
    // Client UI: a panel by id (spec table), its removal (false when there
    // is none) and a notification for seconds. A bad request returns false
    // with the reason in error, which the script gets as a Lua error.
    std::function<bool(const std::string& id, const ScriptValue& spec, std::string& error)> uiPanel;
    std::function<bool(const std::string& id)> uiRemove;
    std::function<bool(const std::string& text, int32_t seconds, std::string& error)> notify;
    // Client game controls: "setCamera" ({x, y}), "bindKey" ({key,
    // command}), and NUI: "sendNuiMessage" (the message table),
    // "setNuiFocus" ({focus, cursor}) and "nuiReply" ({id, data}, the answer
    // to a page's callback). False when this side or game cannot do it.
    std::function<bool(const std::string& kind, const ScriptValue& argument)> control;
    // Monotonic milliseconds for timers and prisonmp.now (steady clock when
    // empty).
    std::function<uint64_t()> clockMs;
    // Calls another resource's export on this side. False with error set
    // when it is not running, has no such export, is already on the call
    // stack, or its function raised an error.
    std::function<bool(const std::string& resource, const std::string& name, const std::vector<ScriptValue>& args,
                       std::vector<ScriptValue>& results, std::string& error)>
        callExport;
    // Server: this resource's key/value storage. A Nil value removes the
    // key; set fails with error when the storage would pass its limits.
    std::function<bool(const std::string& key, const ScriptValue& value, std::string& error)> kvpSet;
    std::function<bool(const std::string& key, ScriptValue& out)> kvpGet;
    std::function<bool(const std::string& prefix, std::vector<std::string>& keys)> kvpKeys;
};

namespace detail {
struct LuaRuntimeState;
}

// One sandboxed Lua VM for one side of one resource. Start runs the entry
// point and then resource_start; any script, memory, instruction, marshalling
// or callback failure closes the VM and returns a bounded error. Callbacks run
// synchronously on the calling thread and never touch sockets or game memory.
class LuaRuntime {
public:
    LuaRuntime(ResourceSide side, ResourcePackage package, LuaCallbacks callbacks);
    ~LuaRuntime();
    LuaRuntime(LuaRuntime&& other) noexcept;
    LuaRuntime& operator=(LuaRuntime&& other) noexcept;
    LuaRuntime(const LuaRuntime&) = delete;
    LuaRuntime& operator=(const LuaRuntime&) = delete;

    bool Start(std::string& error);
    // vetoed, when given, is set when any handler returns false.
    bool Call(const std::string& event, const std::vector<ScriptValue>& args, std::string& error,
              bool* vetoed = nullptr);
    // Runs every timer and thread that is due, each as its own invocation.
    // A failure closes the VM like a failed Call.
    bool Tick(std::string& error);
    // A command line without its '/': "name args...". handled is set when
    // this resource registered the name; the handler gets (source, args,
    // raw) on the server, where source 0 is the operator console, and
    // (args, raw) on a client. A failure closes the VM like a failed Call.
    bool RunCommand(const std::string& line, int32_t source, bool& handled, std::string& error);
    // What it registered, in that order.
    std::vector<CommandInfo> Commands() const;
    // Client: a page's fetch to a callback this resource registered with
    // registerNuiCallback; the handler gets (data, cb), and cb(result)
    // answers request id through control "nuiReply". handled is false when
    // no handler has the name. A failure closes the VM like a failed Call.
    bool RunNuiCallback(const std::string& name, const ScriptValue& data, int64_t id, bool& handled,
                        std::string& error);
    // Runs an export this resource registered with prisonmp.export as its
    // own invocation. A plain Lua error comes back in error with the VM still
    // running; a memory or instruction limit closes the VM and sets closed.
    // Refused while this VM is already running a call (a cycle).
    bool CallExport(const std::string& name, const std::vector<ScriptValue>& args, std::vector<ScriptValue>& results,
                    std::string& error, bool& closed);
    void Stop();
    bool Running() const;
    // True while this VM is inside a call (an event, timer, command or export).
    bool Busy() const;

private:
    std::unique_ptr<detail::LuaRuntimeState> state_;
};

std::string LuaRuntimeRelease();
int LuaRuntimeVersionNumber();

} // namespace prisonmp
