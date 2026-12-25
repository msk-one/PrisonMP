#include "resource_manager.h"

#include "prisonmp/script_json.h"
#include "prisonmp/simulator_eval.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <utility>

namespace prisonmp {

namespace {

constexpr auto kStorageFlushInterval = std::chrono::seconds(30);

std::string ValueText(const ScriptValue& value) {
    if (value.type == ScriptValueType::Bool) {
        return value.boolValue ? "true" : "false";
    }
    if (value.type == ScriptValueType::Integer) {
        return std::to_string(value.integerValue);
    }
    return "string:" + std::to_string(value.stringValue.size());
}

} // namespace

const char* ResourceRunStateName(ResourceRunState state) {
    switch (state) {
    case ResourceRunState::Stopped:
        return "stopped";
    case ResourceRunState::Running:
        return "running";
    case ResourceRunState::Failed:
        return "failed";
    default:
        return "unknown";
    }
}

ResourceManager::ResourceManager(std::vector<ResourcePackage> packages)
    : packages_(std::move(packages)),
      manifest_(MakeManifest(packages_)),
      encodedManifest_(EncodeResourceManifest(manifest_)) {
    for (const ResourceChunk& chunk : MakeResourceChunks(packages_, manifest_.setHash)) {
        encodedChunks_.push_back(EncodeResourceChunk(chunk));
    }
}

void ResourceManager::Attach(ResourceHostActions actions) {
    actions_ = std::move(actions);
    instances_.clear();
    instances_.reserve(packages_.size());
    for (const ResourcePackage& package : packages_) {
        const std::string name = package.name;
        LuaCallbacks callbacks;
        callbacks.log = [this, name](const std::string& message) {
            Log("event=resource-log resource=" + name + " side=server message=" + message);
        };
        callbacks.emit = [this, name](const std::string& event, const ScriptValue& value) {
            ResourceEvent out;
            out.resource = name;
            out.kind = ResourceEventKind::Custom;
            out.name = event;
            out.value = value;
            Log("event=resource-emit resource=" + name + " name=" + event + " value=" + ValueText(value));
            if (actions_.sendToReadyClients) {
                actions_.sendToReadyClients(out);
            }
        };
        callbacks.setGameSpeed = [this, name](int32_t speed) {
            const bool applied = actions_.requestGameSpeed && actions_.requestGameSpeed(name, speed);
            Log("event=resource-speed-request resource=" + name + " speed=" + std::to_string(speed) +
                " applied=" + (applied ? "1" : "0"));
            return applied;
        };
        callbacks.triggerClient = [this, name](const std::string& event, int32_t target,
                                               const std::vector<ScriptValue>& args) {
            ScriptEvent out;
            out.name = event;
            out.args = args;
            const bool sent = actions_.sendScriptEvent && actions_.sendScriptEvent(target, out);
            Log("event=resource-trigger-client resource=" + name + " name=" + event + " target=" +
                std::to_string(target) + " args=" + std::to_string(args.size()) + " sent=" + (sent ? "1" : "0"));
            return sent;
        };
        callbacks.triggerLocal = [this](const std::string& event, const std::vector<ScriptValue>& args) {
            localEvents_.emplace_back(event, args);
        };
        callbacks.setState = [this](uint16_t bag, const std::string& key, const ScriptValue& value) {
            return SetState(bag, key, value);
        };
        callbacks.getState = [this](uint16_t bag, const std::string& key, ScriptValue& out) {
            return GetState(bag, key, out);
        };
        callbacks.setObjectState = [this](int64_t object, const std::string& key, const ScriptValue& value) {
            return SetObjectState(object, key, value);
        };
        callbacks.getObjectState = [this](int64_t object, const std::string& key, ScriptValue& out) {
            return GetObjectState(object, key, out);
        };
        callbacks.query = [this](const std::string& kind, const ScriptValue& argument, ScriptValue& out) {
            return actions_.query && actions_.query(kind, argument, out);
        };
        callbacks.control = [this, name](const std::string& kind, const ScriptValue& argument) {
            return actions_.control && actions_.control(name, kind, argument);
        };
        callbacks.requestCheckpoint = [this, name]() {
            const bool started = actions_.requestCheckpoint && actions_.requestCheckpoint(name);
            Log("event=resource-checkpoint-request resource=" + name + " started=" + (started ? "1" : "0"));
            return started;
        };
        callbacks.simulatorEval = [this, name](const std::string& source, const std::string& resultEvent) {
            const bool sent = actions_.simulatorEval && actions_.simulatorEval(name, source, resultEvent);
            Log("event=resource-simulator-eval resource=" + name + " bytes=" + std::to_string(source.size()) +
                " sent=" + (sent ? "1" : "0"));
            return sent;
        };
        callbacks.callExport = [this](const std::string& resource, const std::string& exportName,
                                      const std::vector<ScriptValue>& args, std::vector<ScriptValue>& results,
                                      std::string& error) {
            return CallExport(resource, exportName, args, results, error);
        };
        const size_t index = instances_.size();
        callbacks.kvpSet = [this, index](const std::string& key, const ScriptValue& value, std::string& error) {
            return KvpSet(index, key, value, error);
        };
        callbacks.kvpGet = [this, index](const std::string& key, ScriptValue& out) { return KvpGet(index, key, out); };
        callbacks.kvpKeys = [this, index](const std::string& prefix, std::vector<std::string>& keys) {
            return KvpKeys(index, prefix, keys);
        };
        instances_.push_back(Instance{ResourceRunState::Stopped,
                                      LuaRuntime(ResourceSide::Server, package, std::move(callbacks)), Storage{},
                                      DigestHex(package.serverHash)});
    }
}

void ResourceManager::SetDataDirectory(std::filesystem::path dir) {
    dataDir_ = std::move(dir);
}

ResourceManager::Instance* ResourceManager::Find(const std::string& name, size_t* index) {
    for (size_t i = 0; i < packages_.size() && i < instances_.size(); ++i) {
        if (packages_[i].name == name) {
            if (index != nullptr) {
                *index = i;
            }
            return &instances_[i];
        }
    }
    return nullptr;
}

void ResourceManager::Log(const std::string& line) const {
    if (actions_.log) {
        actions_.log(line);
    }
}

void ResourceManager::SendClientLifecycle(size_t index, ResourceEventKind kind) const {
    if (packages_[index].clientSource.empty() || !actions_.sendToReadyClients) {
        return;
    }
    ResourceEvent event;
    event.resource = packages_[index].name;
    event.kind = kind;
    actions_.sendToReadyClients(event);
}

void ResourceManager::Failed(size_t index, const std::string& error, bool notifyClients) {
    instances_[index].runtime.Stop();
    instances_[index].state = ResourceRunState::Failed;
    Log("event=resource-failed resource=" + packages_[index].name + " error=" + error);
    if (actions_.scriptError) {
        actions_.scriptError(packages_[index].name, error);
    }
    if (notifyClients) {
        SendClientLifecycle(index, ResourceEventKind::Stop);
    }
}

bool ResourceManager::ReplayReadiness(size_t index, std::string& error) {
    if (!actions_.readyActors) {
        return true;
    }
    for (const uint16_t actor : actions_.readyActors()) {
        ScriptValue value;
        value.type = ScriptValueType::Integer;
        value.integerValue = actor;
        if (!instances_[index].runtime.Call("player_ready", {value}, error)) {
            Failed(index, error, true);
            return false;
        }
    }
    return true;
}

void ResourceManager::StartAll() {
    for (const ResourcePackage& package : packages_) {
        std::string error;
        Start(package.name, error);
    }
}

bool ResourceManager::Start(const std::string& name, std::string& error) {
    size_t index = 0;
    Instance* instance = Find(name, &index);
    if (instance == nullptr) {
        error = "unknown resource " + name;
        return false;
    }
    if (instance->state == ResourceRunState::Running) {
        error = name + ": resource is already running";
        return false;
    }
    for (const std::string& dependency : packages_[index].dependencies) {
        if (State(dependency) != ResourceRunState::Running) {
            error = name + ": dependency " + dependency + " is not running";
            Log("event=resource-start-refused resource=" + name + " dependency=" + dependency);
            return false;
        }
    }
    if (!instance->runtime.Start(error)) {
        Failed(index, error, false);
        return false;
    }
    instance->state = ResourceRunState::Running;
    Log("event=resource-started resource=" + name);
    SendClientLifecycle(index, ResourceEventKind::Start);
    return ReplayReadiness(index, error);
}

bool ResourceManager::Stop(const std::string& name, std::string& error) {
    size_t index = 0;
    Instance* instance = Find(name, &index);
    if (instance == nullptr) {
        error = "unknown resource " + name;
        return false;
    }
    if (instance->state != ResourceRunState::Running) {
        error = name + ": resource is not running";
        return false;
    }
    const std::vector<size_t> dependents = RunningDependents(index);
    for (auto it = dependents.rbegin(); it != dependents.rend(); ++it) {
        std::string dependentError;
        Log("event=resource-stopping-dependent resource=" + packages_[*it].name + " dependency=" + name);
        Stop(packages_[*it].name, dependentError);
    }
    std::string stopError;
    if (!instance->runtime.Call("resource_stop", {}, stopError)) {
        Log("event=resource-stop-handler-failed resource=" + name + " error=" + stopError);
    }
    instance->runtime.Stop();
    instance->state = ResourceRunState::Stopped;
    FlushStorage(index);
    Log("event=resource-stopped resource=" + name);
    SendClientLifecycle(index, ResourceEventKind::Stop);
    return true;
}

bool ResourceManager::Restart(const std::string& name, std::string& error) {
    size_t index = 0;
    if (Find(name, &index) == nullptr) {
        error = "unknown resource " + name;
        return false;
    }
    const std::vector<size_t> dependents = RunningDependents(index);
    if (!Stop(name, error)) {
        return false;
    }
    if (!Start(name, error)) {
        return false;
    }
    Log("event=resource-restarted resource=" + name);
    for (const size_t dependent : dependents) {
        std::string dependentError;
        if (Start(packages_[dependent].name, dependentError)) {
            Log("event=resource-restarted resource=" + packages_[dependent].name + " dependency=" + name);
        }
    }
    return true;
}

void ResourceManager::PollEdits(const ServerConfig& config, uint64_t now) {
    if (!config.developerMode || now < nextPollMs_) {
        return;
    }
    nextPollMs_ = now + 400;
    for (size_t i = 0; i < instances_.size(); ++i) {
        Instance& instance = instances_[i];
        if (instance.state == ResourceRunState::Stopped) {
            continue;
        }
        const ResourcePackage& package = packages_[i];
        const std::string digest = ServerEntryDigest(config, package);
        if (digest != instance.observed) {
            instance.observed = digest;
            instance.pending = true;
        } else if (instance.pending) {
            instance.pending = false;
            std::string error;
            if (!Reload(package.name, config, error)) {
                Log("event=resource-reload-failed resource=" + package.name + " error=" + error);
            }
        }
    }
}

bool ResourceManager::Reload(const std::string& name, const ServerConfig& config, std::string& error) {
    size_t index = 0;
    Instance* instance = Find(name, &index);
    if (!instance) {
        error = "unknown resource " + name;
        return false;
    }
    std::vector<uint8_t> source;
    if (!ReadServerEdit(config, packages_[index], source, error)) {
        error += ". Fix the file or restart the server to load the whole set.";
        if (actions_.scriptError) {
            actions_.scriptError(name, error);
        }
        return false;
    }
    if (config.developerMode) {
        instance->observed = Sha256Hex(source.data(), source.size());
        instance->pending = false;
    }
    if (!instance->runtime.CheckServerSource(source, error)) {
        if (actions_.scriptError) {
            actions_.scriptError(name, error);
        }
        return false;
    }
    const bool wasRunning = instance->state == ResourceRunState::Running;
    const auto dependents = RunningDependents(index);
    const auto stopGroup = [&] {
        for (auto it = dependents.rbegin(); it != dependents.rend(); ++it) {
            if (instances_[*it].state == ResourceRunState::Running) {
                std::string ignored;
                Stop(packages_[*it].name, ignored);
            }
        }
        if (instance->state == ResourceRunState::Running) {
            std::string ignored;
            Stop(name, ignored);
        }
    };
    const auto startGroup = [&](std::string& reason) {
        if (!Start(name, reason)) {
            return false;
        }
        for (size_t dependent : dependents) {
            if (!Start(packages_[dependent].name, reason)) {
                return false;
            }
        }
        if (instance->state != ResourceRunState::Running ||
            std::any_of(dependents.begin(), dependents.end(), [&](size_t i) {
                return instances_[i].state != ResourceRunState::Running;
            })) {
            reason = "a resource failed while starting dependents; see the server log";
            return false;
        }
        return true;
    };
    stopGroup();
    instance->runtime.SwapServerSource(source);
    if (startGroup(error)) {
        Log("event=resource-reloaded resource=" + name + " note=replayed player_ready; counters may advance");
        if (actions_.scriptError) {
            actions_.scriptError(name, {});
        }
        return true;
    }
    std::string recovery;
    stopGroup();
    instance->runtime.SwapServerSource(source);
    if (!wasRunning && dependents.empty()) {
        error += ". Previous code retained, resource not running.";
    } else if (startGroup(recovery)) {
        error += ". Previous code restored.";
    } else {
        error += ". Previous code failed to restart: " + recovery;
    }
    error += " Side effects were not undone.";
    return false;
}

std::vector<size_t> ResourceManager::RunningDependents(size_t index) const {
    std::vector<bool> affected(packages_.size(), false);
    affected[index] = true;
    // Packages are in dependency order, so one forward pass sees every chain.
    for (size_t i = index + 1; i < packages_.size(); ++i) {
        for (const std::string& dependency : packages_[i].dependencies) {
            for (size_t j = 0; j < i; ++j) {
                if (affected[j] && packages_[j].name == dependency) {
                    affected[i] = true;
                }
            }
        }
    }
    std::vector<size_t> out;
    for (size_t i = index + 1; i < packages_.size() && i < instances_.size(); ++i) {
        if (affected[i] && instances_[i].state == ResourceRunState::Running) {
            out.push_back(i);
        }
    }
    return out;
}

bool ResourceManager::CallExport(const std::string& resource, const std::string& name,
                                 const std::vector<ScriptValue>& args, std::vector<ScriptValue>& results,
                                 std::string& error) {
    size_t index = 0;
    Instance* target = Find(resource, &index);
    if (target != nullptr && target->runtime.Busy()) {
        error = "export call cycle: resource " + resource + " is already running a call";
        return false;
    }
    if (target == nullptr || target->state != ResourceRunState::Running) {
        error = "resource " + resource + " is not running";
        return false;
    }
    if (exportDepth_ >= kMaxExportDepth) {
        error = "export calls nested too deeply";
        return false;
    }
    ++exportDepth_;
    bool closed = false;
    const bool ok = target->runtime.CallExport(name, args, results, error, closed);
    --exportDepth_;
    if (closed) {
        Failed(index, error, true);
    }
    return ok;
}

void ResourceManager::StopAll() {
    for (size_t i = instances_.size(); i-- > 0;) {
        Instance& instance = instances_[i];
        if (instance.state == ResourceRunState::Running) {
            std::string error;
            if (!instance.runtime.Call("resource_stop", {}, error)) {
                Log("event=resource-stop-handler-failed resource=" + packages_[i].name + " error=" + error);
            }
            Log("event=resource-stopped resource=" + packages_[i].name);
        }
        instance.runtime.Stop();
        if (instance.state != ResourceRunState::Failed) {
            instance.state = ResourceRunState::Stopped;
        }
    }
    FlushStorage();
}

void ResourceManager::OnPlayerReady(uint16_t actor) {
    Dispatch("player_ready", {ScriptInteger(actor)});
}

void ResourceManager::DeliverToRunning(const std::string& event, const std::vector<ScriptValue>& args,
                                       bool* vetoed) {
    for (size_t i = 0; i < instances_.size(); ++i) {
        if (instances_[i].state != ResourceRunState::Running) {
            continue;
        }
        std::string error;
        if (!instances_[i].runtime.Call(event, args, error, vetoed)) {
            Failed(i, error, true);
        }
    }
}

void ResourceManager::Dispatch(const std::string& event, const std::vector<ScriptValue>& args, bool* vetoed) {
    DeliverToRunning(event, args, vetoed);
    DrainLocal();
}

void ResourceManager::DrainLocal() {
    if (draining_) {
        return;
    }
    draining_ = true;
    size_t delivered = 0;
    while (!localEvents_.empty()) {
        if (delivered == kMaxLocalEventsPerDrain) {
            Log("event=resource-local-events-dropped count=" + std::to_string(localEvents_.size()));
            localEvents_.clear();
            break;
        }
        auto next = std::move(localEvents_.front());
        localEvents_.pop_front();
        ++delivered;
        DeliverToRunning(next.first, next.second, nullptr);
    }
    draining_ = false;
}

void ResourceManager::OnPlayerLeft(uint16_t actor) {
    Dispatch("player_left", {ScriptInteger(actor)});
    if (bags_.erase(actor) != 0 && actions_.sendStateChange) {
        StateBagChange clear;
        clear.bag = actor;
        actions_.sendStateChange(clear);
    }
}

void ResourceManager::OnGameEvent(const std::string& event, const std::vector<ScriptValue>& args) {
    Dispatch(event, args);
    if (event == "checkpoint_saved") {
        FlushStorage();
    }
}

bool ResourceManager::OnChatMessage(uint16_t actor, const std::string& text) {
    bool vetoed = false;
    Dispatch("chat_message", {ScriptInteger(actor), ScriptString(text)}, &vetoed);
    return !vetoed;
}

bool ResourceManager::OnClientEvent(uint16_t actor, const ScriptEvent& event) {
    const std::string resource = event.name.substr(0, event.name.find(':'));
    if (State(resource) == ResourceRunState::Unknown) {
        return false;
    }
    std::vector<ScriptValue> args;
    args.reserve(event.args.size() + 1);
    args.push_back(ScriptInteger(actor));
    args.insert(args.end(), event.args.begin(), event.args.end());
    Dispatch(event.name, args);
    return true;
}

bool ResourceManager::OnCommand(uint16_t actor, const std::string& line) {
    bool handled = false;
    for (size_t i = 0; i < instances_.size() && !handled; ++i) {
        if (instances_[i].state != ResourceRunState::Running) {
            continue;
        }
        std::string error;
        if (!instances_[i].runtime.RunCommand(line, actor, handled, error)) {
            Failed(i, error, true);
        }
    }
    DrainLocal();
    return handled;
}

void ResourceManager::Tick() {
    for (size_t i = 0; i < instances_.size(); ++i) {
        if (instances_[i].state != ResourceRunState::Running) {
            continue;
        }
        std::string error;
        if (!instances_[i].runtime.Tick(error)) {
            Failed(i, error, true);
        }
    }
    DrainLocal();
    const auto now = std::chrono::steady_clock::now();
    if (now - lastFlush_ >= kStorageFlushInterval) {
        lastFlush_ = now;
        FlushStorage();
    }
}

void ResourceManager::OnSimulatorResult(const std::string& resultEvent, const std::vector<ScriptValue>& args) {
    Dispatch(resultEvent, args);
}

bool ResourceManager::SetState(uint16_t bag, const std::string& key, const ScriptValue& value) {
    if (bag > kMaxActorId) {
        return false;
    }
    if (bag != 0) {
        bool ready = false;
        if (actions_.readyActors) {
            for (const uint16_t actor : actions_.readyActors()) {
                ready = ready || actor == bag;
            }
        }
        if (!ready) {
            return false;
        }
    }
    StateBagChange change;
    change.bag = bag;
    change.key = key;
    if (value.type == ScriptValueType::Nil) {
        auto it = bags_.find(bag);
        if (it == bags_.end() || it->second.erase(key) == 0) {
            return true;
        }
    } else {
        auto& entries = bags_[bag];
        if (entries.find(key) == entries.end() && entries.size() >= kMaxStateKeysPerBag) {
            return false;
        }
        change.present = true;
        change.value = value;
        if (EncodeStateBagChange(change).empty()) {
            return false;
        }
        entries[key] = value;
    }
    if (actions_.sendStateChange) {
        actions_.sendStateChange(change);
    }
    return true;
}

bool ResourceManager::GetState(uint16_t bag, const std::string& key, ScriptValue& out) const {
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
}

bool ResourceManager::SetObjectState(int64_t object, const std::string& key, const ScriptValue& value) {
    if (object <= 0 || object > kMaxStateObjectId) {
        return false;
    }
    if (value.type == ScriptValueType::Nil) {
        auto it = objectBags_.find(object);
        if (it == objectBags_.end() || it->second.erase(key) == 0) {
            return true;
        }
        if (it->second.empty()) {
            objectBags_.erase(it);
        }
    } else {
        auto it = objectBags_.find(object);
        if (it == objectBags_.end() && objectBags_.size() >= kMaxStateObjects) {
            return false;
        }
        if (it != objectBags_.end() && it->second.find(key) == it->second.end() &&
            it->second.size() >= kMaxStateKeysPerObject) {
            return false;
        }
        if (EncodeScriptEvent(MakeObjectStateEvent(object, key, value)).empty()) {
            return false;
        }
        objectBags_[object][key] = value;
    }
    if (actions_.sendScriptEvent) {
        actions_.sendScriptEvent(-1, MakeObjectStateEvent(object, key, value));
    }
    return true;
}

bool ResourceManager::GetObjectState(int64_t object, const std::string& key, ScriptValue& out) const {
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
}

std::vector<ScriptEvent> ResourceManager::ObjectStateSnapshot() const {
    std::vector<ScriptEvent> out;
    for (const auto& [object, entries] : objectBags_) {
        for (const auto& [key, value] : entries) {
            out.push_back(MakeObjectStateEvent(object, key, value));
        }
    }
    return out;
}

std::vector<StateBagChange> ResourceManager::StateSnapshot() const {
    std::vector<StateBagChange> out;
    for (const auto& [bag, entries] : bags_) {
        for (const auto& [key, value] : entries) {
            StateBagChange change;
            change.bag = bag;
            change.key = key;
            change.present = true;
            change.value = value;
            out.push_back(std::move(change));
        }
    }
    return out;
}

ResourceManager::Storage& ResourceManager::LoadedStorage(size_t index) {
    Storage& storage = instances_[index].storage;
    if (storage.loaded) {
        return storage;
    }
    storage.loaded = true;
    if (dataDir_.empty()) {
        return storage;
    }
    std::ifstream in(dataDir_ / (packages_[index].name + ".kvp"), std::ios::binary);
    if (!in) {
        return storage;
    }
    size_t skipped = 0;
    std::string line;
    while (std::getline(in, line)) {
        const size_t space = line.find(' ');
        ScriptValue value;
        if (space == std::string::npos || space == 0 || space > kMaxKvpKeyBytes ||
            storage.values.size() >= kMaxKvpKeysPerResource ||
            !JsonToScriptValue(std::string_view(line).substr(space + 1), value)) {
            ++skipped;
            continue;
        }
        const size_t size = line.size() - space - 1;
        storage.bytes += space + size;
        storage.values[line.substr(0, space)] = {std::move(value), size};
    }
    Log("event=resource-storage-loaded resource=" + packages_[index].name + " keys=" +
        std::to_string(storage.values.size()) + " skipped=" + std::to_string(skipped));
    return storage;
}

bool ResourceManager::KvpSet(size_t index, const std::string& key, const ScriptValue& value, std::string& error) {
    Storage& storage = LoadedStorage(index);
    const auto existing = storage.values.find(key);
    if (value.type == ScriptValueType::Nil) {
        if (existing != storage.values.end()) {
            storage.bytes -= key.size() + existing->second.second;
            storage.values.erase(existing);
            storage.dirty = true;
        }
        return true;
    }
    std::string json;
    if (!ScriptValueToJson(value, json)) {
        error = "value too large or not storable";
        return false;
    }
    const size_t previous = existing == storage.values.end() ? 0 : key.size() + existing->second.second;
    if (existing == storage.values.end() && storage.values.size() >= kMaxKvpKeysPerResource) {
        error = "storage full (" + std::to_string(kMaxKvpKeysPerResource) + " keys)";
        return false;
    }
    if (storage.bytes - previous + key.size() + json.size() > kMaxKvpBytesPerResource) {
        error = "storage full (1 MiB)";
        return false;
    }
    storage.bytes = storage.bytes - previous + key.size() + json.size();
    storage.values[key] = {value, json.size()};
    storage.dirty = true;
    return true;
}

bool ResourceManager::KvpGet(size_t index, const std::string& key, ScriptValue& out) {
    const Storage& storage = LoadedStorage(index);
    const auto it = storage.values.find(key);
    if (it == storage.values.end()) {
        return false;
    }
    out = it->second.first;
    return true;
}

bool ResourceManager::KvpKeys(size_t index, const std::string& prefix, std::vector<std::string>& keys) {
    const Storage& storage = LoadedStorage(index);
    for (auto it = storage.values.lower_bound(prefix); it != storage.values.end(); ++it) {
        if (it->first.compare(0, prefix.size(), prefix) != 0) {
            break;
        }
        keys.push_back(it->first);
    }
    return true;
}

void ResourceManager::FlushStorage(size_t index) {
    Storage& storage = instances_[index].storage;
    if (!storage.dirty || dataDir_.empty()) {
        return;
    }
    const std::string& name = packages_[index].name;
    std::error_code ec;
    std::filesystem::create_directories(dataDir_, ec);
    const std::filesystem::path target = dataDir_ / (name + ".kvp");
    const std::filesystem::path temporary = dataDir_ / (name + ".kvp.tmp");
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        for (const auto& [key, entry] : storage.values) {
            std::string json;
            ScriptValueToJson(entry.first, json);
            out << key << ' ' << json << '\n';
        }
        if (!out.good()) {
            Log("event=resource-storage-write-failed resource=" + name + " path=" + temporary.u8string());
            return;
        }
    }
    std::filesystem::rename(temporary, target, ec);
    if (ec) {
        Log("event=resource-storage-write-failed resource=" + name + " error=" + ec.message());
        return;
    }
    storage.dirty = false;
    Log("event=resource-storage-saved resource=" + name + " keys=" + std::to_string(storage.values.size()) +
        " bytes=" + std::to_string(storage.bytes));
}

void ResourceManager::FlushStorage() {
    for (size_t i = 0; i < instances_.size(); ++i) {
        FlushStorage(i);
    }
}

ResourceRunState ResourceManager::State(const std::string& name) const {
    for (size_t i = 0; i < packages_.size() && i < instances_.size(); ++i) {
        if (packages_[i].name == name) {
            return instances_[i].state;
        }
    }
    return ResourceRunState::Unknown;
}

std::vector<std::pair<std::string, ResourceRunState>> ResourceManager::Status() const {
    std::vector<std::pair<std::string, ResourceRunState>> out;
    for (size_t i = 0; i < packages_.size() && i < instances_.size(); ++i) {
        out.emplace_back(packages_[i].name, instances_[i].state);
    }
    return out;
}

std::vector<ResourceEvent> ResourceManager::ClientStartEvents() const {
    std::vector<ResourceEvent> out;
    for (size_t i = 0; i < packages_.size() && i < instances_.size(); ++i) {
        if (instances_[i].state == ResourceRunState::Running && !packages_[i].clientSource.empty()) {
            ResourceEvent event;
            event.resource = packages_[i].name;
            event.kind = ResourceEventKind::Start;
            out.push_back(event);
        }
    }
    return out;
}

} // namespace prisonmp
