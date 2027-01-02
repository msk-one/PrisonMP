#include <windows.h>
#include <bcrypt.h>
#include <MinHook.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <queue>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <condition_variable>
#include <mutex>
#include <optional>

#include <enet/enet.h>
#include "chat_model.h"
#include "prisonmp/access_control.h"
#include "prisonmp/command_help.h"
#include "game_lua.h"
#include "game_menu.h"
#include "chat_overlay.h"
#include "ui_overlay.h"
#include "lab_control.h"
#include "nui_bridge.h"
#include "game_orders.h"
#include "game_research.h"
#include "game_view.h"
#include "game_watch.h"
#include "game_mods.h"
#include "game_resources.h"
#include "game_interface.h"
#include "game_runtime.h"
#include "game_session.h"
#include "game_snapshot.h"
#include "speed_strip.h"
#include "prisonmp/stock_rpc_policy.h"
#include "required_signatures.h"
#include "prisonmp/dlc.h"
#include "prisonmp/game_signatures.h"
#include "prisonmp/log_time.h"
#include "prisonmp/protocol.h"
#include "prisonmp/script_json.h"
#include "prisonmp/repeat_filter.h"
#include "prisonmp/simulator_eval.h"
#include "prisonmp/stock_save.h"
#include "prisonmp/version.h"
#include "prisonmp/version_notice.h"
#include "connection_notice.h"
#include "prisonmp/world_directory.h"

// Compile-time half of the wiring/signature regression gate (the unit test
// game_session_required_signatures_present is the runtime half): the proxy
// wiring below resolves every name in kRequiredSignatureNames, so a missing
// pinned entry must fail the build, not just startup.
static_assert(prisonmp::RequiredSignaturesPresent(), "proxy wiring requires a signature missing from kSignatureSpecs");

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(linker, "/export:POPS_GenerateGUID=pops_api_original.POPS_GenerateGUID")
#pragma comment(linker, "/export:POPS_LegalGetDocument=pops_api_original.POPS_LegalGetDocument")
#pragma comment(linker, "/export:POPS_Initialize=pops_api_original.POPS_Initialize")
#pragma comment(linker, "/export:POPS_AutoStandardTelemetryEnable=pops_api_original.POPS_AutoStandardTelemetryEnable")
#pragma comment(linker, "/export:POPS_AccountLogInWithAuthToken=pops_api_original.POPS_AccountLogInWithAuthToken")
#pragma comment(linker, "/export:POPS_RunCallbacks=pops_api_original.POPS_RunCallbacks")
#pragma comment(linker, "/export:POPS_Shutdown=pops_api_original.POPS_Shutdown")
#pragma comment(linker, "/export:POPS_LegalGetDocumentsList=pops_api_original.POPS_LegalGetDocumentsList")

namespace {

std::atomic<bool> g_stop = false;

class AsyncLogger {
public:
    // Traces go to PRISONMP_TRACE_DIR when set, else to
    // %LOCALAPPDATA%\PrisonMP\logs. A missing directory only loses the trace.
    AsyncLogger() {
        const auto env = [](const wchar_t* name) {
            wchar_t buffer[MAX_PATH];
            const DWORD size = GetEnvironmentVariableW(name, buffer, MAX_PATH);
            return size > 0 && size < MAX_PATH ? std::wstring(buffer, size) : std::wstring();
        };
        std::filesystem::path dir = env(L"PRISONMP_TRACE_DIR");
        if (dir.empty() && !env(L"LOCALAPPDATA").empty()) {
            dir = std::filesystem::path(env(L"LOCALAPPDATA")) / L"PrisonMP" / L"logs";
        }
        std::error_code error;
        std::filesystem::create_directories(dir, error);
        const auto logName = "prisonmp-" + std::to_string(GetCurrentProcessId()) + ".log";
        file_.open(dir / logName, std::ios::trunc);
        worker_ = std::thread([this] { Run(); });
    }

    ~AsyncLogger() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    void Postf(const char* format, ...) {
        char buffer[4096];
        va_list args;
        va_start(args, format);
        vsnprintf(buffer, sizeof(buffer), format, args);
        va_end(args);
        try {
            {
                std::lock_guard lock(mutex_);
                lines_.emplace(prisonmp::LogLinePrefix() + buffer);
            }
            cv_.notify_one();
        } catch (...) {
        }
    }

private:
    void Run() {
        while (true) {
            std::queue<std::string> pending;
            {
                std::unique_lock lock(mutex_);
                cv_.wait_for(lock, std::chrono::milliseconds(100), [this] { return stop_ || !lines_.empty(); });
                pending.swap(lines_);
                if (stop_ && pending.empty()) {
                    break;
                }
            }
            while (!pending.empty()) {
                file_ << pending.front() << '\n';
                pending.pop();
            }
            file_.flush();
        }
    }

    std::ofstream file_;
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::queue<std::string> lines_;
    bool stop_ = false;
};

std::atomic<AsyncLogger*> g_logger = nullptr;

// Coordinated snapshot driver + its proxy-side evidence sources.
std::unique_ptr<prisonmp::GameSnapshotDriver> g_snapshotDriver;
std::atomic<uint64_t> g_receivedGameplay{0};   // gameplay msgs from the server
// Count and digest of the gameplay this transport received, compared against
// the server's in each sync probe. ENet worker only; reset per transport.
prisonmp::StreamDigest g_gameplayStream;
std::atomic<uint64_t> g_queuedStockSends{0};   // QueuedSend hook (game side)
std::atomic<uint64_t> g_actualStockSends{0};   // sends that reached the interface
prisonmp::OutboundGameplayQueue g_gameplayOutbound{4096, 16u << 20};

// RPC 96 GameSpeedChange (RPC<int>, docs/rpc-catalog.md): speed values travel
// as one stock custom integer through the receive dispatcher.
constexpr int kGameSpeedChangeRpcId = 96;
// PrisonMP's own control messages ride the stock custom RPC slot.
constexpr int32_t kCustomRpcId = 144;

void Postf(const char* format, ...) {
    auto* logger = g_logger.load();
    if (!logger) {
        return;
    }
    char buffer[4096];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    logger->Postf("%s", buffer);
}

void ModLog(const char* line) {
    Postf("%s", line);
}

// The joined server's id from HelloAccepted (network thread only).
prisonmp::Sha256Digest g_serverId{};
// This connection's join challenge from HelloAccepted (network thread only).
prisonmp::Sha256Digest g_joinChallenge{};
// The text of the server's last Disconnect ("kicked: REASON"), shown in the
// game's failure popup for a kick, a ban or another version.
std::mutex g_serverMessageLock;
std::string g_serverMessage;
prisonmp::DisconnectReason g_serverMessageReason = prisonmp::DisconnectReason::None;
// The server refused this game for good (RefusesForGood): the game says so
// once and does not connect again.
std::atomic<bool> g_refused{false};
// A server that refused this game's mods is not asked again by itself before
// this time: every such connection ends the same way, a second apart.
std::atomic<uint64_t> g_idleReconnectHoldUntilMs{0};
constexpr uint64_t kModRefusalHoldMs = 60000;
prisonmp::DisconnectReason g_refusedReason = prisonmp::DisconnectReason::None;
bool g_refusalShown = false;

// This PC's identity key, %LOCALAPPDATA%\PrisonMP\identity.key, created on
// first use; null when it cannot be read or made (the game then joins with
// no license identifier).
const prisonmp::IdentityKey* IdentityKey() {
    static bool loaded = false;
    static prisonmp::IdentityKey key{};
    static bool ok = false;
    if (!loaded) {
        loaded = true;
        wchar_t buffer[MAX_PATH];
        const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
        std::string error = "LOCALAPPDATA is not set";
        if (size > 0 && size < MAX_PATH) {
            const std::filesystem::path path =
                std::filesystem::path(std::wstring(buffer, size)) / L"PrisonMP" / L"identity.key";
            ok = prisonmp::LoadOrCreateSecret(path, key, error);
        }
        if (!ok) {
            Postf("event=identity-unavailable error=%s", error.c_str());
        }
    }
    return ok ? &key : nullptr;
}

prisonmp::ClientPlatform RunningPlatform() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll != nullptr && GetProcAddress(ntdll, "wine_get_version") != nullptr
               ? prisonmp::ClientPlatform::Wine
               : prisonmp::ClientPlatform::Windows;
}

// The game's DLC as Steam names them installed, the question the game itself
// asks Steam at its start. Null when Steam answered, else what was in the
// way, so the server reads "unknown" and not "none". The Hello goes out
// before the game has started Steam; the SessionRequest asks again.
const char* SteamDlc(uint16_t& mask) {
    using ClientFn = void*(__cdecl*)();
    using HandleFn = int32_t(__cdecl*)();
    using AppsFn = void*(__cdecl*)(void*, int32_t, int32_t, const char*);
    using InstalledFn = bool(__cdecl*)(void*, uint32_t);
    const HMODULE steam = GetModuleHandleW(L"steam_api64.dll");
    if (steam == nullptr) {
        return "no-steam-library";
    }
    const auto client = reinterpret_cast<ClientFn>(GetProcAddress(steam, "SteamClient"));
    const auto user = reinterpret_cast<HandleFn>(GetProcAddress(steam, "SteamAPI_GetHSteamUser"));
    const auto pipe = reinterpret_cast<HandleFn>(GetProcAddress(steam, "SteamAPI_GetHSteamPipe"));
    const auto apps = reinterpret_cast<AppsFn>(GetProcAddress(steam, "SteamAPI_ISteamClient_GetISteamApps"));
    const auto installed =
        reinterpret_cast<InstalledFn>(GetProcAddress(steam, "SteamAPI_ISteamApps_BIsDlcInstalled"));
    if (client == nullptr || user == nullptr || pipe == nullptr || apps == nullptr || installed == nullptr) {
        return "other-steam-library";
    }
    void* const steamClient = client();
    const int32_t steamPipe = pipe();
    if (steamClient == nullptr || steamPipe == 0) {
        return "steam-not-started";
    }
    void* const steamApps = apps(steamClient, user(), steamPipe, "STEAMAPPS_INTERFACE_VERSION008");
    if (steamApps == nullptr) {
        return "no-steam-apps";
    }
    uint16_t found = 0;
    for (const prisonmp::DlcInfo& dlc : prisonmp::KnownDlc()) {
        if (installed(steamApps, dlc.steamApp)) {
            found = static_cast<uint16_t>(found | (1u << dlc.bit));
        }
    }
    mask = found;
    return nullptr;
}

// Fills what a Hello and a SessionRequest say about the game's DLC.
void ReportDlc(const char* at, bool& known, uint16_t& dlc) {
    const char* const why = SteamDlc(dlc);
    known = why == nullptr;
    if (known) {
        Postf("event=dlc-report at=%s known=1 dlc=%s", at, prisonmp::DlcKeys(dlc).c_str());
    } else {
        dlc = 0;
        Postf("event=dlc-report at=%s known=0 why=%s", at, why);
    }
}

void SendControl(ENetPeer* peer, const std::vector<uint8_t>& encoded) {
    if (peer == nullptr || encoded.empty()) {
        return;
    }
    if (ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE)) {
        enet_peer_send(peer, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
    }
}

// ---------------------------------------------------------------------------
// Explicit standalone modes. No mode means: hooks stay passive, the stock
// launch path is untouched, and no custom ENet connection is made.
// ---------------------------------------------------------------------------

prisonmp::StandaloneOptions g_options;
prisonmp::GameRuntime g_runtime;
std::unique_ptr<prisonmp::GameSessionAdapter> g_adapter;
std::atomic<bool> g_beginJoinSubmitted = false;

struct PayloadSummary {
    uint64_t size = 0;
    uint64_t hash = 0;
    bool valid = false;
};

PayloadSummary SummarizePayload(const void* payload) {
    PayloadSummary result;
    __try {
        if (!payload) {
            return result;
        }
        const auto* base = static_cast<const uint8_t*>(payload);
        const uint64_t size = *reinterpret_cast<const uint64_t*>(base + 0x10);
        const uint64_t capacity = *reinterpret_cast<const uint64_t*>(base + 0x18);
        const uint8_t* bytes = capacity >= 16 ? *reinterpret_cast<const uint8_t* const*>(base) : base;
        if (size > 256ull * 1024ull * 1024ull || (!bytes && size != 0)) {
            return result;
        }
        const size_t sampleSize = static_cast<size_t>(std::min<uint64_t>(size, 64));
        uint64_t hash = 14695981039346656037ull;
        for (size_t i = 0; i < sampleSize; ++i) {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
        result.size = size;
        result.hash = hash;
        result.valid = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = PayloadSummary{};
    }
    return result;
}

struct OptionsSummary {
    int count = 0;
    int target0 = 0;
    std::array<int32_t, 8> targets{};
    int overrideValue = 0;
    bool valid = false;
};

OptionsSummary SummarizeOptions(const void* options) {
    OptionsSummary result;
    __try {
        if (!options) {
            return result;
        }
        const auto* base = static_cast<const uint8_t*>(options);
        result.count = *reinterpret_cast<const int*>(base);
        result.target0 = *reinterpret_cast<const int*>(base + 4);
        for (size_t i = 0; i < result.targets.size(); ++i) {
            result.targets[i] = *reinterpret_cast<const int*>(base + 4 + i * 4);
        }
        result.overrideValue = *reinterpret_cast<const int*>(base + 0x24);
        result.valid = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = OptionsSummary{};
    }
    return result;
}

std::string HashCurrentExecutable() {
    wchar_t pathBuffer[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, pathBuffer, MAX_PATH)) {
        return {};
    }
    std::ifstream file(std::filesystem::path(pathBuffer), std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const auto end = file.tellg();
    if (end <= 0) {
        return {};
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(end));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        return {};
    }

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hashHandle = nullptr;
    std::vector<uint8_t> object;
    uint8_t digest[32];
    uint32_t objectSize = 0;
    ULONG bytesRead = 0;
    std::string result;

    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        return {};
    }
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<uint8_t*>(&objectSize), sizeof(objectSize), &bytesRead, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return {};
    }
    object.resize(objectSize);
    if (BCryptCreateHash(algorithm, &hashHandle, object.data(), objectSize, nullptr, 0, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return {};
    }
    if (BCryptHashData(hashHandle, const_cast<uint8_t*>(bytes.data()), static_cast<uint32_t>(bytes.size()), 0) >= 0 &&
        BCryptFinishHash(hashHandle, digest, sizeof(digest), 0) >= 0) {
        static constexpr char digits[] = "0123456789ABCDEF";
        result.reserve(sizeof(digest) * 2);
        for (uint8_t byte : digest) {
            result.push_back(digits[byte >> 4]);
            result.push_back(digits[byte & 0xF]);
        }
    }
    BCryptDestroyHash(hashHandle);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return result;
}

struct Pattern {
    std::vector<uint8_t> bytes;
    std::vector<bool> wildcard;
};

Pattern ParsePattern(const char* text) {
    Pattern pattern;
    const char* cursor = text;
    while (*cursor) {
        while (*cursor == ' ') {
            ++cursor;
        }
        if (!*cursor) {
            break;
        }
        if (*cursor == '?') {
            pattern.bytes.push_back(0);
            pattern.wildcard.push_back(true);
            cursor += 1;
        } else {
            unsigned value = 0;
            if (sscanf_s(cursor, "%2x", &value) != 1) {
                break;
            }
            pattern.bytes.push_back(static_cast<uint8_t>(value));
            pattern.wildcard.push_back(false);
            cursor += 2;
        }
    }
    return pattern;
}

std::map<std::string, void*> g_addresses;

bool ResolveSignatures() {
    const auto module = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    if (!module) {
        Postf("error=no-module");
        return false;
    }
    const auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(module);
    const auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(module + dos->e_lfanew);
    const auto* section = IMAGE_FIRST_SECTION(nt);
    const uint8_t* text = nullptr;
    size_t textSize = 0;
    uint32_t textRva = 0;
    for (uint32_t i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (std::memcmp(section->Name, ".text", 5) == 0) {
            text = module + section->VirtualAddress;
            textSize = section->Misc.VirtualSize;
            textRva = section->VirtualAddress;
            break;
        }
    }
    if (!text) {
        Postf("error=no-text-section");
        return false;
    }

    for (const auto& spec : kSignatureSpecs) {
        // Hooked from DllMain after its bytes were checked at the pinned
        // address; its prologue is now MinHook's jump.
        if (prisonmp::game_mods::HookedEarly(spec.name)) {
            g_addresses[spec.name] = module + spec.expectedRva;
            Postf("event=signature-ok name=%s rva=0x%lx checked=before-hook", spec.name, spec.expectedRva);
            continue;
        }
        const Pattern pattern = ParsePattern(spec.pattern);
        std::vector<uint32_t> matches;
        if (pattern.bytes.empty()) {
            Postf("event=signature-invalid name=%s", spec.name);
            return false;
        }
        for (size_t offset = 0; offset + pattern.bytes.size() <= textSize; ++offset) {
            if (!pattern.wildcard[0] && text[offset] != pattern.bytes[0]) {
                continue;
            }
            size_t i = 0;
            for (; i < pattern.bytes.size(); ++i) {
                if (!pattern.wildcard[i] && text[offset + i] != pattern.bytes[i]) {
                    break;
                }
            }
            if (i == pattern.bytes.size()) {
                matches.push_back(textRva + static_cast<uint32_t>(offset));
            }
        }
        if (matches.size() != 1 || matches[0] != spec.expectedRva) {
            Postf("event=signature-rejected name=%s matches=%llu expected-rva=0x%lx", spec.name, static_cast<unsigned long long>(matches.size()), spec.expectedRva);
            return false;
        }
        const uint32_t rva = matches[0];
        g_addresses[spec.name] = module + rva;
        Postf("event=signature-ok name=%s rva=0x%lx", spec.name, rva);
    }
    return true;
}

using SendFn = void(__fastcall*)(void*, int, const void*, const void*);
using CustomEventFn = void(__fastcall*)(void*, int, uint8_t, const void*);
using TypedDispatchFn = void(__fastcall*)(void*, int, const void*);
using SaveCompressFn = void(__fastcall*)(void*, int, const void*);
using SaveChunkCountFn = void(__fastcall*)(void*, int, int, int);
using SaveReceiveFn = void(__fastcall*)(void*, int, const void*);
using SaveStateFn = void(__fastcall*)(void*, int);
// Static evidence (manager host 0x3C4230 / manager join 0x3C42F0) shows four
// arguments: (self, room, password, playerName). The earlier fifth argument
// was a mistaken reading of a caller-frame stack slot.
using JoinHostFn = void(__fastcall*)(void*, const void*, const void*, const void*);
using LeaveFn = void(__fastcall*)(void*, bool, bool);
using ManagerConstructorFn = void*(__fastcall*)(void*);
using RoomCallbackFn = void(__fastcall*)(void*, const prisonmp::StockRoomResult*);
using ManagerResetFn = void(__fastcall*)(void*);
using ManagerJoinTransitionFn = void(__fastcall*)(void*, const void*, const void*, const void*);
// PhotonInterfaceNew's constructor (0x1257C0), called by the network
// manager's constructor on the 0x370 bytes it allocated.
using InterfaceConstructorFn = void*(__fastcall*)(void*);

SendFn g_queuedSend = nullptr;
CustomEventFn g_customEvent = nullptr;
TypedDispatchFn g_typedDispatch = nullptr;
SaveCompressFn g_saveCompressSend = nullptr;
SaveChunkCountFn g_saveChunkCount = nullptr;
SaveReceiveFn g_saveReceive = nullptr;
SaveStateFn g_saveAck = nullptr;
using DecompressContinuationFn = void(__fastcall*)(void*, void*);
DecompressContinuationFn g_saveDecompressContinuation = nullptr;
SaveStateFn g_processingStarted = nullptr;
JoinHostFn g_join = nullptr;
JoinHostFn g_host = nullptr;
LeaveFn g_leave = nullptr;
ManagerConstructorFn g_managerConstructor = nullptr;
RoomCallbackFn g_roomJoinCallback = nullptr;
RoomCallbackFn g_roomStartCallback = nullptr;
ManagerResetFn g_managerReset = nullptr;
ManagerJoinTransitionFn g_managerJoinTransition = nullptr;
InterfaceConstructorFn g_interfaceConstructor = nullptr;
constexpr uintptr_t kCloseMapLeaveReturnOffset = 0x7E;
uintptr_t g_closeMapLeaveReturn = 0;
// The shutdown path's CloseMap call (0x3B1610, "[SteamWrapper] Shutting down
// SteamAPI"); every other caller builds a new map right after CloseMap.
constexpr uintptr_t kShutdownCloseMapCall = 0x3B161F;
uintptr_t g_closeMapShutdownReturn = 0;
// The attract screen behind the main menu loads one of the game's premade
// prisons by itself: a minute after the menu appears, then every half
// minute, and after a leave to the menu. This is its call of LoadMap
// (0x189340), in the function that picks the prison (0x204880). LoadMap
// closes the map before it reads the file, at kLoadMapCloseMapCall.
constexpr uintptr_t kAttractLoadMapCall = 0x204A03;
constexpr uintptr_t kLoadMap = 0x189340;
constexpr uintptr_t kLoadMapCloseMapCall = 0x1893C2;
uintptr_t g_attractLoadMapReturn = 0;
// The map closing right now is the attract screen's. Nobody left anything
// and nobody went on alone: the player is still looking at the menu.
std::atomic<bool> g_attractMapClose{false};
// Final checkpoint on a clean simulator quit: CloseMap (app, leave network)
// deletes the world at app+0x198 right after the stock Leave, so the hook
// builds, serializes and compresses the save on the game thread first, the
// way the stock FullSave builder and compression job do, uploads it and
// waits a bounded time for the server's ack before the close goes on.
using CloseMapFn = void(__fastcall*)(void*, bool);
CloseMapFn g_closeMap = nullptr;
struct StockSaveBuffer {
    int32_t size;
    void* data;
};
struct StockString {
    union {
        char buffer[16];
        char* pointer;
    };
    size_t size;
    size_t capacity;
};
struct FinalSaveCalls {
    void*(__fastcall* alloc)(size_t) = nullptr;
    void*(__fastcall* directoryConstruct)(void*) = nullptr;
    void(__fastcall* directoryDestruct)(void*) = nullptr;
    void(__fastcall* sizedFree)(void*, size_t) = nullptr;
    void(__fastcall* stringFree)(void*, void*, size_t) = nullptr;
    void(__fastcall* worldSave)(void*, void*, bool) = nullptr;
    void*(__fastcall* serialize)(void*, StockString*) = nullptr;
    StockSaveBuffer*(__fastcall* compress)(StockSaveBuffer*, StockString*) = nullptr;
    bool(__fastcall* contentOwned)(int32_t, int32_t) = nullptr;
    uint8_t** contentExcluded = nullptr;
};
FinalSaveCalls g_finalSave;
bool g_finalSaveResolved = false;
constexpr size_t kWorldOffsetInApp = 0x198;
constexpr size_t kStockDirectorySize = 0x80;
constexpr uint64_t kFinalCheckpointWaitMs = 20000;
std::mutex g_uploadLock;
std::vector<std::vector<uint8_t>> g_uploadOutbox;
std::atomic<uint32_t> g_uploadNextId = 0;
std::atomic<uint32_t> g_uploadAckId = 0;
std::atomic<bool> g_uploadAckSaved = false;
// Fixed game speed: the stock speed buttons and keys ask the authority check
// at their pinned site and return to site + offset; see
// ManagerIsAuthorityHook.
struct SpeedControlSite {
    const char* name;
    uintptr_t returnOffset;
};
constexpr std::array<SpeedControlSite, 4> kSpeedControlSites{{
    {"SpeedButtonAuthorityCheck", 0x14},
    {"SpeedKeyAuthorityCheck", 0x14},
    {"PauseKeyAuthorityCheck", 0x0D},
    {"ResumeKeyAuthorityCheck", 0x14},
}};
std::array<uintptr_t, kSpeedControlSites.size()> g_speedControlReturns{};
// Where the drawing of an idle speed button asks the same check whether the
// button may light up under the mouse.
uintptr_t g_buttonLightReturn = 0;

