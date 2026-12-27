#pragma once

#include "prisonmp/crypto.h"
#include "prisonmp/lua_runtime.h"
#include "prisonmp/protocol.h"
#include "prisonmp/resource_manifest.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace prisonmp {

struct VerifiedResource {
    std::string name;
    uint32_t version = 0;
    Sha256Digest configHash{};
    std::vector<uint8_t> clientSource;
    // NUI page and files; no page and no files when the resource has no UI.
    UiBundle ui;
};

// Client-side reassembly of one delivered resource set. Accepts one manifest,
// then in-order chunks per entry; every entry is hash-checked when complete.
// Any inconsistency fails the receiver permanently, and nothing is exposed
// through Resources() until the whole set is verified.
class ResourceReceiver {
public:
    // A zero expected digest accepts any set hash.
    bool OnManifest(const ResourceManifest& manifest, const Sha256Digest& expectedSet,
                    std::string& error);
    bool OnChunk(const ResourceChunk& chunk, std::string& error);
    bool Complete() const;
    bool Failed() const { return failed_; }
    const Sha256Digest& SetHash() const { return setHash_; }
    const std::vector<VerifiedResource>& Resources() const { return verified_; }

private:
    struct Pending {
        ResourceEntry entry;
        std::vector<uint8_t> bytes;
        std::vector<uint8_t> uiBytes;
        UiBundle ui;
        bool verified = false;
        bool uiVerified = false;
    };

    bool Fail(std::string& error, const std::string& reason);
    void PublishIfComplete();

    bool hasManifest_ = false;
    bool failed_ = false;
    Sha256Digest setHash_{};
    std::vector<Pending> pending_;
    std::vector<VerifiedResource> verified_;
};

struct ClientResourceActions {
    std::function<void(const std::string& line)> log;
    // Applies an authorized speed through the local stock speed operation.
    std::function<void(int32_t speed)> applySpeed;
    // Sends a client script event to the server; false when it cannot.
    std::function<bool(const ScriptEvent& event)> sendScriptEvent;
    // This game's actor, 0 when it has no session.
    std::function<uint16_t()> localActor;
    // Queues a chunk for the game's own Lua; false when it cannot.
    std::function<bool(const std::string& source, const std::string& resultEvent)> gameEval;
    // Resource UI (panels and notifications), empty when this game has none.
    // uiClear removes everything a resource showed when its VM goes away.
    std::function<bool(const std::string& resource, const std::string& id, const ScriptValue& spec,
                       std::string& error)>
        uiPanel;
    std::function<bool(const std::string& resource, const std::string& id)> uiRemove;
    std::function<bool(const std::string& resource, const std::string& text, int32_t seconds, std::string& error)>
        notify;
    std::function<void(const std::string& resource)> uiClear;
    // The game's view: "camera" ({x, y, zoom}) and "cursor" ({x, y}); false
    // when there is none (no world, or no game).
    std::function<bool(const std::string& kind, ScriptValue& out)> gameQuery;
    // "setCamera" ({x, y}); false when this game cannot.
    std::function<bool(const std::string& kind, const ScriptValue& argument)> gameControl;
    // NUI: a resource's page shows while its client VM runs (nuiOpen when it
    // starts, nuiClose when it stops), and nuiControl carries its
    // sendNuiMessage, setNuiFocus and nuiReply. Empty when there is no NUI.
    std::function<void(const std::string& resource, const UiBundle& ui)> nuiOpen;
    std::function<void(const std::string& resource)> nuiClose;
    std::function<bool(const std::string& resource, const std::string& kind, const ScriptValue& argument)> nuiControl;
};

struct KeyBinding {
    std::string resource;
    std::string key;
    std::string command;
};

// Runs client entry points from a verified resource set in response to the
// server's ResourceEvents: Start creates a client VM, Stop delivers
// resource_stop before destroying it, Custom events reach the owning
// resource's VM, and the internal speed control is handed to applySpeed.
// A client VM failure only stops that VM. OnEvent returns false for a
// protocol violation (unknown resource, foreign event name, invalid speed).
class ClientResourceHost {
public:
    explicit ClientResourceHost(ClientResourceActions actions);
    void SetResources(std::vector<VerifiedResource> resources);
    // Stops every VM and forgets the set until the next SetResources.
    void Reset();
    bool OnEvent(const ResourceEvent& event, std::string& error);
    // A server script event for every client VM that listens to it.
    void OnScriptEvent(const ScriptEvent& event);
    // A local event from outside the VMs (the game's Lua bridge).
    void OnLocalEvent(const std::string& name, const std::vector<ScriptValue>& args);
    // Runs due timers and threads of every running resource.
    void Tick();
    // A typed command without its '/'; true when a client resource
    // registered it (it then never reaches the server).
    bool RunCommand(const std::string& line);
    // The commands of every running client resource, for /help: the server
    // does not know them.
    std::vector<CommandInfo> Commands() const;
    // A page's fetch to https://<resource>/<name>. False when the resource is
    // not running or registered no such callback (the page then gets 404).
    bool OnNuiCallback(const std::string& resource, const std::string& name, const ScriptValue& data, int64_t id);
    // Keys bound by running resources (prisonmp.bindKey), newest last.
    const std::vector<KeyBinding>& KeyBindings() const { return bindings_; }
    // Applies a state bag change and tells every client VM (state_changed,
    // with nil for a removed key).
    void OnStateChange(const StateBagChange& change);
    void StopAll();
    bool Running(const std::string& name) const;

private:
    const VerifiedResource* FindResource(const std::string& name) const;
    void Log(const std::string& line) const;
    void StopRuntime(std::string name);
    // A resource's VM went away: its UI goes with it.
    // Removes what a resource left behind: its UI and its key bindings.
    void ClearUi(const std::string& name);

    void Dispatch(const std::string& event, const std::vector<ScriptValue>& args);
    bool CallExport(const std::string& resource, const std::string& name, const std::vector<ScriptValue>& args,
                    std::vector<ScriptValue>& results, std::string& error);
    void DrainLocal();
    void DeliverToRunning(const std::string& event, const std::vector<ScriptValue>& args);
    ClientResourceActions actions_;
    bool hasResources_ = false;
    std::vector<VerifiedResource> resources_;
    std::map<std::string, LuaRuntime> runtimes_;
    std::map<uint16_t, std::map<std::string, ScriptValue>> bags_;
    std::map<int64_t, std::map<std::string, ScriptValue>> objectBags_;
    std::deque<std::pair<std::string, std::vector<ScriptValue>>> localEvents_;
    bool draining_ = false;
    int exportDepth_ = 0;
    std::vector<KeyBinding> bindings_;
};

} // namespace prisonmp
