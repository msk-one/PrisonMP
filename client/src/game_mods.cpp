#include "game_mods.h"

#include "game_lua.h"
#include "prisonmp/game_signatures.h"
#include "prisonmp/mod_sync.h"
#include "prisonmp/workshop.h"

#include <MinHook.h>
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace prisonmp::game_mods {

namespace {

namespace fs = std::filesystem;

using ModScanFn = uint64_t(__fastcall*)(void* modSystem);
using StringAssignFn = void*(__fastcall*)(void* string, const char* data, size_t size);

constexpr uint32_t kModScanPrefsLea = 0x93;
// The reload after a scan, inside ModPlayNow.
constexpr uint32_t kReloadCacheLoad = 0x18;
constexpr uint32_t kReloadCacheClear = 0x1F;
constexpr uint32_t kReloadObjectLoad = 0x24;
constexpr uint32_t kReloadCalls[] = {0x31, 0x36, 0x3B, 0x40};
// NetworkMapLoad: mov rdi,[rip+app] at +0x34; cmp [rdi+disp32],r14 at +0x3B.
constexpr uint32_t kNetworkMapLoadApp = 0x34;
constexpr uint32_t kNetworkMapLoadMapOffset = 0x3E;
constexpr uint32_t kCloseMapAssignCall = 0x47;
// The scan waits this long without delivery progress before it goes on with
// the player's own mods (the server then refuses the session).
constexpr uint64_t kScanWaitIdleMs = 60000;
constexpr uint64_t kLaunchModeWaitMs = 15000;

ModScanFn g_modScan = nullptr;
bool g_hooked = false;
StringAssignFn g_assign = nullptr;
// The game's MSVC std::string holding the preferences "Mods" value.
void* g_prefsMods = nullptr;
fs::path g_modsDir;
fs::path g_cacheDir;

std::mutex g_logLock;
LogFn g_log = nullptr;
std::vector<std::string> g_pendingLog;

void Logf(const char* format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    std::lock_guard<std::mutex> guard(g_logLock);
    if (g_log != nullptr) {
        g_log(buffer);
    } else if (g_pendingLog.size() < 64) {
        g_pendingLog.emplace_back(buffer);
    }
}

enum class Delivery { Waiting, Ready, Failed };

struct Shared {
    std::mutex lock;
    std::condition_variable changed;
    bool launchKnown = false;
    bool multiplayer = false;
    Delivery delivery = Delivery::Waiting;
    uint64_t lastProgressMs = 0;
    ModManifest manifest;
    Sha256Digest setHash{};
    std::string error;
    // Set once the scan ran: whether it ran with a server set, and which.
    bool scanned = false;
    bool scannedWithSet = false;
    Sha256Digest scannedSet{};
    bool installed = false;
    // A server world is loaded (session accepted, not yet left): the set is
    // not switched under it.
    bool worldLoaded = false;
    // The game asked to join since the last world: a delivered set that the
    // game is not running is switched in for it.
    bool joinRequested = false;
    // The current transport's set is complete in the cache (manifest kept).
    bool delivered = false;
    // Reported active and switched in before the server's world is read.
    bool switchArmed = false;
    // A server world was left: own mods come back at the next map close.
    bool restoreDue = false;
    // The report for the current transport.
    bool reportPending = false;
    ModsInstalled report;
};

Shared g_shared;
std::unique_ptr<ModReceiver> g_receiver;  // network thread only
// The scan's ModSystem, kept from the first scan for rescans.
std::atomic<void*> g_modSystem{nullptr};

using ReloadArgFn = void(__fastcall*)(void* self);
using ReloadFn = void(__fastcall*)();
// Resolved from ModPlayNow; null when its bytes differ (no runtime rescan).
void** g_reloadCache = nullptr;
ReloadArgFn g_reloadClear = nullptr;
void** g_reloadObject = nullptr;
ReloadFn g_reloadSteps[4] = {};
// The app global and its map pointer offset, read from NetworkMapLoad.
void** g_app = nullptr;
uint32_t g_appMapOffset = 0;
using NetworkMapLoadFn = void(__fastcall*)(void*, void*, void*, void*);
NetworkMapLoadFn g_networkMapLoad = nullptr;

// The reload's map step (save to temp-file.prison, LoadMap it back) closes
// and rebuilds the current map itself; CloseMap inside it is not a leave the
// proxy acts on. Game thread only.
using MapReloadFn = void(__fastcall*)(void*, void*, void*, void*);
MapReloadFn g_mapReload = nullptr;
int g_mapReloadDepth = 0;

void __fastcall MapReloadHook(void* a, void* b, void* c, void* d) {
    ++g_mapReloadDepth;
    g_mapReload(a, b, c, d);
    --g_mapReloadDepth;
}

// Workshop files fetched off the network thread; the thread owns a share.
struct WorkshopJob {
    std::atomic<bool> done{false};
    Sha256Digest set{};
    WorkshopFetch result;
};
std::shared_ptr<WorkshopJob> g_workshopJob;  // network thread only

uint64_t NowMs() {
    return GetTickCount64();
}

bool MatchesAt(const uint8_t* address, const char* pattern) {
    const char* cursor = pattern;
    size_t i = 0;
    while (*cursor) {
        while (*cursor == ' ') {
            ++cursor;
        }
        if (!*cursor) {
            break;
        }
        if (*cursor == '?') {
            ++cursor;
        } else {
            unsigned value = 0;
            if (sscanf_s(cursor, "%2x", &value) != 1 || address[i] != static_cast<uint8_t>(value)) {
                return false;
            }
            cursor += 2;
        }
        ++i;
    }
    return i != 0;
}

const SignatureSpec* Spec(std::string_view name) {
    for (const SignatureSpec& spec : kSignatureSpecs) {
        if (name == spec.name) {
            return &spec;
        }
    }
    return nullptr;
}

uint8_t* RelativeTarget(uint8_t* instruction, size_t opcodeBytes) {
    int32_t displacement = 0;
    std::memcpy(&displacement, instruction + opcodeBytes, sizeof(displacement));
    return instruction + opcodeBytes + 4 + displacement;
}

fs::path LocalAppData() {
    PWSTR path = nullptr;
    fs::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path))) {
        result = path;
    }
    CoTaskMemFree(path);
    return result;
}