using DebugLogFn = void(__cdecl*)(const char*, ...);
using RpcStringConstructorFn = void*(__fastcall*)(void*, int, void*, std::function<void(int, std::string)>*);

DebugLogFn g_debugLog = nullptr;
// The game's debug print behind the hook below.
DebugLogFn g_debugLogOriginal = nullptr;
prisonmp::RepeatFilter g_debugLogRepeats;
std::mutex g_debugLogRepeatsMutex;
// PrisonMP's own network interface, built in place of the game's in a
// PrisonMP session. Every message into the game goes through it.
std::atomic<prisonmp::PrisonMPInterface*> g_interface = nullptr;
std::atomic<bool> g_customRpcRegistered = false;
std::atomic<bool> g_enetAccepted = false;
std::atomic<ENetPeer*> g_serverPeer = nullptr;
std::atomic<uint16_t> g_stockActorId = 0;
// Set when a server that serves its own world elects this game its simulator
// (RoleChanged to Host): from then on this game is the stock authority.
std::atomic<bool> g_localAuthority = false;
std::atomic<bool> g_standaloneForwardingReady = false;

bool LocalIsAuthority() {
    return g_localAuthority.load();
}
std::atomic<uint8_t> g_stockRole = static_cast<uint8_t>(prisonmp::StockRole::Unknown);
void* g_customRpc = nullptr;

std::string EncodeGameString(const std::string& value) {
    std::string encoded;
    if (value.empty()) {
        encoded.push_back(0);
        return encoded;
    }
    uint64_t remaining = value.size();
    uint8_t width = 0;
    while (remaining != 0) {
        ++width;
        remaining >>= 8;
    }
    encoded.push_back(static_cast<char>(0x11 + width));
    uint64_t length = value.size();
    for (uint8_t i = 0; i < width; ++i) {
        encoded.push_back(static_cast<char>((length >> (i * 8)) & 0xFF));
    }
    encoded.append(value);
    return encoded;
}

// Binary control payloads go through the stock custom RPC 144 path from
// sender 0 via the receive dispatcher; the dispatcher marshals wrong-thread
// calls onto the game thread itself. Payload bytes are never logged.
void SubmitGameControl(const std::vector<uint8_t>& bytes) {
    prisonmp::PrisonMPInterface* iface = g_interface.load();
    if (!iface) {
        Postf("event=control-submit-dropped reason=receive-interface-unavailable");
        return;
    }
    iface->Dispatch(kCustomRpcId, 0, EncodeGameString(std::string(bytes.begin(), bytes.end())));
}

bool SubmitControlMessage(const prisonmp::ControlMessage& message) {
    std::vector<uint8_t> encoded;
    if (!prisonmp::EncodeControlMessage(message, encoded)) {
        return false;
    }
    g_runtime.SubmitGameControl(encoded);
    return true;
}

// Feeds one exact stock payload into the stock receiver through the receive
// dispatcher (which marshals onto the game thread when needed).
// Network thread only. Unregistered RPC ids never reach the game; inferred
// size and role violations are logged once per RPC and verdict (observe).
bool AdmitInboundStock(const prisonmp::StockEvent& stock) {
    static std::set<uint32_t> logged;
    const prisonmp::StockRpcVerdict verdict =
        prisonmp::CheckStockRpc(stock.rpcId, stock.payload.size(), stock.sourceActor == 1);
    if (verdict == prisonmp::StockRpcVerdict::Unregistered) {
        Postf("event=stock-rpc-dropped rpc=%u actor=%u reason=unregistered", stock.rpcId, stock.sourceActor);
        return false;
    }
    if (verdict != prisonmp::StockRpcVerdict::Allowed &&
        logged.insert(stock.rpcId * 4u + static_cast<uint32_t>(verdict)).second) {
        Postf("event=stock-rpc-policy rpc=%u actor=%u verdict=%s size=%llu mode=observe", stock.rpcId,
              stock.sourceActor, prisonmp::StockRpcVerdictName(verdict),
              static_cast<unsigned long long>(stock.payload.size()));
    }
    return true;
}

// The room epoch a received message is admitted under; read before the
// session check so a leave in between refuses the message.
uint64_t RoomEpoch() {
    prisonmp::PrisonMPInterface* iface = g_interface.load();
    return iface ? iface->RoomEpoch() : 0;
}

void DispatchStockToGame(int32_t rpcId, int sender, const std::vector<uint8_t>& payload, uint64_t roomEpoch) {
    prisonmp::PrisonMPInterface* iface = g_interface.load();
    if (!iface) {
        Postf("event=stock-dispatch-dropped rpc=%d reason=no-interface", rpcId);
        return;
    }
    if (!iface->DispatchRoom(rpcId, sender, std::string(payload.begin(), payload.end()), roomEpoch)) {
        Postf("event=room-traffic-dropped reason=left rpc=%d count=1", rpcId);
    }
}

using GameSpeedCallbackFn = void(__fastcall*)(void*, void*, int32_t);
// Filled by MH_CreateHook for the GameSpeedCallback observation hook: points
// at MinHook's trampoline holding the relocated ORIGINAL callback
// instructions (RIP-relative displacement rewritten to preserve the target).
// ReadStockGameSpeed derives the speed global from this preserved original
// because the pinned entry itself is patched by the hook.
GameSpeedCallbackFn g_gameSpeedCallback = nullptr;

// Resolve a pinned signature address without any game memory involved; kept
// separate so SEH functions stay free of unwindable objects (C2712).
const void* FindSignatureAddress(const char* name) {
    const auto it = g_addresses.find(name);
    return it != g_addresses.end() ? it->second : nullptr;
}

// Reads the stock game-speed float through the signature-proven location:
// the GameSpeedCallback starts with mov rax,[rip+disp32] and stores the
// converted value at [rax+0x198]+0x88, so the read derives the global from
// the pinned bytes instead of guessing an address. The observation MinHook
// PATCHES the pinned entry, so the prologue is read from the hook's
// trampoline (g_gameSpeedCallback): MinHook relocates the RIP-relative
// displacement there to preserve the original target, and the byte check
// below fails closed if that invariant ever breaks. Fail closed when the
// hook was never installed. SEH-guarded; only raw pointers inside the
// __try (no object unwinding).
// The world object behind the speed global ([global]+0x198), or null. Reads
// game memory without a guard: call only inside a caller's __try.
// callback is the preserved original GameSpeedCallback (g_gameSpeedCallback).
const uint8_t* StockWorldUnguarded(const void* callback) {
    const auto* bytes = static_cast<const uint8_t*>(callback);
    if (!bytes || bytes[0] != 0x48 || bytes[1] != 0x8B || bytes[2] != 0x05) {
        return nullptr;
    }
    const int32_t disp = *reinterpret_cast<const int32_t*>(bytes + 3);
    const auto* global = reinterpret_cast<const uint8_t* const*>(bytes + 7 + disp);
    const uint8_t* base = *global;
    if (!base) {
        return nullptr;
    }
    return *reinterpret_cast<const uint8_t* const*>(base + 0x198);
}

