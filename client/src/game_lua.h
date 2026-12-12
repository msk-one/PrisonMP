#pragma once

// The game's own Lua (5.1, statically linked) as seen from the proxy
// (Windows only). The bridge builds one long-lived ScriptSystem of its own the
// way the game builds the one for scripted objects: ScriptSystemInit plus the
// game's World, Game (campaign and grants) and Object tables, whose functions
// read the current world when called. It adds a PrisonMP table, then cuts the
// globals down to the read functions and a safe standard library subset, so
// client scripts cannot change the world (changes go through the server).
// Client resource scripts run chunks in it while a map is loaded, under an
// instruction limit and a heap cap. On the simulator a second state runs
// server resources' chunks (prisonmp.simulatorEval) with the game's whole
// API, under the same limits. Every touch of the
// game's Lua happens on the game thread, in OnFrame and inside the PrisonMP
// functions the game calls. The network thread only queues requests and
// drains results.

#include "prisonmp/script_value.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace prisonmp::game_lua {

using LogFn = void (*)(const char* line);

constexpr size_t kMaxEvalSourceBytes = 16 * 1024;
constexpr size_t kMaxQueuedEvals = 32;
constexpr size_t kMaxEvalsPerFrame = 8;
constexpr size_t kMaxQueuedGameEvents = 256;
// Lua VM instructions one eval may run before it fails.
constexpr int32_t kEvalInstructionLimit = 1000000;
// The bridge state's heap; growth past this fails with a memory error.
constexpr size_t kMaxBridgeMemoryBytes = 64u * 1024 * 1024;

// After the signature pass: resolves the Lua functions and the game's table
// registrations from call sites in ScriptSystemInit and the scripted-object
// setup. False when any site differs (the bridge then stays off and evals
// fail). mapLoaded gates evals.
bool Install(uint8_t* module, uint8_t* scriptSystemInit, bool (*mapLoaded)(), LogFn log);
// This game's actor for PrisonMP.LocalActor(), 0 without a session.
void SetLocalActorSource(uint16_t (*localActor)());

// Game thread, each frame: runs queued evals against the bridge's Lua.
void OnFrame();

// Network thread. Queue returns false when the bridge is off, the source is
// too large or the queue is full.
bool QueueEval(const std::string& source, const std::string& resultEvent);
// A local event for the client resources: an eval's result (ok, values or
// error) or a PrisonMP.Trigger call from the game's Lua.
struct LocalEvent {
    std::string name;
    std::vector<ScriptValue> args;
};
std::vector<LocalEvent> DrainEvents();

// Network thread, on the simulator: a server resource's chunk (request id
// from the server) for the simulator state, which has the game's whole API.
// False when the bridge is off, the source is too large or the queue is full.
bool QueueSimulatorEval(uint32_t id, const std::string& source);
// The finished simulator chunks: ok, then the results or the error.
struct SimulatorResult {
    uint32_t id;
    std::vector<ScriptValue> args;
};
std::vector<SimulatorResult> DrainSimulatorResults();

} // namespace prisonmp::game_lua