std::string ReadGameString(const void* string) {
    const auto* bytes = static_cast<const uint8_t*>(string);
    size_t size = 0;
    size_t capacity = 0;
    std::memcpy(&size, bytes + 0x10, sizeof(size));
    std::memcpy(&capacity, bytes + 0x18, sizeof(capacity));
    const char* data = nullptr;
    if (capacity >= 16) {
        std::memcpy(&data, bytes, sizeof(data));
    } else {
        data = reinterpret_cast<const char*>(bytes);
    }
    return std::string(data, size);
}

// Places the set and runs the scan with "Mods" naming the set's mods, then
// puts the player's list back. False when the set could not be placed (the
// scan has not run).
bool ScanWithSet(void* modSystem, const ModManifest& manifest, uint64_t& result, size_t& ownMods,
                 std::string& error) {
    if (!InstallModSet(manifest, g_cacheDir, g_modsDir, error)) {
        return false;
    }
    const std::string list = ModEnabledList(manifest);
    const std::string own = ReadGameString(g_prefsMods);
    g_assign(g_prefsMods, list.data(), list.size());
    result = g_modScan(modSystem);
    g_assign(g_prefsMods, own.data(), own.size());
    ownMods = own.empty() ? size_t{0} : static_cast<size_t>(std::count(own.begin(), own.end(), ',') + 1);
    return true;
}