bool ReadStockGameSpeed(int32_t* speedOut) {
    const void* trampoline = reinterpret_cast<const void*>(g_gameSpeedCallback);
    __try {
        if (!speedOut) {
            return false;
        }
        const uint8_t* world = StockWorldUnguarded(trampoline);
        if (!world) {
            return false;
        }
        const float speed = *reinterpret_cast<const float*>(world + 0x88);
        *speedOut = static_cast<int32_t>(speed >= 0.0f ? speed + 0.5f : speed - 0.5f);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Occupied slots in the world's object slot allocator (World+0x44B0, pinned
// by the WorldAddObject signature): slot count at +4, one used flag byte per
// slot behind +0x10. Sampled from the ENet worker while the game runs, so it
// is a sample, never a snapshot; the server tolerates small skew.
constexpr size_t kWorldObjectSlotsOffset = 0x44B0;
constexpr int32_t kMaxObjectSlots = 1 << 22;

bool ReadStockObjectCount(int64_t* countOut) {
    const bool pinned = FindSignatureAddress("WorldAddObject") != nullptr;
    const void* trampoline = reinterpret_cast<const void*>(g_gameSpeedCallback);
    __try {
        if (!countOut || !pinned) {
            return false;
        }
        const uint8_t* world = StockWorldUnguarded(trampoline);
        if (!world) {
            return false;
        }
        const uint8_t* slots = world + kWorldObjectSlotsOffset;
        const int32_t size = *reinterpret_cast<const int32_t*>(slots + 4);
        const uint8_t* used = *reinterpret_cast<const uint8_t* const*>(slots + 0x10);
        if (size < 0 || size > kMaxObjectSlots || (size > 0 && !used)) {
            return false;
        }
        int64_t count = 0;
        for (int32_t i = 0; i < size; ++i) {
            count += used[i] != 0 ? 1 : 0;
        }
        *countOut = count;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void SampleSyncValues(std::vector<prisonmp::SyncValue>& values) {
    int32_t speed = 0;
    if (ReadStockGameSpeed(&speed)) {
        values.push_back({static_cast<uint16_t>(prisonmp::SyncValueKey::GameSpeed), speed});
    }
    int64_t objects = 0;
    if (ReadStockObjectCount(&objects)) {
        values.push_back({static_cast<uint16_t>(prisonmp::SyncValueKey::ObjectCount), objects});
    }
}

// Delivers the stock game-speed operation (RPC 96) through the PROVEN
// wrong-thread dispatch queue: called from the ENet worker (not the game
// thread), the receive dispatcher enqueues it and the game-thread pump runs
// it in FIFO order with every other dispatch. The payload is one stock
// custom integer (speed 0 is the single byte 0x00). Both same-thread
// variants fail: with the +8 receive interface the RPC 96 lookup
// misses its registration map (the call returns, nothing runs); with the
// base pointer the call never returns and the process disappears. Entry and
// return diagnostics bracket the call so a log can tell
// rejection vs no-return vs later callback failure.
void SubmitStockGameSpeed(int32_t speed) {
    prisonmp::PrisonMPInterface* iface = g_interface.load();
    if (!iface) {
        Postf("event=speed-submit-dropped value=%d reason=no-interface", speed);
        return;
    }
    const auto payloadBytes = prisonmp::EncodeStockIntPayload(speed);
    Postf("event=speed-dispatch-enter value=%d tid=%lu", speed, GetCurrentThreadId());
    iface->Dispatch(kGameSpeedChangeRpcId, 0, std::string(payloadBytes.begin(), payloadBytes.end()));
    Postf("event=speed-dispatch-return value=%d tid=%lu", speed, GetCurrentThreadId());
}

void __fastcall GameSpeedCallbackHook(void* unused1, void* unused2, int32_t speed);

// Game speed is fixed by the server in a PrisonMP session: 1x unless the
// server (or a server resource with game.speed) sets another speed.
std::atomic<int32_t> g_serverSpeed = 1;
prisonmp::SpeedKeeper g_speedKeeper;

// A server's world is loaded: from the end of its load to the next map close.
std::atomic<bool> g_serverWorldLoaded{false};

// The prison on screen is a server's: it was loaded from one, or this game is
// in a session. The first alone misses a prison the game loads again by
// itself while it stays in the session, and then the game's own main menu
// and its autosave came back.
bool ServerPrisonLoaded() {
    return g_serverWorldLoaded.load() || (g_adapter && g_adapter->Phase() == prisonmp::SessionPhase::Joined);
}
// From the server's acceptance to the end of the session or the player leaving
// it. g_standaloneForwardingReady stays set after a leave, because the player's
// own prison needs the full simulation.
std::atomic<bool> g_inRoom{false};

bool SpeedControlsLocked() {
    return g_runtime.StandaloneSessionEnabled() && g_inRoom.load();
}

// The prison on screen is the player's own in a game that was started for a
// server: they left the session, or went on alone because the server never
// answered. From that leave to the next session binding. Such a prison runs
// as in a game without PrisonMP, whatever became of the session.
std::atomic<bool> g_ownPrison{false};
// The join this game was started for had not begun when the player went on
// alone (loaded or made a prison; the menu changing the prison behind it is
// not that), because the server had not answered yet. It never begins: a server
// that comes back minutes later would otherwise take the game into its
// prison, over the one the player has opened by then. Joining again is a
// press on Join in the server list.
std::atomic<bool> g_startupJoinDropped{false};
// The prison on screen is the one the attract screen put behind the main
// menu: the game starts with it, changes it by itself and loads one after a
// leave to the menu. It is nobody's session and runs as in a game without
// PrisonMP. Any other map close ends that (CloseMapHook).
std::atomic<bool> g_menuPrison{true};
// The game has started to join a server (the stock join ran) and neither a
// leave nor a refusal has ended that. With the server's prison not on
// screen yet, that is the loading screen.
std::atomic<bool> g_joinBegun{false};

void ShowChatNotice(const char* text);

void UpdateChatHidden() {
    prisonmp::ChatOverlay::SetHidden(g_joinBegun.load() && !g_serverWorldLoaded.load());
}

// On the authority the stock speed buttons and keys write the world's speed
// themselves after asking the authority check. Answering false at exactly
// those four call sites sends them down the client path instead: manager
// slot 0x380 (0x3CA920), which asks again, gets the true answer and does
// nothing. Every other authority check is untouched.
using ManagerIsAuthorityFn = bool(__fastcall*)(void*);
ManagerIsAuthorityFn g_managerIsAuthority = nullptr;

bool __fastcall ManagerIsAuthorityHook(void* self) {
    const bool authority = g_managerIsAuthority(self);
    if (!SpeedControlsLocked()) {
        return authority;
    }
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (caller == g_buttonLightReturn) {
        // Only drawn for a player who may press it.
        return true;
    }
    if (!authority) {
        return false;
    }
    for (size_t site = 0; site < g_speedControlReturns.size(); ++site) {
        if (caller == g_speedControlReturns[site]) {
            Postf("event=speed-control-blocked site=%s", kSpeedControlSites[site].name);
            return false;
        }
    }
    return authority;
}

// The clock window's speed and pause buttons are named "Speed_N" (N is the
// speed, 0 pauses). In a PrisonMP session their strip shows what SpeedStrip
// says: the buttons, which send /speed, for a player the server allows that,
// or a line of text. Outside a session they are the game's own. The keys stay
// inert through the authority hook. The game's third button is its 5x and the
// one after it 10x. In a session the third is kFastestSpeed, which its name
// has to say, because the game lights the button whose name is the current
// speed, and the last is gone.
prisonmp::SpeedStrip g_speedStrip;
std::mutex g_speedStripLock;

// A game std::string.
struct GameSmallString {
    char text[16];
    uint64_t size;
    uint64_t capacity;
};
static_assert(sizeof(GameSmallString) == 32);

std::string_view GameStringView(const void* string) {
    const auto* game = static_cast<const GameSmallString*>(string);
    const char* text = game->text;
    if (game->capacity >= sizeof(game->text)) {
        std::memcpy(&text, game->text, sizeof(text));
    }
    return std::string_view(text, static_cast<size_t>(game->size));
}

struct ClockButton {
    unsigned char head[0x18];
    float x;
    float y;
    float width;
    float height;
    unsigned char caption[0x48];
    GameSmallString name;
};
static_assert(offsetof(ClockButton, name) == 0x70);
struct ClockButtonDraw {
    ClockButton* button;
    float x;
    float y;
};
struct ClockButtonInput {
    int32_t kind;
    int32_t mouseButton;
    unsigned char rest[0x58];
    ClockButton* button;
};
static_assert(offsetof(ClockButtonInput, button) == 0x60);
constexpr int32_t kClickInput = 3;
constexpr size_t kWindowWidthOffset = 0x14;
constexpr uintptr_t kButtonLightAuthorityReturn = 0xFE;
constexpr uintptr_t kWindowEventCall = 0x25;
static_assert(sizeof(std::u32string) == 32);

using ClockButtonRenderFn = void(__fastcall*)(void*, ClockButtonDraw*);
using ClockButtonEventFn = void(__fastcall*)(void*, ClockButtonInput*);
using DrawCentredTextFn = void(__fastcall*)(void*, float, float, const uint8_t*, float, const std::u32string*);
ClockButtonRenderFn g_clockButtonRender = nullptr;
ClockButtonEventFn g_clockButtonEvent = nullptr;
ClockButtonEventFn g_windowButtonEvent = nullptr;
DrawCentredTextFn g_drawCentredText = nullptr;

void QueueChatLine(std::string text);

constexpr int kStockFastestButton = 5;
static_assert(prisonmp::kFastestSpeed > 2 && prisonmp::kFastestSpeed < 10);

// The N of a "Speed_N" button, or -1.
int SpeedOfButton(const ClockButton* button) {
    constexpr std::string_view kPrefix = "Speed_";
    const std::string_view name = button ? GameStringView(&button->name) : std::string_view();
    if (name.size() <= kPrefix.size() || name.substr(0, kPrefix.size()) != kPrefix) {
        return -1;
    }
    return std::atoi(std::string(name.substr(kPrefix.size())).c_str());
}

// Gives the third button the speed it stands for; returns the button's speed.
int NameThirdButton(ClockButton* button, int speed, bool inSession) {
    if (speed != kStockFastestButton && speed != prisonmp::kFastestSpeed) {
        return speed;
    }
    const int wanted = inSession ? prisonmp::kFastestSpeed : kStockFastestButton;
    button->name.text[button->name.size - 1] = static_cast<char>('0' + wanted);
    return wanted;
}

prisonmp::SpeedStripView SpeedStripNow() {
    int32_t speed = 0;
    ReadStockGameSpeed(&speed);
    std::lock_guard<std::mutex> guard(g_speedStripLock);
    g_speedStrip.OnGameSpeed(speed);
    return g_speedStrip.View(SpeedControlsLocked(), ServerPrisonLoaded());
}

void __fastcall ClockButtonRenderHook(void* window, ClockButtonDraw* draw) {
    int speed = SpeedOfButton(draw->button);
    if (speed < 0) {
        g_clockButtonRender(window, draw);
        return;
    }
    const prisonmp::SpeedStripView view = SpeedStripNow();
    speed = NameThirdButton(draw->button, speed, view.mode != prisonmp::SpeedStripMode::Game);
    static prisonmp::SpeedStripMode shown = prisonmp::SpeedStripMode::Game;
    if (view.mode != shown) {
        shown = view.mode;
        Postf("event=speed-strip mode=%s", shown == prisonmp::SpeedStripMode::Controls ? "controls"
                                           : shown == prisonmp::SpeedStripMode::Status ? "status"
                                                                                       : "game");
    }
    if (view.mode == prisonmp::SpeedStripMode::Game ||
        (view.mode == prisonmp::SpeedStripMode::Controls && prisonmp::IsRoomSpeed(speed))) {
        g_clockButtonRender(window, draw);
        return;
    }
    if (view.mode == prisonmp::SpeedStripMode::Status && speed == 1) {
        const float windowWidth = *reinterpret_cast<const float*>(static_cast<const char*>(window) + kWindowWidthOffset);
        const float height = draw->button->height * 0.7f;
        const std::u32string text(view.text.begin(), view.text.end());
        constexpr uint8_t kWhite[4] = {255, 255, 255, 255};
        g_drawCentredText(nullptr, draw->x - draw->button->x + windowWidth * 0.5f,
                          draw->y + (draw->button->height - height) * 0.5f, kWhite, height, &text);
    }
}

void __fastcall ClockButtonEventHook(void* window, ClockButtonInput* input) {
    int speed = SpeedOfButton(input->button);
    if (speed < 0) {
        g_clockButtonEvent(window, input);
        return;
    }
    const prisonmp::SpeedStripMode mode = SpeedStripNow().mode;
    speed = NameThirdButton(input->button, speed, mode != prisonmp::SpeedStripMode::Game);
    if (mode == prisonmp::SpeedStripMode::Game) {
        g_clockButtonEvent(window, input);
        return;
    }
    if (mode != prisonmp::SpeedStripMode::Controls || !prisonmp::IsRoomSpeed(speed)) {
        return;
    }
    g_windowButtonEvent(window, input);
    if (input->kind != kClickInput || input->mouseButton != 0) {
        return;
    }
    std::optional<std::string> command;
    {
        std::lock_guard<std::mutex> guard(g_speedStripLock);
        command = g_speedStrip.Press(speed, SpeedControlsLocked(), prisonmp::CurrentTimeMs());
    }
    Postf("event=speed-button-pressed speed=%d sent=%d", speed, command ? 1 : 0);
    if (command) {
        QueueChatLine(std::move(*command));
    }
}

// The game's autosave timer writes the loaded prison over the player's own
// saves\autosave.prison and points continue_game.json at it. A server's
// world is not the player's: from the moment one finished loading until the
// next map close (the player loading or creating a prison of their own) the
// timer is told no, and it starts over as it does after a save. A map close
// that keeps the network, the game making the prison bigger after a land
// purchase, is not such a close.
using CanAutosaveFn = bool(__fastcall*)(void*);
CanAutosaveFn g_canAutosave = nullptr;

// The chat is out of sight from the moment the game starts to join until
// the server's prison is on screen: a loading screen shows no chat.
void UpdateChatHidden();

void HoldAutosave(bool hold) {
    if (g_serverWorldLoaded.exchange(hold) != hold) {
        Postf("event=autosave-%s", hold ? "held reason=server-world" : "resumed");
    }
    UpdateChatHidden();
}

bool __fastcall CanAutosaveHook(void* app) {
    if (ServerPrisonLoaded()) {
        return false;
    }
    return g_canAutosave(app);
}

// The main menu (Escape overlays it on the running prison) offers the stock
// Photon online modes. A PrisonMP game joins servers through the launcher
// and prisonmp:// links; the stock join from this menu crashes in the Photon
// interface thread. Those
// entries are dropped from the menu's list right after its constructor,
// before Create lays the list out. The entry objects are left allocated.
using MainMenuBuildFn = void*(__fastcall*)(void*);
MainMenuBuildFn g_mainMenuBuild = nullptr;
constexpr size_t kMainMenuEntries = 0xC0;
constexpr size_t kMainMenuEntryCount = 0xCC;
constexpr std::string_view kOnlineMenuEntries[] = {"StartOnlineGame", "JoinOnlineGame", "MultiplayerOptions"};

void* __fastcall MainMenuBuildHook(void* menu) {
    void* result = g_mainMenuBuild(menu);
    if (!g_runtime.StandaloneSessionEnabled()) {
        return result;
    }
    if (prisonmp::game_menu::OnBuilt(menu)) {
        return result;
    }
    auto* base = static_cast<uint8_t*>(menu);
    void** entries = nullptr;
    std::memcpy(&entries, base + kMainMenuEntries, sizeof(entries));
    int32_t count = 0;
    std::memcpy(&count, base + kMainMenuEntryCount, sizeof(count));
    if (entries == nullptr || count <= 0) {
        return result;
    }
    int32_t kept = 0;
    for (int32_t i = 0; i < count; ++i) {
        const std::string_view name = entries[i] != nullptr ? GameStringView(entries[i]) : std::string_view();
        if (std::find(std::begin(kOnlineMenuEntries), std::end(kOnlineMenuEntries), name) ==
            std::end(kOnlineMenuEntries)) {
            entries[kept++] = entries[i];
        }
    }
    std::memcpy(base + kMainMenuEntryCount, &kept, sizeof(kept));
    Postf("event=online-menu-entries-removed count=%d", count - kept);
    return result;
}

// A world can hold typeless ("None", type 0) objects: the network
// ObjectAdded receive builds them as plain WorldObjects and the save writes
// them without a Type, but the save loader cannot create an object without
// a known type and leaves the slot empty. A joiner loading the simulator's
// world then allocates its next object one slot early and the stock object
// list check disconnects it. In a
// PrisonMP session every directory the loader cannot create becomes the same
// plain type 0 WorldObject the network path builds, loaded from the
// directory, so every slot the simulator saved is occupied after the load.
using ReadNewObjectFn = void*(__fastcall*)(void*);
using GameOperatorNewFn = void*(__cdecl*)(size_t);
using WorldObjectConstructorFn = void*(__fastcall*)(void*);
using WorldObjectLoadFn = void(__fastcall*)(void*, void*);
constexpr size_t kPlainWorldObjectSize = 0x238;
constexpr size_t kWorldObjectLoadSlot = 0x100;
constexpr size_t kWorldObjectTypeOffset = 0x40;
ReadNewObjectFn g_readNewObject = nullptr;
GameOperatorNewFn g_gameOperatorNew = nullptr;
WorldObjectConstructorFn g_worldObjectConstructor = nullptr;

uintptr_t RelativeCallTarget(uintptr_t callInstruction) {
    int32_t displacement = 0;
    std::memcpy(&displacement, reinterpret_cast<const void*>(callInstruction + 1), sizeof(displacement));
    return callInstruction + 5 + static_cast<intptr_t>(displacement);
}

// Between loading the world and the server marking the session ready, the
// stock authority check still answers true (no room, so single player), and
// a resumed game would run the full world simulation on its own: a
// joiner's contraband update would find no search jobs yet, end the simulator's
// shakedown locally and zero its total. In a PrisonMP session the full
// simulation runs only once the session is ready; until then the frame runs
// the stock client world update, as on any non-authority game.
using WorldUpdateFn = void(__fastcall*)(void*, float);
WorldUpdateFn g_worldSimulate = nullptr;
WorldUpdateFn g_worldClientUpdate = nullptr;
std::atomic<bool> g_worldSimulateHeldLogged = false;

void __fastcall WorldSimulateHook(void* world, float dt) {
    if (SpeedControlsLocked() && g_serverSpeed.load() == 0) {
        // The game itself lifts a pause in places, such as after an event's
        // call. A paused room does not move until EnforceServerSpeed has put
        // the speed back.
        return;
    }
    if (!g_runtime.StandaloneSessionEnabled() || g_standaloneForwardingReady.load() || g_ownPrison.load() ||
        g_menuPrison.load() || !g_worldClientUpdate) {
        g_worldSimulateHeldLogged = false;
        g_worldSimulate(world, dt);
        return;
    }
    if (!g_worldSimulateHeldLogged.exchange(true)) {
        Postf("event=world-simulation-held reason=session-not-ready");
    }
    g_worldClientUpdate(world, dt);
}

// A game that loads a world mid-shakedown has the shakedown flag and total
// from the save but a remaining count of 0 until the simulator's first count
// arrives, and the stock client contraband update ends a shakedown whose
// count is 0, zeroing the total for good (the panel then shows its
// background with no label or bar). In a PrisonMP session
// the update sees a count of 1 until a real count has arrived for this
// shakedown; after that a count of 0 ends it as stock.
using ClientContrabandUpdateFn = void(__fastcall*)(void*);
ClientContrabandUpdateFn g_clientContrabandUpdate = nullptr;
constexpr size_t kContrabandShakedownOffset = 0x60;
constexpr size_t kContrabandRemainingOffset = 0x68;
bool g_shakedownCountSeen = false;

void __fastcall ClientContrabandUpdateHook(void* contraband) {
    auto* bytes = static_cast<uint8_t*>(contraband);
    auto* remaining = reinterpret_cast<int32_t*>(bytes + kContrabandRemainingOffset);
    if (!g_runtime.StandaloneSessionEnabled() || bytes[kContrabandShakedownOffset] == 0) {
        g_shakedownCountSeen = false;
        g_clientContrabandUpdate(contraband);
        return;
    }
    if (*remaining > 0) {
        g_shakedownCountSeen = true;
    }
    if (g_shakedownCountSeen) {
        g_clientContrabandUpdate(contraband);
        return;
    }
    *remaining = 1;
    g_clientContrabandUpdate(contraband);
    if (*remaining == 1) {
        *remaining = 0;
    }
}

// Without an accountant the game refuses to hire staff whose wages would take
// the daily cashflow below zero ("Exceeds Daily Budget"). A server can lift
// that for its world (staff_budget_limit=0).
using StaffBudgetAllowsFn = bool(__fastcall*)(void*, int32_t);
StaffBudgetAllowsFn g_staffBudgetAllows = nullptr;
std::atomic<bool> g_noStaffBudgetLimit{false};

bool __fastcall StaffBudgetAllowsHook(void* finance, int32_t dailyChange) {
    if (g_runtime.StandaloneSessionEnabled() && ServerPrisonLoaded() && g_noStaffBudgetLimit.load()) {
        return true;
    }
    return g_staffBudgetAllows(finance, dailyChange);
}

void* __fastcall ReadNewObjectHook(void* directory) {
    void* object = g_readNewObject(directory);
    if (object || !directory || !g_runtime.StandaloneSessionEnabled() || !g_gameOperatorNew ||
        !g_worldObjectConstructor) {
        return object;
    }
    object = g_worldObjectConstructor(g_gameOperatorNew(kPlainWorldObjectSize));
    const auto vtable = *reinterpret_cast<const uintptr_t* const*>(object);
    reinterpret_cast<WorldObjectLoadFn>(vtable[kWorldObjectLoadSlot / sizeof(uintptr_t)])(object, directory);
    auto* bytes = static_cast<uint8_t*>(object);
    *reinterpret_cast<int32_t*>(bytes + kWorldObjectTypeOffset) = 0;
    Postf("event=typeless-object-loaded slot=%d id=%d", *reinterpret_cast<const int32_t*>(bytes + 0x3C),
          *reinterpret_cast<const int32_t*>(bytes + 0x38));
    return object;
}

void DispatchControlMessage(const prisonmp::ControlMessage& message) {
    if (!g_adapter) {
        Postf("event=control-dropped kind=%u reason=no-adapter", static_cast<unsigned>(message.kind));
        return;
    }
    switch (message.kind) {
    case prisonmp::ControlKind::BeginManagedJoin:
        g_adapter->OnBeginManagedJoin();
        break;
    case prisonmp::ControlKind::SessionAccepted:
        g_adapter->OnSessionAccepted(message);
        break;
    case prisonmp::ControlKind::SessionEnded:
        g_adapter->OnSessionEnded(message);
        break;
    case prisonmp::ControlKind::SessionRejected:
        g_adapter->OnSessionRejected(message.reason);
        break;
    case prisonmp::ControlKind::SnapshotControl:
        if (g_snapshotDriver) {
            const auto identity = g_runtime.Identity();
            const bool localIsHost = LocalIsAuthority();
            g_snapshotDriver->OnSnapshotControl(message.snapshot, identity.actorId, localIsHost);
        }
        break;
    case prisonmp::ControlKind::ConfirmSpeed:
        if (g_snapshotDriver) {
            g_snapshotDriver->OnSpeedConfirm();
        }
        break;
    case prisonmp::ControlKind::TransportDropped:
        g_adapter->OnTransportDropped(message.transport);
        break;
    case prisonmp::ControlKind::ApplyJoinerSpeed:
        // Same stock callback RPC96 reaches on the authority (bound at the
        // RPC96 registration, 0x3C29B8); it ignores its first two arguments.
        GameSpeedCallbackHook(nullptr, nullptr, message.speed);
        break;
    default:
        Postf("event=control-dropped kind=%u reason=unknown", static_cast<unsigned>(message.kind));
        break;
    }
}

void CustomRpcCallback(int sender, std::string value) {
    prisonmp::ControlMessage control;
    if (prisonmp::DecodeControlMessage(reinterpret_cast<const uint8_t*>(value.data()), value.size(), control)) {
        // Only the local ENet worker (sender 0) submits internal control;
        // remote custom events and stock actors reach this callback too.
        if (sender != 0) {
            Postf("event=prisonmp-control-rejected sender=%d kind=%u tid=%lu", sender,
                  static_cast<unsigned>(control.kind), GetCurrentThreadId());
            return;
        }
        // Internal binary control: log only kind/size, never payload bytes.
        Postf("event=prisonmp-control kind=%u size=%llu tid=%lu",
              static_cast<unsigned>(control.kind), static_cast<unsigned long long>(value.size()),
              GetCurrentThreadId());
        DispatchControlMessage(control);
        return;
    }
    if (value.size() >= 4 && std::memcmp(value.data(), "PMPC", 4) == 0) {
        // Malformed internal control payload: never log it as a C string.
        Postf("event=prisonmp-control-malformed size=%llu tid=%lu",
              static_cast<unsigned long long>(value.size()), GetCurrentThreadId());
        return;
    }
    Postf("event=prisonmp-custom-rpc sender=%d tid=%lu value=%s", sender, GetCurrentThreadId(), value.c_str());
    if (g_debugLog) {
        g_debugLog("[PrisonMP] custom event from actor %d: %s", sender, value.c_str());
    }
}

void RegisterCustomRpc(void* rawInterface) {
    if (g_customRpcRegistered.exchange(true)) {
        return;
    }
    const auto callIt = g_addresses.find("RpcStringConstructorCall");
    if (!rawInterface || callIt == g_addresses.end()) {
        g_customRpcRegistered = false;
        Postf("event=custom-rpc-register-failed reason=missing-interface-or-callsite");
        return;
    }
    const auto* call = static_cast<const uint8_t*>(callIt->second);
    if (*call != 0xE8) {
        g_customRpcRegistered = false;
        Postf("event=custom-rpc-register-failed reason=not-a-call");
        return;
    }
    const int32_t relative = *reinterpret_cast<const int32_t*>(call + 1);
    auto constructor = reinterpret_cast<RpcStringConstructorFn>(const_cast<uint8_t*>(call) + 5 + relative);
    const auto expected = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + 0x3D09D0;
    if (reinterpret_cast<uint8_t*>(constructor) != expected) {
        g_customRpcRegistered = false;
        Postf("event=custom-rpc-register-failed reason=target-mismatch target=%p", constructor);
        return;
    }
    void* storage = std::malloc(0x58);
    if (!storage) {
        g_customRpcRegistered = false;
        Postf("event=custom-rpc-register-failed reason=allocation");
        return;
    }
    std::function<void(int, std::string)> callback = CustomRpcCallback;
    constructor(storage, kCustomRpcId, rawInterface, &callback);
    g_customRpc = storage;
    Postf("event=custom-rpc-registered id=%d interface=%p", kCustomRpcId, rawInterface);
}

void AttachInterface(const char* when);

// Captures the manager after its original constructor (or first stock
// host/join action) and registers custom RPC 144 against its raw interface.
void EnsureManagerCaptured(void* manager) {
    if (!manager) {
        return;
    }
    if (g_runtime.Manager() == nullptr) {
        g_runtime.SetManager(manager);
        Postf("event=manager-captured manager=%p tid=%lu", manager, GetCurrentThreadId());
    }
    if (g_options.mode != prisonmp::StandaloneMode::None) {
        RegisterCustomRpc(*reinterpret_cast<void**>(static_cast<uint8_t*>(manager) + 0x10));
    }
    if (g_runtime.StandaloneSessionEnabled()) {
        AttachInterface("manager-captured");
    }
}

std::atomic<bool> g_workerReady = false;
prisonmp::ReconnectTestSchedule g_reconnectTestSchedule;

bool ReadPayloadBytes(const void* payload, std::vector<uint8_t>& output) {
    __try {
        if (!payload) {
            return false;
        }
        const auto* base = static_cast<const uint8_t*>(payload);
        const uint64_t size = *reinterpret_cast<const uint64_t*>(base + 0x10);
        const uint64_t capacity = *reinterpret_cast<const uint64_t*>(base + 0x18);
        const uint8_t* data = capacity >= 16 ? *reinterpret_cast<const uint8_t* const*>(base) : base;
        if (size > prisonmp::kMaxStockPayloadBytes || (!data && size != 0)) {
            return false;
        }
        output.assign(data, data + size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Standalone stock-event forwarding readiness: accepted identity/session/
// actor plus ENet acceptance in the joined phase, never a fixed actor.
bool StandaloneForwardingActive() {
    if (!g_runtime.StandaloneSessionEnabled()) {
        return false;
    }
    if (!g_standaloneForwardingReady.load()) {
        // Bound only after the accepted stock room callback has completed.
        return false;
    }
    const auto identity = g_runtime.Identity();
    const auto role = LocalIsAuthority() ? prisonmp::StockRole::Host : prisonmp::StockRole::Client;
    return prisonmp::DecideStockForwarding(
               role, identity.actorId, identity.sessionId, g_enetAccepted.load(),
               g_adapter ? g_adapter->Phase() : prisonmp::SessionPhase::Idle) ==
           prisonmp::ForwardingDecision::Forward;
}

bool ForwardStockEvent(int id, const void* options, const void* payload) {
    if (!g_serverPeer.load()) {
        return false;
    }
    const auto identity = g_runtime.Identity();
    const uint16_t actor = g_stockActorId.load();
    const auto role = LocalIsAuthority() ? prisonmp::StockRole::Host : prisonmp::StockRole::Client;
    const auto decision = prisonmp::DecideStockForwarding(
        role, actor, identity.sessionId, g_enetAccepted.load(),
        g_adapter ? g_adapter->Phase() : prisonmp::SessionPhase::Idle);
    if (decision != prisonmp::ForwardingDecision::Forward) {
        return false;
    }
    const auto summary = SummarizeOptions(options);
    if (!summary.valid || summary.count < 0 || summary.count > 8) {
        return false;
    }
    prisonmp::StockEvent stock;
    stock.rpcId = static_cast<uint16_t>(id);
    stock.sourceActor = actor;
    stock.overrideValue = summary.overrideValue;
    stock.targetCount = static_cast<uint16_t>(summary.count);
    stock.targetActors = summary.targets;
    if (!ReadPayloadBytes(payload, stock.payload)) {
        return false;
    }
    auto encoded = prisonmp::EncodeStockEvent(stock);
    if (encoded.empty()) {
        return false;
    }
    if (!g_gameplayOutbound.Push(std::move(encoded))) {
        Postf("event=stock-event-queue-full id=%d dropped=%llu", id,
              static_cast<unsigned long long>(g_gameplayOutbound.Dropped()));
        return false;
    }
    const auto payloadSummary = SummarizePayload(payload);
    Postf("event=stock-event-forwarded id=%d actor=%u targets=%u payload-size=%llu payload-hash=%016llx",
        id, actor, stock.targetCount, static_cast<unsigned long long>(payloadSummary.size), static_cast<unsigned long long>(payloadSummary.hash));
    return true;
}

void LogPayload(const char* event, int id, const void* payload, const void* caller) {
    const auto summary = SummarizePayload(payload);
    Postf("event=%s id=%d tid=%lu caller=%p payload-valid=%d payload-size=%llu payload-hash=%016llx",
        event, id, GetCurrentThreadId(), caller, summary.valid ? 1 : 0,
        static_cast<unsigned long long>(summary.size), static_cast<unsigned long long>(summary.hash));
}

using GameStringDestroyFn = void(__fastcall*)(void*);
GameStringDestroyFn g_gameStringDestroy = nullptr;

// A stock event leaving the game, on whatever thread the game sends from
// (the manager's RPC queue thread, or the game thread for direct sends).
void InterfaceSend(int32_t id, const void* options, const void* payload) {
    g_actualStockSends.fetch_add(1);
    LogPayload("transport-send", id, payload, _ReturnAddress());
    if (!StandaloneForwardingActive() || !ForwardStockEvent(id, options, payload)) {
        Postf("event=transport-send-dropped id=%d tid=%lu", id, GetCurrentThreadId());
    }
}

// Sends and the per-frame pump run while the interface is attached: from
// manager capture, and again right after each session reset, whose stock
// stop detaches it.
void AttachInterface(const char* when) {
    prisonmp::PrisonMPInterface* iface = g_interface.load();
    if (!iface) {
        Postf("event=interface-attach-failed when=%s reason=no-interface tid=%lu", when, GetCurrentThreadId());
        return;
    }
    if (!iface->Attached()) {
        iface->Attach();
        Postf("event=interface-attached when=%s tid=%lu", when, GetCurrentThreadId());
    }
    g_workerReady = true;
}

void RunManagerReset(const char* when);
thread_local prisonmp::ServiceReentryGuard g_serviceGuard;
using LocalPlayerNumberFn = int32_t(__fastcall*)(void*);
std::atomic<int32_t> g_reportedLocalPlayerNumber{INT32_MIN};
std::atomic<bool> g_roomViewReported{false};

prisonmp::InterfaceCallbacks MakeInterfaceCallbacks() {
    prisonmp::InterfaceCallbacks callbacks;
    callbacks.send = &InterfaceSend;
    callbacks.destroyString = [](void* payload) {
        if (g_gameStringDestroy) {
            g_gameStringDestroy(payload);
        }
    };
    // Stock authority checks read the local player number.
    callbacks.localPlayerNumber = [](int32_t stockValue) {
        const int32_t reported = prisonmp::StandaloneLocalPlayerNumber(
            g_standaloneForwardingReady.load(), g_stockActorId.load(), LocalIsAuthority(), stockValue);
        if (g_reportedLocalPlayerNumber.exchange(reported) != reported) {
            Postf("event=local-player-number stock=%d reported=%d tid=%lu", stockValue, reported,
                  GetCurrentThreadId());
        }
        return reported;
    };
    // The stock RPC1 save-count codec reads the room view.
    callbacks.roomView = []() -> const void* {
        if (!g_standaloneForwardingReady.load()) {
            return nullptr;
        }
        if (!g_roomViewReported.exchange(true)) {
            Postf("event=room-view-standalone tid=%lu", GetCurrentThreadId());
        }
        return &prisonmp::StandaloneRoomView();
    };
    callbacks.delivered = [](int32_t id, int32_t sender) {
        Postf("event=receive-dispatch id=%d sender=%d tid=%lu", id, sender, GetCurrentThreadId());
    };
    // A session reset asked for while the pump dispatches runs only after
    // the outermost pump returns.
    callbacks.serviceBegin = [] { g_serviceGuard.Enter(); };
    callbacks.serviceEnd = [] {
        if (g_serviceGuard.Leave()) {
            RunManagerReset("after-service");
        }
    };
    callbacks.note = [](const char* event, int32_t a, int32_t b) {
        Postf("event=interface-%s a=%d b=%d tid=%lu", event, a, b, GetCurrentThreadId());
    };
    return callbacks;
}

// The manager's constructor builds the game's network interface here. A
// PrisonMP session gets PrisonMP's own in the same buffer, so no Photon
// object, worker, socket or thread exists; a stock launch keeps the stock one.
void* __fastcall InterfaceConstructorHook(void* buffer) {
    if (!g_runtime.StandaloneSessionEnabled()) {
        return g_interfaceConstructor(buffer);
    }
    auto* iface = new (buffer) prisonmp::PrisonMPInterface(MakeInterfaceCallbacks());
    g_interface = iface;
    Postf("event=interface-built at=%p tid=%lu", buffer, GetCurrentThreadId());
    return static_cast<prisonmp::InterfaceTable*>(iface);
}

void __fastcall QueuedSendHook(void* self, int id, const void* options, const void* payload) {
    const auto summary = SummarizeOptions(options);
    LogPayload("queued-send", id, payload, _ReturnAddress());
    Postf("event=queued-options id=%d count=%d target0=%d override=%d valid=%d", id, summary.count, summary.target0, summary.overrideValue, summary.valid ? 1 : 0);
    g_queuedStockSends.fetch_add(1);
    g_queuedSend(self, id, options, payload);
}

void __fastcall CustomEventHook(void* self, int sender, uint8_t id, const void* content) {
    Postf("event=custom-event id=%u sender=%d tid=%lu caller=%p content=%p", id, sender, GetCurrentThreadId(), _ReturnAddress(), content);
    g_customEvent(self, sender, id, content);
}

void __fastcall TypedDispatchHook(void* self, int sender, const void* payload) {
    LogPayload("typed-dispatch", -1, payload, _ReturnAddress());
    Postf("event=typed-dispatch-sender sender=%d tid=%lu self=%p", sender, GetCurrentThreadId(), self);
    g_typedDispatch(self, sender, payload);
}

void __fastcall SaveCompressSendHook(void* self, int player, const void* directory) {
    Postf("event=save-compress-send player=%d tid=%lu directory=%p", player, GetCurrentThreadId(), directory);
    g_saveCompressSend(self, player, directory);
}

void __fastcall SaveChunkCountHook(void* self, int sender, int chunks, int value) {
    Postf("event=save-chunk-count sender=%d chunks=%d value=%d tid=%lu", sender, chunks, value, GetCurrentThreadId());
    g_saveChunkCount(self, sender, chunks, value);
}

void __fastcall SaveReceiveHook(void* self, int sender, const void* block) {
    // Per-chunk receive ONLY: stock completes the save asynchronously after
    // the final chunk, so this hook must never signal load completion. The
    // correlated SaveWorldLoad success observation is the sole evidence that
    // releases Loaded (wired in InstallHooks).
    Postf("event=save-receive sender=%d tid=%lu block=%p", sender, GetCurrentThreadId(), block);
    g_saveReceive(self, sender, block);
}

// Correlation state for the pinned world-load gate: the continuation's
// decompressed block pointer (never dereferenced, only compared) identifies
// the save operation belonging to the active snapshot; an outermost guard
// prevents nested/foreign loads from satisfying the gate.
std::atomic<void*> g_correlatedLoadBlock{nullptr};
std::atomic<bool> g_worldLoadObserving{false};

// Read-only observation of the pinned save-receive ASYNC continuation entry
// (0x3E6290, invoked once per save after the final chunk). Its second
// argument is the decompressed block, which the original tests immediately
// (0x3E62AF mov rbx,rdx / 0x3E62BC test rbx,rbx): non-null exactly on the
// decompression-success path, null on the failure branch. Arms the
// correlation token for the world-load gate and records the earlier-stage
// decompression evidence (which alone must NEVER release Loaded).
//
// A save nobody waits for is not loaded. The game unpacks every save it was
// sent, also the one of a transfer the server gave up on and sent again, and
// would load the second copy into the running session minutes later: the
// game died of that right after loading a big prison. Only the receiver is
// put back, as the original does first (0x3E5540).
using SaveReceiverResetFn = void(__fastcall*)(void*);
SaveReceiverResetFn g_saveReceiverReset = nullptr;

void __fastcall SaveDecompressContinuationHook(void* context, void* block) {
    const bool success = block != nullptr;
    Postf("event=save-decompress-continuation success=%d tid=%lu", success ? 1 : 0,
          GetCurrentThreadId());
    if (success && g_snapshotDriver && g_runtime.StandaloneSessionEnabled() &&
        g_snapshotDriver->State() != prisonmp::SnapshotClientState::Loading) {
        Postf("event=save-dropped reason=not-awaited state=%d reset=%d", static_cast<int>(g_snapshotDriver->State()),
              g_saveReceiverReset ? 1 : 0);
        if (g_saveReceiverReset) {
            g_saveReceiverReset(context);
        }
        return;
    }
    if (success) {
        g_correlatedLoadBlock.store(block);
        if (g_snapshotDriver) {
            g_snapshotDriver->OnSaveDecompressSucceeded();
        }
    } else if (g_snapshotDriver) {
        g_snapshotDriver->OnSaveDecompressFailed();
    }
    g_saveDecompressContinuation(context, block);
}

// Read-only observation of the pinned synchronous save/world-load result
// point (0x7CC2D0): single exit, AL = 1 on success / 0 on failure, no async
// starters - the caller tests AL immediately, so the result is observed here
// AFTER the original returns. Only the OUTERMOST call whose block matches
// the armed continuation token is correlated: ordinary game loads and
// nested loads never satisfy the gate. Records thread-safe evidence only;
// the original result is forwarded untouched.
using SaveWorldLoadFn = uint8_t(__fastcall*)(void*, void*, void*);
SaveWorldLoadFn g_saveWorldLoad = nullptr;

uint8_t __fastcall SaveWorldLoadHook(void* world, void* block, void* aux) {
    void* expected = g_correlatedLoadBlock.load();
    const bool correlated = expected != nullptr && block == expected;
    bool observing = false;
    if (correlated) {
        observing = !g_worldLoadObserving.exchange(true);
    }
    const uint8_t result = g_saveWorldLoad(world, block, aux);
    if (observing) {
        g_worldLoadObserving.store(false);
        g_correlatedLoadBlock.store(nullptr); // one-shot: consume the token
        Postf("event=save-world-load result=%u tid=%lu", result, GetCurrentThreadId());
        if (g_snapshotDriver) {
            if (result != 0) {
                HoldAutosave(true);
                g_snapshotDriver->OnWorldLoadSucceeded();
            } else {
                g_snapshotDriver->OnWorldLoadFailed();
            }
        }
    }
    return result;
}

// Read-only observation of the pinned stock GameSpeedCallback (0x3CA970):
// logs the integer the stock dispatcher hands it and the signature-derived
// speed value observed right after the original returns. This distinguishes
// "queued dispatch never reached the handler" from "handler ran with an
// unexpected value" from "handler ran but the write is not observable".
void __fastcall GameSpeedCallbackHook(void* unused1, void* unused2, int32_t speed) {
    Postf("event=gamespeed-callback value=%d tid=%lu", speed, GetCurrentThreadId());
    g_gameSpeedCallback(unused1, unused2, speed);
    int32_t observed = -1;
    if (ReadStockGameSpeed(&observed)) {
        Postf("event=gamespeed-callback-observed value=%d", observed);
    } else {
        Postf("event=gamespeed-callback-observed-unavailable");
    }
    if (g_snapshotDriver) {
        g_snapshotDriver->OnSpeedObserved(speed);
    }
}

void RunManagerReset(const char* when) {
    void* manager = g_runtime.Manager();
    if (manager && g_managerReset) {
        Postf("event=session-reset when=%s tid=%lu", when, GetCurrentThreadId());
        // A join that was refused ends here, and what the server said
        // about it shows in the chat. With the server's prison on screen
        // (a reconnect) the chat was not hidden.
        g_joinBegun = false;
        UpdateChatHidden();
        g_managerReset(manager);
        if (g_runtime.StandaloneSessionEnabled()) {
            AttachInterface("reset");
        }
    }
}

void __fastcall SaveAckHook(void* self, int sender) {
    Postf("event=save-ack sender=%d tid=%lu", sender, GetCurrentThreadId());
    g_saveAck(self, sender);
}

void __fastcall ProcessingStartedHook(void* self, int sender) {
    Postf("event=processing-started sender=%d tid=%lu", sender, GetCurrentThreadId());
    g_processingStarted(self, sender);
}

void __fastcall JoinHook(void* self, const void* a, const void* b, const void* c) {
    Postf("event=host-start tid=%lu args=%p,%p,%p", GetCurrentThreadId(), a, b, c);
    prisonmp::game_mods::BeforeJoin();
    g_join(self, a, b, c);
    EnsureManagerCaptured(self);
    if (g_runtime.StandaloneSessionEnabled() && g_adapter) {
        g_adapter->OnUserHostingAction();
    }
}

void __fastcall HostHook(void* self, const void* a, const void* b, const void* c) {
    Postf("event=join-online tid=%lu args=%p,%p,%p", GetCurrentThreadId(), a, b, c);
    prisonmp::game_mods::BeforeJoin();
    g_joinBegun = true;
    UpdateChatHidden();
    g_host(self, a, b, c);
    EnsureManagerCaptured(self);
    if (g_runtime.StandaloneSessionEnabled() && g_adapter) {
        g_adapter->OnUserJoinAction();
    }
}

void __fastcall LeaveHook(void* self, bool a, bool b) {
    Postf("event=leave tid=%lu args=%d,%d caller=%p", GetCurrentThreadId(), a ? 1 : 0, b ? 1 : 0,
          _ReturnAddress());
    if (g_runtime.ReconnectTestEnabled() && g_reconnectTestSchedule.Armed() &&
        !g_reconnectTestSchedule.Fired()) {
        Postf("event=user-leave-preserved reason=reconnect-test tid=%lu", GetCurrentThreadId());
    }
    const auto source = reinterpret_cast<uintptr_t>(_ReturnAddress()) == g_closeMapLeaveReturn
                            ? prisonmp::StockLeaveSource::MapClose
                            : prisonmp::StockLeaveSource::Other;
    // A menu rotation while the joiner waits for its snapshot must not reach
    // the stock Leave: it clears the manager's session flag (+0x420), resets
    // the SaveGameSender (0x3C4140 -> 0x3E5270 on +0x540) and disconnects the
    // client, so the received save is never decompressed and loaded (every
    // chunk arrives, then nothing continues).
    // CloseMap ignores the result and standalone Photon is suppressed.
    if (g_runtime.StandaloneSessionEnabled() && g_adapter &&
        source == prisonmp::StockLeaveSource::MapClose && g_adapter->KeepsSessionOnMapClose()) {
        Postf("event=leave-skipped reason=map-close-before-world tid=%lu", GetCurrentThreadId());
        return;
    }
    g_leave(self, a, b);
    if (g_runtime.StandaloneSessionEnabled() && g_adapter && !g_adapter->OnUserLeave(source)) {
        Postf("event=leave-kept-session reason=map-close-before-world tid=%lu", GetCurrentThreadId());
        return;
    }
    // The game's own mods reload (a language pack from the Workshop picked
    // in Options, the mods window) saves the prison to a temporary file and
    // loads it back. In a session that load is this leave: say so, as the
    // player did not ask to leave.
    if (g_inRoom.load() && prisonmp::game_mods::InGameReload()) {
        Postf("event=session-left reason=game-mods-reload tid=%lu", GetCurrentThreadId());
        ShowChatNotice("The game reloaded its mods or language pack, and that left the server. "
                       "Press Join on the server list to come back.");
    }
    // Room traffic still queued for the game thread, or admitted by the
    // network thread just before this, belongs to the world just left; it
    // must never reach the prison that loads next.
    if (prisonmp::PrisonMPInterface* iface = g_interface.load()) {
        const size_t dropped = iface->EndRoom(kCustomRpcId);
        if (dropped != 0) {
            Postf("event=room-traffic-dropped reason=left count=%zu tid=%lu", dropped, GetCurrentThreadId());
        }
    }
    prisonmp::game_mods::OnWorldLeft();
    // Whatever was being joined is over.
    g_joinBegun = false;
    UpdateChatHidden();
    if (g_attractMapClose.load()) {
        // The menu changed the prison behind it. The player has opened
        // nothing: the game goes on waiting for its server.
        Postf("event=menu-prison-changed tid=%lu", GetCurrentThreadId());
    } else {
        // What loads next is the player's own, and it runs. A session that
        // binds later takes that back.
        g_ownPrison = true;
        if (g_options.mode == prisonmp::StandaloneMode::Connect && !g_beginJoinSubmitted.load() &&
            !g_enetAccepted.load() && !g_startupJoinDropped.exchange(true)) {
            Postf("event=startup-join-dropped reason=server-did-not-answer tid=%lu", GetCurrentThreadId());
        }
    }
    // The room's speed, or its pause, is not the next prison's.
    g_inRoom = false;
    g_stockActorId = 0;
    g_stockRole = static_cast<uint8_t>(prisonmp::StockRole::Unknown);
}

template <typename T>
bool ResolveCallAt(uintptr_t site, T& out) {
    if (*reinterpret_cast<const uint8_t*>(site) != 0xE8) {
        return false;
    }
    out = (T)(RelativeCallTarget(site));
    return true;
}

template <typename T>
bool ResolveDirectCall(const char* name, T& out);

// Every target comes from a call inside a pinned function; any site that is
// not the expected instruction leaves the final checkpoint off.
bool ResolveFinalSave() {
    uintptr_t build = 0;
    uintptr_t job = 0;
    uintptr_t send = 0;
    if (!ResolveDirectCall("SaveFullBuild", build) || !ResolveDirectCall("SaveCompressJob", job) ||
        !ResolveDirectCall("SaveCompressSend", send)) {
        return false;
    }
    uintptr_t queue = 0;
    bool ok = ResolveCallAt(build + 0x32, g_finalSave.alloc) && ResolveCallAt(build + 0x3E, g_finalSave.directoryConstruct) &&
              ResolveCallAt(build + 0xAC, g_finalSave.stringFree) && ResolveCallAt(build + 0xC5, g_finalSave.worldSave) &&
              ResolveCallAt(build + 0x1AC, queue) && ResolveCallAt(queue + 0x57, g_finalSave.directoryDestruct) &&
              ResolveCallAt(queue + 0x64, g_finalSave.sizedFree) && ResolveCallAt(job + 0x2E, g_finalSave.serialize) &&
              ResolveCallAt(job + 0x47, g_finalSave.compress) && ResolveCallAt(send + 0x186, g_finalSave.contentOwned);
    const auto* load = reinterpret_cast<const uint8_t*>(send + 0x18F);
    ok = ok && load[0] == 0x48 && load[1] == 0x8B && load[2] == 0x15;
    if (ok) {
        int32_t displacement = 0;
        std::memcpy(&displacement, load + 3, sizeof(displacement));
        g_finalSave.contentExcluded = reinterpret_cast<uint8_t**>(send + 0x18F + 7 + static_cast<intptr_t>(displacement));
    }
    Postf("event=final-checkpoint-resolved ok=%d", ok ? 1 : 0);
    return ok;
}

// The world's content (DLC) mask exactly as the stock sender reports it
// (0x3E5962): owned content that the excluded set (an MSVC std::set<int>)
// does not list.
uint32_t StockContentMask() {
    uint32_t mask = 0;
    for (int32_t bit = 0; bit < 15; ++bit) {
        if (!g_finalSave.contentOwned(bit, 0)) {
            continue;
        }
        uint8_t* head = *g_finalSave.contentExcluded;
        uint8_t* node = *reinterpret_cast<uint8_t**>(head + 8);
        uint8_t* found = head;
        while (node[0x19] == 0) {
            if (*reinterpret_cast<int32_t*>(node + 0x1C) < bit) {
                node = *reinterpret_cast<uint8_t**>(node + 0x10);
            } else {
                found = node;
                node = *reinterpret_cast<uint8_t**>(node);
            }
        }
        const bool excluded = found != head && bit >= *reinterpret_cast<int32_t*>(found + 0x1C);
        if (!excluded) {
            mask |= 1u << bit;
        }
    }
    return mask;
}

// Game calls only (no unwindable objects, C2712). Builds the FullSave
// Directory of the live world, serializes it and compresses it; the caller
// frees out->data.
bool BuildStockSaveRaw(void* world, StockSaveBuffer* out, uint32_t* mask) {
    __try {
        auto* directory = static_cast<uint8_t*>(g_finalSave.alloc(kStockDirectorySize));
        if (!directory) {
            return false;
        }
        g_finalSave.directoryConstruct(directory);
        if (*reinterpret_cast<size_t*>(directory + 0x18) == 15) {
            std::memcpy(directory, "FullSave", 9);
            *reinterpret_cast<size_t*>(directory + 0x10) = 8;
        }
        g_finalSave.worldSave(world, directory, true);
        StockString text{};
        text.capacity = 15;
        g_finalSave.serialize(directory, &text);
        g_finalSave.directoryDestruct(directory);
        g_finalSave.sizedFree(directory, kStockDirectorySize);
        g_finalSave.compress(out, &text);
        if (text.capacity >= 16) {
            g_finalSave.stringFree(&text, text.pointer, text.capacity + 1);
        }
        *mask = StockContentMask();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void UploadFinalCheckpoint(void* app) {
    void* world = *reinterpret_cast<void**>(static_cast<uint8_t*>(app) + kWorldOffsetInApp);
    if (!world) {
        Postf("event=final-checkpoint-skipped reason=no-world");
        return;
    }
    const uint64_t started = prisonmp::CurrentTimeMs();
    StockSaveBuffer compressed{};
    uint32_t mask = 0;
    const bool built = BuildStockSaveRaw(world, &compressed, &mask);
    std::vector<uint8_t> block;
    if (built && compressed.size > 0 && compressed.data) {
        const auto* bytes = static_cast<const uint8_t*>(compressed.data);
        block.assign(bytes, bytes + compressed.size);
    }
    if (compressed.data) {
        g_finalSave.sizedFree(compressed.data, 0);
    }
    std::vector<uint8_t> raw;
    std::string error = "build-failed";
    if (block.empty() || block.size() > prisonmp::kMaxCheckpointUploadBytes ||
        !prisonmp::DecompressStockBlock(block, raw, error)) {
        Postf("event=final-checkpoint-failed reason=%s bytes=%zu", error.c_str(), block.size());
        return;
    }
    const uint32_t uploadId = g_uploadNextId.fetch_add(1) + 1;
    std::vector<std::vector<uint8_t>> pieces;
    for (size_t offset = 0; offset < block.size(); offset += prisonmp::kMaxCheckpointUploadPieceBytes) {
        prisonmp::CheckpointUpload piece;
        piece.uploadId = uploadId;
        piece.contentMask = mask;
        piece.totalSize = static_cast<uint32_t>(block.size());
        piece.offset = static_cast<uint32_t>(offset);
        const size_t size = (std::min)(prisonmp::kMaxCheckpointUploadPieceBytes, block.size() - offset);
        piece.data.assign(block.begin() + static_cast<ptrdiff_t>(offset),
                          block.begin() + static_cast<ptrdiff_t>(offset + size));
        pieces.push_back(prisonmp::EncodeCheckpointUpload(piece));
    }
    {
        std::lock_guard<std::mutex> guard(g_uploadLock);
        g_uploadOutbox = std::move(pieces);
    }
    Postf("event=final-checkpoint-upload upload=%u bytes=%zu raw=%zu content-mask=0x%04x build-ms=%llu", uploadId,
          block.size(), raw.size(), mask, static_cast<unsigned long long>(prisonmp::CurrentTimeMs() - started));
    const uint64_t deadline = prisonmp::CurrentTimeMs() + kFinalCheckpointWaitMs;
    while (g_uploadAckId.load() != uploadId && g_enetAccepted.load() && prisonmp::CurrentTimeMs() < deadline) {
        Sleep(10);
    }
    if (g_uploadAckId.load() == uploadId) {
        Postf("event=final-checkpoint-acked upload=%u saved=%d ms=%llu", uploadId, g_uploadAckSaved.load() ? 1 : 0,
              static_cast<unsigned long long>(prisonmp::CurrentTimeMs() - started));
    } else {
        std::lock_guard<std::mutex> guard(g_uploadLock);
        g_uploadOutbox.clear();
        Postf("event=final-checkpoint-failed reason=%s upload=%u", g_enetAccepted.load() ? "timeout" : "disconnected",
              uploadId);
    }
}

// The close comes from the attract screen's load: its return address is on
// the stack two calls above the hook (the hook, LoadMap, the attract
// screen). A walk that finds nothing answers no.
bool ClosedByAttractScreen() {
    if (g_attractLoadMapReturn == 0) {
        return false;
    }
    void* frames[8] = {};
    const USHORT count = CaptureStackBackTrace(0, 8, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        if (reinterpret_cast<uintptr_t>(frames[i]) == g_attractLoadMapReturn) {
            return true;
        }
    }
    return false;
}

// Steam finished downloading an update for a Workshop mod that is enabled,
// and the game opens "Mods Updated" (also in the middle of a join).
// Accept on "Mods Updated". The game saves the prison on screen over
// saves/autosave.prison and reloads the player's mods. In a game started
// for a server the prison on screen is the menu's or the server's until the
// player opens one of their own, and the mods may be the server's: then the
// box only closes, as the game closes it after its own work.
using ModsUpdatedAcceptFn = void(__fastcall*)(void* modSystem, void* box);
ModsUpdatedAcceptFn g_modsUpdatedAccept = nullptr;

void __fastcall ModsUpdatedAcceptHook(void* modSystem, void* box) {
    if (g_runtime.StandaloneSessionEnabled() &&
        (!g_ownPrison.load() || prisonmp::game_mods::ServerSetInPlace())) {
        Postf("event=mods-updated-box-closed reason=%s tid=%lu",
              prisonmp::game_mods::ServerSetInPlace() ? "server-mods" : "not-the-players-prison",
              GetCurrentThreadId());
        if (box != nullptr) {
            auto** table = *static_cast<void***>(box);
            reinterpret_cast<void(__fastcall*)(void*)>(table[3])(box);
        }
        return;
    }
    g_modsUpdatedAccept(modSystem, box);
}

void __fastcall CloseMapHook(void* app, bool leaveNetwork) {
    // The close of a land purchase keeps the server's prison: the bigger one
    // the game loads next is still not the player's to autosave.
    if (leaveNetwork) {
        HoldAutosave(false);
    }
    if (g_finalSaveResolved && g_runtime.StandaloneSessionEnabled() &&
        g_options.mode == prisonmp::StandaloneMode::Connect && g_localAuthority.load() &&
        g_standaloneForwardingReady.load() && g_enetAccepted.load() && g_serverPeer.load()) {
        UploadFinalCheckpoint(app);
    }
    if (g_closeMapShutdownReturn != 0 && reinterpret_cast<uintptr_t>(_ReturnAddress()) != g_closeMapShutdownReturn) {
        // Only a close that leaves the network leaves the server's world. The
        // game also closes the map to make it bigger after a land purchase,
        // and stays in the session: switching to the player's own mods there
        // left the game unable to join again without a restart.
        prisonmp::game_mods::BeforeMapClose(leaveNetwork && g_adapter &&
                                            g_adapter->Phase() == prisonmp::SessionPhase::Joined &&
                                            !g_adapter->KeepsSessionOnMapClose());
    }
    // A leave to the menu loads the attract screen's prison from inside the
    // stock Leave: the mark is for this close only.
    const bool attract = ClosedByAttractScreen();
    const bool outer = g_attractMapClose.exchange(attract);
    g_closeMap(app, leaveNetwork);
    g_attractMapClose = outer;
    // The map that is built next is the menu's, or it is not.
    g_menuPrison = attract;
}

void SendQueuedUploads(ENetPeer* server) {
    std::vector<std::vector<uint8_t>> pieces;
    {
        std::lock_guard<std::mutex> guard(g_uploadLock);
        pieces.swap(g_uploadOutbox);
    }
    for (const auto& encoded : pieces) {
        ENetPacket* packet = encoded.empty() ? nullptr
                                             : enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE);
        if (packet) {
            enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Bulk), packet);
        }
    }
}

void* __fastcall ManagerConstructorHook(void* self) {
    void* result = g_managerConstructor(self);
    EnsureManagerCaptured(self);
    return result;
}

// Stock SynchronisationError(this, const std::string* cause): observed, then
// the original runs unchanged (it logs the cause and leaves the session). The
// cause is queued for the ENet worker, which reports it to the server.
using SynchronisationErrorFn = void(__fastcall*)(void*, const void*);
SynchronisationErrorFn g_synchronisationError = nullptr;
std::mutex g_stockErrorMutex;
std::string g_stockErrorCause;
std::atomic<bool> g_stockErrorPending{false};

// Copies an MSVC x64 std::string out of game memory (inline buffer below a
// capacity of 16, else the pointer at +0; size at +0x10, capacity at +0x18).
// SEH-guarded, raw pointers only.
size_t CopyStockString(const void* source, char* out, size_t capacity) {
    __try {
        const auto* bytes = static_cast<const uint8_t*>(source);
        const uint64_t size = *reinterpret_cast<const uint64_t*>(bytes + 0x10);
        const uint64_t reserved = *reinterpret_cast<const uint64_t*>(bytes + 0x18);
        const char* data = reserved >= 0x10 ? *reinterpret_cast<const char* const*>(bytes)
                                            : reinterpret_cast<const char*>(bytes);
        const size_t count = size < capacity ? static_cast<size_t>(size) : capacity;
        for (size_t i = 0; i < count; ++i) {
            out[i] = data[i];
        }
        return count;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void __fastcall SynchronisationErrorHook(void* self, const void* cause) {
    char buffer[prisonmp::kMaxSyncErrorBytes];
    const size_t size = cause ? CopyStockString(cause, buffer, sizeof(buffer)) : 0;
    std::string text(buffer, size);
    if (text.empty()) {
        text = "unknown";
    }
    Postf("event=stock-sync-error cause=%s tid=%lu", text.c_str(), GetCurrentThreadId());
    {
        std::lock_guard<std::mutex> lock(g_stockErrorMutex);
        g_stockErrorCause = std::move(text);
    }
    g_stockErrorPending = true;
    g_synchronisationError(self, cause);
}

// The game presents each frame with GDI32!SwapBuffers on its render thread;
// the chat panel is drawn into the back buffer first. Not in the pinned
// table: it is a system export, and the overlay falls back to its layered
// window when this hook is missing.
using SwapBuffersFn = BOOL(WINAPI*)(HDC);
SwapBuffersFn g_swapBuffers = nullptr;

BOOL WINAPI SwapBuffersHook(HDC deviceContext) {
    prisonmp::game_lua::OnFrame();
    prisonmp::game_view::OnFrame();
    prisonmp::game_watch::OnFrame(LocalIsAuthority() && prisonmp::game_mods::MapLoaded());
    prisonmp::game_menu::OnFrame();
    // Pages and panels would cover the open folder. They come back with the
    // prison.
    const bool folderOpen = prisonmp::game_menu::Open();
    prisonmp::UiOverlay::SetHidden(folderOpen);
    prisonmp::nui::SetHidden(folderOpen);
    prisonmp::game_orders::OnFrame(LocalIsAuthority() && prisonmp::game_mods::MapLoaded());
    // Layers, back to front: HTML pages, native panels, chat. A page that
    // has focus comes in front of the panels (they do not take the mouse
    // while it has it), so an open page is never covered by them.
    const bool pageInFront = prisonmp::nui::HasFocus();
    if (!pageInFront) {
        prisonmp::nui::DrawInFrame(deviceContext);
    }
    prisonmp::UiOverlay::DrawInFrame(deviceContext);
    if (pageInFront) {
        prisonmp::nui::DrawInFrame(deviceContext);
    }
    prisonmp::ChatOverlay::DrawInFrame(deviceContext);
    prisonmp::lab::OnFrame(deviceContext);
    return g_swapBuffers(deviceContext);
}

void CreateSwapBuffersHook() {
    const HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    void* target = gdi ? reinterpret_cast<void*>(GetProcAddress(gdi, "SwapBuffers")) : nullptr;
    const auto status = target ? MH_CreateHook(target, reinterpret_cast<void*>(&SwapBuffersHook),
                                               reinterpret_cast<void**>(&g_swapBuffers))
                               : MH_ERROR_FUNCTION_NOT_FOUND;
    Postf("event=overlay-swap-hook ok=%d status=%d", status == MH_OK ? 1 : 0, static_cast<int>(status));
}

// The game's debug print (0xF26B0) opens debug.txt, writes the line and
// closes the file for every call, on the calling thread. A warning it
// repeats for every object in every frame then takes a good part of the
// frame (prisonmp/repeat_filter.h). The text is made here as the game makes
// it, 0x2800 bytes at most, and goes on to the game's own print unless the
// same line has just been written three times this second. What was left
// out is counted in the log before the next one.
void __cdecl DebugLogHook(const char* format, ...) {
    if (format == nullptr || g_debugLogOriginal == nullptr) {
        return;
    }
    char text[0x2800];
    va_list args;
    va_start(args, format);
    const int length = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (length < 0) {
        text[0] = 0;
    }
    text[sizeof(text) - 1] = 0;
    prisonmp::RepeatFilter::Verdict verdict;
    {
        std::lock_guard lock(g_debugLogRepeatsMutex);
        verdict = g_debugLogRepeats.Offer(text, GetTickCount64());
    }
    if (verdict.firstLeftOut) {
        std::string line(text);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
            line.pop_back();
        }
        Postf("event=game-log-repeats text=%.200s", line.c_str());
    }
    if (!verdict.write) {
        return;
    }
    if (verdict.leftOut != 0) {
        g_debugLogOriginal("%s", prisonmp::RepeatNote(verdict.leftOut).c_str());
    }
    g_debugLogOriginal("%s", text);
}

template <typename T>
bool CreateNamedHook(const char* name, void* hook, T* original) {
    const auto it = g_addresses.find(name);
    if (it == g_addresses.end()) {
        Postf("event=hook-missing name=%s", name);
        return false;
    }
    const auto status = MH_CreateHook(it->second, hook, reinterpret_cast<void**>(original));
    if (status != MH_OK) {
        Postf("event=hook-create-failed name=%s status=%d", name, static_cast<int>(status));
        return false;
    }
    return true;
}

// Direct-call targets are invoked through their raw addresses; they are not
// hooked and must not go through MH_CreateHook (no detour, no trampoline).
template <typename T>
bool ResolveDirectCall(const char* name, T& out) {
    const auto it = g_addresses.find(name);
    if (it == g_addresses.end()) {
        Postf("event=direct-call-missing name=%s", name);
        return false;
    }
    out = reinterpret_cast<T>(it->second);
    Postf("event=direct-call-resolved name=%s", name);
    return true;
}

void QueueChatLine(std::string text);
void QueueLabKey(const std::string& key);
prisonmp::game_menu::Actions ServerMenuActions();

bool InstallHooks() {
    const auto status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
        Postf("event=minhook-init-failed status=%d", static_cast<int>(status));
        return false;
    }
    bool ok = true;
    ok &= CreateNamedHook("Join", &JoinHook, &g_join);
    ok &= CreateNamedHook("DebugLog", &DebugLogHook, &g_debugLogOriginal);
    ok &= CreateNamedHook("ModsUpdatedAccept", &ModsUpdatedAcceptHook, &g_modsUpdatedAccept);
    ok &= CreateNamedHook("Host", &HostHook, &g_host);
    ok &= CreateNamedHook("Leave", &LeaveHook, &g_leave);
    ok &= CreateNamedHook("QueuedSend", &QueuedSendHook, &g_queuedSend);
    ok &= CreateNamedHook("CustomEvent", &CustomEventHook, &g_customEvent);
    ok &= CreateNamedHook("TypedDispatch", &TypedDispatchHook, &g_typedDispatch);
    ok &= CreateNamedHook("SaveCompressSend", &SaveCompressSendHook, &g_saveCompressSend);
    ok &= CreateNamedHook("SaveChunkCount", &SaveChunkCountHook, &g_saveChunkCount);
    ok &= CreateNamedHook("SaveReceive", &SaveReceiveHook, &g_saveReceive);
    ok &= CreateNamedHook("SaveDecompressContinuation", &SaveDecompressContinuationHook, &g_saveDecompressContinuation);
    // The continuation's first call, at +0x27 (E8 rel32, part of its
    // signature), is the receiver's reset.
    if (const auto found = g_addresses.find("SaveDecompressContinuation"); found != g_addresses.end()) {
        const uint8_t* call = static_cast<const uint8_t*>(found->second) + 0x27;
        if (*call == 0xE8) {
            int32_t offset = 0;
            std::memcpy(&offset, call + 1, sizeof(offset));
            g_saveReceiverReset = reinterpret_cast<SaveReceiverResetFn>(const_cast<uint8_t*>(call) + 5 + offset);
        }
    }
    ok &= CreateNamedHook("SaveWorldLoad", &SaveWorldLoadHook, &g_saveWorldLoad);
    ok &= CreateNamedHook("GameSpeedCallback", &GameSpeedCallbackHook, &g_gameSpeedCallback);
    ok &= CreateNamedHook("SaveAck", &SaveAckHook, &g_saveAck);
    ok &= CreateNamedHook("ProcessingStarted", &ProcessingStartedHook, &g_processingStarted);
    ok &= CreateNamedHook("ManagerConstructor", &ManagerConstructorHook, &g_managerConstructor);
    ok &= CreateNamedHook("SynchronisationError", &SynchronisationErrorHook, &g_synchronisationError);
    ok &= CreateNamedHook("ManagerIsAuthority", &ManagerIsAuthorityHook, &g_managerIsAuthority);
    ok &= CreateNamedHook("ClockButtonRender", &ClockButtonRenderHook, &g_clockButtonRender);
    ok &= CreateNamedHook("ClockButtonEvent", &ClockButtonEventHook, &g_clockButtonEvent);
    ok &= CreateNamedHook("MainMenuBuild", &MainMenuBuildHook, &g_mainMenuBuild);
    ok &= CreateNamedHook("ReadNewObject", &ReadNewObjectHook, &g_readNewObject);
    ok &= CreateNamedHook("WorldSimulate", &WorldSimulateHook, &g_worldSimulate);
    ok &= CreateNamedHook("ClientContrabandUpdate", &ClientContrabandUpdateHook, &g_clientContrabandUpdate);
    ok &= CreateNamedHook("StaffBudgetAllows", &StaffBudgetAllowsHook, &g_staffBudgetAllows);
    ok &= CreateNamedHook("CloseMap", &CloseMapHook, &g_closeMap);
    ok &= CreateNamedHook("CanAutosave", &CanAutosaveHook, &g_canAutosave);
    ok &= CreateNamedHook("InterfaceConstructor", &InterfaceConstructorHook, &g_interfaceConstructor);
    if (ok) {
        for (size_t site = 0; site < kSpeedControlSites.size(); ++site) {
            uintptr_t address = 0;
            ok &= ResolveDirectCall(kSpeedControlSites[site].name, address);
            g_speedControlReturns[site] = address + kSpeedControlSites[site].returnOffset;
        }
        ok &= ResolveDirectCall("ClockButtonRender", g_buttonLightReturn);
        g_buttonLightReturn += kButtonLightAuthorityReturn;
        uintptr_t buttonEvent = 0;
        ok &= ResolveDirectCall("ClockButtonEvent", buttonEvent);
        if (buttonEvent) {
            g_windowButtonEvent = reinterpret_cast<ClockButtonEventFn>(RelativeCallTarget(buttonEvent + kWindowEventCall));
        }
        ok &= ResolveDirectCall("DrawCentredText", g_drawCentredText);
        uintptr_t updateDispatch = 0;
        ok &= ResolveDirectCall("WorldUpdateDispatch", updateDispatch);
        if (updateDispatch) {
            g_worldClientUpdate = reinterpret_cast<WorldUpdateFn>(RelativeCallTarget(updateDispatch + 0x22));
        }
        uintptr_t plainCreate = 0;
        ok &= ResolveDirectCall("PlainWorldObjectCreate", plainCreate);
        if (plainCreate) {
            g_gameOperatorNew = reinterpret_cast<GameOperatorNewFn>(RelativeCallTarget(plainCreate + 0x05));
            g_worldObjectConstructor =
                reinterpret_cast<WorldObjectConstructorFn>(RelativeCallTarget(plainCreate + 0x12));
        }
        // Direct calls resolved from the pinned table (no hooks attached).
        ok &= ResolveDirectCall("RoomJoinCallback", g_roomJoinCallback);
        ok &= ResolveDirectCall("RoomStartCallback", g_roomStartCallback);
        ok &= ResolveDirectCall("ManagerReset", g_managerReset);
        ok &= ResolveDirectCall("DebugLog", g_debugLog);
        ok &= ResolveDirectCall("Host", g_managerJoinTransition);
        ok &= ResolveDirectCall("GameStringDestroy", g_gameStringDestroy);
        ok &= ResolveDirectCall("CloseMap", g_closeMapLeaveReturn);
        const uintptr_t shutdownCall =
            reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + kShutdownCloseMapCall;
        if (g_closeMapLeaveReturn != 0 && *reinterpret_cast<const uint8_t*>(shutdownCall) == 0xE8 &&
            RelativeCallTarget(shutdownCall) == g_closeMapLeaveReturn) {
            g_closeMapShutdownReturn = shutdownCall + 5;
        } else {
            Postf("event=mods-map-close-unavailable reason=shutdown-call");
        }
        // The attract screen's load, checked against the calls it is told
        // by: its call goes to LoadMap, and LoadMap's goes to CloseMap.
        const uintptr_t module = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const uintptr_t attractCall = module + kAttractLoadMapCall;
        const uintptr_t loadMapCloseCall = module + kLoadMapCloseMapCall;
        if (g_closeMapLeaveReturn != 0 && *reinterpret_cast<const uint8_t*>(attractCall) == 0xE8 &&
            RelativeCallTarget(attractCall) == module + kLoadMap &&
            *reinterpret_cast<const uint8_t*>(loadMapCloseCall) == 0xE8 &&
            RelativeCallTarget(loadMapCloseCall) == g_closeMapLeaveReturn) {
            g_attractLoadMapReturn = attractCall + 5;
        } else {
            Postf("event=attract-screen-unavailable reason=load-call");
        }
        g_closeMapLeaveReturn += kCloseMapLeaveReturnOffset;
        g_finalSaveResolved = ResolveFinalSave();
    }
    if (!ok) {
        return false;
    }
    prisonmp::lab::Init(
        &ModLog, [](const std::string& text) { QueueChatLine(text); },
        [](const std::string& key) { QueueLabKey(key); });
    prisonmp::game_view::Install(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)), &ModLog);
    prisonmp::game_research::Install(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)),
                                     reinterpret_cast<uint8_t*>(g_addresses["ResearchAdvance"]), &ModLog);
    prisonmp::game_orders::Install(reinterpret_cast<uint8_t*>(g_addresses["EmergencyChange"]),
                                   reinterpret_cast<uint8_t*>(g_addresses["LockdownToggle"]),
                                   reinterpret_cast<uint8_t*>(g_addresses["PrisonerCalmDown"]),
                                   reinterpret_cast<uint8_t*>(g_addresses["IsStaffType"]),
                                   reinterpret_cast<uint8_t*>(g_addresses["PrisonerStaysOut"]),
                                   reinterpret_cast<uint8_t*>(g_addresses["WorkQueueFinish"]), &ModLog);
    prisonmp::game_lua::SetLocalActorSource([]() -> uint16_t { return g_runtime.Identity().actorId; });
    prisonmp::game_lua::Install(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)),
                                reinterpret_cast<uint8_t*>(g_addresses["ScriptSystemInit"]),
                                &prisonmp::game_mods::MapLoaded, &ModLog);
    prisonmp::game_menu::Addresses menu;
    menu.build = reinterpret_cast<uint8_t*>(g_addresses["MainMenuBuild"]);
    menu.create = reinterpret_cast<uint8_t*>(g_addresses["MainMenuCreate"]);
    menu.click = reinterpret_cast<uint8_t*>(g_addresses["MainMenuClick"]);
    menu.draw = reinterpret_cast<uint8_t*>(g_addresses["MainMenuDraw"]);
    menu.removeElement = reinterpret_cast<uint8_t*>(g_addresses["WindowRemoveButton"]);
    prisonmp::game_menu::Install(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)), menu, ServerMenuActions(),
                                 &ModLog);
    CreateSwapBuffersHook();
    const auto enableStatus = MH_EnableHook(MH_ALL_HOOKS);
    if (enableStatus != MH_OK) {
        Postf("event=minhook-enable-failed status=%d", static_cast<int>(enableStatus));
        return false;
    }
    Postf("event=hooks-enabled count=22");
    return true;
}

