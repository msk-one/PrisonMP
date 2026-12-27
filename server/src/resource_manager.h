#pragma once

#include "prisonmp/lua_runtime.h"
#include "prisonmp/protocol.h"
#include "prisonmp/resource_manifest.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace prisonmp {

enum class ResourceRunState : uint8_t { Unknown, Stopped, Running, Failed };
const char* ResourceRunStateName(ResourceRunState state);

// Everything a server resource can cause outside its VM. The server supplies
// these; the manager never touches sockets, sessions or game state itself.
struct ResourceHostActions {
    std::function<void(const std::string& line)> log;
    std::function<void(const ResourceEvent& event)> sendToReadyClients;
    std::function<bool(const std::string& resource, int32_t speed)> requestGameSpeed;
    std::function<std::vector<uint16_t>()> readyActors;
    // A script event to one ready actor's game, or every ready game for -1.
    std::function<bool(int32_t target, const ScriptEvent& event)> sendScriptEvent;
    // A state bag change for every ready game.
    std::function<void(const StateBagChange& change)> sendStateChange;
    // Host facts for scripts (players, names, the world store).
    std::function<bool(const std::string& kind, const ScriptValue& argument, ScriptValue& out)> query;
    std::function<bool(const std::string& resource)> requestCheckpoint;
    std::function<bool(const std::string& resource)> reloadPlayers;
    // Runs a resource's chunk on the simulator; the answer comes back through
    // ResourceManager::OnSimulatorResult. False when no simulator can take it.
    std::function<bool(const std::string& resource, const std::string& source, const std::string& resultEvent)>
        simulatorEval;
    // Player administration from a resource: "kickPlayer" and "banPlayer"
    // with {actor, reason}. False when there is no such player. The server
    // menu: "setMenuName" and "setMenuMessage" with a string or nil.
    std::function<bool(const std::string& resource, const std::string& kind, const ScriptValue& argument)> control;
    // The resource stopped or failed: what it set outside itself goes.
    std::function<void(const std::string& resource)> resourceEnded;
};

// Local events a script raised, delivered after the invocation that raised
// them; a chain longer than this in one delivery is dropped.
constexpr size_t kMaxLocalEventsPerDrain = 256;

// The server's resource set, loaded once at startup: the packages, their
// manifest and encoded client chunks (content changes need a server restart),
// plus one server VM per package with its runtime lifecycle. Lifecycle
// commands reuse the already distributed packages and never reload files.
class ResourceManager {
public:
    explicit ResourceManager(std::vector<ResourcePackage> packages);
    ResourceManager(const ResourceManager&) = delete;
    ResourceManager& operator=(const ResourceManager&) = delete;

    const std::vector<ResourcePackage>& Packages() const { return packages_; }
    const Sha256Digest& SetHash() const { return manifest_.setHash; }
    size_t ResourceCount() const { return manifest_.resources.size(); }
    const std::vector<uint8_t>& EncodedManifest() const { return encodedManifest_; }
    const std::vector<std::vector<uint8_t>>& EncodedChunks() const { return encodedChunks_; }