uint64_t __fastcall ModScanHook(void* modSystem) {
    g_modSystem.store(modSystem);
    std::string error;
    {
        std::unique_lock<std::mutex> lock(g_shared.lock);
        if (g_shared.scanned) {
            // The game's own rescan (its mods menu). Under a server world the
            // server's set stays; otherwise the player's list runs, with our
            // folders out of the way, and a later join switches back.
            if (g_shared.worldLoaded && g_shared.scannedWithSet && g_shared.delivered &&
                g_shared.scannedSet == g_shared.setHash) {
                const ModManifest manifest = g_shared.manifest;
                lock.unlock();
                uint64_t result = 0;
                size_t ownMods = 0;
                if (ScanWithSet(modSystem, manifest, result, ownMods, error)) {
                    Logf("event=mods-game-rescan kept=server-set");
                    return result;
                }
                Logf("event=mods-install-failed error=%s", error.c_str());
                lock.lock();
            }
            g_shared.scannedWithSet = false;
            g_shared.installed = false;
            lock.unlock();
            if (!RestoreModFolders(g_modsDir, error)) {
                Logf("event=mods-restore-failed error=%s", error.c_str());
            }
            Logf("event=mods-game-rescan kept=own-mods");
            return g_modScan(modSystem);
        }
    }
    if (!RestoreModFolders(g_modsDir, error)) {
        Logf("event=mods-restore-failed error=%s", error.c_str());
    }
    std::unique_lock<std::mutex> lock(g_shared.lock);
    const uint64_t waitStart = NowMs();
    while (!g_shared.launchKnown && NowMs() - waitStart < kLaunchModeWaitMs) {
        g_shared.changed.wait_for(lock, std::chrono::milliseconds(50));
    }
    if (!g_shared.multiplayer) {
        lock.unlock();
        return g_modScan(modSystem);
    }
    if (g_shared.lastProgressMs == 0) {
        g_shared.lastProgressMs = waitStart;
    }
    Logf("event=mod-scan-waiting");
    while (g_shared.delivery == Delivery::Waiting && NowMs() - g_shared.lastProgressMs < kScanWaitIdleMs) {
        g_shared.changed.wait_for(lock, std::chrono::milliseconds(250));
    }
    g_shared.scanned = true;
    if (g_shared.delivery != Delivery::Ready) {
        const bool failed = g_shared.delivery == Delivery::Failed;
        Logf("event=mod-scan-without-server-set reason=%s waited-ms=%llu",
             failed ? g_shared.error.c_str() : "timeout", static_cast<unsigned long long>(NowMs() - waitStart));
        if (failed) {
            g_shared.report = ModsInstalled{};
            g_shared.report.setHash = g_shared.setHash;
            g_shared.report.status = ModsStatus::Failed;
            g_shared.report.detail = g_shared.error.substr(0, kMaxModStatusDetailBytes);
            g_shared.reportPending = true;
        }
        lock.unlock();
        return g_modScan(modSystem);
    }
    const ModManifest manifest = g_shared.manifest;
    const Sha256Digest setHash = g_shared.setHash;
    lock.unlock();

    const uint64_t installStart = NowMs();
    ModsInstalled report;
    report.setHash = setHash;
    uint64_t result = 0;
    size_t ownMods = 0;
    if (!ScanWithSet(modSystem, manifest, result, ownMods, error)) {
        Logf("event=mods-install-failed error=%s", error.c_str());
        report.status = ModsStatus::Failed;
        report.detail = error.substr(0, kMaxModStatusDetailBytes);
        result = g_modScan(modSystem);
    } else {
        report.status = ModsStatus::Active;
        Logf("event=mods-scanned mods=%zu list=\"%s\" own-mods=%zu wait-ms=%llu install-ms=%llu tid=%lu",
             manifest.mods.size(), ModEnabledList(manifest).c_str(), ownMods,
             static_cast<unsigned long long>(installStart - waitStart),
             static_cast<unsigned long long>(NowMs() - installStart), GetCurrentThreadId());
    }
    lock.lock();
    g_shared.installed = report.status == ModsStatus::Active;
    g_shared.scannedWithSet = g_shared.installed;
    g_shared.scannedSet = setHash;
    g_shared.report = report;
    g_shared.reportPending = true;
    return result;
}