// Drives the standalone session flow from the ENet worker: the auto join
// transition for --prisonmp-connect, session request/ready sends, and the
// awaiting deadline. No world/session mutation happens on this thread; game
// work is marshalled through SubmitGameControl.
// Network-thread-only resource delivery state, reset with each SessionRequest.
prisonmp::ResourceReceiver g_resources;
prisonmp::Sha256Digest g_expectedResourceSet{};
bool g_resourceReadySent = false;

// An authorized server speed control takes the same stock paths the
// snapshot resume uses: RPC96 through the wrong-thread dispatch queue on the
// host (the authority), the joiner-speed control on the game thread otherwise.
void ApplySpeedHere(int32_t speed) {
    g_speedKeeper.OnChange(prisonmp::CurrentTimeMs());
    if (LocalIsAuthority()) {
        SubmitStockGameSpeed(speed);
        return;
    }
    prisonmp::ControlMessage apply;
    apply.kind = prisonmp::ControlKind::ApplyJoinerSpeed;
    apply.speed = speed;
    SubmitControlMessage(apply);
}

void ApplyServerResourceSpeed(int32_t speed) {
    g_serverSpeed = speed;
    ApplySpeedHere(speed);
    Postf("event=resource-speed-submitted value=%d role=%s", speed, LocalIsAuthority() ? "host" : "joiner");
}