    void Attach(ResourceHostActions actions);
    // Where each resource's key/value storage lives (<dir>/<name>.kvp).
    // Empty keeps it in memory only.
    void SetDataDirectory(std::filesystem::path dir);
    void StartAll();
    // Start requires stopped (or failed) and every dependency running; stop
    // and restart require running. A start tells ready clients first, then
    // replays player_ready for every ready actor so the resource's policy
    // reaches the current world. Stop stops the running resources that
    // depend on it first; restart starts them again afterwards.
    bool Start(const std::string& name, std::string& error);
    bool Stop(const std::string& name, std::string& error);
    bool Restart(const std::string& name, std::string& error);
    // Shutdown: runs resource_stop and closes every VM without client events,
    // then writes key/value storage.
    void StopAll();
    // Writes every resource's changed key/value storage now.
    void FlushStorage();
    void OnPlayerReady(uint16_t actor);
    // A player's session ended: player_left, then their state bag is cleared.
    void OnPlayerLeft(uint16_t actor);
    // Server game events (simulator_elected, simulator_left, checkpoint_saved)
    // for every running resource.
    void OnGameEvent(const std::string& event, const std::vector<ScriptValue>& args);
    // chat_message: false when a handler returned false (the line is dropped).
    bool OnChatMessage(uint16_t actor, const std::string& text);
    // A ready player's script event; its handlers get the actor first. False
    // when the event names no running resource (the client is wrong).
    bool OnClientEvent(uint16_t actor, const ScriptEvent& event);
    // A simulatorEval answer (or its failure): resultEvent(ok, ...) for every
    // running resource, like a local event.
    void OnSimulatorResult(const std::string& resultEvent, const std::vector<ScriptValue>& args);
    // Runs due timers and threads of every running resource.
    void Tick();
    // A chat or console command without its '/' ("name args"); actor 0 is
    // the operator console. True when a running resource registered it.
    bool OnCommand(uint16_t actor, const std::string& line);
    // The commands of every running resource. A name two of them registered
    // is listed once, for the one that runs it.
    std::vector<CommandInfo> Commands() const;
    // Every key of every bag, for a game that just became ready.
    std::vector<StateBagChange> StateSnapshot() const;
    // Every key of every object bag, as prisonmp:objectState events.
    std::vector<ScriptEvent> ObjectStateSnapshot() const;

    ResourceRunState State(const std::string& name) const;
    std::vector<std::pair<std::string, ResourceRunState>> Status() const;
    // Start events a newly ready client needs for running client entries.
    std::vector<ResourceEvent> ClientStartEvents() const;

private:
    struct Storage {
        bool loaded = false;
        bool dirty = false;
        size_t bytes = 0;
        // Values with the size of their JSON, which is what the file holds.
        std::map<std::string, std::pair<ScriptValue, size_t>> values;
    };
    struct Instance {
        ResourceRunState state = ResourceRunState::Stopped;
        LuaRuntime runtime;
        Storage storage;
    };

    Instance* Find(const std::string& name, size_t* index = nullptr);
    void Log(const std::string& line) const;
    void SendClientLifecycle(size_t index, ResourceEventKind kind) const;
    void Failed(size_t index, const std::string& error, bool notifyClients);
    bool ReplayReadiness(size_t index, std::string& error);
    // Delivers to every running resource, then the queued local events.
    void Dispatch(const std::string& event, const std::vector<ScriptValue>& args, bool* vetoed = nullptr);
    void DeliverToRunning(const std::string& event, const std::vector<ScriptValue>& args, bool* vetoed);
    void DrainLocal();
    bool SetState(uint16_t bag, const std::string& key, const ScriptValue& value);
    bool GetState(uint16_t bag, const std::string& key, ScriptValue& out) const;
    bool SetObjectState(int64_t object, const std::string& key, const ScriptValue& value);
    bool GetObjectState(int64_t object, const std::string& key, ScriptValue& out) const;
    bool CallExport(const std::string& resource, const std::string& name, const std::vector<ScriptValue>& args,
                    std::vector<ScriptValue>& results, std::string& error);
    // Running resources that depend on index, directly or not, in start order.
    std::vector<size_t> RunningDependents(size_t index) const;
    Storage& LoadedStorage(size_t index);
    bool KvpSet(size_t index, const std::string& key, const ScriptValue& value, std::string& error);
    bool KvpGet(size_t index, const std::string& key, ScriptValue& out);
    bool KvpKeys(size_t index, const std::string& prefix, std::vector<std::string>& keys);
    void FlushStorage(size_t index);

    std::vector<ResourcePackage> packages_;
    ResourceManifest manifest_;
    std::vector<uint8_t> encodedManifest_;
    std::vector<std::vector<uint8_t>> encodedChunks_;
    ResourceHostActions actions_;
    std::vector<Instance> instances_;
    std::map<uint16_t, std::map<std::string, ScriptValue>> bags_;
    std::map<int64_t, std::map<std::string, ScriptValue>> objectBags_;
    std::deque<std::pair<std::string, std::vector<ScriptValue>>> localEvents_;
    bool draining_ = false;
    int exportDepth_ = 0;
    std::filesystem::path dataDir_;
    std::chrono::steady_clock::time_point lastFlush_ = std::chrono::steady_clock::now();
};

} // namespace prisonmp