void Fail(const std::string& error) {
    Logf("event=mod-download-failed error=%s", error.c_str());
    std::lock_guard<std::mutex> guard(g_shared.lock);
    if (!g_shared.scanned) {
        g_shared.delivery = Delivery::Failed;
        g_shared.error = error;
        g_shared.changed.notify_all();
    } else {
        g_shared.report = ModsInstalled{};
        g_shared.report.setHash = g_shared.setHash;
        g_shared.report.status = ModsStatus::Failed;
        g_shared.report.detail = error.substr(0, kMaxModStatusDetailBytes);
        g_shared.reportPending = true;
    }
}

// After the startup scan, with the set delivered (lock held): report it
// active when the game runs it, refuse under a loaded world, arm it for the
// server's world once the game asks to join, and otherwise wait for that.
void DecideLocked() {
    ModSwitchState state;
    state.delivered = g_shared.delivered;
    state.setRunning = g_shared.scannedWithSet && g_shared.scannedSet == g_shared.setHash;
    state.worldLoaded = g_shared.worldLoaded;
    state.canRescan = g_modSystem.load() != nullptr && g_reloadClear != nullptr;
    state.joinRequested = g_shared.joinRequested;
    ModsInstalled report;
    report.setHash = g_shared.setHash;
    switch (DecideModSwitch(state)) {
    case ModSwitch::Wait:
        return;
    case ModSwitch::SwitchBeforeWorld:
        // The set is complete in the cache; it goes in before the server's
        // world is read, which the server only sends after this report.
        g_shared.switchArmed = true;
        Logf("event=mods-switch-armed");
        report.status = ModsStatus::Active;
        break;
    case ModSwitch::ReportActive:
        g_shared.switchArmed = false;
        report.status = ModsStatus::Active;
        break;
    case ModSwitch::RestartRequired:
        // Everything the decision came from, for the log a player sends in.
        Logf("event=mods-restart-required world-loaded=%d scanned-with-set=%d same-set=%d installed=%d can-rescan=%d "
             "join-requested=%d mods=%zu",
             state.worldLoaded ? 1 : 0, g_shared.scannedWithSet ? 1 : 0,
             g_shared.scannedSet == g_shared.setHash ? 1 : 0, g_shared.installed ? 1 : 0, state.canRescan ? 1 : 0,
             state.joinRequested ? 1 : 0, g_shared.manifest.mods.size());
        report.status = ModsStatus::RestartRequired;
        report.detail = state.worldLoaded ? "a server world with other mods is loaded"
                                          : "the game scanned its mods before the server's set arrived";
        break;
    }
    g_shared.report = report;
    g_shared.reportPending = true;
}

// The cache holds the whole set: hand it to a waiting scan, or decide at
// once when the scan already ran (a reconnect, or a scan that gave up).
void OnDeliveryComplete() {
    const ModReceiver& receiver = *g_receiver;
    Logf("event=mods-downloaded files=%zu bytes=%llu", receiver.ReceivedFiles(),
         static_cast<unsigned long long>(receiver.ReceivedBytes()));
    std::lock_guard<std::mutex> guard(g_shared.lock);
    g_shared.setHash = receiver.SetHash();
    g_shared.manifest = receiver.Manifest();
    g_shared.delivered = true;
    if (!g_shared.scanned) {
        g_shared.delivery = Delivery::Ready;
        g_shared.changed.notify_all();
        return;
    }
    DecideLocked();
}