// Client entry points of the verified set, run on this ENet worker thread.
// Scripts never touch game memory from here: game Lua chunks are queued for
// the game thread (game_lua) and their results come back as local events.
// Resource UI: client resources edit the model on the network thread, the
// UI overlay thread draws it and queues button clicks, and the network
// thread hands the clicks to the resources as local events.
prisonmp::UiModel g_uiModel;
std::mutex g_uiLock;
std::vector<prisonmp::UiHit> g_uiClicks;
// Clicks on the proxy's own panel, which no resource hears of.
std::vector<prisonmp::UiHit> g_ownUiClicks;

void QueueUiClick(const prisonmp::UiHit& hit) {
    std::lock_guard<std::mutex> guard(g_uiLock);
    std::vector<prisonmp::UiHit>& clicks = hit.resource == prisonmp::kOwnUiResource ? g_ownUiClicks : g_uiClicks;
    if (clicks.size() < 16) {
        clicks.push_back(hit);
    }
}

void UiChanged() {
    static bool started = false;
    if (!started) {
        started = true;
        Postf("event=ui-overlay-started ok=%d", prisonmp::UiOverlay::Start(g_uiModel, g_uiLock, QueueUiClick) ? 1 : 0);
    }
    prisonmp::UiOverlay::Invalidate();
}

prisonmp::ClientResourceHost g_resourceHost{prisonmp::ClientResourceActions{
    [](const std::string& line) { Postf("%s", line.c_str()); },
    [](int32_t speed) { ApplyServerResourceSpeed(speed); },
    [](const prisonmp::ScriptEvent& event) {
        ENetPeer* server = g_serverPeer.load();
        const std::vector<uint8_t> encoded = prisonmp::EncodeScriptEvent(event);
        ENetPacket* packet = server && !encoded.empty()
                                 ? enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE)
                                 : nullptr;
        if (!packet) {
            return false;
        }
        enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
        return true;
    },
    []() { return g_runtime.Identity().actorId; },
    [](const std::string& source, const std::string& resultEvent) {
        return prisonmp::game_lua::QueueEval(source, resultEvent);
    },
    [](const std::string& resource, const std::string& id, const prisonmp::ScriptValue& spec, std::string& error) {
        bool set = false;
        {
            std::lock_guard<std::mutex> guard(g_uiLock);
            set = g_uiModel.SetPanel(resource, id, spec, error);
        }
        if (set) {
            UiChanged();
        }
        return set;
    },
    [](const std::string& resource, const std::string& id) {
        bool removed = false;
        {
            std::lock_guard<std::mutex> guard(g_uiLock);
            removed = g_uiModel.RemovePanel(resource, id);
        }
        if (removed) {
            UiChanged();
        }
        return removed;
    },
    [](const std::string& resource, const std::string& text, int32_t seconds, std::string& error) {
        bool shown = false;
        {
            std::lock_guard<std::mutex> guard(g_uiLock);
            shown = g_uiModel.Notify(resource, text, seconds, GetTickCount64(), error);
        }
        if (shown) {
            UiChanged();
        }
        return shown;
    },
    [](const std::string& resource) {
        {
            std::lock_guard<std::mutex> guard(g_uiLock);
            g_uiModel.RemoveResource(resource);
        }
        prisonmp::UiOverlay::Invalidate();
    },
    [](const std::string& kind, prisonmp::ScriptValue& out) {
        prisonmp::game_view::View view;
        if (!prisonmp::game_mods::MapLoaded() || !prisonmp::game_view::Read(view)) {
            return false;
        }
        const auto number = [](double value) {
            prisonmp::ScriptValue v;
            v.type = prisonmp::ScriptValueType::Number;
            v.numberValue = value;
            return v;
        };
        out.type = prisonmp::ScriptValueType::Table;
        out.tableKeys = {prisonmp::ScriptString("x"), prisonmp::ScriptString("y")};
        if (kind == "camera") {
            out.tableValues = {number(view.cameraX), number(view.cameraY)};
            out.tableKeys.push_back(prisonmp::ScriptString("zoom"));
            out.tableValues.push_back(number(view.zoom));
        } else {
            out.tableValues = {number(view.mouseX), number(view.mouseY)};
        }
        return true;
    },
    [](const std::string& kind, const prisonmp::ScriptValue& argument) {
        if (kind != "setCamera" || argument.tableValues.size() != 2 || !prisonmp::game_mods::MapLoaded()) {
            return false;
        }
        return prisonmp::game_view::RequestCamera(static_cast<float>(argument.tableValues[0].numberValue),
                                                  static_cast<float>(argument.tableValues[1].numberValue));
    },
    [](const std::string& resource, const prisonmp::UiBundle& ui) { prisonmp::nui::Open(resource, ui); },
    [](const std::string& resource) { prisonmp::nui::Close(resource); },
    [](const std::string& resource, const std::string& kind, const prisonmp::ScriptValue& argument) {
        return prisonmp::nui::Control(resource, kind, argument);
    }}};

// NUI: the host's log lines, and each page callback handed to its resource's
// client script (404 when no script took it, 400 for a body that is not JSON).
void PollNui() {
    prisonmp::nui::Drained drained = prisonmp::nui::Drain();
    for (const std::string& line : drained.logs) {
        Postf("%s", line.c_str());
    }
    for (const prisonmp::nui::Callback& callback : drained.callbacks) {
        prisonmp::ScriptValue data;
        if (!prisonmp::JsonToScriptValue(callback.json, data)) {
            prisonmp::nui::Reply(callback.id, 400, "{}");
            continue;
        }
        const bool handled = g_resourceHost.OnNuiCallback(callback.resource, callback.name, data, callback.id);
        Postf("event=nui-callback resource=%s name=%s handled=%d", callback.resource.c_str(), callback.name.c_str(),
              handled ? 1 : 0);
        if (!handled) {
            prisonmp::nui::Reply(callback.id, 404, "{}");
        }
    }
}

