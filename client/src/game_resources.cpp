#include "game_resources.h"

#include "prisonmp/simulator_eval.h"

#include <algorithm>
#include <utility>

namespace prisonmp {

bool ResourceReceiver::Fail(std::string& error, const std::string& reason) {
    failed_ = true;
    verified_.clear();
    error = reason;
    return false;
}

bool ResourceReceiver::OnManifest(const ResourceManifest& manifest, const Sha256Digest& expectedSet,
                                  std::string& error) {
    if (failed_ || hasManifest_) {
        return Fail(error, "unexpected resource manifest");
    }
    if (expectedSet != Sha256Digest{} && manifest.setHash != expectedSet) {
        return Fail(error, "resource set hash does not match the expected set");
    }
    if (manifest.resources.size() > kMaxResourcesPerManifest) {
        return Fail(error, "too many resources");
    }
    Sha256Digest emptyHash{};
    Sha256(nullptr, 0, emptyHash);
    uint64_t total = 0;
    uint64_t totalUi = 0;
    for (const ResourceEntry& entry : manifest.resources) {
        const bool duplicate = std::any_of(pending_.begin(), pending_.end(), [&](const Pending& other) {
            return other.entry.name == entry.name;
        });
        if (entry.name.empty() || duplicate) {
            return Fail(error, "invalid or duplicate resource name");
        }
        total += entry.clientSize;
        totalUi += entry.uiSize;
        if (entry.clientSize > kMaxResourceEntryBytes || total > kMaxResourceTotalClientBytes ||
            entry.uiSize > kMaxResourceUiBytes || totalUi > kMaxResourceTotalUiBytes) {
            return Fail(error, "resource sizes exceed delivery limits");
        }
        if ((entry.clientSize == 0 && entry.clientHash != emptyHash) ||
            (entry.uiSize == 0 && entry.uiHash != emptyHash)) {
            return Fail(error, "empty client entry carries a non-empty hash");
        }
        Pending pending;
        pending.entry = entry;
        pending.verified = entry.clientSize == 0;
        pending.uiVerified = entry.uiSize == 0;
        pending_.push_back(std::move(pending));
    }
    hasManifest_ = true;
    setHash_ = manifest.setHash;
    PublishIfComplete();
    return true;
}

bool ResourceReceiver::OnChunk(const ResourceChunk& chunk, std::string& error) {
    if (failed_ || !hasManifest_) {
        return Fail(error, "unexpected resource chunk");
    }
    if (chunk.setHash != setHash_) {
        return Fail(error, "resource chunk belongs to a different set");
    }
    const auto it = std::find_if(pending_.begin(), pending_.end(),
                                 [&](const Pending& pending) { return pending.entry.name == chunk.name; });
    const bool ui = chunk.part == ResourcePart::Ui;
    if (it == pending_.end() || (ui ? it->uiVerified : it->verified)) {
        return Fail(error, "resource chunk for an unknown or completed entry");
    }
    std::vector<uint8_t>& bytes = ui ? it->uiBytes : it->bytes;
    const uint32_t expected = ui ? it->entry.uiSize : it->entry.clientSize;
    if (chunk.totalSize != expected || chunk.offset != bytes.size() || chunk.data.empty() ||
        chunk.data.size() > kMaxResourceChunkBytes || chunk.data.size() > chunk.totalSize - chunk.offset) {
        return Fail(error, "resource chunk offset or size is inconsistent");
    }
    bytes.insert(bytes.end(), chunk.data.begin(), chunk.data.end());
    if (bytes.size() == expected) {
        Sha256Digest digest{};
        Sha256(bytes.data(), bytes.size(), digest);
        if (digest != (ui ? it->entry.uiHash : it->entry.clientHash)) {
            return Fail(error, "resource entry hash mismatch");
        }
        if (ui) {
            if (!DecodeUiBundle(bytes.data(), bytes.size(), it->ui)) {
                return Fail(error, "resource UI bundle is malformed");
            }
            bytes.clear();
            bytes.shrink_to_fit();
            it->uiVerified = true;
        } else {
            it->verified = true;
        }
        PublishIfComplete();
    }
    return true;
}

bool ResourceReceiver::Complete() const {
    return hasManifest_ && !failed_ &&
           std::all_of(pending_.begin(), pending_.end(),
                       [](const Pending& pending) { return pending.verified && pending.uiVerified; });
}

void ResourceReceiver::PublishIfComplete() {
    if (!Complete()) {
        return;
    }
    for (const Pending& pending : pending_) {
        verified_.push_back(VerifiedResource{pending.entry.name, pending.entry.version,
                                             pending.entry.configHash, pending.bytes, pending.ui});
    }
}

ClientResourceHost::ClientResourceHost(ClientResourceActions actions) : actions_(std::move(actions)) {}

void ClientResourceHost::SetResources(std::vector<VerifiedResource> resources) {
    StopAll();
    resources_ = std::move(resources);
    hasResources_ = true;
}

void ClientResourceHost::Reset() {
    StopAll();
    resources_.clear();
    hasResources_ = false;
    bags_.clear();
    objectBags_.clear();
    localEvents_.clear();
}

const VerifiedResource* ClientResourceHost::FindResource(const std::string& name) const {
    for (const VerifiedResource& resource : resources_) {
        if (resource.name == name) {
            return &resource;
        }
    }
    return nullptr;
}

void ClientResourceHost::Log(const std::string& line) const {
    if (actions_.log) {
        actions_.log(line);
    }
}

bool ClientResourceHost::Running(const std::string& name) const {
    const auto it = runtimes_.find(name);
    return it != runtimes_.end() && it->second.Running();
}

void ClientResourceHost::StopRuntime(std::string name) {
    const auto it = runtimes_.find(name);
    if (it == runtimes_.end()) {
        return;
    }
    std::string error;
    if (it->second.Running() && !it->second.Call("resource_stop", {}, error)) {
        Log("event=resource-client-failed resource=" + name + " reason=" + error);
    }
    it->second.Stop();
    runtimes_.erase(it);
    ClearUi(name);
    Log("event=resource-client-stopped resource=" + name);
}

void ClientResourceHost::ClearUi(const std::string& name) {
    bindings_.erase(std::remove_if(bindings_.begin(), bindings_.end(),
                                   [&name](const KeyBinding& binding) { return binding.resource == name; }),
                    bindings_.end());
    if (actions_.uiClear) {
        actions_.uiClear(name);
    }
    if (actions_.nuiClose) {
        actions_.nuiClose(name);
    }
}

void ClientResourceHost::DeliverToRunning(const std::string& event, const std::vector<ScriptValue>& args) {
    std::vector<std::string> names;
    for (const auto& [name, runtime] : runtimes_) {
        names.push_back(name);
    }
    for (const std::string& name : names) {
        const auto it = runtimes_.find(name);
        if (it == runtimes_.end() || !it->second.Running()) {
            continue;
        }
        std::string error;
        if (!it->second.Call(event, args, error)) {
            Log("event=resource-client-failed resource=" + name + " reason=" + error);
            runtimes_.erase(it);
            ClearUi(name);
            Log("event=resource-client-stopped resource=" + name);
        }
    }
}

bool ClientResourceHost::CallExport(const std::string& resource, const std::string& name,
                                    const std::vector<ScriptValue>& args, std::vector<ScriptValue>& results,
                                    std::string& error) {
    const auto it = runtimes_.find(resource);
    if (it != runtimes_.end() && it->second.Busy()) {
        error = "export call cycle: resource " + resource + " is already running a call";
        return false;
    }
    if (it == runtimes_.end() || !it->second.Running()) {
        error = "resource " + resource + " is not running";
        return false;
    }
    if (exportDepth_ >= kMaxExportDepth) {
        error = "export calls nested too deeply";
        return false;
    }
    ++exportDepth_;
    bool closed = false;
    const bool ok = it->second.CallExport(name, args, results, error, closed);
    --exportDepth_;
    if (closed) {
        Log("event=resource-client-failed resource=" + resource + " reason=" + error);
        runtimes_.erase(it);
        ClearUi(resource);
        Log("event=resource-client-stopped resource=" + resource);
    }
    return ok;
}

void ClientResourceHost::Dispatch(const std::string& event, const std::vector<ScriptValue>& args) {
    DeliverToRunning(event, args);
    DrainLocal();
}

bool ClientResourceHost::RunCommand(const std::string& line) {
    bool handled = false;
    std::vector<std::string> names;
    for (const auto& [name, runtime] : runtimes_) {
        names.push_back(name);
    }
    for (const std::string& name : names) {
        const auto it = runtimes_.find(name);
        if (handled || it == runtimes_.end() || !it->second.Running()) {
            continue;
        }
        std::string error;
        if (!it->second.RunCommand(line, 0, handled, error)) {
            Log("event=resource-client-failed resource=" + name + " reason=" + error);
            runtimes_.erase(it);
            ClearUi(name);
            Log("event=resource-client-stopped resource=" + name);
        }
    }
    DrainLocal();
    return handled;
}

std::vector<CommandInfo> ClientResourceHost::Commands() const {
    std::vector<CommandInfo> out;
    for (const auto& [name, runtime] : runtimes_) {
        for (CommandInfo& command : runtime.Commands()) {
            out.push_back(std::move(command));
        }
    }
    return out;
}

bool ClientResourceHost::OnNuiCallback(const std::string& resource, const std::string& name, const ScriptValue& data,
                                       int64_t id) {
    const auto it = runtimes_.find(resource);
    if (it == runtimes_.end() || !it->second.Running()) {
        return false;
    }
    bool handled = false;
    std::string error;
    if (!it->second.RunNuiCallback(name, data, id, handled, error)) {
        Log("event=resource-client-failed resource=" + resource + " reason=" + error);
        runtimes_.erase(it);
        ClearUi(resource);
        Log("event=resource-client-stopped resource=" + resource);
    }
    DrainLocal();
    return handled;
}

void ClientResourceHost::Tick() {
    std::vector<std::string> names;
    for (const auto& [name, runtime] : runtimes_) {
        names.push_back(name);
    }
    for (const std::string& name : names) {
        const auto it = runtimes_.find(name);
        if (it == runtimes_.end() || !it->second.Running()) {
            continue;
        }
        std::string error;
        if (!it->second.Tick(error)) {
            Log("event=resource-client-failed resource=" + name + " reason=" + error);
            runtimes_.erase(it);
            ClearUi(name);
            Log("event=resource-client-stopped resource=" + name);
        }
    }
    DrainLocal();
}

void ClientResourceHost::DrainLocal() {
    if (draining_) {
        return;
    }
    draining_ = true;
    size_t delivered = 0;
    while (!localEvents_.empty()) {
        if (delivered == 256) {
            Log("event=resource-client-local-events-dropped count=" + std::to_string(localEvents_.size()));
            localEvents_.clear();
            break;
        }
        auto next = std::move(localEvents_.front());
        localEvents_.pop_front();
        ++delivered;
        DeliverToRunning(next.first, next.second);
    }
    draining_ = false;
}

void ClientResourceHost::OnScriptEvent(const ScriptEvent& event) {
    if (event.name == kObjectStateName) {
        int64_t object = 0;
        std::string key;
        ScriptValue value;
        if (!ParseObjectStateEvent(event, object, key, value)) {
            return;
        }
        if (value.type == ScriptValueType::Nil) {
            const auto it = objectBags_.find(object);
            if (it == objectBags_.end() || it->second.erase(key) == 0) {
                return;
            }
            if (it->second.empty()) {
                objectBags_.erase(it);
            }
        } else {
            auto it = objectBags_.find(object);
            if ((it == objectBags_.end() && objectBags_.size() >= kMaxStateObjects) ||
                (it != objectBags_.end() && it->second.find(key) == it->second.end() &&
                 it->second.size() >= kMaxStateKeysPerObject)) {
                return;
            }
            objectBags_[object][key] = value;
        }
        Dispatch("object_state_changed", {ScriptInteger(object), ScriptString(key), value});
        return;
    }
    Dispatch(event.name, event.args);
}

void ClientResourceHost::OnLocalEvent(const std::string& name, const std::vector<ScriptValue>& args) {
    Dispatch(name, args);
}

void ClientResourceHost::OnStateChange(const StateBagChange& change) {
    std::vector<std::string> removed;
    if (change.key.empty()) {
        const auto it = bags_.find(change.bag);
        if (it != bags_.end()) {
            for (const auto& [key, value] : it->second) {
                removed.push_back(key);
            }
            bags_.erase(it);
        }
    } else if (!change.present) {
        const auto it = bags_.find(change.bag);
        if (it != bags_.end() && it->second.erase(change.key) != 0) {
            removed.push_back(change.key);
        }
    } else {
        bags_[change.bag][change.key] = change.value;
        Dispatch("state_changed", {ScriptInteger(change.bag), ScriptString(change.key), change.value});
        return;
    }
    for (const std::string& key : removed) {
        Dispatch("state_changed", {ScriptInteger(change.bag), ScriptString(key), ScriptNil()});
    }
}

void ClientResourceHost::StopAll() {
    while (!runtimes_.empty()) {
        StopRuntime(runtimes_.begin()->first);
    }
}

bool ClientResourceHost::OnEvent(const ResourceEvent& event, std::string& error) {
    if (!hasResources_) {
        error = "resource event before a verified resource set";
        return false;
    }
    // The server's own speed (no resource): game speed is fixed by the
    // server, so a new authority is set to it whatever its game had.
    if (event.resource.empty() && event.kind == ResourceEventKind::Custom &&
        event.name == kResourceSpeedControlName) {
        if (event.value.type != ScriptValueType::Integer ||
            (event.value.integerValue != 1 && event.value.integerValue != 2)) {
            error = "invalid speed control value";
            return false;
        }
        const auto speed = static_cast<int32_t>(event.value.integerValue);
        Log("event=server-speed-control speed=" + std::to_string(speed));
        if (actions_.applySpeed) {
            actions_.applySpeed(speed);
        }
        return true;
    }
    const VerifiedResource* resource = FindResource(event.resource);
    if (resource == nullptr) {
        error = "resource event for unknown resource";
        return false;
    }
    switch (event.kind) {
    case ResourceEventKind::Start: {
        StopRuntime(event.resource);
        if (resource->clientSource.empty()) {
            Log("event=resource-client-skipped resource=" + event.resource + " reason=no-client-entry");
            return true;
        }
        ResourcePackage package;
        package.name = resource->name;
        package.version = resource->version;
        package.clientSource = resource->clientSource;
        LuaCallbacks callbacks;
        const std::string name = resource->name;
        callbacks.log = [this, name](const std::string& message) {
            Log("event=resource-log resource=" + name + " side=client message=" + message);
        };
        callbacks.triggerServer = [this](const std::string& event, const std::vector<ScriptValue>& args) {
            ScriptEvent out;
            out.name = event;
            out.args = args;
            return actions_.sendScriptEvent && actions_.sendScriptEvent(out);
        };
        callbacks.triggerLocal = [this](const std::string& event, const std::vector<ScriptValue>& args) {
            localEvents_.emplace_back(event, args);
        };
        callbacks.gameEval = [this](const std::string& source, const std::string& resultEvent) {
            return actions_.gameEval && actions_.gameEval(source, resultEvent);
        };
        if (actions_.uiPanel) {
            callbacks.uiPanel = [this, name](const std::string& id, const ScriptValue& spec, std::string& error) {
                return actions_.uiPanel(name, id, spec, error);
            };
        }
        if (actions_.uiRemove) {
            callbacks.uiRemove = [this, name](const std::string& id) { return actions_.uiRemove(name, id); };
        }
        if (actions_.notify) {
            callbacks.notify = [this, name](const std::string& text, int32_t seconds, std::string& error) {
                return actions_.notify(name, text, seconds, error);
            };
        }
        callbacks.getState = [this](uint16_t bag, const std::string& key, ScriptValue& out) {
            const auto bagIt = bags_.find(bag);
            if (bagIt == bags_.end()) {
                return false;
            }
            const auto keyIt = bagIt->second.find(key);
            if (keyIt == bagIt->second.end()) {
                return false;
            }
            out = keyIt->second;
            return true;
        };
        callbacks.getObjectState = [this](int64_t object, const std::string& key, ScriptValue& out) {
            const auto bagIt = objectBags_.find(object);
            if (bagIt == objectBags_.end()) {
                return false;
            }
            const auto keyIt = bagIt->second.find(key);
            if (keyIt == bagIt->second.end()) {
                return false;
            }
            out = keyIt->second;
            return true;
        };
        callbacks.control = [this, name](const std::string& kind, const ScriptValue& argument) {
            if (kind == "sendNuiMessage" || kind == "setNuiFocus" || kind == "nuiReply") {
                return actions_.nuiControl && actions_.nuiControl(name, kind, argument);
            }
            if (kind == "setCamera") {
                return actions_.gameControl && actions_.gameControl(kind, argument);
            }
            if (kind != "bindKey" || argument.tableValues.size() != 2) {
                return false;
            }
            const std::string& key = argument.tableValues[0].stringValue;
            const std::string& command = argument.tableValues[1].stringValue;
            size_t mine = 0;
            for (KeyBinding& binding : bindings_) {
                if (binding.resource == name && binding.key == key) {
                    binding.command = command;
                    return true;
                }
                mine += binding.resource == name ? 1 : 0;
            }
            if (mine >= kMaxKeyBindingsPerResource) {
                return false;
            }
            bindings_.push_back(KeyBinding{name, key, command});
            return true;
        };
        callbacks.callExport = [this](const std::string& target, const std::string& exportName,
                                      const std::vector<ScriptValue>& args, std::vector<ScriptValue>& results,
                                      std::string& error) { return CallExport(target, exportName, args, results, error); };
        callbacks.query = [this](const std::string& kind, const ScriptValue&, ScriptValue& out) {
            if (kind == "camera" || kind == "cursor") {
                return actions_.gameQuery && actions_.gameQuery(kind, out);
            }
            if (kind != "localActor" || !actions_.localActor) {
                return false;
            }
            const uint16_t actor = actions_.localActor();
            if (actor == 0) {
                return false;
            }
            out = ScriptInteger(actor);
            return true;
        };
        LuaRuntime runtime(ResourceSide::Client, std::move(package), std::move(callbacks));
        std::string startError;
        if (!runtime.Start(startError)) {
            Log("event=resource-client-failed resource=" + name + " reason=" + startError);
            ClearUi(name);
            return true;
        }
        runtimes_.emplace(name, std::move(runtime));
        Log("event=resource-client-started resource=" + name);
        if (!resource->ui.page.empty() && actions_.nuiOpen) {
            actions_.nuiOpen(name, resource->ui);
        }
        return true;
    }
    case ResourceEventKind::Stop:
    case ResourceEventKind::Error:
        StopRuntime(event.resource);
        return true;
    case ResourceEventKind::Custom:
        break;
    default:
        error = "invalid resource event kind";
        return false;
    }
    if (event.name == kResourceSpeedControlName) {
        if (event.value.type != ScriptValueType::Integer ||
            (event.value.integerValue != 1 && event.value.integerValue != 2)) {
            error = "invalid speed control value";
            return false;
        }
        const auto speed = static_cast<int32_t>(event.value.integerValue);
        Log("event=resource-speed-control resource=" + event.resource + " speed=" + std::to_string(speed));
        if (actions_.applySpeed) {
            actions_.applySpeed(speed);
        }
        return true;
    }
    if (event.name.size() <= event.resource.size() + 1 ||
        event.name.compare(0, event.resource.size(), event.resource) != 0 ||
        event.name[event.resource.size()] != ':') {
        error = "resource event name outside its resource";
        return false;
    }
    const auto it = runtimes_.find(event.resource);
    if (it == runtimes_.end()) {
        Log("event=resource-client-event-dropped resource=" + event.resource + " name=" + event.name);
        return true;
    }
    std::string callError;
    if (!it->second.Call(event.name, {event.value}, callError)) {
        Log("event=resource-client-failed resource=" + event.resource + " reason=" + callError);
        runtimes_.erase(it);
        ClearUi(event.resource);
        Log("event=resource-client-stopped resource=" + event.resource);
    }
    return true;
}

} // namespace prisonmp