// Once the manifest is in: files from Steam's CDN first (on a worker
// thread, polled from the network thread), then requests to the server for
// the rest.
void StartRequests(const SendFn& send) {
    const ModManifest& manifest = g_receiver->Manifest();
    std::error_code ec;
    const bool workshop = std::any_of(manifest.mods.begin(), manifest.mods.end(), [&ec](const ModEntry& mod) {
        return !mod.workshopUrl.empty() &&
               std::any_of(mod.files.begin(), mod.files.end(), [&ec](const ModFile& file) {
                   return !fs::exists(ModCachePath(g_cacheDir, file.hash), ec);
               });
    });
    size_t workshopFiles = 0;
    if (workshop) {
        if (g_workshopJob && g_workshopJob->done.load() && g_workshopJob->set != g_receiver->SetHash()) {
            g_workshopJob.reset();
        }
        if (!g_workshopJob) {
            auto job = std::make_shared<WorkshopJob>();
            job->set = g_receiver->SetHash();
            g_workshopJob = job;
            std::thread([job, manifest, cache = g_cacheDir] {
                FetchWorkshopFiles(manifest, cache, SteamWorkshopSource(), job->result);
                job->done.store(true);
            }).detach();
            Logf("event=mod-workshop-started");
            return;
        }
        {
            std::lock_guard<std::mutex> guard(g_shared.lock);
            g_shared.lastProgressMs = NowMs();
        }
        if (!g_workshopJob->done.load() || g_workshopJob->set != g_receiver->SetHash()) {
            return;
        }
        for (const std::string& line : g_workshopJob->result.log) {
            Logf("%s", line.c_str());
        }
        workshopFiles = g_workshopJob->result.imported.files;
        g_workshopJob.reset();
    }
    const std::vector<ModFileRequest> requests = g_receiver->StartRequests();
    Logf("event=mod-manifest-received mods=%zu bytes=%llu missing=%zu missing-bytes=%llu workshop-files=%zu "
         "list=\"%s\"",
         manifest.mods.size(), static_cast<unsigned long long>(ModSetBytes(manifest)), g_receiver->MissingFiles(),
         static_cast<unsigned long long>(g_receiver->MissingBytes()), workshopFiles,
         ModEnabledList(manifest).c_str());
    for (const ModFileRequest& request : requests) {
        send(EncodeModFileRequest(request));
    }
    if (g_receiver->Complete()) {
        OnDeliveryComplete();
    }
}

} // namespace

void OnSessionAccepted() {
    std::lock_guard<std::mutex> guard(g_shared.lock);
    g_shared.worldLoaded = true;
    g_shared.joinRequested = false;
    g_shared.restoreDue = false;
}

void BeforeJoin() {
    std::lock_guard<std::mutex> guard(g_shared.lock);
    if (!g_shared.scanned) {
        return;
    }
    g_shared.joinRequested = true;
    DecideLocked();
}

void OnWorldLeft() {
    std::lock_guard<std::mutex> guard(g_shared.lock);
    if (!g_shared.worldLoaded) {
        return;
    }
    g_shared.worldLoaded = false;
    g_shared.joinRequested = false;
    g_shared.switchArmed = false;
    if (g_shared.scannedWithSet && g_reloadClear != nullptr) {
        g_shared.restoreDue = true;
        Logf("event=mods-restore-due");
    }
}

bool ServerSetInPlace() {
    std::lock_guard<std::mutex> guard(g_shared.lock);
    return g_shared.scannedWithSet || g_shared.switchArmed;
}

bool InGameReload() {
    return g_mapReloadDepth > 0;
}

bool MapLoaded() {
    return g_app != nullptr && *g_app != nullptr &&
           *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(*g_app) + g_appMapOffset) != nullptr;
}