// A server resource's chunk for this game's simulator state. A game that is
// not the simulator, or cannot queue it, answers at once with the failure.
void OnSimulatorEvalRequest(ENetPeer* server, const prisonmp::ScriptEvent& event) {
    uint32_t id = 0;
    std::string source;
    if (!prisonmp::ParseSimulatorEval(event, id, source)) {
        Postf("event=simulator-eval-rejected reason=malformed");
        return;
    }
    const char* refusal = !LocalIsAuthority()                                   ? "not the simulator"
                          : !prisonmp::game_lua::QueueSimulatorEval(id, source) ? "the game's Lua is unavailable or busy"
                                                                               : nullptr;
    Postf("event=simulator-eval-received id=%u bytes=%zu queued=%d", id, source.size(), refusal == nullptr ? 1 : 0);
    if (refusal != nullptr) {
        prisonmp::ScriptValue ok;
        ok.type = prisonmp::ScriptValueType::Bool;
        SendControl(server, prisonmp::EncodeScriptEvent(
                                prisonmp::MakeSimulatorResult(id, {ok, prisonmp::ScriptString(refusal)})));
    }
}

void DriveStandaloneSession(ENetPeer* server) {
    if (!g_adapter) {
        return;
    }
    static std::atomic<bool> waitingLogged = false;
    const bool maySubmit = !g_startupJoinDropped.load() &&
                           prisonmp::MaySubmitBeginManagedJoin(g_enetAccepted.load(), g_runtime.Manager() != nullptr,
                                                               g_workerReady.load(), g_beginJoinSubmitted.load());
    if (!maySubmit && !g_beginJoinSubmitted.load() && g_options.mode == prisonmp::StandaloneMode::Connect &&
        !waitingLogged.exchange(true)) {
        Postf("event=begin-managed-join-waiting accepted=%d manager=%d worker=%d tid=%lu",
              g_enetAccepted.load() ? 1 : 0, g_runtime.Manager() != nullptr ? 1 : 0,
              g_workerReady.load() ? 1 : 0, GetCurrentThreadId());
    }
    if (maySubmit) {
        prisonmp::ControlMessage begin;
        begin.kind = prisonmp::ControlKind::BeginManagedJoin;
        if (SubmitControlMessage(begin)) {
            g_beginJoinSubmitted = true;
            Postf("event=begin-managed-join-submitted tid=%lu", GetCurrentThreadId());
        }
    }

    // A rejoin runs the first join again once the transport is accepted:
    // the managed join on the game thread, then a fresh SessionRequest.
    if (g_beginJoinSubmitted.load() && g_enetAccepted.load() && g_runtime.Manager() != nullptr &&
        g_workerReady.load() && g_adapter->PollRejoin(prisonmp::CurrentTimeMs())) {
        prisonmp::ControlMessage begin;
        begin.kind = prisonmp::ControlKind::BeginManagedJoin;
        if (SubmitControlMessage(begin)) {
            Postf("event=rejoin-submitted tid=%lu", GetCurrentThreadId());
        }
    }

    // Wire order: never consume (and thus never lose) the adapter's pending
    // request/ready while the peer handshake is incomplete. This keeps a
    // reconnect-with-token request on the wire only after the fresh
    // HelloAccepted, which the server requires before any session message.
    static std::atomic<bool> heldLogged = false;
    const bool maySend = prisonmp::MaySendSessionTraffic(server != nullptr, g_enetAccepted.load());
    if (!maySend && !heldLogged.exchange(true)) {
        Postf("event=session-traffic-held reason=handshake-pending tid=%lu", GetCurrentThreadId());
    }

    // The player loaded or started another prison: end the session on the
    // server, keep the connection, and stop the server's resources here.
    prisonmp::SessionEnded leave;
    if (maySend && server && g_adapter->PollSessionLeave(leave)) {
        const auto encoded = prisonmp::EncodeSessionEnded(leave);
        if (ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE)) {
            enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
        }
        g_resources = prisonmp::ResourceReceiver{};
        g_resourceReadySent = false;
        g_resourceHost.Reset();
        Postf("event=session-leave-sent session=%llu actor=%u", static_cast<unsigned long long>(leave.sessionId),
              leave.actorId);
    }

    prisonmp::SessionRequest request;
    if (maySend && g_adapter->PollSessionRequest(request)) {
        if (!server) {
            Postf("event=session-request-dropped reason=no-peer role=%u nonce=%lu",
                  static_cast<unsigned>(request.role), static_cast<unsigned long>(request.requestNonce));
        } else {
            request.steamId = g_options.steamId;
            ReportDlc("join", request.dlcKnown, request.dlc);
            if (const prisonmp::IdentityKey* key = IdentityKey()) {
                request.identityProof = prisonmp::IdentityProof(*key, g_serverId);
            }
            g_resources = prisonmp::ResourceReceiver{};
            g_resourceReadySent = false;
            g_resourceHost.Reset();
            g_expectedResourceSet = request.expectedResourceSet;
            request.joinProof = prisonmp::JoinProof(g_options.joinPassword, g_serverId, g_joinChallenge);
            const auto encoded = prisonmp::EncodeSessionRequest(request);
            ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE);
            if (packet) {
                enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
                Postf("event=session-request-sent role=%u nonce=%lu reconnect=%d",
                      static_cast<unsigned>(request.role), static_cast<unsigned long>(request.requestNonce),
                      request.reconnectToken != 0 ? 1 : 0);
            }
        }
    }

    prisonmp::SessionReady ready;
    if (maySend && g_adapter->PollHostReady(ready)) {
        if (!server) {
            Postf("event=session-ready-dropped reason=no-peer session=%llu actor=%u",
                  static_cast<unsigned long long>(ready.sessionId), ready.actorId);
        } else {
            const auto encoded = prisonmp::EncodeSessionReady(ready);
            ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE);
            if (packet) {
                enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
                Postf("event=session-ready-sent session=%llu actor=%u transfer=%llu",
                      static_cast<unsigned long long>(ready.sessionId), ready.actorId,
                      static_cast<unsigned long long>(ready.transferId));
            }
        }
    }
}

// Sends snapshot controls the game-thread driver emitted (host Paused, joiner
// Loaded, host Resumed) and the joiner's post-resume SessionReady with the
// bound transfer id. Wire order rules from DriveStandaloneSession apply.
// Any other path that changes this game's speed is put back to the server's
// speed when SpeedKeeper says so, and never while a snapshot transfer owns the
// speed. The game has a few: it ends its own pauses and slows down for some
// events.
void EnforceServerSpeed() {
    if (!SpeedControlsLocked() || !(LocalIsAuthority() || ServerPrisonLoaded()) || !g_snapshotDriver) {
        return;
    }
    const auto state = g_snapshotDriver->State();
    if (state != prisonmp::SnapshotClientState::Idle &&
        state != prisonmp::SnapshotClientState::Complete &&
        state != prisonmp::SnapshotClientState::Aborted) {
        return;
    }
    int32_t observed = 0;
    if (!ReadStockGameSpeed(&observed)) {
        return;
    }
    const int32_t expected = g_serverSpeed.load();
    if (!g_speedKeeper.Due(LocalIsAuthority(), observed, expected, prisonmp::CurrentTimeMs())) {
        return;
    }
    Postf("event=speed-corrected observed=%d expected=%d", observed, expected);
    ApplySpeedHere(expected);
}

void DriveSnapshotTransfer(ENetPeer* server) {
    if (!g_snapshotDriver || !server || !g_enetAccepted.load()) {
        return;
    }
    const auto identity = g_runtime.Identity();
    prisonmp::SnapshotOutgoingEvent event;
    while (g_snapshotDriver->PollEvent(event)) {
        if (event.isSpeedChange) {
            // Deliver through the proven wrong-thread dispatch queue (this
            // thread is not the game thread, so the dispatcher enqueues and
            // the game-thread pump runs it in FIFO order), then submit a
            // local ConfirmSpeed control BEHIND it on the same queue: when
            // that control reaches the game thread, the queued speed change
            // has already run, and the driver confirms actual application
            // before Paused is ever emitted. A joiner only ever changes speed
            // on Resume, and RPC96 has no effect off the authority, so it
            // runs the stock callback through a local control instead.
            if (!LocalIsAuthority()) {
                prisonmp::ControlMessage apply;
                apply.kind = prisonmp::ControlKind::ApplyJoinerSpeed;
                apply.speed = event.speed;
                g_serverSpeed = event.speed;
                g_speedKeeper.OnChange(prisonmp::CurrentTimeMs());
                SubmitControlMessage(apply);
                Postf("event=joiner-speed-requested value=%d tid=%lu", event.speed,
                      GetCurrentThreadId());
                continue;
            }
            // A restored speed is the server's: what was read at the pause can
            // be older than a change that was on its way.
            SubmitStockGameSpeed(event.speed == 0 ? 0 : g_serverSpeed.load());
            g_speedKeeper.OnChange(prisonmp::CurrentTimeMs());
            if (event.speed == 0) {
                prisonmp::ControlMessage confirm;
                confirm.kind = prisonmp::ControlKind::ConfirmSpeed;
                SubmitControlMessage(confirm);
                Postf("event=speed-confirm-requested tid=%lu", GetCurrentThreadId());
            }
            continue;
        }
        auto control = event.control;
        control.actorId = identity.actorId;
        const auto encoded = prisonmp::EncodeSnapshotControl(control);
        ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE);
        if (packet) {
            enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
            Postf("event=snapshot-control-sent phase=%u transfer=%llu tid=%lu",
                  static_cast<unsigned>(control.phase),
                  static_cast<unsigned long long>(control.transferId), GetCurrentThreadId());
        }
    }
    uint64_t readyTransfer = 0;
    if (g_snapshotDriver->PollSessionReady(&readyTransfer)) {
        g_adapter->OnJoinerWorldLoaded();
        prisonmp::SessionReady ready;
        ready.sessionId = identity.sessionId;
        ready.actorId = identity.actorId;
        ready.transferId = readyTransfer;
        const auto encoded = prisonmp::EncodeSessionReady(ready);
        ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE);
        if (packet) {
            // Gameplay, not Control: ENet orders only within a channel, and
            // the server must see this ready before the joiner's next events.
            enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Gameplay), packet);
            Postf("event=session-ready-sent session=%llu actor=%u transfer=%llu",
                  static_cast<unsigned long long>(ready.sessionId), ready.actorId,
                  static_cast<unsigned long long>(ready.transferId));
            // The reconnect test drops a joiner that is in its loaded world,
            // never one still inside its snapshot transfer.
            if (g_runtime.ReconnectTestEnabled() && g_reconnectTestSchedule.Arm(prisonmp::CurrentTimeMs())) {
                Postf("event=reconnect-test-armed delay-ms=2000 tid=%lu", GetCurrentThreadId());
            }
        }
    }
}

std::atomic<uint16_t> g_clientId{0};

// Verifies the delivered client resource set and answers ResourceReady,
// which the server requires before SessionAccepted. Verified entries stay in
// g_resources for the client resource runtime; nothing here executes them.
void HandleResourceDelivery(const ENetEvent& event, prisonmp::MessageType type) {
    std::string error = "malformed resource message";
    bool ok = false;
    if (type == prisonmp::MessageType::ResourceManifest) {
        prisonmp::ResourceManifest manifest;
        ok = prisonmp::DecodeResourceManifest(event.packet->data, event.packet->dataLength, manifest) &&
             g_resources.OnManifest(manifest, g_expectedResourceSet, error);
        Postf("event=resource-manifest-received resources=%zu ok=%d", manifest.resources.size(),
              ok ? 1 : 0);
    } else {
        prisonmp::ResourceChunk chunk;
        ok = prisonmp::DecodeResourceChunk(event.packet->data, event.packet->dataLength, chunk) &&
             g_resources.OnChunk(chunk, error);
    }
    if (!ok) {
        Postf("event=resource-rejected reason=%s", error.c_str());
        prisonmp::Disconnect disconnect;
        disconnect.clientId = g_clientId.load();
        disconnect.reason = prisonmp::DisconnectReason::ResourceMismatch;
        disconnect.message = "resource verification failed";
        const auto encoded = prisonmp::EncodeDisconnect(disconnect);
        if (ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE)) {
            enet_peer_send(event.peer, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
        }
        enet_peer_disconnect_later(event.peer, 0);
        return;
    }
    if (g_adapter) {
        g_adapter->OnResourceProgress(prisonmp::CurrentTimeMs());
    }
    if (g_resourceReadySent || !g_resources.Complete()) {
        return;
    }
    prisonmp::ResourceReady ready;
    ready.setHash = g_resources.SetHash();
    const auto encoded = prisonmp::EncodeResourceReady(ready);
    if (ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE)) {
        enet_peer_send(event.peer, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
        g_resourceReadySent = true;
        g_resourceHost.SetResources(g_resources.Resources());
        Postf("event=resource-set-verified resources=%zu set-prefix=%02x%02x%02x%02x",
              g_resources.Resources().size(), ready.setHash[0], ready.setHash[1], ready.setHash[2],
              ready.setHash[3]);
    }
}

// Presence and chat: the network thread feeds the model, the overlay thread
// draws it and queues typed lines, and the network thread sends them.
prisonmp::ChatModel g_chat;
std::mutex g_chatLock;
std::vector<std::string> g_chatOutbox;
prisonmp::ChatOverlay g_chatOverlay;

void QueueChatLine(std::string text) {
    std::lock_guard<std::mutex> guard(g_chatLock);
    if (g_chatOutbox.size() < 8) {
        g_chatOutbox.push_back(std::move(text));
    }
}

// The server menu: the network thread feeds the model, the game thread shows
// it.
prisonmp::MenuModel g_menu;
std::mutex g_menuLock;

prisonmp::game_menu::Actions ServerMenuActions() {
    prisonmp::game_menu::Actions actions;
    actions.inServerPrison = [] { return g_runtime.StandaloneSessionEnabled() && ServerPrisonLoaded(); };
    actions.view = [] {
        std::vector<prisonmp::PresencePlayer> players;
        {
            std::lock_guard<std::mutex> guard(g_chatLock);
            players = g_chat.Players();
        }
        // The link alone can be back while the session is not.
        const bool connected = g_enetAccepted.load() && g_adapter &&
                               g_adapter->Phase() == prisonmp::SessionPhase::Joined;
        std::lock_guard<std::mutex> guard(g_menuLock);
        return g_menu.View(players, g_runtime.Identity().actorId, connected, prisonmp::CurrentTimeMs());
    };
    actions.openServerList = [] {
        // The launcher behind a Join there offers to close this game first.
        const bool opened = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", L"https://hub.prison.mp/", nullptr,
                                                                    nullptr, SW_SHOWNORMAL)) > 32;
        Postf("event=server-list-opened ok=%d", opened ? 1 : 0);
    };
    actions.requestCheckpoint = [] {
        bool ask = false;
        {
            std::lock_guard<std::mutex> guard(g_menuLock);
            ask = g_menu.AskForCheckpoint(prisonmp::CurrentTimeMs());
        }
        if (ask) {
            QueueChatLine("/checkpoint");
        }
    };
    return actions;
}

// Bound keys run their client command on the press, while the game window
// has focus and the chat input is closed.
int KeyCode(const std::string& key) {
    if (key.size() == 1) {
        return static_cast<unsigned char>(key[0]);
    }
    return VK_F1 + std::atoi(key.c_str() + 1) - 1;
}

std::vector<std::string> g_labKeys;

void QueueLabKey(const std::string& key) {
    std::lock_guard<std::mutex> guard(g_chatLock);
    if (g_labKeys.size() < 8) {
        g_labKeys.push_back(key);
    }
}

constexpr double kGameMinutesPerHour = 60.0;

// The simulator's clock watcher: day and hour changes of the world's
// TimeIndex go to the server as game events. The first sample of a world
// only sets the baseline.
void WatchGameClock(ENetPeer* server) {
    static uint64_t lastSampleMs = 0;
    static int64_t lastHour = -1;
    static uint64_t lastLogMs = 0;
    const uint64_t now = GetTickCount64();
    if (now - lastSampleMs < 250) {
        return;
    }
    lastSampleMs = now;
    double time = 0;
    float balance = 0;
    if (server == nullptr || !LocalIsAuthority() || !prisonmp::game_mods::MapLoaded() ||
        !prisonmp::game_view::ReadWorld(time, balance) || time < 0) {
        lastHour = -1;
        return;
    }
    if (now - lastLogMs >= 60000) {
        lastLogMs = now;
        Postf("event=game-clock time-index=%.3f balance=%.2f", time, static_cast<double>(balance));
    }
    const int64_t hour = static_cast<int64_t>(std::floor(time / kGameMinutesPerHour));
    if (hour == lastHour) {
        return;
    }
    const int64_t previous = lastHour;
    lastHour = hour;
    if (previous < 0 || hour < previous || hour - previous > 48) {
        return;
    }
    // Every hour the clock passed since the last sample gets its event, in
    // order: a clock that runs ahead (3x, or an admin moving the time) crosses
    // several hours, and midnight, between two samples.
    for (int64_t passed = previous + 1; passed <= hour; ++passed) {
        const int64_t day = passed / 24 + 1;
        const int64_t hourOfDay = passed % 24;
        SendControl(server, prisonmp::EncodeScriptEvent(prisonmp::MakeSimulatorGameEvent(
                                "hour_changed", {prisonmp::ScriptInteger(day), prisonmp::ScriptInteger(hourOfDay)})));
        if (hourOfDay == 0) {
            SendControl(server, prisonmp::EncodeScriptEvent(
                                    prisonmp::MakeSimulatorGameEvent("day_changed", {prisonmp::ScriptInteger(day)})));
        }
        Postf("event=game-clock-event day=%lld hour=%lld time-index=%.3f", static_cast<long long>(day),
              static_cast<long long>(hourOfDay), time);
    }
}

void PollKeyBindings() {
    static std::map<int, bool> down;
    std::vector<std::string> labKeys;
    {
        std::lock_guard<std::mutex> guard(g_chatLock);
        labKeys.swap(g_labKeys);
    }
    for (const std::string& key : labKeys) {
        const std::vector<prisonmp::KeyBinding> bound = g_resourceHost.KeyBindings();
        for (const prisonmp::KeyBinding& binding : bound) {
            if (binding.key == key) {
                Postf("event=key-binding key=%s command=%s lab=1", binding.key.c_str(), binding.command.c_str());
                g_resourceHost.RunCommand(binding.command);
            }
        }
    }
    const HWND foreground = GetForegroundWindow();
    DWORD process = 0;
    GetWindowThreadProcessId(foreground, &process);
    bool typing = false;
    {
        std::lock_guard<std::mutex> guard(g_chatLock);
        typing = g_chat.InputOpen();
    }
    const bool active =
        process == GetCurrentProcessId() && !typing && prisonmp::game_mods::MapLoaded() && !prisonmp::nui::HasFocus();
    const std::vector<prisonmp::KeyBinding> bindings = g_resourceHost.KeyBindings();
    for (const prisonmp::KeyBinding& binding : bindings) {
        const int code = KeyCode(binding.key);
        const bool now = active && (GetAsyncKeyState(code) & 0x8000) != 0;
        const bool was = down[code];
        down[code] = now;
        if (now && !was) {
            Postf("event=key-binding key=%s command=%s", binding.key.c_str(), binding.command.c_str());
            g_resourceHost.RunCommand(binding.command);
        }
    }
}

void ShowChatNotice(const char* text);

void SendQueuedChat(ENetPeer* server) {
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> guard(g_chatLock);
        lines.swap(g_chatOutbox);
    }
    for (const std::string& text : lines) {
        if (text.size() > 1 && text[0] == '/' && g_resourceHost.RunCommand(text.substr(1))) {
            Postf("event=command-local name=%s", text.substr(1, text.find(' ') - 1).c_str());
            continue;
        }
        prisonmp::Chat chat;
        chat.text = text;
        if (text == "/help" || text.rfind("/help ", 0) == 0) {
            // This game's own commands are the first ones on the pages.
            std::vector<std::string> own;
            for (const prisonmp::CommandInfo& command : g_resourceHost.Commands()) {
                own.push_back(prisonmp::HelpEntry(command.name, "", command.description));
            }
            if (!own.empty()) {
                const size_t page = prisonmp::ParseHelpRequest(text).page;
                for (const std::string& line : prisonmp::LocalHelpLines(own, page)) {
                    ShowChatNotice(line.c_str());
                }
                chat.text = "/help " + std::to_string(page) + " " + std::to_string(own.size());
            }
        }
        const auto encoded = prisonmp::EncodeChat(chat);
        ENetPacket* packet = encoded.empty() ? nullptr
                                             : enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE);
        if (packet) {
            enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
            Postf("event=chat-sent bytes=%zu", text.size());
        }
    }
}

// A line from the proxy itself in the chat area, also before any roster
// arrived (the overlay starts with the first thing to show).
void ShowChatNotice(const char* text) {
    {
        std::lock_guard<std::mutex> guard(g_chatLock);
        g_chat.OnNotice(text, GetTickCount64());
    }
    if (!g_chatOverlay.Running()) {
        const bool started = g_chatOverlay.Start(g_chat, g_chatLock, QueueChatLine);
        Postf("event=chat-overlay-started ok=%d", started ? 1 : 0);
    }
    g_chatOverlay.Invalidate();
}

// Shows such a refusal in the game's own failure popup, once the game is
// far enough to show one.
void DriveRefusal() {
    if (!g_refused.load() || g_refusalShown || !g_adapter) {
        return;
    }
    // A stopped game already says why over its prison.
    if (g_adapter->Status().state == prisonmp::ConnectionState::Stopped) {
        g_refusalShown = true;
        return;
    }
    const auto step = prisonmp::NextRefusalStep(g_adapter->Phase(), g_adapter->Rejoining(),
                                                g_runtime.Manager() != nullptr && g_workerReady.load());
    if (step == prisonmp::RefusalStep::Wait) {
        return;
    }
    if (step == prisonmp::RefusalStep::BeginAndReject) {
        prisonmp::ControlMessage begin;
        begin.kind = prisonmp::ControlKind::BeginManagedJoin;
        if (!SubmitControlMessage(begin)) {
            return;
        }
        g_beginJoinSubmitted = true;
    }
    prisonmp::ControlMessage rejected;
    rejected.kind = prisonmp::ControlKind::SessionRejected;
    rejected.reason = g_refusedReason;
    // When only the first of the two went out, the next call finds the join
    // under way and lets it fail.
    if (SubmitControlMessage(rejected)) {
        g_refusalShown = true;
        Postf("event=version-refusal-shown started-join=%d",
              step == prisonmp::RefusalStep::BeginAndReject ? 1 : 0);
    }
}

