#pragma once

#include "prisonmp/protocol.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace prisonmp {

// A server resource's prisonmp.simulatorEval on the wire: script events on
// Control under the reserved resource name "prisonmp" (no resource may take
// it). The server sends kSimulatorEvalName to
// the ready simulator with (id, source part, ...), the source split into
// parts of at most kMaxScriptPayloadStringBytes. The simulator runs it in
// the game's own Lua and answers kSimulatorResultName with (id, ok, values
// or error). The server takes an answer only from the game it asked, for an
// id it is waiting on.
constexpr const char* kSimulatorEvalName = "prisonmp:simEval";
constexpr const char* kSimulatorResultName = "prisonmp:simResult";
constexpr size_t kMaxSimulatorEvalSourceBytes = 8192;
// What an answer's ok and values may add up to on the wire; longer strings
// are cut and later values dropped to stay under the script payload limit.
constexpr size_t kMaxSimulatorResultBytes = 10 * 1024;
// Server: requests in flight or waiting, and how long one may wait for its
// answer. A request made while a snapshot or checkpoint transfer runs waits
// for the transfer to end, at most kSimulatorEvalTransferWaitMs.
constexpr size_t kMaxPendingSimulatorEvals = 64;
constexpr uint64_t kSimulatorEvalTimeoutMs = 10000;
constexpr uint64_t kSimulatorEvalTransferWaitMs = 60000;

// Game events the simulator reports on its own (prisonmp:simGameEvent with
// the event name, then its values): only names IsSimulatorGameEvent knows,
// with the values its spec gives. The server takes them only from the ready
// simulator and hands them to the resources as server events.
constexpr const char* kSimulatorGameEventName = "prisonmp:simGameEvent";

// Object state (per-object state bags): the
// server sends prisonmp:objectState (object, key, value) to every ready game,
// a nil value removing the key. Objects are named by unique id.
constexpr const char* kObjectStateName = "prisonmp:objectState";
constexpr size_t kMaxStateObjects = 4096;
constexpr size_t kMaxStateKeysPerObject = 32;
constexpr int64_t kMaxStateObjectId = 0x7FFFFFFF;
ScriptEvent MakeObjectStateEvent(int64_t object, const std::string& key, const ScriptValue& value);
bool ParseObjectStateEvent(const ScriptEvent& event, int64_t& object, std::string& key, ScriptValue& value);
constexpr size_t kMaxSimulatorGameEventsPerSecond = 20;
// day_changed(day) and hour_changed(day, hour) from the world's clock;
// misconduct(prisoner, type, quantity, x, y) for a new misconduct report
// entry (prisoner by unique id, type as the save names it, the prisoner's
// position then, -1, -1 when not found),
// lockdown_changed, weapons_free_changed and bangup_changed(active),
// riot_changed(active, prisoners), prisoner_died, staff_died,
// prisoner_released and prisoner_escaped(id, x, y) from the world's event
// log (a released or escaped prisoner at its last place seen), and
// deaths_changed(total) from the world's death count.
bool IsSimulatorGameEvent(const std::string& name);
ScriptEvent MakeSimulatorGameEvent(const std::string& name, const std::vector<ScriptValue>& values);
bool ParseSimulatorGameEvent(const ScriptEvent& event, std::string& name, std::vector<ScriptValue>& values);

bool MakeSimulatorEval(uint32_t id, const std::string& source, ScriptEvent& out);
bool ParseSimulatorEval(const ScriptEvent& event, uint32_t& id, std::string& source);
// okAndValues: a Bool, then the values (or the error string). Values past
// kMaxScriptArgs - 1 or kMaxSimulatorResultBytes are cut; tables go as-is
// when they fit.
ScriptEvent MakeSimulatorResult(uint32_t id, const std::vector<ScriptValue>& okAndValues);
bool ParseSimulatorResult(const ScriptEvent& event, uint32_t& id, std::vector<ScriptValue>& okAndValues);

} // namespace prisonmp