namespace {

// What the game runs after its own rescans (mods menu OK, Play Now): drops
// cached data, then reloads language, sprites and data, which needs a loaded
// map. Its last step saves the map to saves/temp-file.prison and loads it
// back; it is left out here, where the game closes the map right after.
void ReloadGameData() {
    g_reloadClear(*g_reloadCache);
    void* object = *g_reloadObject;
    auto** table = *static_cast<void***>(object);
    reinterpret_cast<ReloadArgFn>(table[0x58 / sizeof(void*)])(object);
    for (size_t i = 0; i + 1 < std::size(g_reloadSteps); ++i) {
        g_reloadSteps[i]();
    }
}

void SwitchToServerSet() {
    ModManifest manifest;
    Sha256Digest setHash{};
    {
        std::lock_guard<std::mutex> guard(g_shared.lock);
        if (!g_shared.switchArmed) {
            return;
        }
        g_shared.switchArmed = false;
        manifest = g_shared.manifest;
        setHash = g_shared.setHash;
    }
    const uint64_t start = NowMs();
    std::string error;
    bool switched = false;
    if (!MapLoaded()) {
        error = "no map loaded for the reload";
    } else {
        if (!RestoreModFolders(g_modsDir, error)) {
            Logf("event=mods-restore-failed error=%s", error.c_str());
        }
        uint64_t result = 0;
        size_t ownMods = 0;
        switched = ScanWithSet(g_modSystem.load(), manifest, result, ownMods, error);
        if (switched) {
            ReloadGameData();
            Logf("event=mods-switched mods=%zu list=\"%s\" own-mods=%zu ms=%llu tid=%lu", manifest.mods.size(),
                 ModEnabledList(manifest).c_str(), ownMods, static_cast<unsigned long long>(NowMs() - start),
                 GetCurrentThreadId());
        }
    }
    if (!switched) {
        Logf("event=mods-switch-failed error=%s", error.c_str());
    }
    std::lock_guard<std::mutex> guard(g_shared.lock);
    g_shared.installed = g_shared.installed || switched;
    g_shared.scannedWithSet = switched;
    g_shared.scannedSet = setHash;
    if (!switched) {
        // Reported active when armed: the server now drops the session.
        g_shared.report = ModsInstalled{};
        g_shared.report.setHash = setHash;
        g_shared.report.status = ModsStatus::Failed;
        g_shared.report.detail = error.substr(0, kMaxModStatusDetailBytes);
        g_shared.reportPending = true;
    }
}

void __fastcall NetworkMapLoadHook(void* a, void* b, void* c, void* d) {
    if (g_mapReloadDepth == 0) {
        SwitchToServerSet();
    }
    g_networkMapLoad(a, b, c, d);
}

} // namespace

void BeforeMapClose(bool sessionWorld) {
    if (g_mapReloadDepth > 0) {
        // The game's own mods reload (Play Now) is rebuilding this map; the
        // player's mods come back at the next map instead.
        return;
    }
    {
        std::lock_guard<std::mutex> guard(g_shared.lock);
        const bool leaving = sessionWorld && g_shared.worldLoaded && g_shared.scannedWithSet;
        if (!(leaving || g_shared.restoreDue) || g_reloadClear == nullptr || !MapLoaded()) {
            return;
        }
        g_shared.restoreDue = false;
        g_shared.scannedWithSet = false;
    }
    // Back to the player's own mods: our folders go, theirs return, and the
    // scan reads their own "Mods" list.
    const uint64_t start = NowMs();
    std::string error;
    if (!RestoreModFolders(g_modsDir, error)) {
        Logf("event=mods-restore-failed error=%s", error.c_str());
    }
    g_modScan(g_modSystem.load());
    ReloadGameData();
    {
        std::lock_guard<std::mutex> guard(g_shared.lock);
        g_shared.installed = false;
    }
    Logf("event=mods-restored own-mods=%s ms=%llu tid=%lu", ReadGameString(g_prefsMods).empty() ? "none" : "listed",
         static_cast<unsigned long long>(NowMs() - start), GetCurrentThreadId());
}