// The panel over the server's prison while the game is not connected to it
// the way it was, and its buttons (network thread).
void DriveConnectionPanel() {
    static prisonmp::ConnectionStatus shown;
    if (!g_adapter) {
        return;
    }
    std::vector<prisonmp::UiHit> clicks;
    {
        std::lock_guard<std::mutex> guard(g_uiLock);
        clicks.swap(g_ownUiClicks);
    }
    for (const prisonmp::UiHit& hit : clicks) {
        if (hit.button == prisonmp::kRejoinButton && g_adapter->RequestRejoin()) {
            Postf("event=rejoin-requested");
        } else if (hit.button == prisonmp::kQuitButton) {
            Postf("event=quit-requested");
            prisonmp::UiOverlay::CloseGame();
        }
    }
    prisonmp::ConnectionStatus status = g_adapter->Status();
    if (status.state == prisonmp::ConnectionState::Stopped && g_refused.load() &&
        g_refusedReason != prisonmp::DisconnectReason::Banned &&
        g_refusedReason != prisonmp::DisconnectReason::MissingDlc) {
        status.reason = prisonmp::DisconnectReason::ProtocolMismatch;
        status.canRejoin = false;
    }
    if (status.state == shown.state && status.reason == shown.reason && status.canRejoin == shown.canRejoin) {
        return;
    }
    shown = status;
    Postf("event=connection-panel state=%u reason=%u rejoin=%d", static_cast<unsigned>(status.state),
          static_cast<unsigned>(status.reason), status.canRejoin ? 1 : 0);
    if (status.state == prisonmp::ConnectionState::Ok) {
        {
            std::lock_guard<std::mutex> guard(g_uiLock);
            g_uiModel.RemovePanel(prisonmp::kOwnUiResource, prisonmp::kConnectionPanelId);
        }
        UiChanged();
        return;
    }
    std::string message;
    {
        std::lock_guard<std::mutex> lock(g_serverMessageLock);
        if (g_serverMessageReason == status.reason || g_refused.load()) {
            message = g_serverMessage;
        }
    }
    const prisonmp::UiPanel panel = prisonmp::ConnectionPanel(status, message);
    const std::string title = panel.title;
    {
        std::lock_guard<std::mutex> guard(g_uiLock);
        g_uiModel.SetOwnPanel(panel);
    }
    UiChanged();
    if (status.state == prisonmp::ConnectionState::Stopped) {
        // The server's resources ended with the session, their panels too.
        g_resources = prisonmp::ResourceReceiver{};
        g_resourceReadySent = false;
        g_resourceHost.Reset();
        ShowChatNotice(title.c_str());
    }
}

void HandleStandaloneReceive(const ENetEvent& event) {
    const uint64_t roomEpoch = RoomEpoch();
    const auto type = static_cast<prisonmp::MessageType>(event.packet->data[0]);
    if (type == prisonmp::MessageType::HelloAccepted) {
        prisonmp::HelloAccepted accepted;
        if (prisonmp::DecodeHelloAccepted(event.packet->data, event.packet->dataLength, accepted) &&
            prisonmp::ValidateStandaloneHelloAccepted(accepted)) {
            g_clientId = accepted.clientId;
            g_serverId = accepted.serverId;
            g_joinChallenge = accepted.joinChallenge;
            {
                std::lock_guard<std::mutex> guard(g_menuLock);
                g_menu.OnHello(accepted.serverName, accepted.serverTimeMs, prisonmp::CurrentTimeMs());
            }
            g_noStaffBudgetLimit = (accepted.features & prisonmp::kFeatureNoStaffBudgetLimit) != 0;
            g_enetAccepted = true;
            Postf("event=enet-hello-accepted client=%u mode=standalone server-release=%s", accepted.clientId,
                  accepted.release.c_str());
        } else {
            // Never falsely accept: no client id adoption, no accepted flag.
            Postf("event=standalone-hello-rejected");
        }
    } else if (type == prisonmp::MessageType::ResourceManifest ||
               type == prisonmp::MessageType::ResourceChunk) {
        HandleResourceDelivery(event, type);
    } else if (type == prisonmp::MessageType::ModManifestChunk) {
        prisonmp::ModManifestChunk chunk;
        if (prisonmp::DecodeModManifestChunk(event.packet->data, event.packet->dataLength, chunk)) {
            prisonmp::game_mods::OnManifestChunk(
                chunk, [&event](const std::vector<uint8_t>& encoded) { SendControl(event.peer, encoded); });
        } else {
            Postf("event=mod-manifest-invalid");
        }
    } else if (type == prisonmp::MessageType::ModFileChunk) {
        prisonmp::ModFileChunk chunk;
        if (prisonmp::DecodeModFileChunk(event.packet->data, event.packet->dataLength, chunk)) {
            prisonmp::game_mods::OnFileChunk(
                chunk, [&event](const std::vector<uint8_t>& encoded) { SendControl(event.peer, encoded); });
        } else {
            Postf("event=mod-file-invalid");
        }
    } else if (type == prisonmp::MessageType::SessionAccepted) {
        prisonmp::SessionAccepted accepted;
        if (prisonmp::DecodeSessionAccepted(event.packet->data, event.packet->dataLength, accepted)) {
            prisonmp::ControlMessage control;
            control.kind = prisonmp::ControlKind::SessionAccepted;
            control.sessionId = accepted.sessionId;
            control.requestNonce = accepted.requestNonce;
            control.actorId = accepted.actorId;
            control.role = accepted.role;
            control.reconnectToken = accepted.reconnectToken;
            SubmitControlMessage(control);
            {
                std::lock_guard<std::mutex> guard(g_chatLock);
                g_chat.SetSelfActor(accepted.actorId);
            }
            {
                std::lock_guard<std::mutex> guard(g_menuLock);
                g_menu.OnSessionStarted();
            }
            prisonmp::game_mods::OnSessionAccepted();
            // Token is deliberately not logged.
            Postf("event=session-accepted-received session=%llu nonce=%lu actor=%u role=%u",
                  static_cast<unsigned long long>(accepted.sessionId),
                  static_cast<unsigned long>(accepted.requestNonce), accepted.actorId,
                  static_cast<unsigned>(accepted.role));
        }
    } else if (type == prisonmp::MessageType::SessionEnded) {
        prisonmp::SessionEnded ended;
        if (prisonmp::DecodeSessionEnded(event.packet->data, event.packet->dataLength, ended)) {
            prisonmp::ControlMessage control;
            control.kind = prisonmp::ControlKind::SessionEnded;
            control.sessionId = ended.sessionId;
            control.actorId = ended.actorId;
            control.reason = ended.reason;
            SubmitControlMessage(control);
            // The server tells every player about every session that ends.
            // Only this game's own session ending stops its own load.
            if (g_snapshotDriver && prisonmp::EndsOwnSession(g_runtime.Identity(), ended.sessionId)) {
                g_snapshotDriver->AbortLocal(ended.reason);
            }
            Postf("event=session-ended-received session=%llu actor=%u reason=%u",
                  static_cast<unsigned long long>(ended.sessionId), ended.actorId,
                  static_cast<unsigned>(ended.reason));
        }
    } else if (type == prisonmp::MessageType::StockEvent) {
        prisonmp::StockEvent stock;
        if (!prisonmp::AdmitsRoomTraffic(g_adapter ? g_adapter->Phase() : prisonmp::SessionPhase::Idle)) {
            Postf("event=room-traffic-dropped reason=no-session count=1");
        } else if (prisonmp::DecodeStockEvent(event.packet->data, event.packet->dataLength, stock) &&
                   AdmitInboundStock(stock)) {
            const bool bulk = event.channelID == static_cast<uint8_t>(prisonmp::Channel::Bulk);
            if (bulk && g_snapshotDriver && stock.rpcId == 1) {
                // Save count relay: validate the transfer binding, then hand
                // the exact stock bytes to the stock receiver.
                uint32_t chunks = 0;
                uint32_t second = 0;
                if (!prisonmp::DecodeStockChunkCount(stock.payload, chunks, second)) {
                    Postf("event=save-count-invalid");
                } else if (!g_snapshotDriver->OnSaveCount(g_snapshotDriver->TransferId(), chunks)) {
                    Postf("event=save-count-rejected chunks=%u", chunks);
                } else {
                    DispatchStockToGame(stock.rpcId, stock.sourceActor, stock.payload, roomEpoch);
                    Postf("event=save-count-received chunks=%u second=%u", chunks, second);
                }
            } else if (bulk) {
                // Authorization replay and any other save-path traffic: exact
                // bytes into the stock receiver; never counted as gameplay.
                DispatchStockToGame(stock.rpcId, stock.sourceActor, stock.payload, roomEpoch);
                Postf("event=stock-save-path-received id=%u actor=%u payload-size=%llu",
                      stock.rpcId, stock.sourceActor,
                      static_cast<unsigned long long>(stock.payload.size()));
            } else {
                g_receivedGameplay.fetch_add(1);
                g_gameplayStream.Add(event.packet->data, event.packet->dataLength);
                DispatchStockToGame(stock.rpcId, stock.sourceActor, stock.payload, roomEpoch);
                Postf("event=stock-event-received id=%u actor=%u payload-size=%llu", stock.rpcId, stock.sourceActor,
                      static_cast<unsigned long long>(stock.payload.size()));
            }
        }
    } else if (type == prisonmp::MessageType::SnapshotData) {
        prisonmp::SnapshotData data;
        if (prisonmp::DecodeSnapshotData(event.packet->data, event.packet->dataLength, data) &&
            g_snapshotDriver) {
            // The envelope validator rejects stale/duplicate/out-of-order or
            // overflowing chunks; accepted bytes go to the stock receiver
            // exactly as framed (host actor 1 by the identity model).
            if (g_snapshotDriver->OnSaveData(data.transferId, data.chunkIndex, data.chunkCount,
                                             data.payload)) {
                DispatchStockToGame(3, 1, data.payload, roomEpoch);
                Postf("event=save-chunk-received transfer=%llu index=%u size=%llu",
                      static_cast<unsigned long long>(data.transferId), data.chunkIndex,
                      static_cast<unsigned long long>(data.payload.size()));
            } else {
                Postf("event=save-chunk-rejected transfer=%llu index=%u",
                      static_cast<unsigned long long>(data.transferId), data.chunkIndex);
            }
        }
    } else if (type == prisonmp::MessageType::SnapshotControl) {
        prisonmp::SnapshotControl control;
        if (prisonmp::DecodeSnapshotControl(event.packet->data, event.packet->dataLength, control)) {
            const auto identity = g_runtime.Identity();
            if (control.actorId != 0 && control.actorId != identity.actorId) {
                Postf("event=snapshot-control-ignored phase=%u transfer=%llu actor=%u",
                      static_cast<unsigned>(control.phase),
                      static_cast<unsigned long long>(control.transferId), control.actorId);
            } else if (control.phase == prisonmp::SnapshotPhase::Pause &&
                       !LocalIsAuthority() && g_snapshotDriver) {
                // A joiner's Pause only changes driver state (no world, no
                // stock call), and the save count follows it on this thread,
                // so it is applied here rather than behind the game queue.
                g_snapshotDriver->OnSnapshotControl(control, identity.actorId, false);
                Postf("event=snapshot-control-applied phase=%u transfer=%llu",
                      static_cast<unsigned>(control.phase),
                      static_cast<unsigned long long>(control.transferId));
            } else {
                prisonmp::ControlMessage message;
                message.kind = prisonmp::ControlKind::SnapshotControl;
                message.snapshot = control;
                SubmitControlMessage(message);
                Postf("event=snapshot-control-received phase=%u transfer=%llu",
                      static_cast<unsigned>(control.phase),
                      static_cast<unsigned long long>(control.transferId));
            }
        }
    } else if (type == prisonmp::MessageType::CustomEvent) {
        // Ordinary gameplay broadcast; counted for the snapshot barrier.
        prisonmp::CustomEvent custom;
        if (prisonmp::DecodeCustomEvent(event.packet->data, event.packet->dataLength, custom)) {
            g_receivedGameplay.fetch_add(1);
            g_gameplayStream.Add(event.packet->data, event.packet->dataLength);
            Postf("event=custom-event-received name=%s source=%u payload-size=%llu",
                  custom.name.c_str(), custom.sourceClientId,
                  static_cast<unsigned long long>(custom.payload.size()));
        }
    } else if (type == prisonmp::MessageType::RoleChanged) {
        // Only the server's election of this very session to actor 1 Host
        // is honoured; the flip is atomic and read by the stock authority
        // check (local player number) on the game thread.
        prisonmp::RoleChanged changed;
        const auto identity = g_runtime.Identity();
        if (prisonmp::DecodeRoleChanged(event.packet->data, event.packet->dataLength, changed) &&
            changed.sessionId == identity.sessionId && changed.actorId == identity.actorId &&
            changed.actorId == 1 && changed.role == prisonmp::StockRole::Host) {
            g_localAuthority = true;
            g_stockRole = static_cast<uint8_t>(prisonmp::StockRole::Host);
            Postf("event=simulator-elected session=%llu actor=%u",
                  static_cast<unsigned long long>(changed.sessionId), changed.actorId);
        } else {
            Postf("event=role-change-ignored");
        }
    } else if (type == prisonmp::MessageType::CheckpointUploadAck) {
        prisonmp::CheckpointUploadAck ack;
        if (prisonmp::DecodeCheckpointUploadAck(event.packet->data, event.packet->dataLength, ack)) {
            g_uploadAckSaved = ack.saved;
            g_uploadAckId = ack.uploadId;
        }
    } else if (type == prisonmp::MessageType::Presence) {
        prisonmp::Presence presence;
        if (prisonmp::DecodePresence(event.packet->data, event.packet->dataLength, presence)) {
            {
                std::lock_guard<std::mutex> guard(g_chatLock);
                g_chat.OnPresence(presence, GetTickCount64());
            }
            if (!g_chatOverlay.Running()) {
                const bool started = g_chatOverlay.Start(g_chat, g_chatLock, QueueChatLine);
                Postf("event=chat-overlay-started ok=%d", started ? 1 : 0);
            }
            g_chatOverlay.Invalidate();
            {
                std::lock_guard<std::mutex> guard(g_speedStripLock);
                g_speedStrip.OnPlayers(presence.players.size());
            }
            Postf("event=presence-received change=%u actor=%u players=%zu", static_cast<unsigned>(presence.change),
                  presence.actorId, presence.players.size());
        }
    } else if (type == prisonmp::MessageType::SpeedStatus) {
        prisonmp::SpeedStatus status;
        if (prisonmp::DecodeSpeedStatus(event.packet->data, event.packet->dataLength, status)) {
            std::lock_guard<std::mutex> guard(g_speedStripLock);
            g_speedStrip.OnStatus(status);
            Postf("event=speed-status-received speed=%d may-change=%d", status.speed, status.mayChange ? 1 : 0);
        }
    } else if (type == prisonmp::MessageType::Chat) {
        prisonmp::Chat chat;
        if (prisonmp::DecodeChat(event.packet->data, event.packet->dataLength, chat)) {
            {
                std::lock_guard<std::mutex> guard(g_chatLock);
                g_chat.OnChat(chat, GetTickCount64());
            }
            g_chatOverlay.Invalidate();
            Postf("event=chat-received actor=%u bytes=%zu", chat.actorId, chat.text.size());
        }
    } else if (type == prisonmp::MessageType::SyncProbe) {
        // Answers with this transport's stream state before the probe and the
        // sampled world values; the probe itself then counts as gameplay, as
        // it does in the server's count.
        prisonmp::SyncProbe probe;
        if (prisonmp::DecodeSyncProbe(event.packet->data, event.packet->dataLength, probe)) {
            prisonmp::SyncReport report;
            report.probeId = probe.probeId;
            report.gameplayCount = g_gameplayStream.count;
            report.gameplayDigest = g_gameplayStream.digest;
            SampleSyncValues(report.values);
            g_receivedGameplay.fetch_add(1);
            g_gameplayStream.Add(event.packet->data, event.packet->dataLength);
            const bool streamMatches = report.gameplayCount == probe.gameplayCount &&
                                       report.gameplayDigest == probe.gameplayDigest;
            const auto encoded = prisonmp::EncodeSyncReport(report);
            if (ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE)) {
                enet_peer_send(event.peer, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
            }
            Postf("event=sync-probe-answered probe=%u stream=%s count=%llu expected=%llu values=%zu",
                  probe.probeId, streamMatches ? "match" : "mismatch",
                  static_cast<unsigned long long>(report.gameplayCount),
                  static_cast<unsigned long long>(probe.gameplayCount), report.values.size());
        }
    } else if (type == prisonmp::MessageType::ScriptEvent) {
        prisonmp::ScriptEvent scriptEvent;
        if (prisonmp::DecodeScriptEvent(event.packet->data, event.packet->dataLength, scriptEvent) &&
            scriptEvent.actorId == 0) {
            if (scriptEvent.name == prisonmp::kSimulatorEvalName) {
                OnSimulatorEvalRequest(event.peer, scriptEvent);
            } else {
                g_resourceHost.OnScriptEvent(scriptEvent);
            }
        } else {
            Postf("event=script-event-rejected");
        }
    } else if (type == prisonmp::MessageType::StateBagChange) {
        prisonmp::StateBagChange change;
        if (prisonmp::DecodeStateBagChange(event.packet->data, event.packet->dataLength, change)) {
            bool own = false;
            {
                std::lock_guard<std::mutex> guard(g_menuLock);
                own = g_menu.OnStateChange(change);
            }
            if (!own) {
                g_resourceHost.OnStateChange(change);
            }
        } else {
            Postf("event=state-change-rejected");
        }
    } else if (type == prisonmp::MessageType::ResourceEvent) {
        prisonmp::ResourceEvent resourceEvent;
        std::string error = "malformed resource event";
        if (!prisonmp::DecodeResourceEvent(event.packet->data, event.packet->dataLength, resourceEvent) ||
            !g_resourceHost.OnEvent(resourceEvent, error)) {
            Postf("event=resource-event-rejected reason=%s", error.c_str());
        }
    } else if (type == prisonmp::MessageType::Disconnect) {
        prisonmp::Disconnect disconnect;
        if (prisonmp::DecodeDisconnect(event.packet->data, event.packet->dataLength, disconnect)) {
            Postf("event=enet-server-disconnect reason=%u message=%s", static_cast<uint16_t>(disconnect.reason), disconnect.message.c_str());
            if (disconnect.reason == prisonmp::DisconnectReason::ModMismatch) {
                g_idleReconnectHoldUntilMs = prisonmp::CurrentTimeMs() + kModRefusalHoldMs;
            }
            {
                std::lock_guard<std::mutex> lock(g_serverMessageLock);
                g_serverMessage = disconnect.message;
                g_serverMessageReason = disconnect.reason;
            }
            const auto phase = g_adapter ? g_adapter->Phase() : prisonmp::SessionPhase::Idle;
            if (prisonmp::RefusesForGood(disconnect.reason, g_enetAccepted.load())) {
                if (disconnect.reason == prisonmp::DisconnectReason::Malformed) {
                    std::lock_guard<std::mutex> lock(g_serverMessageLock);
                    g_serverMessage = prisonmp::VersionMismatchText(
                        {}, {prisonmp::kProtocolVersion, prisonmp::kBuildId, prisonmp::kVersion},
                        prisonmp::kDownloadShort);
                }
                g_refusedReason = disconnect.reason;
                g_refused = true;
                if (disconnect.reason == prisonmp::DisconnectReason::Banned) {
                    prisonmp::game_mods::StopWaiting("the server banned this address");
                    Postf("event=ban-refused");
                } else if (disconnect.reason == prisonmp::DisconnectReason::MissingDlc) {
                    prisonmp::game_mods::StopWaiting("the server needs DLC this game does not have");
                    Postf("event=dlc-refused");
                } else {
                    prisonmp::game_mods::StopWaiting("the server runs another version");
                    Postf("event=version-refused reason=%u", static_cast<unsigned>(disconnect.reason));
                }
            } else if (phase == prisonmp::SessionPhase::AwaitingAccepted && !prisonmp::RefusesJoin(disconnect.reason)) {
                // The connection drops next, and the adapter asks again on
                // the new one.
                Postf("event=session-request-kept reason=%u", static_cast<uint16_t>(disconnect.reason));
            } else if (phase == prisonmp::SessionPhase::AwaitingAccepted) {
                prisonmp::ControlMessage control;
                control.kind = prisonmp::ControlKind::SessionRejected;
                control.reason = disconnect.reason;
                SubmitControlMessage(control);
            } else if (phase == prisonmp::SessionPhase::Joined) {
                const auto identity = g_runtime.Identity();
                prisonmp::ControlMessage control;
                control.kind = prisonmp::ControlKind::SessionEnded;
                control.sessionId = identity.sessionId;
                control.actorId = identity.actorId;
                control.reason = disconnect.reason;
                SubmitControlMessage(control);
            }
            if (g_snapshotDriver) {
                g_snapshotDriver->AbortLocal(disconnect.reason);
            }
            g_enetAccepted = false;
        }
    } else if (type == prisonmp::MessageType::HeartbeatAck) {
        prisonmp::HeartbeatAck ack;
        if (prisonmp::DecodeHeartbeatAck(event.packet->data, event.packet->dataLength, ack)) {
            Postf("event=enet-heartbeat-ack sequence=%u rtt-ms=%llu", ack.sequence, static_cast<unsigned long long>(prisonmp::CurrentTimeMs() - ack.sentAtMs));
        }
    } else {
        Postf("event=standalone-ignored-message type=%u", static_cast<unsigned>(type));
    }
}

void SendQueuedGameplay(ENetPeer* server) {
    for (const auto& encoded : g_gameplayOutbound.Drain()) {
        ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE);
        if (packet) {
            enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Gameplay), packet);
        }
    }
}