bool InstallEarly() {
    const auto* scanSpec = Spec("ModScan");
    const auto* closeSpec = Spec("CloseMap");
    auto* module = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    if (scanSpec == nullptr || closeSpec == nullptr || module == nullptr) {
        return false;
    }
    uint8_t* scan = module + scanSpec->expectedRva;
    uint8_t* close = module + closeSpec->expectedRva;
    if (!MatchesAt(scan, scanSpec->pattern) || !MatchesAt(close, closeSpec->pattern) ||
        scan[kModScanPrefsLea] != 0x48 || scan[kModScanPrefsLea + 1] != 0x8D ||
        scan[kModScanPrefsLea + 2] != 0x0D || scan[kModScanPrefsLea + 7] != 0xE8 ||
        close[kCloseMapAssignCall] != 0xE8) {
        Logf("event=mod-sync-unavailable reason=signature");
        return false;
    }
    g_prefsMods = RelativeTarget(scan + kModScanPrefsLea, 3);
    g_assign = reinterpret_cast<StringAssignFn>(RelativeTarget(close + kCloseMapAssignCall, 1));
    const fs::path local = LocalAppData();
    if (local.empty()) {
        Logf("event=mod-sync-unavailable reason=no-local-app-data");
        return false;
    }
    g_modsDir = local / L"Introversion" / L"Prison Architect" / L"mods";
    g_cacheDir = local / L"PrisonMP" / L"mod-cache";
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("event=mod-sync-unavailable reason=minhook-init status=%d", static_cast<int>(init));
        return false;
    }
    if (MH_CreateHook(scan, reinterpret_cast<void*>(&ModScanHook), reinterpret_cast<void**>(&g_modScan)) != MH_OK ||
        MH_EnableHook(scan) != MH_OK) {
        Logf("event=mod-sync-unavailable reason=hook");
        return false;
    }
    g_hooked = true;
    const auto* playSpec = Spec("ModPlayNow");
    uint8_t* play = playSpec != nullptr ? module + playSpec->expectedRva : nullptr;
    if (play != nullptr && MatchesAt(play, playSpec->pattern)) {
        g_reloadCache = reinterpret_cast<void**>(RelativeTarget(play + kReloadCacheLoad, 3));
        g_reloadObject = reinterpret_cast<void**>(RelativeTarget(play + kReloadObjectLoad, 3));
        g_reloadClear = reinterpret_cast<ReloadArgFn>(RelativeTarget(play + kReloadCacheClear, 1));
        for (size_t i = 0; i < 4; ++i) {
            g_reloadSteps[i] = reinterpret_cast<ReloadFn>(RelativeTarget(play + kReloadCalls[i], 1));
        }
        void* mapStep = reinterpret_cast<void*>(g_reloadSteps[3]);
        const auto* loadSpec = Spec("NetworkMapLoad");
        uint8_t* load = loadSpec != nullptr ? module + loadSpec->expectedRva : nullptr;
        if (load == nullptr || !MatchesAt(load, loadSpec->pattern)) {
            Logf("event=mod-rescan-unavailable reason=network-map-load");
            g_reloadClear = nullptr;
        } else {
            g_app = reinterpret_cast<void**>(RelativeTarget(load + kNetworkMapLoadApp, 3));
            std::memcpy(&g_appMapOffset, load + kNetworkMapLoadMapOffset, sizeof(g_appMapOffset));
            if (MH_CreateHook(mapStep, reinterpret_cast<void*>(&MapReloadHook),
                              reinterpret_cast<void**>(&g_mapReload)) != MH_OK ||
                MH_EnableHook(mapStep) != MH_OK ||
                MH_CreateHook(load, reinterpret_cast<void*>(&NetworkMapLoadHook),
                              reinterpret_cast<void**>(&g_networkMapLoad)) != MH_OK ||
                MH_EnableHook(load) != MH_OK) {
                Logf("event=mod-rescan-unavailable reason=hook");
                g_reloadClear = nullptr;
            }
        }
    } else {
        Logf("event=mod-rescan-unavailable reason=signature");
    }
    Logf("event=mod-sync-armed rescan=%d", g_reloadClear != nullptr ? 1 : 0);
    return true;
}

bool Hooked() {
    return g_hooked;
}

bool HookedEarly(std::string_view name) {
    return (name == "ModScan" && g_hooked) || (name == "NetworkMapLoad" && g_networkMapLoad != nullptr);
}

void Abandon(const char* reason) {
    Logf("event=mod-sync-abandoned reason=%s", reason);
    std::lock_guard<std::mutex> guard(g_shared.lock);
    g_shared.launchKnown = true;
    g_shared.multiplayer = false;
    g_shared.delivery = Delivery::Failed;
    g_shared.error = std::string("proxy stopped: ") + reason;
    g_shared.changed.notify_all();
}

void StopWaiting(const char* reason) {
    std::lock_guard<std::mutex> guard(g_shared.lock);
    if (g_shared.scanned || g_shared.delivery != Delivery::Waiting) {
        return;
    }
    g_shared.delivery = Delivery::Failed;
    g_shared.error = reason;
    g_shared.changed.notify_all();
}

void SetLaunchMode(bool multiplayer) {
    std::lock_guard<std::mutex> guard(g_shared.lock);
    g_shared.launchKnown = true;
    g_shared.multiplayer = multiplayer;
    g_shared.changed.notify_all();
}

void SetLogger(LogFn log) {
    std::lock_guard<std::mutex> guard(g_logLock);
    g_log = log;
    for (const std::string& line : g_pendingLog) {
        log(line.c_str());
    }
    g_pendingLog.clear();
}

void OnTransportConnected() {
    g_receiver = std::make_unique<ModReceiver>(g_cacheDir);
    std::lock_guard<std::mutex> guard(g_shared.lock);
    g_shared.reportPending = false;
    g_shared.delivered = false;
    g_shared.lastProgressMs = NowMs();
}

void OnManifestChunk(const ModManifestChunk& chunk, const SendFn& send) {
    if (!g_receiver || g_cacheDir.empty()) {
        return;
    }
    std::string error;
    if (!g_receiver->OnManifestChunk(chunk, error)) {
        Fail(error);
        return;
    }
    {
        std::lock_guard<std::mutex> guard(g_shared.lock);
        g_shared.lastProgressMs = NowMs();
    }
    if (g_receiver->HaveManifest()) {
        StartRequests(send);
    }
}

void OnFileChunk(const ModFileChunk& chunk, const SendFn& send) {
    (void)send;
    if (!g_receiver) {
        return;
    }
    std::string error;
    if (!g_receiver->OnFileChunk(chunk, error)) {
        Fail(error);
        return;
    }
    {
        std::lock_guard<std::mutex> guard(g_shared.lock);
        g_shared.lastProgressMs = NowMs();
    }
    if (g_receiver->Complete()) {
        OnDeliveryComplete();
    }
}

void Poll(bool helloAccepted, const SendFn& send) {
    if (!helloAccepted) {
        return;
    }
    if (g_receiver && g_receiver->HaveManifest() && !g_receiver->Requested()) {
        StartRequests(send);
    }
    ModsInstalled report;
    {
        std::lock_guard<std::mutex> guard(g_shared.lock);
        if (!g_shared.reportPending) {
            return;
        }
        g_shared.reportPending = false;
        report = g_shared.report;
    }
    send(EncodeModsInstalled(report));
    static constexpr const char* kStatus[] = {"active", "restart", "failed"};
    Logf("event=mods-reported status=%s", kStatus[static_cast<size_t>(report.status)]);
}

void RestoreOnExit() {
    bool installed = false;
    {
        std::lock_guard<std::mutex> guard(g_shared.lock);
        installed = g_shared.installed;
    }
    if (installed) {
        std::string error;
        RestoreModFolders(g_modsDir, error);
    }
}

} // namespace prisonmp::game_mods