void RunEnetClient() {
    if (enet_initialize() != 0) {
        Postf("event=enet-initialize-failed");
        return;
    }
    ENetHost* host = enet_host_create(nullptr, 1, 3, 0, 0);
    if (!host) {
        Postf("event=enet-host-create-failed");
        enet_deinitialize();
        return;
    }
    ENetAddress address;
    if (enet_address_set_host(&address, g_options.host.c_str()) != 0) {
        Postf("event=enet-resolve-failed host=%s", g_options.host.c_str());
        enet_host_destroy(host);
        enet_deinitialize();
        return;
    }
    address.port = g_options.port;
    ENetPeer* server = enet_host_connect(host, &address, 3, 0);
    if (!server) {
        Postf("event=enet-connect-request-failed");
        enet_host_destroy(host);
        enet_deinitialize();
        return;
    }
    g_serverPeer = server;
    uint32_t heartbeatSequence = 0;
    uint64_t nextHeartbeat = prisonmp::CurrentTimeMs() + 1000;
    prisonmp::IdleReconnectBackoff idleReconnect;
    constexpr uint64_t kRejoinNoticeEveryMs = 30000;
    bool rejoinNoticed = false;
    uint64_t nextRejoinNotice = 0;
    Postf("event=enet-connect-request host=%s port=%u mode=%u", g_options.host.c_str(), g_options.port,
          static_cast<unsigned>(g_options.mode));
    while (!g_stop.load()) {
        // The lab's commands are read with or without a server: a game that
        // went on alone can still be looked at.
        prisonmp::lab::Poll();
        if (server) {
            SendQueuedGameplay(server);
            prisonmp::game_mods::Poll(g_enetAccepted.load(),
                                      [server](const std::vector<uint8_t>& encoded) { SendControl(server, encoded); });
            for (const prisonmp::game_lua::LocalEvent& event : prisonmp::game_lua::DrainEvents()) {
                g_resourceHost.OnLocalEvent(event.name, event.args);
            }
            g_resourceHost.Tick();
            PollNui();
            PollKeyBindings();
            WatchGameClock(server);
            for (const prisonmp::game_watch::GameEvent& found : prisonmp::game_watch::Drain()) {
                SendControl(server, prisonmp::EncodeScriptEvent(
                                        prisonmp::MakeSimulatorGameEvent(found.name, found.values)));
                Postf("event=game-watch-event name=%s values=%zu", found.name.c_str(), found.values.size());
            }
            std::vector<prisonmp::UiHit> clicks;
            {
                std::lock_guard<std::mutex> guard(g_uiLock);
                clicks.swap(g_uiClicks);
            }
            for (const prisonmp::UiHit& hit : clicks) {
                Postf("event=ui-click resource=%s panel=%s button=%s", hit.resource.c_str(), hit.panel.c_str(),
                      hit.button.c_str());
                g_resourceHost.OnLocalEvent(hit.event, {prisonmp::ScriptString(hit.panel), prisonmp::ScriptString(hit.button)});
            }
            for (const prisonmp::game_lua::SimulatorResult& result : prisonmp::game_lua::DrainSimulatorResults()) {
                SendControl(server, prisonmp::EncodeScriptEvent(prisonmp::MakeSimulatorResult(result.id, result.args)));
            }
            DriveStandaloneSession(server);
            DriveSnapshotTransfer(server);
            EnforceServerSpeed();
            if (g_runtime.ReconnectTestEnabled() && g_adapter &&
                g_adapter->Phase() == prisonmp::SessionPhase::Joined && server &&
                g_reconnectTestSchedule.PollDue(prisonmp::CurrentTimeMs())) {
                // Flush queued reliable packets first: enet_peer_disconnect
                // discards queued-but-unsent data. The
                // transport drop then drives the existing
                // OnTransportDropped/PollReconnectTransport token path.
                enet_host_flush(host);
                enet_peer_disconnect(server, 0);
                Postf("event=reconnect-test-disconnect tid=%lu", GetCurrentThreadId());
            }
        }
        ENetEvent event;
        const int result = enet_host_service(host, &event, 5);
        if (result < 0) {
            Postf("event=enet-service-failed");
            break;
        }
        if (result > 0) {
            switch (event.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                Postf("event=enet-transport-connect");
                if (g_adapter) {
                    g_adapter->OnTransportConnected();
                }
                prisonmp::game_mods::OnTransportConnected();
                enet_peer_timeout(event.peer, 0, 0, 0);
                g_gameplayStream = prisonmp::StreamDigest{};
                server = event.peer;
                g_serverPeer = server;
                g_enetAccepted = false;
                prisonmp::Hello hello;
                hello.clientName = g_options.playerName;
                hello.launcherRelease = g_options.launcherRelease;
                hello.package = g_options.package;
                hello.platform = RunningPlatform();
                hello.nonce = static_cast<uint32_t>(prisonmp::CurrentTimeMs());
                ReportDlc("hello", hello.dlcKnown, hello.dlc);
                const auto encoded = prisonmp::EncodeHello(hello);
                ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE);
                if (packet) {
                    enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
                }
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE:
                if (event.packet->data && event.packet->dataLength > 0 && event.packet->dataLength <= prisonmp::kMaxPacketBytes) {
                    HandleStandaloneReceive(event);
                    // Only an accepted hello starts the delays over: a server
                    // that refuses this game as it connects is asked less and
                    // less often.
                    if (g_enetAccepted.load()) {
                        idleReconnect.Reset();
                    }
                }
                enet_packet_destroy(event.packet);
                break;
            case ENET_EVENT_TYPE_DISCONNECT:
                Postf("event=enet-transport-disconnect");
                g_enetAccepted = false;
                g_gameplayOutbound.Clear();
                if (g_snapshotDriver) {
                    g_snapshotDriver->AbortLocal(prisonmp::DisconnectReason::Aborted);
                }
                server = nullptr;
                g_serverPeer = nullptr;
                {
                    prisonmp::ControlMessage dropped;
                    dropped.kind = prisonmp::ControlKind::TransportDropped;
                    dropped.transport = g_adapter ? g_adapter->Transport() : 0;
                    SubmitControlMessage(dropped);
                }
                break;
            default:
                break;
            }
        }
        const uint64_t now = prisonmp::CurrentTimeMs();
        DriveRefusal();
        DriveConnectionPanel();
        const bool mayConnect = !server && g_adapter && !g_refused.load() && !g_startupJoinDropped.load();
        if (mayConnect && g_adapter->PollReconnectTransport(now)) {
            ENetPeer* peer = enet_host_connect(host, &address, 3, 0);
            if (peer) {
                // A dead server fails the attempt in a few seconds instead of
                // ENet's default, so every backed-off attempt fits the grace.
                enet_peer_timeout(peer, 0, prisonmp::kAutoReconnectConnectTimeoutMs,
                                  prisonmp::kAutoReconnectConnectTimeoutMs);
                server = peer;
                g_serverPeer = peer;
                Postf("event=reconnect-attempt host=%s port=%u", g_options.host.c_str(), g_options.port);
            } else {
                Postf("event=reconnect-failed");
                prisonmp::ControlMessage dropped;
                dropped.kind = prisonmp::ControlKind::TransportDropped;
                dropped.transport = g_adapter->Transport();
                SubmitControlMessage(dropped);
            }
        }
        const bool rejoining = g_adapter && !g_refused.load() && g_adapter->Rejoining();
        if (!server && mayConnect && g_adapter->WantsIdleTransport() &&
            (rejoining || prisonmp::CurrentTimeMs() >= g_idleReconnectHoldUntilMs.load()) &&
            idleReconnect.PollDue(now, rejoining ? prisonmp::kRejoinReconnectMaxDelayMs
                                                 : prisonmp::kIdleReconnectMaxDelayMs)) {
            ENetPeer* peer = enet_host_connect(host, &address, 3, 0);
            if (peer) {
                // As for a reclaim: a server that is away fails the attempt
                // in a few seconds, so the next one finds it soon after it
                // is back.
                enet_peer_timeout(peer, 0, prisonmp::kAutoReconnectConnectTimeoutMs,
                                  prisonmp::kAutoReconnectConnectTimeoutMs);
                server = peer;
                g_serverPeer = peer;
                Postf("event=idle-reconnect-attempt host=%s port=%u", g_options.host.c_str(), g_options.port);
            } else {
                Postf("event=idle-reconnect-failed");
            }
        }
        if (rejoining && (!rejoinNoticed || now >= nextRejoinNotice)) {
            const bool lost = prisonmp::SessionFailureRetries(g_adapter->Status().reason);
            ShowChatNotice(rejoinNoticed ? "Still trying to rejoin the server..."
                           : lost         ? "Lost the server. Trying to rejoin, this can take a few minutes."
                                          : "Rejoining the server...");
            Postf("event=rejoin-notice repeat=%d", rejoinNoticed ? 1 : 0);
            nextRejoinNotice = now + kRejoinNoticeEveryMs;
        }
        rejoinNoticed = rejoining;
        // The join timeout runs with or without a transport, so a request
        // that can never reach the server still ends in the failure dialog.
        if (g_adapter && g_adapter->Tick(now)) {
            prisonmp::ControlMessage timeout;
            timeout.kind = prisonmp::ControlKind::SessionRejected;
            timeout.reason = prisonmp::DisconnectReason::Timeout;
            if (SubmitControlMessage(timeout)) {
                Postf("event=session-request-timeout nonce-awaiting tid=%lu", GetCurrentThreadId());
            }
        }
        if (server && g_enetAccepted.load()) {
            if (prisonmp::MaySendChat(true, true, g_adapter ? g_adapter->Phase() : prisonmp::SessionPhase::Idle,
                                      g_runtime.Identity().sessionId)) {
                SendQueuedChat(server);
            }
            SendQueuedUploads(server);
        }
        if (server && g_enetAccepted.load() && now >= nextHeartbeat) {
            prisonmp::Heartbeat heartbeat;
            heartbeat.clientId = g_clientId.load();
            heartbeat.sequence = ++heartbeatSequence;
            heartbeat.sentAtMs = now;
            const auto encoded = prisonmp::EncodeHeartbeat(heartbeat);
            ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), 0);
            if (packet) {
                enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
            }
            nextHeartbeat = now + 1000;
        }
        if (server && g_enetAccepted.load() && g_stockErrorPending.exchange(false)) {
            prisonmp::SyncReport report;
            report.gameplayCount = g_gameplayStream.count;
            report.gameplayDigest = g_gameplayStream.digest;
            {
                std::lock_guard<std::mutex> lock(g_stockErrorMutex);
                report.stockError = g_stockErrorCause;
            }
            const auto encoded = prisonmp::EncodeSyncReport(report);
            if (ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE)) {
                enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
                Postf("event=stock-sync-error-reported");
            }
        }
    }
    if (server) {
        prisonmp::Disconnect disconnect;
        disconnect.clientId = g_clientId.load();
        disconnect.message = "game client shutdown";
        const auto encoded = prisonmp::EncodeDisconnect(disconnect);
        ENetPacket* packet = enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE);
        if (packet) {
            enet_peer_send(server, static_cast<enet_uint8>(prisonmp::Channel::Control), packet);
        }
        enet_peer_disconnect(server, 0);
        enet_host_flush(host);
        const uint64_t deadline = prisonmp::CurrentTimeMs() + 250;
        ENetEvent event;
        while (prisonmp::CurrentTimeMs() < deadline && enet_host_service(host, &event, 5) > 0) {
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(event.packet);
            }
        }
    }
    g_serverPeer = nullptr;
    enet_host_destroy(host);
    enet_deinitialize();
    Postf("event=enet-client-stopped");
}

std::vector<std::string> CommandLineArguments() {
    std::vector<std::string> args;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        return args;
    }
    for (int i = 0; i < argc; ++i) {
        const int size = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
        if (size <= 0) {
            continue;
        }
        // The converted size includes the null terminator; write it into a
        // size-byte buffer, then drop the terminator.
        std::string arg(static_cast<size_t>(size), '\0');
        if (WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, arg.data(), size, nullptr, nullptr) <= 0) {
            continue;
        }
        arg.resize(static_cast<size_t>(size) - 1);
        args.push_back(std::move(arg));
    }
    LocalFree(argv);
    return args;
}

// Runs one MessageQueue start from a pinned slice of stock manager Start: the
// call at site+callOffset must reach MessageQueue start 0x15F7A0.
bool StartStockManagerQueue(uint8_t* manager, const char* site, size_t callOffset,
                            size_t queueOffset) {
    const auto siteIt = g_addresses.find(site);
    if (siteIt == g_addresses.end()) {
        Postf("event=manager-queue-start-failed site=%s reason=missing-site", site);
        return false;
    }
    const auto* call = static_cast<const uint8_t*>(siteIt->second) + callOffset;
    if (*call != 0xE8) {
        Postf("event=manager-queue-start-failed site=%s reason=not-a-call", site);
        return false;
    }
    const int32_t relative = *reinterpret_cast<const int32_t*>(call + 1);
    auto* target = const_cast<uint8_t*>(call) + 5 + relative;
    if (target != reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + 0x15F7A0) {
        Postf("event=manager-queue-start-failed site=%s reason=target-mismatch target=%p", site,
              target);
        return false;
    }
    using MessageQueueStartFn = void(__fastcall*)(void*);
    reinterpret_cast<MessageQueueStartFn>(target)(manager + queueOffset);
    return true;
}

// The last block of stock manager Start: registers the game's shared sounds
// (NetworkSoundSystem, manager +0x930) with the world updates. Without it the
// simulator collects the sounds of its world in a list nobody sends or
// empties, and the other games play only sounds of their own. Every game
// registers it once; +0x28 of the sound system says it is registered.
void EnsureSharedSounds(uint8_t* manager) {
    constexpr size_t kSharedSounds = 0x930;
    constexpr size_t kRegistered = 0x28;
    if (manager[kSharedSounds + kRegistered] != 0) {
        return;
    }
    const auto site = g_addresses.find("ManagerStartSharedSounds");
    if (site == g_addresses.end()) {
        Postf("event=shared-sounds-failed reason=missing-site");
        return;
    }
    using RegisterFn = void(__fastcall*)(void*);
    reinterpret_cast<RegisterFn>(RelativeCallTarget(reinterpret_cast<uintptr_t>(site->second) + 0x7))(
        manager + kSharedSounds);
    Postf("event=shared-sounds-started ok=%d", manager[kSharedSounds + kRegistered] != 0 ? 1 : 0);
}

// Mirrors the queue blocks of stock manager Start in stock order: the RPC9
// DirectoryData queue (0x3C3DDD: start +0x1C8, then +0x3D8 = 1) and the save
// queue (0x3C3DF0: start +0x540, then +0x750 and +0x7C0 = 1).
void EnsureJoinerManagerQueues(prisonmp::StockRole role) {
    auto* manager = static_cast<uint8_t*>(g_runtime.Manager());
    if (!manager) {
        Postf("event=manager-queue-start-failed reason=missing-manager");
        return;
    }
    const bool directoryStarted = manager[0x3D8] != 0;
    if (!prisonmp::ShouldStartJoinerQueue(role, directoryStarted)) {
        Postf("event=directory-queue-start-skipped role=%u started=%d",
              static_cast<unsigned>(role), directoryStarted ? 1 : 0);
    } else if (StartStockManagerQueue(manager, "ManagerStartDirectoryQueue", 0x7, 0x1C8)) {
        manager[0x3D8] = 1;
        Postf("event=directory-queue-started tid=%lu", GetCurrentThreadId());
    }
    const bool saveStarted = manager[0x7C0] != 0;
    if (!prisonmp::ShouldStartJoinerQueue(role, saveStarted)) {
        Postf("event=save-queue-start-skipped role=%u started=%d", static_cast<unsigned>(role),
              saveStarted ? 1 : 0);
    } else if (StartStockManagerQueue(manager, "ManagerStartSaveQueue", 0x10, 0x540)) {
        manager[0x750] = 1;
        manager[0x7C0] = 1;
        Postf("event=save-queue-started tid=%lu", GetCurrentThreadId());
    }
    EnsureSharedSounds(manager);
}

void WireSnapshotDependencies() {
    prisonmp::GameSnapshotDriver::Dependencies deps;
    deps.readSpeed = [](int32_t* speedOut) { return ReadStockGameSpeed(speedOut); };
    deps.receivedGameplay = [] { return g_receivedGameplay.load(); };
    deps.outboundDrained = [] {
        return g_actualStockSends.load() >= g_queuedStockSends.load();
    };
    deps.log = [](const char* note) { Postf("event=snapshot-driver note=%s", note); };
    g_snapshotDriver = std::make_unique<prisonmp::GameSnapshotDriver>(std::move(deps));
}

void WireAdapterDependencies() {
    if (g_adapter) {
        // Create the adapter once; later manager captures must not reset an
        // active session.
        return;
    }
    prisonmp::GameSessionAdapter::Dependencies deps;
    deps.runManagedJoin = [] {
        void* manager = g_runtime.Manager();
        if (!manager || !g_managerJoinTransition) {
            Postf("event=managed-join-skipped reason=no-manager");
            return;
        }
        // Local argument storage: the strings outlive the synchronous call.
        const std::string room = "PrisonMP Standalone";
        const std::string password;
        const std::string playerName = "PrisonMP Player";
        Postf("event=managed-join-transition tid=%lu", GetCurrentThreadId());
        g_managerJoinTransition(manager, &room, &password, &playerName);
    };
    deps.deliverRoomResult = [](bool isHost, int32_t status, const std::string& message) {
        void* manager = g_runtime.Manager();
        const auto callback = isHost ? g_roomStartCallback : g_roomJoinCallback;
        if (!manager || !callback) {
            Postf("event=room-callback-skipped host=%d status=%d reason=no-manager", isHost ? 1 : 0, status);
            return;
        }
        prisonmp::StockRoomResult result;
        result.status = status;
        result.message = message;
        if (status != 0) {
            const auto reason = static_cast<prisonmp::DisconnectReason>(status);
            std::lock_guard<std::mutex> lock(g_serverMessageLock);
            result.message = prisonmp::JoinFailureMessage(
                reason, g_serverMessageReason == reason || g_refused.load() ? g_serverMessage : std::string());
        }
        callback(manager, &result);
        Postf("event=room-callback-invoked host=%d status=%d tid=%lu", isHost ? 1 : 0, status, GetCurrentThreadId());
    };
    // Bind the validated assigned identity into stock forwarding readiness
    // BEFORE the stock room callback runs (the adapter calls this first):
    // the stock callback itself can emit stock RPCs - live evidence showed
    // the joiner's AuthoriseConnection (id 5) executing on the queue thread
    // inside the callback - and those must be forwarded, not fall through to
    // stock Photon. This is readiness to forward, never a world-ready claim:
    // the server still gates SessionReady on the coordinated snapshot.
    deps.bindStandaloneForwarding = [](const prisonmp::AssignedIdentity& identity,
                                       prisonmp::StockRole role) {
        if (identity.actorId == 0 || identity.actorId > prisonmp::kMaxActorId ||
            identity.sessionId == 0) {
            Postf("event=standalone-forwarding-bind-rejected actor=%u session=%llu",
                  identity.actorId, static_cast<unsigned long long>(identity.sessionId));
            return;
        }
        g_stockActorId = identity.actorId;
        g_stockRole = static_cast<uint8_t>(role);
        g_standaloneForwardingReady = true;
        g_ownPrison = false;
        g_inRoom = true;
        Postf("event=standalone-forwarding-bound actor=%u session=%llu tid=%lu", identity.actorId,
              static_cast<unsigned long long>(identity.sessionId), GetCurrentThreadId());
        EnsureJoinerManagerQueues(role);
    };
    deps.resetSessionState = [] {
        g_stockActorId = 0;
        g_localAuthority = false;
        g_serverSpeed = 1;
        {
            std::lock_guard<std::mutex> guard(g_speedStripLock);
            g_speedStrip.OnSessionReset();
        }
        g_stockRole = static_cast<uint8_t>(prisonmp::StockRole::Unknown);
        g_standaloneForwardingReady = false;
        g_inRoom = false;
        if (g_serviceGuard.RequestReset()) {
            RunManagerReset("immediate");
        } else {
            Postf("event=session-reset-deferred tid=%lu", GetCurrentThreadId());
        }
    };
    deps.reconnectTestPending = [] {
        return g_reconnectTestSchedule.Armed() && !g_reconnectTestSchedule.Fired();
    };
    deps.releaseAuthority = [] {
        if (g_localAuthority.exchange(false)) {
            Postf("event=authority-released tid=%lu", GetCurrentThreadId());
        }
    };
    g_adapter = std::make_unique<prisonmp::GameSessionAdapter>(g_runtime, std::move(deps));
    g_adapter->SetNonceGenerator([] {
        uint32_t value = 0;
        if (BCryptGenRandom(nullptr, reinterpret_cast<uint8_t*>(&value), sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            value = static_cast<uint32_t>(GetCurrentProcessId()) ^ static_cast<uint32_t>(GetCurrentThreadId()) ^
                   static_cast<uint32_t>(prisonmp::CurrentTimeMs());
        }
        return value;
    });
}

DWORD __stdcall TraceThread(void*) {
    AsyncLogger logger;
    g_logger = &logger;
    Postf("event=trace-start pid=%lu tid=%lu version=%s protocol=%u", GetCurrentProcessId(), GetCurrentThreadId(),
          prisonmp::kVersion, static_cast<unsigned>(prisonmp::kProtocolVersion));
    prisonmp::game_mods::SetLogger(&ModLog);
    const std::string hash = HashCurrentExecutable();
    Postf("event=executable-hash value=%s", hash.c_str());
    if (hash != kExpectedExecutableSha256) {
        Postf("event=hash-rejected expected=%s", kExpectedExecutableSha256);
        prisonmp::game_mods::SetLaunchMode(false);
        g_logger = nullptr;
        return 0;
    }
    auto args = CommandLineArguments();
    const bool hasFlags = std::any_of(args.begin(), args.end(), [](const std::string& arg) {
        return arg.rfind("--prisonmp-", 0) == 0;
    });
    // Without --prisonmp-* flags the mode comes from prisonmp.ini next to the
    // game executable, so a plain Steam launch works and secrets stay off the
    // command line. Its values are never logged.
    wchar_t exePath[MAX_PATH];
    bool fromIni = false;
    if (!hasFlags && GetModuleFileNameW(nullptr, exePath, MAX_PATH)) {
        std::ifstream ini(std::filesystem::path(exePath).parent_path() / L"prisonmp.ini", std::ios::binary);
        if (ini) {
            const std::string text((std::istreambuf_iterator<char>(ini)), std::istreambuf_iterator<char>());
            std::vector<std::string> iniArgs;
            std::string iniError;
            if (prisonmp::ProxyIniArguments(text, iniArgs, iniError)) {
                args.insert(args.end(), iniArgs.begin(), iniArgs.end());
                // install.bat, which only the zip has, writes this file.
                fromIni = true;
                Postf("event=ini-loaded settings=%zu", iniArgs.size());
            } else {
                Postf("event=ini-parse-failed error=%s", iniError.c_str());
            }
        }
    }
    std::string parseError;
    if (!prisonmp::ParseStandaloneOptions(args, g_options, parseError)) {
        Postf("event=mode-parse-failed error=%s", parseError.c_str());
        g_options = prisonmp::StandaloneOptions{};
    }
    if (fromIni) {
        g_options.package = prisonmp::PackageKind::Zip;
    }
    prisonmp::game_mods::SetLaunchMode(g_options.mode == prisonmp::StandaloneMode::Connect);
    Postf("event=modes mode=%u reconnect-test=%d endpoint=%s:%u",
          static_cast<unsigned>(g_options.mode), g_options.reconnectTest ? 1 : 0,
          g_options.host.c_str(), g_options.port);
    // Configure before hooks install so standalone suppression and the mode
    // gates are already active when the manager constructor fires.
    g_runtime.Configure(g_options.mode, g_options.reconnectTest, SubmitGameControl);
    if (!ResolveSignatures()) {
        prisonmp::game_mods::Abandon("signatures");
        g_logger = nullptr;
        return 0;
    }
    if (!InstallHooks()) {
        prisonmp::game_mods::Abandon("hooks");
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_logger = nullptr;
        return 0;
    }
    WireAdapterDependencies();
    WireSnapshotDependencies();
    if (g_options.mode != prisonmp::StandaloneMode::None) {
        RunEnetClient();
    } else {
        Postf("event=stock-mode-no-enet");
    }
    g_logger = nullptr;
    return 0;
}

}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        // Before any game code runs: the mod scan must be hooked before the
        // game reaches it.
        prisonmp::game_mods::InstallEarly();
        const auto handle = CreateThread(nullptr, 0, &TraceThread, nullptr, 0, nullptr);
        if (handle) {
            CloseHandle(handle);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        g_stop = true;
        prisonmp::game_mods::RestoreOnExit();
    }
    return TRUE;
}
