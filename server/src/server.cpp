#include "server.h"

#include "prisonmp/chat.h"
#include "prisonmp/command_help.h"
#include "prisonmp/crypto.h"
#include "prisonmp/dlc.h"
#include "prisonmp/log_time.h"
#include "prisonmp/play_permissions.h"
#include "prisonmp/resource_api.h"
#include "prisonmp/script_json.h"
#include "prisonmp/server_menu.h"
#include "prisonmp/stock_rpc_policy.h"
#include "prisonmp/stock_save.h"
#include "prisonmp/version.h"
#include "prisonmp/version_notice.h"
#include "prisonmp/workshop.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <iostream>
#include <map>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#ifdef _WIN32
#include <process.h>
#include <stdlib.h>
#else
#include <unistd.h>
#endif

namespace prisonmp {

namespace {

constexpr uint16_t kResourceProtocolVersion = 1;
// ENet peer slots. One address can hold address_pending_max, eight sessions
// and kRefusalSlots of them, so it never reaches the end of the table.
constexpr size_t kListenerPeerSlots = 256;
// Slots one address may use beyond that for connections being refused; ENet
// ignores its connect requests past them.
constexpr size_t kRefusalSlots = 8;
constexpr uint64_t kHandshakeTimeoutMs = 5000;
constexpr uint64_t kHandshakeReportMs = 10000;
// Server query replies across all askers; queries past this are dropped.
constexpr double kQueryRepliesPerSecond = 50;
constexpr double kQueryReplyBurst = 100;
// Games up to this protocol try again without telling the player why they were
// refused. They do show chat, so the reason goes there. They are let go later
// than others, but before CheckTimeouts would do it, so that they come back and
// repeat it less often.
constexpr uint16_t kLastSilentProtocol = 13;
constexpr uint64_t kSilentGameDisconnectMs = 4000;
constexpr uint64_t kMasterHeartbeatMs = 30000;
// The third heartbeat goes out a minute after the first.
constexpr int kMasterUnreachableHeartbeats = 3;
constexpr uint64_t kMasterResolveMs = 10 * 60 * 1000;
// ENet's intercept callback has no user pointer; one server per process.
Server* g_interceptServer = nullptr;
// Ordinary gameplay for a loading joiner is held (never delivered mid-load)
// and released in order after the resume acknowledgment. The bound is a hard
// per-client cap; overflow drops the newest message for that client with an
// explicit log - never an unbounded buffer.
constexpr size_t kMaxHeldGameplayPerClient = 1024;
constexpr size_t kMaxHeldGameplayBytesPerClient = 8u * 1024u * 1024u;
// The room plays on while a joiner loads its world, a minute on a slow PC.
constexpr size_t kMaxHeldGameplayForJoiner = 16384;
constexpr size_t kMaxPendingJoiners = 7; // actors 2..8 minus the active joiner
// World loads one connection may fail in a row before it is refused. Each
// failed load of a live world pauses the room until it is aborted.
constexpr uint32_t kMaxLoadAttempts = 3;
// How long the player holding actor 1 may sit without a transfer of its own
// (before its AuthoriseConnection, or between its resume and its ready)
// while the world has no simulator.
constexpr uint64_t kSimulatorCandidateIdleMs = 20000;
// Standalone stock event budgets per client, far above the peaks of a
// large populated prison (host about 180 events/s and 170 KB/s; joiners about 45 events/s after
// ready and 245/s during their world load). The save-path RPCs are paced by
// the transfer protocol and are not counted. Exceeding a budget is
// RateLimited. The game that runs the prison reports a big change all at
// once: a plan of 800 jobs that finishes in one tick is 2,400 events within
// a second, and losing that game costs everyone the minutes since the last
// checkpoint. So it may save up ten seconds of its budget.
constexpr double kHostStockEventsPerSecond = 2000;
constexpr double kHostStockBytesPerSecond = 2.0 * 1024 * 1024;
constexpr double kPlayerStockEventsPerSecond = 300;
constexpr double kPlayerStockBytesPerSecond = 256.0 * 1024;
constexpr double kHostStockBurstSeconds = 10;
constexpr double kStockBurstSeconds = 2;
// Chat: chat_burst lines at once, then chat_lines_per_minute (five and sixty
// unless server.conf says otherwise); twenty refused lines in a row end the
// session for rate.
constexpr uint32_t kMaxChatDropsInRow = 20;
constexpr char kRestartNote[] = "Using code loaded at server startup. Restart the server to pick up edits.";
// Client script events: per player, dropped past the rate and rejected after
// a long run of drops.
constexpr double kScriptEventsPerSecond = 30;
constexpr double kScriptEventBurst = 60;
constexpr double kScriptBytesPerSecond = 64 * 1024;
constexpr double kScriptBytesBurst = 128 * 1024;
constexpr uint32_t kMaxScriptDropsInRow = 100;

// Stock RPC ids (see docs/rpc-catalog.md): 5 is
// AuthoriseConnection, 1 is the save chunk count, 3 the save data chunk.
constexpr uint16_t kAuthoriseConnectionRpcId = 5;
constexpr uint16_t kSaveChunkCountRpcId = 1;
constexpr uint16_t kSaveDataChunkRpcId = 3;
// Save control plane: 2 is the empty chunk
// acknowledgement, 4 ProcessingStarted, 8 SendingSaveGame.
constexpr uint16_t kSaveAckRpcId = 2;
constexpr uint16_t kProcessingStartedRpcId = 4;
constexpr uint16_t kSendingSaveGameRpcId = 8;
// The stock refusals of an AuthoriseConnection.
constexpr uint16_t kKickPlayerRpcId = 6;
constexpr uint16_t kIncorrectPasswordRpcId = 7;
// GameSpeedChange (RPC<int>): speed and pause, applied when it returns.
constexpr uint16_t kGameSpeedChangeRpcId = 96;
constexpr uint16_t kLandPurchasedRpcId = 10;
// How often one player is told about the same refused action.
constexpr uint64_t kPlayDenialNoticeMs = 5000;
// A world reset is said in the chat this long before it happens, and waits
// this many seconds more for a join or a save that is in its way.
constexpr uint64_t kWorldResetDelayMs = 5000;
constexpr int kWorldResetTries = 30;

// Strict unsigned decimal parse: digits only, complete consumption.
template <typename T>
bool ParseUnsigned(std::string_view text, T& out) {
    if (text.empty()) {
        return false;
    }
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), out, 10);
    return result.ec == std::errc() && result.ptr == text.data() + text.size();
}

int HexNibble(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

// Decimal, or 0x-prefixed hexadecimal, for test-only numeric overrides.
bool ParseU64Auto(std::string_view text, uint64_t& out) {
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        for (size_t i = 2; i < text.size(); ++i) {
            if (HexNibble(text[i]) < 0) {
                return false;
            }
        }
        const auto result = std::from_chars(text.data() + 2, text.data() + text.size(), out, 16);
        return result.ec == std::errc() && result.ptr == text.data() + text.size();
    }
    return ParseUnsigned(text, out);
}

TokenGenerator MakeTokenGenerator(uint64_t testBase) {
    if (testBase == 0) {
        // OS RNG; zero results are skipped by the registry itself.
        return [] {
            uint64_t value = 0;
            SecureRandomBytes(&value, sizeof(value));
            return value;
        };
    }
    // Deterministic nonzero sequence for controlled reconnect tests. Tokens
    // derived from it are known to the test without touching logs or disk.
    return [next = testBase]() mutable { return next++; };
}

const char* ReasonText(DisconnectReason reason) {
    switch (reason) {
    case DisconnectReason::ProtocolMismatch:
        return "protocol mismatch";
    case DisconnectReason::BuildMismatch:
        return "game build mismatch";
    case DisconnectReason::Malformed:
        return "malformed message";
    case DisconnectReason::TooLarge:
        return "packet too large";
    case DisconnectReason::Timeout:
        return "timed out";
    case DisconnectReason::ServerShutdown:
        return "server shutdown";
    case DisconnectReason::RateLimited:
        return "rate limited";
    case DisconnectReason::InvalidSession:
        return "invalid session";
    case DisconnectReason::ServerFull:
        return "server full";
    case DisconnectReason::HostConflict:
        return "host conflict";
    case DisconnectReason::HostUnavailable:
        return "host unavailable";
    case DisconnectReason::SnapshotMismatch:
        return "snapshot mismatch";
    case DisconnectReason::ResourceMismatch:
        return "resource mismatch";
    case DisconnectReason::PermissionDenied:
        return "permission denied";
    case DisconnectReason::Aborted:
        return "aborted";
    case DisconnectReason::AuthFailed:
        return "authentication failed";
    case DisconnectReason::SimulatorChanged:
        return "simulator changed";
    case DisconnectReason::ModMismatch:
        return "mod mismatch";
    case DisconnectReason::Kicked:
        return "kicked";
    case DisconnectReason::Banned:
        return "banned";
    case DisconnectReason::MissingDlc:
        return "missing dlc";
    case DisconnectReason::None:
        return "none";
    }
    return "unknown";
}

const char* RoleText(StockRole role) {
    return role == StockRole::Host ? "host" : "client";
}

// Names the server reserves for its own internal resource lifecycle/control
// events. Neither clients nor resources may emit them.
bool IsReservedInternalEventName(const std::string& name) {
    return name == "player_ready" || name.rfind("prisonmp.", 0) == 0;
}

std::string HexDigest(const Sha256Digest& digest) {
    static constexpr char kHexDigits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(digest.size() * 2);
    for (const uint8_t byte : digest) {
        hex.push_back(kHexDigits[byte >> 4]);
        hex.push_back(kHexDigits[byte & 0x0F]);
    }
    return hex;
}

std::string JsonEscape(const std::string& value) {
    std::string out;
    for (const char c : value) {
        const auto byte = static_cast<uint8_t>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x", byte);
            out += buffer;
        } else {
            out += c;
        }
    }
    return out;
}

bool RequireValue(int argc, char** argv, int& i, const char* name, std::string_view& value,
                  std::string& error) {
    if (i + 1 >= argc) {
        error = std::string("missing value for ") + name;
        return false;
    }
    value = argv[++i];
    return true;
}

} // namespace

bool ParseServerCommandLine(int argc, char** argv, ServerCommandLine& out, std::string& error) {
    std::string configPath;
    std::string writeContractPath;
    uint32_t durationSeconds = 0;
    uint32_t snapshotChunkDelayMs = 0;
    uint64_t testTokensBase = 0;
    uint64_t testReconnectGraceMs = 0;

    bool hasListenHost = false;
    std::string listenHost;
    bool hasListenPort = false;
    uint16_t listenPort = 0;
    bool hasMaxPlayers = false;
    int maxPlayers = 0;
    bool hasServerName = false;
    std::string serverName;
    bool hasLogPath = false;
    std::string logPath;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        std::string_view value;
        if (arg == "--config") {
            if (!RequireValue(argc, argv, i, "--config", value, error)) {
                return false;
            }
            configPath = std::string(value);
        } else if (arg == "--write-contract") {
            if (!RequireValue(argc, argv, i, "--write-contract", value, error)) {
                return false;
            }
            writeContractPath = std::string(value);
        } else if (arg == "--duration-seconds") {
            if (!RequireValue(argc, argv, i, "--duration-seconds", value, error) ||
                !ParseUnsigned(value, durationSeconds) || durationSeconds == 0 ||
                durationSeconds > 86400) {
                error = error.empty() ? "invalid --duration-seconds" : error;
                return false;
            }
        } else if (arg == "--listen-host") {
            if (!RequireValue(argc, argv, i, "--listen-host", value, error)) {
                return false;
            }
            hasListenHost = true;
            listenHost = std::string(value);
        } else if (arg == "--listen-port") {
            if (!RequireValue(argc, argv, i, "--listen-port", value, error) ||
                !ParseUnsigned(value, listenPort) || listenPort == 0) {
                error = error.empty() ? "invalid --listen-port" : error;
                return false;
            }
            hasListenPort = true;
        } else if (arg == "--max-players") {
            if (!RequireValue(argc, argv, i, "--max-players", value, error) ||
                !ParseUnsigned(value, maxPlayers) || maxPlayers < 1 || maxPlayers > 8) {
                error = error.empty() ? "invalid --max-players" : error;
                return false;
            }
            hasMaxPlayers = true;
        } else if (arg == "--server-name") {
            if (!RequireValue(argc, argv, i, "--server-name", value, error)) {
                return false;
            }
            hasServerName = true;
            serverName = std::string(value);
        } else if (arg == "--mode") {
            if (!RequireValue(argc, argv, i, "--mode", value, error)) {
                return false;
            }
            if (value == "stock_compat") {
                error = "--mode stock_compat is no longer supported";
                return false;
            }
            if (value != "standalone") {
                error = "invalid --mode: " + std::string(value);
                return false;
            }
        } else if (arg == "--log-path") {
            if (!RequireValue(argc, argv, i, "--log-path", value, error)) {
                return false;
            }
            hasLogPath = true;
            logPath = std::string(value);
        } else if (arg == "--snapshot-chunk-delay-ms") {
            if (!RequireValue(argc, argv, i, "--snapshot-chunk-delay-ms", value, error) ||
                !ParseUnsigned(value, snapshotChunkDelayMs)) {
                error = error.empty() ? "invalid --snapshot-chunk-delay-ms" : error;
                return false;
            }
        } else if (arg == "--test-reconnect-grace-ms") {
            if (!RequireValue(argc, argv, i, "--test-reconnect-grace-ms", value, error) ||
                !ParseU64Auto(value, testReconnectGraceMs) || testReconnectGraceMs == 0) {
                error = error.empty() ? "invalid --test-reconnect-grace-ms" : error;
                return false;
            }
        } else if (arg == "--test-tokens-base") {
            if (!RequireValue(argc, argv, i, "--test-tokens-base", value, error) ||
                !ParseU64Auto(value, testTokensBase)) {
                error = error.empty() ? "invalid --test-tokens-base" : error;
                return false;
            }
        } else {
            error = "unknown argument: " + arg;
            return false;
        }
    }

    if (!configPath.empty()) {
        if (!LoadServerConfig(configPath, out.config, error)) {
            return false;
        }
    }
    if (hasListenHost) {
        out.config.listenHost = listenHost;
    }
    if (hasListenPort) {
        out.config.listenPort = listenPort;
    }
    if (hasMaxPlayers) {
        out.config.maxPlayers = maxPlayers;
    }
    if (hasServerName) {
        if (serverName.empty() || serverName.size() > kMaxServerNameBytes) {
            error = "invalid --server-name length";
            return false;
        }
        out.config.serverName = serverName;
    }
    if (hasLogPath) {
        out.config.logPath = logPath;
    }
    if (out.config.listenHost.empty()) {
        error = "listen host must not be empty";
        return false;
    }
    if (!ValidatePublicServer(out.config, error)) {
        return false;
    }
    out.writeContractPath = writeContractPath;
    out.durationSeconds = durationSeconds;
    out.snapshotChunkDelayMs = snapshotChunkDelayMs;
    out.testTokensBase = testTokensBase;
    out.testReconnectGraceMs = testReconnectGraceMs;
    return true;
}

bool ValidateServerBootstrap(const ServerCommandLine& command, std::vector<ResourcePackage>& packages,
                             ServerWorld& world, ModManifest& mods, std::vector<std::string>& notes,
                             std::string& error) {
    if (!LoadResourcePackages(command.config, packages, error)) {
        return false;
    }
    std::map<std::string, std::string> workshopUrls;
    const WorkshopSource source = command.config.workshopMirror.empty()
                                      ? SteamWorkshopSource()
                                      : MirrorWorkshopSource(command.config.workshopMirror);
    if (!SyncWorkshopMods(command.config.modRoot, command.config.mods, command.config.workshopFetch, source,
                          workshopUrls, notes, error) ||
        !BuildModManifest(command.config.modRoot, command.config.mods, mods, error)) {
        error = "mods: " + error;
        return false;
    }
    for (ModEntry& mod : mods.mods) {
        const auto url = workshopUrls.find(mod.name);
        if (url != workshopUrls.end()) {
            mod.workshopUrl = url->second;
        }
    }
    if (!LoadServerWorld(command.config, world, error)) {
        return false;
    }
    bool modsRewritten = false;
    if (!SetWorldMods(world, mods, modsRewritten, error)) {
        error = "world: " + error;
        return false;
    }
    if (modsRewritten) {
        notes.push_back("event=world-mods detail=the prison named other mods than this server runs; it now names the "
                        "server's " + std::to_string(mods.mods.size()));
    }
    if (!command.config.logPath.empty()) {
        std::ofstream probe(command.config.logPath, std::ios::app);
        if (!probe.good()) {
            error = "cannot open log_path: " + command.config.logPath;
            return false;
        }
    }
    return true;
}

bool WriteServerContract(const ServerCommandLine& command, const ResourceManager& resources,
                         const std::filesystem::path& path, std::string& error) {
    std::ofstream out(path, std::ios::trunc | std::ios::binary);
    if (!out.good()) {
        error = "cannot open contract path: " + path.string();
        return false;
    }
    out << "{\n";
    out << "  \"contractVersion\": 1,\n";
    out << "  \"protocolVersion\": " << kProtocolVersion << ",\n";
    out << "  \"buildId\": " << kBuildId << ",\n";
    out << "  \"serverName\": \"" << JsonEscape(command.config.serverName) << "\",\n";
    out << "  \"mode\": \"standalone\",\n";
    out << "  \"resourceProtocol\": " << kResourceProtocolVersion << ",\n";
    out << "  \"resourceSet\": \"" << HexDigest(resources.SetHash()) << "\",\n";
    out << "  \"resources\": [";
    for (size_t i = 0; i < resources.Packages().size(); ++i) {
        if (i != 0) {
            out << ", ";
        }
        out << "\"" << JsonEscape(resources.Packages()[i].name) << "\"";
    }
    out << "],\n";
    out << "  \"luaContract\": \"" << JsonEscape(GenerateLuaContract()) << "\"\n";
    out << "}\n";
    out.flush();
    if (!out.good()) {
        error = "failed writing contract: " + path.string();
        return false;
    }
    return true;
}

Server::Server(ServerCommandLine command, std::vector<ResourcePackage> packages, ServerWorld world,
               ModManifest mods, const std::atomic<bool>& stopRequested)
    : command_(std::move(command)),
      stopRequested_(stopRequested),
      addressLimiter_(command_.config.addressLimits),
      registry_(MakeTokenGenerator(command_.testTokensBase)),
      resources_(std::move(packages)),
      world_(std::move(world)),
      mods_(std::move(mods)) {
    registry_.SetServerAuthority(world_.Loaded());
    if (command_.testReconnectGraceMs != 0) {
        registry_.SetReconnectGraceMs(command_.testReconnectGraceMs);
    }
    const std::vector<uint8_t> body = EncodeModManifestBody(mods_);
    Sha256(body.data(), body.size(), modSetHash_);
    for (size_t offset = 0; offset < body.size() || offset == 0; offset += kMaxModChunkBytes) {
        ModManifestChunk chunk;
        chunk.setHash = modSetHash_;
        chunk.offset = static_cast<uint32_t>(offset);
        chunk.totalSize = static_cast<uint32_t>(body.size());
        const size_t take = (std::min)(kMaxModChunkBytes, body.size() - offset);
        chunk.data.assign(body.begin() + static_cast<ptrdiff_t>(offset),
                          body.begin() + static_cast<ptrdiff_t>(offset + take));
        modManifestChunks_.push_back(EncodeModManifestChunk(chunk));
        if (body.size() <= offset + take) {
            break;
        }
    }
    modIndex_ = IndexModFiles(command_.config.modRoot, mods_);
    checkpointPath_ = CheckpointPathFor(command_.config);
    saveLayout_ = SaveLayoutFor(command_.config);
    if (world_.Loaded() && world_.source == "checkpoint") {
        std::error_code ec;
        const auto written = std::filesystem::last_write_time(checkpointPath_, ec);
        if (!ec) {
            const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::filesystem::file_time_type::clock::now() - written);
            savedAtMs_ = static_cast<int64_t>(CurrentTimeMs()) - (std::max)(int64_t{0}, int64_t{age.count()});
        }
    }
    if (world_.Loaded()) {
        roomSpeed_ = LoadRoomSpeed(checkpointPath_, saveLayout_);
    }
    // The log grows across starts; each start begins with this line, so the
    // run before a crash or restart is still there to read.
    if (!command_.config.logPath.empty()) {
        logFile_.open(command_.config.logPath, std::ios::app);
    }
#ifdef _WIN32
    const long pid = static_cast<long>(_getpid());
#else
    const long pid = static_cast<long>(getpid());
#endif
    Logf("event=server-start pid=%ld protocol=%u build=%u version=%s", pid, static_cast<unsigned>(kProtocolVersion),
         static_cast<unsigned>(kBuildId), kVersion);
}

void Server::LogNotes(const std::vector<std::string>& notes) {
    for (const std::string& note : notes) {
        Logf("%s", note.c_str());
    }
}

void Server::Logf(const char* format, ...) {
    char buffer[4096];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    std::string line = LogLinePrefix();
    for (const char* p = buffer; *p != '\0'; ++p) {
        const auto c = static_cast<unsigned char>(*p);
        if (c < 0x20 || c == 0x7f || c == '\\') {
            char escaped[5];
            snprintf(escaped, sizeof(escaped), "\\x%02x", c);
            line += escaped;
        } else {
            line += *p;
        }
    }
    std::cout << line << '\n';
    std::cout.flush();
    logRing_.emplace_back(++logSeq_, line);
    while (logRing_.size() > 2000) {
        logRing_.pop_front();
    }
    if (logFile_) {
        logFile_ << line << '\n';
        logFile_.flush();
    }
}

int Server::Run() {
    if (!LoadAccess()) {
        return 1;
    }
    if (enet_initialize() != 0) {
        Logf("error=enet-initialize");
        return 1;
    }
    ENetAddress address{};
    address.port = command_.config.listenPort;
    if (command_.config.listenHost == "0.0.0.0") {
        address.host = ENET_HOST_ANY;
    } else if (enet_address_set_host(&address, command_.config.listenHost.c_str()) != 0) {
        Logf("error=resolve-host host=%s", command_.config.listenHost.c_str());
        enet_deinitialize();
        return 1;
    }
    host_ = enet_host_create(&address, kListenerPeerSlots, 3, 0, 0);
    if (!host_) {
        Logf("error=host-create");
        enet_deinitialize();
        return 1;
    }
    handshakes_.resize(host_->peerCount);
    if (command_.config.addressLimits.pendingMax != 0) {
        host_->duplicatePeers = command_.config.addressLimits.pendingMax + kMaxActorId + kRefusalSlots;
    }
    g_interceptServer = this;
    host_->intercept = &Server::InterceptDatagram;
    const uint64_t started = CurrentTimeMs();
    Logf("event=server-listen host=%s port=%u max-players=%d mode=standalone join-password=%d "
         "speed=%d sync-check-seconds=%u",
         command_.config.listenHost.c_str(), command_.config.listenPort,
         command_.config.maxPlayers,
         command_.config.joinPassword.empty() ? 0 : 1,
         roomSpeed_.speed, command_.config.syncCheckSeconds);
    Logf("event=connection-limits address-pending-max=%u address-connects-per-minute=%u address-joins-per-minute=%u "
         "session-deadline-seconds=%u",
         command_.config.addressLimits.pendingMax, command_.config.addressLimits.connectsPerMinute,
         command_.config.addressLimits.joinsPerMinute, command_.config.sessionDeadlineSeconds);
    if (command_.config.openServer) {
        Logf("event=open-server detail=anyone who reaches this server can join, no password is asked");
    }
    if (command_.config.requiredDlc != 0) {
        Logf("event=required-dlc dlc=%s detail=a game without them is refused",
             DlcKeys(command_.config.requiredDlc).c_str());
    }
    if (command_.config.speedControlIgnored) {
        Logf("event=config-ignored key=speed_control reason=speed-is-fixed");
    }
    if (command_.config.hostKeyIgnored) {
        Logf("event=config-ignored key=host_key reason=no-game-hosts");
    }
    if (command_.config.publicListing) {
        while (listingToken_ == 0) {
            listingToken_ = MakeTokenGenerator(0)();
        }
        Logf("event=public-listing master=%s", command_.config.masterServer.c_str());
    }
    LogWorld();
    AttachResources();
    const std::filesystem::path resourceData = ResourceDataPathFor(command_.config);
    resources_.SetDataDirectory(resourceData);
    Logf("event=resource-data path=%s", resourceData.string().c_str());
    Logf("event=console-input mode=%s", console_.ModeName());
    resources_.StartAll();
    startedMs_ = started;
    StartAdminWeb();
    uint64_t nextTimeoutCheck = started + 1000;
    const uint64_t syncIntervalMs = command_.config.syncCheckSeconds * 1000ull;
    uint64_t nextSyncRound = started + syncIntervalMs;
    const uint64_t checkpointIntervalMs = command_.config.checkpointSeconds * 1000ull;
    nextCheckpointMs_ = started + checkpointIntervalMs;
    while (!stopRequested_.load() && !quitRequested_ &&
           (command_.durationSeconds == 0 ||
            CurrentTimeMs() - started < command_.durationSeconds * 1000ull)) {
        ENetEvent event;
        const int result = enet_host_service(host_, &event, 5);
        if (result < 0) {
            Logf("error=enet-service");
            break;
        }
        if (result > 0) {
            HandleEvent(event);
        }
        const uint64_t now = CurrentTimeMs();
        // Timestamped sends (snapshot chunk diagnostics, legacy chunk delay)
        // fire from here, never from a blocking sleep: heartbeats and
        // timeouts keep being serviced while a transfer is delayed.
        ProcessScheduledSends(now);
        PumpModUploads();
        for (auto it = clients_.begin(); it != clients_.end();) {
            ClientState& client = it->second;
            if (client.disconnectAtMs != 0 && now >= client.disconnectAtMs) {
                client.disconnectAtMs = 0;
                enet_peer_disconnect(client.peer, client.disconnectData);
            }
            ++it;
        }
        if (now >= nextTimeoutCheck) {
            CheckTimeouts(now);
            nextTimeoutCheck = now + 1000;
        }
        if (command_.config.publicListing && now >= nextHeartbeatMs_) {
            SendMasterHeartbeat(now, false);
            nextHeartbeatMs_ = now + kMasterHeartbeatMs;
        }
        if (syncIntervalMs != 0 && now >= nextSyncRound) {
            RunSyncRound();
            nextSyncRound = now + syncIntervalMs;
        }
        if (world_.Loaded() && checkpointIntervalMs != 0 && now >= nextCheckpointMs_) {
            nextCheckpointMs_ = now + checkpointIntervalMs;
            RequestCheckpoint("timer");
        }
        if (checkpointWanted_ && !hasTransfer_ && pendingJoiners_.empty() && awaitingReadyTransfer_ == 0) {
            RequestCheckpoint("retry");
        }
        if (worldResetAtMs_ != 0 && now >= worldResetAtMs_) {
            if (WorldResetBusy() && ++worldResetTries_ < kWorldResetTries) {
                worldResetAtMs_ = now + 1000;
            } else {
                worldResetAtMs_ = 0;
                worldResetTries_ = 0;
                std::string error;
                if (worldResetNeedsSave_ && checkpointsSaved_ == worldResetSavesBefore_) {
                    // No save of the prison as it is, so it stays.
                    error = "it could not be saved first";
                    Logf("event=world-reset result=error by=%s error=%s", worldResetBy_.c_str(), error.c_str());
                }
                if (!error.empty() || !ResetWorld(worldResetBy_, error)) {
                    SendChat(0, "The prison did not start over: " + error + ".");
                }
            }
        }
        PollOperatorConsole();
        adminWeb_.Poll(now);
        SendWaitingSimulatorEvals(now);
        ExpireSimulatorEvals(now);
        resources_.Tick();
    }
    if (world_.Loaded() && HasReadyHost()) {
        RequestCheckpoint("shutdown");
        DrainForShutdownCheckpoint();
    }
    resources_.StopAll();
    if (command_.config.publicListing) {
        SendMasterHeartbeat(CurrentTimeMs(), true);
    }
    adminWeb_.Stop();
    Shutdown();
    g_interceptServer = nullptr;
    enet_deinitialize();
    Logf("event=server-stopped queries-answered=%llu%s", static_cast<unsigned long long>(queryRepliesSent_),
         restartRequested_ ? " restart=1" : "");
    return restartRequested_ ? kServerRestartExitCode : 0;
}

void Server::HandleEvent(ENetEvent& event) {
    switch (event.type) {
    case ENET_EVENT_TYPE_CONNECT: {
        const uint16_t id = nextClientId_++;
        if (nextClientId_ == 0) {
            ++nextClientId_;
        }
        peerToId_[event.peer] = id;
        ClientState state;
        state.peer = event.peer;
        state.lastSeen = CurrentTimeMs();
        state.rateWindowStart = state.lastSeen;
        char address[64] = {};
        if (enet_address_get_host_ip(&event.peer->address, address, sizeof(address)) == 0) {
            state.address = address;
            state.ipIdentifier = IpIdentifier(ipKey_, state.address);
        }
        state.sessionlessSinceMs = state.lastSeen;
        event.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(id));
        AdmitTransport(clients_.emplace(id, std::move(state)).first->second);
        break;
    }
    case ENET_EVENT_TYPE_RECEIVE:
        OnReceive(event.peer, event.channelID, event.packet);
        enet_packet_destroy(event.packet);
        break;
    case ENET_EVENT_TYPE_DISCONNECT: {
        const auto it = peerToId_.find(event.peer);
        if (it != peerToId_.end()) {
            OnTransportGone(it->second, DisconnectReason::None);
        }
        event.peer->data = nullptr;
        break;
    }
    default:
        break;
    }
}

void Server::AdmitTransport(ClientState& client) {
    const uint16_t id = IdFor(client);
    size_t pending = 0;
    for (const auto& [otherId, other] : clients_) {
        if (otherId != id && other.ipIdentifier == client.ipIdentifier && !other.rejected &&
            SessionFor(other) == nullptr) {
            ++pending;
        }
    }
    AddressLimit refusedBy = AddressLimit::Pending;
    if (!addressLimiter_.AdmitConnect(client.ipIdentifier, pending, client.lastSeen, refusedBy)) {
        client.quiet = true;
        if (refusedBy == AddressLimit::Pending) {
            Reject(client, DisconnectReason::ServerFull, "too many connections from your address are waiting to join");
        } else {
            Reject(client, DisconnectReason::RateLimited,
                   "too many connection attempts from your address, try again in a minute");
        }
        return;
    }
    Logf("event=transport-connect transport=%u ip=%s", id,
         client.ipIdentifier.empty() ? "none" : client.ipIdentifier.c_str());
    if (const BanEntry* ban = bans_.Find({client.ipIdentifier})) {
        Logf("event=ban-refused transport=%u identifier=%s", id, client.ipIdentifier.c_str());
        Reject(client, DisconnectReason::Banned, "banned: " + ban->reason);
    }
}

bool Server::AdmitJoin(ClientState& client) {
    if (!client.joinAdmitted && !addressLimiter_.AdmitJoin(client.ipIdentifier, CurrentTimeMs())) {
        Reject(client, DisconnectReason::RateLimited, "too many joins from your address, try again in a minute");
        return false;
    }
    client.joinAdmitted = true;
    return true;
}

void Server::OnReceive(ENetPeer* peer, uint8_t channel, const ENetPacket* packet) {
    const auto peerIt = peerToId_.find(peer);
    if (peerIt == peerToId_.end()) {
        return;
    }
    const uint16_t id = peerIt->second;
    auto& client = clients_.at(id);
    client.lastSeen = CurrentTimeMs();
    // A rejected client only awaits its deferred disconnect. Its in-flight
    // traffic (late save acks, Loaded, SessionReady) must never advance a
    // session, transfer or resource state; the transport end aborts the
    // transfer it was bound to.
    if (client.rejected) {
        return;
    }
    if (!packet->data || packet->dataLength == 0 || packet->dataLength > kMaxPacketBytes) {
        Reject(client, DisconnectReason::TooLarge, "invalid packet size");
        return;
    }
    const auto type = static_cast<MessageType>(packet->data[0]);
    if (type == MessageType::SnapshotData) {
        // Save-data envelopes are server-originated; a client sending one is
        // a protocol violation.
        Reject(client, DisconnectReason::Malformed, "snapshot data is server-originated");
        return;
    }
    // A joiner's SessionReady travels on Gameplay so ENet orders it against
    // that joiner's own events (OnSessionReady checks which role uses which).
    if (type == MessageType::SyncProbe) {
        Reject(client, DisconnectReason::Malformed, "sync probe is server-originated");
        return;
    }
    const bool validChannel =
        type == MessageType::CustomEvent || type == MessageType::StockEvent
            ? channel == static_cast<uint8_t>(Channel::Gameplay)
        : type == MessageType::SessionReady
            ? channel == static_cast<uint8_t>(Channel::Gameplay) ||
                  channel == static_cast<uint8_t>(Channel::Control)
        : type == MessageType::CheckpointUpload
            ? channel == static_cast<uint8_t>(Channel::Bulk)
            : channel == static_cast<uint8_t>(Channel::Control);
    if (!validChannel) {
        Reject(client, DisconnectReason::Malformed, "message on wrong channel");
        return;
    }
    if (type != MessageType::Hello && !client.ready) {
        Reject(client, DisconnectReason::Malformed, "message before hello");
        return;
    }
    switch (type) {
    case MessageType::Hello:
        OnHello(client, packet);
        break;
    case MessageType::Heartbeat:
        OnHeartbeat(client, packet);
        break;
    case MessageType::CustomEvent:
        OnCustomEvent(client, packet);
        break;
    case MessageType::StockEvent: {
        StockEvent peek;
        const bool decoded = DecodeStockEvent(packet->data, packet->dataLength, peek);
        const bool saveRpc = decoded &&
                             (peek.rpcId == kSaveChunkCountRpcId || peek.rpcId == kSaveDataChunkRpcId ||
                              peek.rpcId == kSaveAckRpcId);
        if (!saveRpc) {
            const SessionRecord* record = SessionFor(client);
            const bool host = record && record->role == StockRole::Host;
            const double events = host ? kHostStockEventsPerSecond : kPlayerStockEventsPerSecond;
            const double bytes = host ? kHostStockBytesPerSecond : kPlayerStockBytesPerSecond;
            const double burst = host ? kHostStockBurstSeconds : kStockBurstSeconds;
            const uint64_t now = CurrentTimeMs();
            if (!client.stockEvents.Take(1, events, events * burst, now) ||
                !client.stockBytes.Take(static_cast<double>(packet->dataLength), bytes, bytes * burst, now)) {
                if (decoded) {
                    RejectStockEvent(client, peek, "rate-limited", DisconnectReason::RateLimited,
                                     "stock event rate limit", "too many messages at once");
                } else {
                    Reject(client, DisconnectReason::RateLimited, "stock event rate limit");
                }
                break;
            }
        }
        OnStockEvent(client, packet);
        break;
    }
    case MessageType::Disconnect:
        OnDisconnectMessage(client, packet);
        break;
    case MessageType::SessionRequest:
        OnSessionRequest(client, packet);
        break;
    case MessageType::SessionReady:
        OnSessionReady(client, packet, channel);
        break;
    case MessageType::ResourceReady:
        OnResourceReady(client, packet);
        break;
    case MessageType::SessionEnded:
        OnSessionEndedMessage(client, packet);
        break;
    case MessageType::SnapshotControl:
        OnSnapshotControl(client, packet);
        break;
    case MessageType::SyncReport:
        OnSyncReport(client, packet);
        break;
    case MessageType::Chat:
        OnChat(client, packet);
        break;
    case MessageType::CheckpointUpload:
        OnCheckpointUpload(client, packet);
        break;
    case MessageType::ScriptEvent:
        OnScriptEvent(client, packet);
        break;
    case MessageType::ModFileRequest:
        OnModFileRequest(client, packet);
        break;
    case MessageType::ModsInstalled:
        OnModsInstalled(client, packet);
        break;
    default:
        // Includes server-to-client resource messages a client must never send.
        Reject(client, DisconnectReason::Malformed,
               "message type not supported by this server version");
        break;
    }
}

void Server::OnHello(ClientState& client, const ENetPacket* packet) {
    const uint16_t id = IdFor(client);
    if (client.ready) {
        Reject(client, DisconnectReason::Malformed, "duplicate hello");
        return;
    }
    // The versions come first and are read on their own: the rest of another
    // version's Hello may look different.
    HelloVersion version;
    if (!DecodeHelloVersion(packet->data, packet->dataLength, version)) {
        Reject(client, DisconnectReason::Malformed, "invalid hello");
        return;
    }
    if (version.protocolVersion != kProtocolVersion || version.buildId != kBuildId) {
        RefuseVersion(client, version);
        return;
    }
    Hello hello;
    if (!DecodeHello(packet->data, packet->dataLength, hello)) {
        Reject(client, DisconnectReason::Malformed, "invalid hello");
        return;
    }
    if (hello.gameSha256 != kExpectedGameSha256) {
        Reject(client, DisconnectReason::BuildMismatch, "game build mismatch");
        return;
    }
    if (!AdmitsDlc(client, hello)) {
        return;
    }
    if (!SecureRandomBytes(client.joinChallenge.data(), client.joinChallenge.size())) {
        Reject(client, DisconnectReason::Aborted, "the server has no random numbers");
        return;
    }
    client.ready = true;
    client.name = hello.clientName.empty() ? "client" : hello.clientName;
    client.requestedName = hello.clientName;
    client.release = hello.release;
    client.features = hello.features;
    Logf("event=hello-accepted transport=%u name=%s nonce=%u", id, client.name.c_str(),
         hello.nonce);
    Logf("event=client-info transport=%u release=%s launcher=%s package=%s platform=%s", id, hello.release.c_str(),
         hello.launcherRelease.empty() ? "none" : hello.launcherRelease.c_str(), PackageKindName(hello.package),
         ClientPlatformName(hello.platform));
    HelloAccepted accepted;
    accepted.clientId = id;
    accepted.serverTimeMs = CurrentTimeMs();
    accepted.serverName = command_.config.serverName;
    accepted.serverId = serverId_;
    accepted.joinChallenge = client.joinChallenge;
    if (!command_.config.staffBudgetLimit) {
        accepted.features |= kFeatureNoStaffBudgetLimit;
    }
    Send(client, Channel::Control, EncodeHelloAccepted(accepted), true);
    // Every client gets the mod set, even an empty one: the game must report
    // the set it scanned before it gets a session.
    for (const std::vector<uint8_t>& chunk : modManifestChunks_) {
        Send(client, Channel::Bulk, chunk, true);
    }
    Logf("event=mod-manifest-sent transport=%u set=%s mods=%zu files=%zu bytes=%llu", id,
         HexDigest(modSetHash_).c_str(), mods_.mods.size(), modIndex_.size(),
         static_cast<unsigned long long>(ModSetBytes(mods_)));
}

// A server with required_dlc lets in only a game that says it has them. That
// is the game's own word, what Steam told it, and not a proof of purchase.
// A game seldom knows at its Hello, which goes out before Steam answers it:
// then the SessionRequest decides.
bool Server::AdmitsDlc(ClientState& client, const Hello& hello) {
    const uint16_t required = command_.config.requiredDlc;
    const uint16_t id = IdFor(client);
    client.dlcKnown = hello.dlcKnown;
    client.dlc = hello.dlc;
    if (hello.dlcKnown) {
        Logf("event=client-dlc transport=%u dlc=%s", id, DlcKeys(hello.dlc).c_str());
    }
    if (required == 0 || (hello.dlcSent && !hello.dlcKnown)) {
        return true;
    }
    if (!hello.dlcSent) {
        // A release that reports no DLC knows no MissingDlc either; it shows
        // these words as it shows another version's.
        Logf("event=dlc-refused transport=%u cause=old-game release=%s required=%s", id, hello.release.c_str(),
             DlcKeys(required).c_str());
        Reject(client, DisconnectReason::BuildMismatch, OldGameDlcText(required, hello.release, kDownloadShort));
        return false;
    }
    return HasRequiredDlc(client);
}

bool Server::AdmitsDlc(ClientState& client, const SessionRequest& request) {
    const uint16_t id = IdFor(client);
    if (request.dlcSent && request.dlcKnown && (!client.dlcKnown || client.dlc != request.dlc)) {
        client.dlcKnown = true;
        client.dlc = request.dlc;
        Logf("event=client-dlc transport=%u dlc=%s", id, DlcKeys(request.dlc).c_str());
    }
    const uint16_t required = command_.config.requiredDlc;
    if (required == 0) {
        return true;
    }
    if (!client.dlcKnown) {
        Logf("event=dlc-refused transport=%u cause=unknown required=%s", id, DlcKeys(required).c_str());
        Reject(client, DisconnectReason::MissingDlc, UnknownDlcText(required));
        return false;
    }
    return HasRequiredDlc(client);
}

bool Server::HasRequiredDlc(ClientState& client) {
    const uint16_t required = command_.config.requiredDlc;
    if ((client.dlc & required) == required) {
        return true;
    }
    Logf("event=dlc-refused transport=%u cause=missing required=%s missing=%s", IdFor(client),
         DlcKeys(required).c_str(), DlcKeys(static_cast<uint16_t>(required & ~client.dlc)).c_str());
    Reject(client, DisconnectReason::MissingDlc, MissingDlcText(required, client.dlc));
    return false;
}

void Server::RefuseVersion(ClientState& client, const HelloVersion& version) {
    Logf("event=version-refused transport=%u protocol=%u build=%u release=%s", IdFor(client), version.protocolVersion,
         static_cast<unsigned>(version.buildId), version.release.empty() ? "unknown" : version.release.c_str());
    const std::string text =
        VersionMismatchText({kProtocolVersion, kBuildId, kVersion},
                            {version.protocolVersion, version.buildId, version.release}, kDownloadShort);
    const bool silent = version.protocolVersion <= kLastSilentProtocol;
    if (silent) {
        // The chat area opens with the first roster.
        Send(client, Channel::Control, EncodePresence(Presence{}), true);
        Send(client, Channel::Control, EncodeChat(Chat{0, text}), true);
    }
    Reject(client,
           version.protocolVersion != kProtocolVersion ? DisconnectReason::ProtocolMismatch
                                                       : DisconnectReason::BuildMismatch,
           text);
    if (silent) {
        // Such a game holds its start, on a black screen, until it has the
        // server's mods, and every new connection makes it wait longer. A mod
        // list that does not match its hash makes it go on with its own mods.
        Send(client, Channel::Bulk, EncodeModManifestChunk(ModManifestChunk{}), true);
        client.disconnectAtMs = CurrentTimeMs() + kSilentGameDisconnectMs;
    }
}

void Server::OnHeartbeat(ClientState& client, const ENetPacket* packet) {
    const uint16_t id = IdFor(client);
    Heartbeat heartbeat;
    if (!DecodeHeartbeat(packet->data, packet->dataLength, heartbeat) || heartbeat.clientId != id) {
        Reject(client, DisconnectReason::Malformed, "invalid heartbeat");
        return;
    }
    HeartbeatAck ack;
    ack.clientId = id;
    ack.sequence = heartbeat.sequence;
    ack.sentAtMs = heartbeat.sentAtMs;
    ack.serverTimeMs = CurrentTimeMs();
    Send(client, Channel::Control, EncodeHeartbeatAck(ack), false);
}

void Server::OnCustomEvent(ClientState& client, const ENetPacket* packet) {
    const uint16_t id = IdFor(client);
    const uint64_t now = CurrentTimeMs();
    if (now - client.rateWindowStart >= 1000) {
        client.rateWindowStart = now;
        client.eventsInWindow = 0;
    }
    if (++client.eventsInWindow > 64) {
        Reject(client, DisconnectReason::RateLimited, "event rate limit");
        return;
    }
    CustomEvent custom;
    if (!DecodeCustomEvent(packet->data, packet->dataLength, custom)) {
        Reject(client, DisconnectReason::Malformed, "invalid custom event");
        return;
    }
    if (IsReservedInternalEventName(custom.name)) {
        Reject(client, DisconnectReason::Malformed, "reserved internal event name");
        return;
    }
    // Custom events stay inside the session world: only a Ready session may
    // send one and only Ready sessions receive it (a loading joiner gets it
    // through its hold queue).
    const SessionRecord* sender = SessionFor(client);
    if (!sender || sender->state != SessionState::Ready) {
        Reject(client, DisconnectReason::Malformed, "custom event requires a ready session");
        return;
    }
    custom.sourceClientId = id;
    const auto encoded = EncodeCustomEvent(custom);
    uint32_t recipients = 0;
    for (auto& [otherId, other] : clients_) {
        if (!other.ready || (otherId != id && HoldGameplayFor(otherId, encoded))) {
            continue;
        }
        const SessionRecord* otherRecord = SessionFor(other);
        if (!otherRecord || otherRecord->state != SessionState::Ready) {
            continue;
        }
        Send(other, Channel::Gameplay, encoded, true);
        ++recipients;
    }
    Logf("event=custom-event transport=%u event-id=%u name=%s payload-size=%llu recipients=%u",
         id, custom.eventId, custom.name.c_str(),
         static_cast<unsigned long long>(custom.payload.size()), recipients);
}

void Server::OnStockEvent(ClientState& client, const ENetPacket* packet) {
    const uint16_t id = IdFor(client);
    const SessionRecord* record = SessionFor(client);
    if (!record || record->state != SessionState::Ready) {
        const uint16_t actorId = record ? record->actorId : uint16_t{0};
        if (record && HandleJoinAuthorization(client, *record, packet)) {
            // A transfer that failed as it began has already ended this
            // session and asked the game to join again.
            if (SessionFor(client) == nullptr) {
                return;
            }
            client.awaitingFreshSnapshot = false;
            if (client.handoverPending) {
                client.handoverPending = false;
                Logf("event=handover-rejoined transport=%u actor=%u dropped=%u", id, actorId,
                     client.handoverEventsDropped);
            }
            return;
        }
        // Events its game sent before it saw the handover, or from its old
        // world before its new AuthoriseConnection, belong to no session.
        if (client.handoverPending) {
            ++client.handoverEventsDropped;
            return;
        }
        // A game that joins again from inside its old world (after a server
        // restart, or while it waits in the snapshot queue after a handover)
        // can send events from that world around its AuthoriseConnection.
        // They belong to no session either.
        StockEvent early;
        if (record && world_.Loaded() && record->role == StockRole::Client &&
            record->state == SessionState::Assigned &&
            DecodeStockEvent(packet->data, packet->dataLength, early) &&
            early.rpcId != kAuthoriseConnectionRpcId) {
            Logf("event=pre-join-event-dropped transport=%u rpc=%u", id, early.rpcId);
            return;
        }
        // The bound joiner stays Loading for the whole transfer, so its
        // per-chunk acknowledgements must be routed before the Ready gate.
        StockEvent loading;
        if (record && record->state == SessionState::Loading &&
            DecodeStockEvent(packet->data, packet->dataLength, loading) &&
            loading.sourceActor == record->actorId) {
            if (loading.rpcId == kSaveAckRpcId) {
                HandleSaveAck(client, *record, loading);
                return;
            }
            // The stock world load on the bound joiner broadcasts cosmetic
            // events before it is Ready (live: RPC89
            // TriggerPositionedSoundEvent). Nothing from a Loading session
            // reaches other clients, but these must not end the transfer.
            // Save RPCs keep their rejection below.
            const bool saveRpc = loading.rpcId == kSaveChunkCountRpcId ||
                                 loading.rpcId == kSaveDataChunkRpcId ||
                                 loading.rpcId == kProcessingStartedRpcId ||
                                 loading.rpcId == kSendingSaveGameRpcId;
            // After the host's Resumed completes the transfer, the joiner stays
            // Loading until its SessionReady; a large world
            // already simulates and emits events in that window.
            const bool boundTransfer = hasTransfer_ && transfer_.joinerTransport == id &&
                                       record->transferId == transfer_.transferId;
            const bool awaitingReady = !hasTransfer_ && awaitingReadyTransfer_ != 0 &&
                                       record->transferId == awaitingReadyTransfer_;
            if (!saveRpc && (boundTransfer || awaitingReady)) {
                // The joiner's ready shares the Gameplay channel with its
                // events, so anything after a queued ready is post-ready
                // traffic: held, then replayed in order once the ready applies.
                const bool readyQueued =
                    std::any_of(pendingReadies_.begin(), pendingReadies_.end(),
                                [record](const SessionReady& ready) {
                                    return ready.sessionId == record->sessionId;
                                });
                if (!readyQueued) {
                    Logf("event=snapshot-joiner-event-dropped transport=%u rpc=%u", id,
                         loading.rpcId);
                    return;
                }
                auto& held = heldJoinerEvents_[id];
                if (held.messages.size() >= kMaxHeldGameplayPerClient ||
                    held.bytes + packet->dataLength > kMaxHeldGameplayBytesPerClient) {
                    heldJoinerEvents_.erase(id);
                    Reject(client, DisconnectReason::TooLarge,
                           "joiner events overflow before ready");
                    return;
                }
                held.messages.emplace_back(packet->data, packet->data + packet->dataLength);
                held.bytes += packet->dataLength;
                Logf("event=snapshot-joiner-event-held transport=%u rpc=%u held=%u", id,
                     loading.rpcId, static_cast<unsigned>(held.messages.size()));
                return;
            }
            if (!saveRpc && loading.rpcId != kSaveAckRpcId && client.awaitingFreshSnapshot &&
                record->transferId == 0) {
                Logf("event=reclaim-event-dropped transport=%u rpc=%u", id, loading.rpcId);
                return;
            }
        }
        Reject(client, DisconnectReason::Malformed,
               "stock event requires an active ready session");
        return;
    }
    StockEvent stock;
    if (!DecodeStockEvent(packet->data, packet->dataLength, stock)) {
        Reject(client, DisconnectReason::Malformed, "invalid stock event");
        return;
    }
    if (stock.sourceActor != record->actorId) {
        RejectStockEvent(client, stock, "wrong-actor", DisconnectReason::Malformed, "invalid stock source actor",
                         "a message in another player's name");
        return;
    }
    const StockRpcVerdict verdict =
        CheckStockRpc(stock.rpcId, stock.payload.size(), record->role == StockRole::Host);
    if (verdict == StockRpcVerdict::Unregistered) {
        RejectStockEvent(client, stock, StockRpcVerdictName(verdict), DisconnectReason::Malformed,
                         "stock rpc not registered", "a message the server does not know");
        return;
    }
    if (command_.config.stockRpcPolicy == StockRpcPolicyMode::Enforce) {
        switch (StockRpcActionFor(verdict)) {
        case StockRpcAction::Forward:
            break;
        case StockRpcAction::Drop:
            LogStockRefusal(client, stock, StockRpcVerdictName(verdict), "dropped");
            return;
        case StockRpcAction::Disconnect:
            if (verdict == StockRpcVerdict::Oversize) {
                RejectStockEvent(client, stock, StockRpcVerdictName(verdict), DisconnectReason::TooLarge,
                                 "stock rpc payload too large", "a message that is too large");
            } else {
                RejectStockEvent(client, stock, StockRpcVerdictName(verdict), DisconnectReason::PermissionDenied,
                                 "stock rpc not allowed for joiners",
                                 "a message only the game that runs the prison may send");
            }
            return;
        }
    }
    // Observe mode logs each client's first event per RPC and verdict.
    if (verdict != StockRpcVerdict::Allowed &&
        client.rpcPolicyLogged.insert(stock.rpcId * 4u + static_cast<uint32_t>(verdict)).second) {
        Logf("event=stock-rpc-policy transport=%u actor=%u rpc=%u verdict=%s size=%llu mode=observe role=%s name=%s",
             id, stock.sourceActor, stock.rpcId, StockRpcVerdictName(verdict),
             static_cast<unsigned long long>(stock.payload.size()), RoleText(record->role),
             StockRpcLimitsFor(stock.rpcId).name);
    }
    // Game speed is fixed: a game's speed or pause change goes nowhere,
    // host or simulator included. Stock applies RPC 96 only when it comes
    // back, so no world changes; only server resources with game.speed
    // change speed, applied locally on every game.
    if (stock.rpcId == kGameSpeedChangeRpcId) {
        Logf("event=speed-change-dropped transport=%u actor=%u reason=server-only", id, stock.sourceActor);
        return;
    }
    // What a player may do in the prison, once the owner has written a rule
    // about it (play, play.staff, play.build.objects ...). The game that runs
    // the prison acts by itself and sends nothing to check, so this is about
    // everybody else. Without any such rule everybody may do everything.
    if (record->role != StockRole::Host && access_.HasRuleUnder(kPlayRoot)) {
        for (const std::string& object : PlayObjectsFor(stock.rpcId, stock.payload)) {
            if (access_.IsAllowed(client.identifiers, object)) {
                continue;
            }
            Logf("event=play-denied transport=%u actor=%u rpc=%u object=%s", id, stock.sourceActor, stock.rpcId,
                 object.c_str());
            const uint64_t now = CurrentTimeMs();
            uint64_t& told = playDenialsTold_[{id, object}];
            if (told == 0 || now - told >= kPlayDenialNoticeMs) {
                told = now;
                SendChatTo(stock.sourceActor, "This server does not let you " + PlayObjectText(object) + ".");
            }
            return;
        }
    }
    // A land purchase replaces the simulator's world with a bigger one. The
    // stock game would now send its save to every other game, and they wait
    // for it ("loading land expansion"). That save does not exist here, so
    // the event goes nowhere and every other player joins again in place and
    // loads the simulator's world as it is now.
    if (stock.rpcId == kLandPurchasedRpcId && record->role == StockRole::Host) {
        ReloadOtherPlayers(id, "land-purchased");
        return;
    }
    // Between the host's pause and its save cut, a non-host event can reach
    // the host after it serialized (the cut is still in flight), so whether
    // it is in the save is unknowable here. Everyone is paused, so it waits
    // and is replayed in order right after the cut: post-save for the host,
    // held for the joiner.
    // A checkpoint has no joiner to keep in step, so nothing waits for it.
    if (hasTransfer_ && !transfer_.checkpoint && !transfer_.hostSaveCut && record->role != StockRole::Host) {
        if (deferredNonHost_.size() >= kMaxHeldGameplayPerClient ||
            deferredNonHostBytes_ + packet->dataLength > kMaxHeldGameplayBytesPerClient) {
            Reject(client, DisconnectReason::TooLarge, "gameplay overflow during snapshot pause");
            return;
        }
        deferredNonHost_.push_back({id, std::vector<uint8_t>(packet->data, packet->data + packet->dataLength)});
        deferredNonHostBytes_ += packet->dataLength;
        Logf("event=snapshot-nonhost-deferred transport=%u rpc=%u deferred=%u", id, stock.rpcId,
             static_cast<unsigned>(deferredNonHost_.size()));
        return;
    }
    // The stock save RPCs exist only inside a coordinated transfer and only
    // from the host; anywhere else they would leak save data as ordinary
    // gameplay.
    if (stock.rpcId == kSaveChunkCountRpcId || stock.rpcId == kSaveDataChunkRpcId) {
        if (record->role != StockRole::Host) {
            Reject(client, DisconnectReason::Malformed, "save rpc from non-host");
            return;
        }
        HandleHostSaveRpc(client, stock);
        return;
    }
    // Save chunk acknowledgement (RPC2): returned to the host on Bulk.
    if (stock.rpcId == kSaveAckRpcId) {
        HandleSaveAck(client, *record, stock);
        return;
    }
    // Save lifecycle control (RPC4 ProcessingStarted / RPC8 SendingSaveGame):
    // forwarded to the bound joiner on Bulk.
    if (stock.rpcId == kProcessingStartedRpcId || stock.rpcId == kSendingSaveGameRpcId) {
        HandleSaveControlRpc(client, *record, stock);
        return;
    }
    // The simulator's stock game may keep the checkpoint actor, which asked
    // for its save like a joiner, in later target lists. Nobody plays it.
    if (stock.targetCount != 0 && record->role == StockRole::Host) {
        uint16_t kept = 0;
        for (uint16_t i = 0; i < stock.targetCount; ++i) {
            if (stock.targetActors[i] != static_cast<int32_t>(kCheckpointActorId)) {
                stock.targetActors[kept++] = stock.targetActors[i];
            }
        }
        if (kept != stock.targetCount) {
            for (uint16_t i = kept; i < stock.targetCount; ++i) {
                stock.targetActors[i] = 0;
            }
            const bool onlyCheckpoint = kept == 0;
            stock.targetCount = kept;
            if (onlyCheckpoint) {
                Logf("event=checkpoint-target-dropped transport=%u rpc=%u", id, stock.rpcId);
                if (hasTransfer_ && transfer_.checkpoint &&
                    (stock.rpcId == kKickPlayerRpcId || stock.rpcId == kIncorrectPasswordRpcId)) {
                    Logf("event=checkpoint-failed transfer=%llu reason=%s",
                         static_cast<unsigned long long>(transfer_.transferId),
                         stock.rpcId == kKickPlayerRpcId ? "refused" : "incorrect-password");
                    AbortTransfer(DisconnectReason::Aborted);
                }
                return;
            }
        }
    }
    // A target may have left while the message was on its way.
    uint16_t present = 0;
    for (uint16_t i = 0; i < stock.targetCount; ++i) {
        const int32_t target = stock.targetActors[i];
        if (target < 1 || target > static_cast<int32_t>(kMaxActorId)) {
            RejectStockEvent(client, stock, "invalid-target", DisconnectReason::Malformed, "invalid target actor",
                             "a message for a player who cannot exist");
            return;
        }
        const SessionRecord* targetRecord =
            registry_.FindActor(static_cast<uint16_t>(target));
        if (targetRecord && targetRecord->state != SessionState::Disconnected) {
            stock.targetActors[present++] = target;
        }
    }
    if (present != stock.targetCount) {
        for (uint16_t i = present; i < stock.targetCount; ++i) {
            stock.targetActors[i] = 0;
        }
        stock.targetCount = present;
        if (present == 0) {
            LogStockRefusal(client, stock, "target-left", "dropped");
            return;
        }
    }
    const auto encoded = EncodeStockEvent(stock);
    uint32_t recipients = 0;
    // Explicit self-targeting: standalone suppresses stock Photon, so an
    // event whose target list names the SENDER's own actor must return
    // through the server to reach the sender's stock simulation (live:
    // host RPC96 self-targets had recipients=0 and the prison clock never
    // advanced). targetCount==0 broadcasts keep excluding the sender.
    bool targetsSelf = false;
    for (uint16_t i = 0; i < stock.targetCount; ++i) {
        if (stock.targetActors[i] == record->actorId) {
            targetsSelf = true;
            break;
        }
    }
    for (auto& [otherId, other] : clients_) {
        if (otherId == id && !targetsSelf) {
            continue;
        }
        const SessionRecord* otherRecord = SessionFor(other);
        if (!otherRecord || otherRecord->state == SessionState::Disconnected) {
            continue;
        }
        bool sendToOther = stock.targetCount == 0;
        for (uint16_t i = 0; i < stock.targetCount; ++i) {
            if (stock.targetActors[i] == otherRecord->actorId) {
                sendToOther = true;
                break;
            }
        }
        if (!sendToOther) {
            continue;
        }
        // Loading joiners bound to the active transfer hold the message
        // instead of receiving it (HoldGameplayFor validates the binding and
        // bounds the queue). A self-targeted sender that is Loading is held
        // like any other targeted client.
        if (HoldGameplayFor(otherId, encoded) || otherRecord->state != SessionState::Ready) {
            continue;
        }
        Send(other, Channel::Gameplay, encoded, true);
        ++recipients;
    }
    FailHeldOverflow();
    Logf("event=stock-event transport=%u actor=%u rpc=%u target-count=%u payload-size=%llu recipients=%u",
         id, stock.sourceActor, stock.rpcId, stock.targetCount,
         static_cast<unsigned long long>(stock.payload.size()), recipients);
}

bool Server::HandleJoinAuthorization(ClientState& client, const SessionRecord& record,
                                     const ENetPacket* packet) {
    const uint16_t id = IdFor(client);
    // Pre-snapshot clients hold Assigned or Loading (a token reconnect forces
    // Loading until a fresh snapshot completes). Ready and invalid states
    // keep the rejection path.
    if ((record.state != SessionState::Assigned && record.state != SessionState::Loading) ||
        record.role != StockRole::Client) {
        return false;
    }
    StockEvent stock;
    if (!DecodeStockEvent(packet->data, packet->dataLength, stock)) {
        return false;
    }
    if (stock.rpcId != kAuthoriseConnectionRpcId) {
        return false;
    }
    // Strict source validation: the event must carry this session's actor.
    if (stock.sourceActor != record.actorId) {
        return false;
    }
    // Strict target/role/session validation: actor 1 is the server itself
    // when it serves its own world; otherwise the ready host must own actor 1
    // and be bound on this server.
    uint16_t authorityActor = 1;
    if (!world_.Loaded() || HasReadyHost()) {
        const uint16_t hostTransport = registry_.HostTransport();
        if (hostTransport == 0) {
            return false;
        }
        const auto hostIt = clients_.find(hostTransport);
        if (hostIt == clients_.end()) {
            return false;
        }
        const SessionRecord* hostRecord = SessionFor(hostIt->second);
        if (!hostRecord || hostRecord->state != SessionState::Ready ||
            hostRecord->role != StockRole::Host) {
            return false;
        }
        authorityActor = hostRecord->actorId;
    }
    if (stock.targetCount > 0) {
        for (uint16_t i = 0; i < stock.targetCount; ++i) {
            if (stock.targetActors[i] != static_cast<int32_t>(authorityActor)) {
                return false;
            }
        }
    }
    client.authorizationPayload = stock.payload;
    // Duplicate authorization from a joiner already bound to the active
    // transfer (or already queued) is acknowledged without double work.
    if (hasTransfer_ && transfer_.joinerTransport == id) {
        Logf("event=snapshot-auth-duplicate transport=%u transfer=%llu", id,
             static_cast<unsigned long long>(transfer_.transferId));
        return true;
    }
    for (const PendingJoiner& pending : pendingJoiners_) {
        if (pending.transportId == id) {
            Logf("event=snapshot-auth-duplicate transport=%u queued=1", id);
            return true;
        }
    }
    // With no simulator, actor 1 loads first and is elected; anyone else
    // waits for it and loads its live world (after a handover the other
    // players' AuthoriseConnections can arrive before actor 1's).
    if (hasTransfer_ || (record.actorId != 1 && world_.Loaded() && !HasReadyHost() && SimulatorJoining())) {
        QueueOrReject(client, record, stock);
        return true;
    }
    BeginTransfer(client, record, stock);
    return true;
}

bool Server::SimulatorJoining() const {
    for (const auto& [id, other] : clients_) {
        const SessionRecord* record = SessionFor(other);
        if (record && record->actorId == 1 && record->state != SessionState::Disconnected) {
            return true;
        }
    }
    return false;
}

void Server::QueueOrReject(ClientState& client, const SessionRecord& record,
                           const StockEvent& authorization) {
    const uint16_t id = IdFor(client);
    // Everyone who waits here already holds a session, and sessions are
    // capped by max_players when they are assigned, so a whole room can wait
    // (after a handover every player but the first does).
    if (pendingJoiners_.size() >= kMaxPendingJoiners) {
        Reject(client, DisconnectReason::ServerFull, "snapshot queue full");
        return;
    }
    pendingJoiners_.push_back(PendingJoiner{id, record.sessionId, record.actorId, authorization});
    Logf("event=snapshot-queued transport=%u position=%u", id,
         static_cast<unsigned>(pendingJoiners_.size()));
}

void Server::BeginTransfer(ClientState& client, const SessionRecord& record,
                           const StockEvent& authorization) {
    if (world_.Loaded() && !HasReadyHost()) {
        BeginServedTransfer(client, record);
        return;
    }
    const uint16_t id = IdFor(client);
    const uint64_t now = CurrentTimeMs();
    SnapshotProgress progress{};
    DisconnectReason reason = DisconnectReason::None;
    if (!coordinator_.Begin(record.actorId, now, progress, reason)) {
        Reject(client, reason, "snapshot begin failed");
        return;
    }
    if (!registry_.MarkLoading(record.sessionId, progress.transferId)) {
        coordinator_.Abort(progress.transferId, DisconnectReason::Aborted);
        Reject(client, DisconnectReason::Aborted, "snapshot bind failed");
        return;
    }
    const uint16_t hostTransport = registry_.HostTransport();
    transfer_ = ActiveTransfer{};
    transfer_.transferId = progress.transferId;
    transfer_.joinerTransport = id;
    transfer_.joinerSession = record.sessionId;
    transfer_.joinerActor = record.actorId;
    transfer_.hostTransport = hostTransport;
    transfer_.authorization = authorization; // encoded payload only, never a native pointer
    transfer_.hostGameplaySnapshot =
        clients_.count(hostTransport) != 0 ? clients_.at(hostTransport).gameplaySent.count : 0;
    transfer_.chunksRelayed = 0;
    hasTransfer_ = true;
    Logf("event=snapshot-begin transfer=%llu joiner-session=%llu actor=%u",
         static_cast<unsigned long long>(progress.transferId),
         static_cast<unsigned long long>(record.sessionId), record.actorId);
    // Pause order: the host first (it must pause, drain, and serialize), then
    // the other loaded clients, then the joiner's transfer binding.
    const auto hostIt = clients_.find(hostTransport);
    if (hostIt != clients_.end()) {
        const SessionRecord* hostRecord = SessionFor(hostIt->second);
        SendPause(hostIt->second, hostRecord ? hostRecord->actorId : 1,
                  transfer_.hostGameplaySnapshot);
    }
    for (auto& [otherId, other] : clients_) {
        if (otherId == hostTransport || otherId == id) {
            continue;
        }
        const SessionRecord* otherRecord = SessionFor(other);
        if (otherRecord && otherRecord->state == SessionState::Ready) {
            SendPause(other, otherRecord->actorId, other.gameplaySent.count);
        }
    }
    SendPause(client, record.actorId, 0);
}

// The server is stock actor 1 for this join. Nobody simulates the stored
// world, so only the joiner is paused, and its Pause travels on Bulk ahead of
// the save stream so the joiner is bound before the count can arrive. The
// stream is what a stock host sends: RPC 4 and
// RPC 8 (empty, to the joiner), RPC 1 (chunk count and content token), then
// one RPC 3 chunk per RPC 2 ack.
void Server::BeginServedTransfer(ClientState& client, const SessionRecord& record) {
    const uint64_t now = CurrentTimeMs();
    SnapshotProgress progress{};
    DisconnectReason reason = DisconnectReason::None;
    if (!coordinator_.Begin(record.actorId, now, progress, reason)) {
        Reject(client, reason, "snapshot begin failed");
        return;
    }
    if (!registry_.MarkLoading(record.sessionId, progress.transferId)) {
        coordinator_.Abort(progress.transferId, DisconnectReason::Aborted);
        Reject(client, DisconnectReason::Aborted, "snapshot bind failed");
        return;
    }
    const WorldSnapshot& snapshot = world_.snapshot;
    const auto chunks = static_cast<uint32_t>(snapshot.chunks.size());
    const int32_t token =
        EncodeSaveContentToken(static_cast<int32_t>(chunks), world_.contentMask);
    transfer_ = ActiveTransfer{};
    transfer_.transferId = progress.transferId;
    transfer_.joinerTransport = IdFor(client);
    transfer_.joinerSession = record.sessionId;
    transfer_.joinerActor = record.actorId;
    transfer_.hostSaveCut = true;
    transfer_.served = true;
    hasTransfer_ = true;
    Logf("event=snapshot-begin transfer=%llu joiner-session=%llu actor=%u source=world",
         static_cast<unsigned long long>(progress.transferId),
         static_cast<unsigned long long>(record.sessionId), record.actorId);
    SendPause(client, record.actorId, 0, Channel::Bulk);
    if (!coordinator_.Paused(progress.transferId, roomSpeed_.speed, 1, now) ||
        !coordinator_.Drain(progress.transferId, 2, now) ||
        !coordinator_.Serializing(progress.transferId, chunks, static_cast<uint32_t>(token),
                                  now)) {
        AbortTransfer(DisconnectReason::Malformed);
        return;
    }
    StockEvent control{};
    control.sourceActor = 1;
    control.targetCount = 1;
    control.targetActors[0] = static_cast<int32_t>(record.actorId);
    control.rpcId = kProcessingStartedRpcId;
    Send(client, Channel::Bulk, EncodeStockEvent(control), true);
    control.rpcId = kSendingSaveGameRpcId;
    Send(client, Channel::Bulk, EncodeStockEvent(control), true);
    StockEvent count = control;
    count.rpcId = kSaveChunkCountRpcId;
    count.payload = EncodeStockChunkCount(static_cast<int32_t>(chunks), token);
    Send(client, Channel::Bulk, EncodeStockEvent(count), true);
    Logf("event=snapshot-served-count transfer=%llu chunks=%u token=%d content-mask=0x%04x "
         "bytes=%zu sha256=%s",
         static_cast<unsigned long long>(progress.transferId), chunks, token,
         world_.contentMask, snapshot.block.size(), snapshot.sha256.c_str());
    // Everything goes out at once: waiting for an ack per chunk costs a round
    // trip each, and the joiner's transport keeps the order.
    while (transfer_.chunksRelayed < chunks) {
        if (!SendServedChunk(client)) {
            AbortTransfer(DisconnectReason::Malformed);
            return;
        }
    }
}

bool Server::SendServedChunk(ClientState& joiner) {
    const WorldSnapshot& snapshot = world_.snapshot;
    const uint32_t index = transfer_.chunksRelayed;
    if (index >= snapshot.chunks.size()) {
        return false;
    }
    const std::vector<uint8_t> payload = EncodeStockChunk(snapshot.chunks[index]);
    if (!coordinator_.PushChunk(transfer_.transferId, payload, CurrentTimeMs())) {
        return false;
    }
    SnapshotData data{};
    data.transferId = transfer_.transferId;
    data.chunkIndex = index;
    data.chunkCount = static_cast<uint32_t>(snapshot.chunks.size());
    data.payload = payload;
    const auto encoded = EncodeSnapshotData(data);
    if (encoded.empty()) {
        return false;
    }
    transfer_.chunksRelayed += 1;
    Send(joiner, Channel::Bulk, encoded, true);
    Logf("event=snapshot-chunk transfer=%llu index=%u bytes=%llu source=world",
         static_cast<unsigned long long>(transfer_.transferId), index,
         static_cast<unsigned long long>(payload.size()));
    return true;
}

// A served join's RPC 2: exactly one ack per chunk sent, to actor 1, empty.
void Server::HandleServedSaveAck(ClientState& client, const StockEvent& stock) {
    if (stock.targetCount != 1 || stock.targetActors[0] != 1) {
        Reject(client, DisconnectReason::Malformed, "save ack must target actor 1");
        return;
    }
    if (transfer_.chunksAcked >= transfer_.chunksRelayed) {
        Reject(client, DisconnectReason::Malformed, "save ack without an unacknowledged chunk");
        return;
    }
    transfer_.chunksAcked += 1;
    // Every chunk went out at once, so the coordinator already waits for the
    // load. A slow download is still progress, not a load that hangs.
    coordinator_.ChunkDelivered(transfer_.transferId, CurrentTimeMs());
    Logf("event=snapshot-ack transfer=%llu actor=%u index=%u source=world",
         static_cast<unsigned long long>(transfer_.transferId), stock.sourceActor,
         transfer_.chunksAcked - 1);
    if (transfer_.servedLoaded && transfer_.chunksAcked == transfer_.chunksRelayed) {
        FinishServedTransfer();
    }
}

// No host game resumes a served join: the server resumes the joiner and
// confirms its own resume.
void Server::FinishServedTransfer() {
    const uint64_t transferId = transfer_.transferId;
    SendResume(transfer_.joinerTransport);
    coordinator_.Resumed(transferId, CurrentTimeMs());
    Logf("event=snapshot-resumed transfer=%llu source=world",
         static_cast<unsigned long long>(transferId));
    CompleteTransfer();
}

// A checkpoint asks the simulator for its save the way a joiner does, as
// stock actor kCheckpointActorId: the simulator gets an AuthoriseConnection
// and its stock save path streams RPC 4, 8, 1 and 3 to that actor, and the
// server acknowledges each chunk itself. The game writes its whole world in
// one call on its own thread and compresses that copy on another, so the save
// is one moment of the prison without a pause, and play goes on. The
// decoded world replaces the server's and is written to the checkpoint file.
// Only one transfer runs at a time, so a checkpoint asked for during a join
// waits for it.
void Server::RequestCheckpoint(const char* reason) {
    checkpointWanted_ = false;
    if (!world_.Loaded()) {
        Logf("event=checkpoint-skipped trigger=%s reason=no-world", reason);
        return;
    }
    if (!HasReadyHost()) {
        Logf("event=checkpoint-skipped trigger=%s reason=no-simulator", reason);
        return;
    }
    if (hasTransfer_ && transfer_.checkpoint) {
        Logf("event=checkpoint-skipped trigger=%s reason=checkpoint-active", reason);
        return;
    }
    if (hasTransfer_ || !pendingJoiners_.empty() || awaitingReadyTransfer_ != 0) {
        checkpointWanted_ = true;
        Logf("event=checkpoint-deferred trigger=%s reason=transfer-active", reason);
        return;
    }
    BeginCheckpoint(reason);
}

void Server::BeginCheckpoint(const char* reason) {
    const uint16_t hostTransport = registry_.HostTransport();
    const auto hostIt = clients_.find(hostTransport);
    const SessionRecord* hostRecord = hostIt != clients_.end() ? SessionFor(hostIt->second) : nullptr;
    if (!hostRecord || hostRecord->state != SessionState::Ready) {
        Logf("event=checkpoint-skipped trigger=%s reason=no-simulator", reason);
        return;
    }
    const uint64_t now = CurrentTimeMs();
    SnapshotProgress progress{};
    DisconnectReason failure = DisconnectReason::None;
    if (!coordinator_.Begin(kCheckpointActorId, now, progress, failure)) {
        Logf("event=checkpoint-skipped trigger=%s reason=begin-failed", reason);
        return;
    }
    transfer_ = ActiveTransfer{};
    transfer_.transferId = progress.transferId;
    transfer_.joinerActor = kCheckpointActorId;
    transfer_.hostTransport = hostTransport;
    transfer_.hostGameplaySnapshot = hostIt->second.gameplaySent.count;
    transfer_.checkpoint = true;
    transfer_.checkpointTrigger = reason;
    StockEvent authorization{};
    authorization.rpcId = kAuthoriseConnectionRpcId;
    authorization.sourceActor = kCheckpointActorId;
    authorization.targetCount = 1;
    authorization.targetActors[0] = static_cast<int32_t>(hostRecord->actorId);
    // The simulator's game refuses a password other than the one it joined
    // with (IncorrectPassword), so the request carries its own; the stock
    // empty string only when it never sent one.
    const std::vector<uint8_t>& own = hostIt->second.authorizationPayload;
    authorization.payload = own.empty() ? std::vector<uint8_t>{0x00} : own;
    transfer_.authorization = authorization;
    hasTransfer_ = true;
    Logf("event=checkpoint-begin transfer=%llu trigger=%s simulator=%u credential=%s",
         static_cast<unsigned long long>(progress.transferId), reason, hostRecord->actorId,
         own.empty() ? "empty" : "own");
    if (!coordinator_.Paused(progress.transferId, roomSpeed_.speed, 1, now) ||
        !coordinator_.Drain(progress.transferId, 2, now)) {
        AbortTransfer(DisconnectReason::Aborted);
        return;
    }
    ReplayAuthorization();
}

void Server::ReplayAuthorization() {
    const auto hostIt = clients_.find(transfer_.hostTransport);
    if (hostIt == clients_.end()) {
        return;
    }
    Send(hostIt->second, Channel::Bulk, EncodeStockEvent(transfer_.authorization), true);
    Logf("event=snapshot-auth-replay transfer=%llu actor=%u payload-size=%llu",
         static_cast<unsigned long long>(transfer_.transferId), transfer_.authorization.sourceActor,
         static_cast<unsigned long long>(transfer_.authorization.payload.size()));
}

void Server::HandleCheckpointSaveRpc(ClientState& host, const StockEvent& stock) {
    const uint64_t now = CurrentTimeMs();
    const uint64_t transferId = transfer_.transferId;
    const auto* progress = coordinator_.Progress();
    if (stock.rpcId == kSaveChunkCountRpcId) {
        uint32_t chunks = 0;
        uint32_t token = 0;
        if (progress->state != SnapshotState::Serializing ||
            !DecodeStockChunkCount(stock.payload, chunks, token) ||
            !coordinator_.Serializing(transferId, chunks, token, now)) {
            Logf("event=checkpoint-failed transfer=%llu reason=invalid-save-count",
                 static_cast<unsigned long long>(transferId));
            AbortTransfer(DisconnectReason::Malformed);
            return;
        }
        transfer_.hostSaveCut = true;
        transfer_.checkpointToken = static_cast<int32_t>(token);
        Logf("event=checkpoint-save-count transfer=%llu chunks=%u",
             static_cast<unsigned long long>(transferId), chunks);
        ReleaseDeferredNonHost();
        return;
    }
    if (progress->state != SnapshotState::TransferringChunks ||
        !coordinator_.PushChunk(transferId, stock.payload, now)) {
        Logf("event=checkpoint-failed transfer=%llu reason=invalid-save-chunk",
             static_cast<unsigned long long>(transferId));
        AbortTransfer(DisconnectReason::Malformed);
        return;
    }
    transfer_.chunksRelayed += 1;
    const SessionRecord* hostRecord = SessionFor(host);
    StockEvent ack{};
    ack.rpcId = kSaveAckRpcId;
    ack.sourceActor = kCheckpointActorId;
    ack.targetCount = 1;
    ack.targetActors[0] = static_cast<int32_t>(hostRecord ? hostRecord->actorId : 1);
    Send(host, Channel::Bulk, EncodeStockEvent(ack), true);
    if (coordinator_.Progress()->state == SnapshotState::LoadingOnClient) {
        FinishCheckpoint();
    }
}

// A prison a game saved names the mods that game ran. The prison this server
// keeps and serves names the server's own, or the next game to load it
// would go looking for the others.
void Server::KeepOwnMods(ServerWorld& world, const char* from) {
    bool changed = false;
    std::string error;
    if (!SetWorldMods(world, mods_, changed, error)) {
        Logf("event=world-mods from=%s result=error error=%s", from, error.c_str());
    } else if (changed) {
        Logf("event=world-mods from=%s detail=the prison named other mods than this server runs; it now names the "
             "server's %zu",
             from, mods_.mods.size());
    }
}

void Server::FinishCheckpoint() {
    const uint64_t transferId = transfer_.transferId;
    const std::vector<uint8_t>& block = coordinator_.CompressedSnapshot();
    const uint32_t chunks = coordinator_.Progress()->expectedChunks;
    const uint32_t mask = DecodeSaveContentToken(static_cast<int32_t>(chunks), transfer_.checkpointToken);
    Sha256Digest digest{};
    ServerWorld world;
    std::string error = "digest";
    if (!Sha256(block.data(), block.size(), digest) || !WorldFromStockBlock(block, mask, world, error) ||
        !coordinator_.Loaded(transferId, block.size(), digest, CurrentTimeMs())) {
        Logf("event=checkpoint-failed transfer=%llu reason=%s",
             static_cast<unsigned long long>(transferId), error.c_str());
        AbortTransfer(DisconnectReason::SnapshotMismatch);
        return;
    }
    if (mask != world_.contentMask) {
        Logf("event=checkpoint-content-mask transfer=%llu simulator=0x%04x previous=0x%04x",
             static_cast<unsigned long long>(transferId), mask, world_.contentMask);
    }
    world.path = checkpointPath_;
    KeepOwnMods(world, "checkpoint");
    world_ = std::move(world);
    if (!SaveCheckpoint(world_, checkpointPath_, saveLayout_, error)) {
        Logf("event=checkpoint-write-failed transfer=%llu path=%s error=%s",
             static_cast<unsigned long long>(transferId), checkpointPath_.string().c_str(), error.c_str());
    } else {
        ++checkpointsSaved_;
        savedAtMs_ = static_cast<int64_t>(CurrentTimeMs());
        Logf("event=checkpoint-saved transfer=%llu path=%s bytes=%zu chunks=%zu directories=%zu "
             "sha256=%s content-mask=0x%04x",
             static_cast<unsigned long long>(transferId), checkpointPath_.string().c_str(),
             world_.snapshot.block.size(), world_.snapshot.chunks.size(), world_.stats.directories,
             world_.snapshot.sha256.c_str(), world_.contentMask);
    }
    const std::string trigger = transfer_.checkpointTrigger;
    coordinator_.Resumed(transferId, CurrentTimeMs());
    CompleteTransfer();
    RefreshMenu();
    resources_.OnGameEvent("checkpoint_saved", {ScriptString(trigger)});
}

// The simulator uploads its own save as it closes its world, so a clean quit
// keeps everything played since the last checkpoint. Only the elected
// simulator may upload; the newest world wins over a checkpoint in flight.
void Server::OnCheckpointUpload(ClientState& client, const ENetPacket* packet) {
    CheckpointUpload piece;
    if (!DecodeCheckpointUpload(packet->data, packet->dataLength, piece)) {
        Reject(client, DisconnectReason::Malformed, "invalid checkpoint upload");
        return;
    }
    const uint16_t id = IdFor(client);
    const auto refuse = [&](const char* reason) {
        Logf("event=checkpoint-upload-refused transport=%u upload=%u reason=%s", id, piece.uploadId, reason);
        client.uploadId = 0;
        client.upload = {};
        CheckpointUploadAck ack;
        ack.uploadId = piece.uploadId;
        Send(client, Channel::Control, EncodeCheckpointUploadAck(ack), true);
    };
    if (piece.offset == 0) {
        const SessionRecord* record = SessionFor(client);
        if (!world_.Loaded()) {
            refuse("no-world");
            return;
        }
        if (!record || record->role != StockRole::Host || !HasReadyHost() || registry_.HostTransport() != id) {
            refuse("not-simulator");
            return;
        }
        client.uploadId = piece.uploadId;
        client.uploadMask = piece.contentMask;
        client.uploadTotal = piece.totalSize;
        client.upload.clear();
        client.upload.reserve(piece.totalSize);
        Logf("event=checkpoint-upload-begin transport=%u upload=%u bytes=%u", id, piece.uploadId, piece.totalSize);
    } else if (piece.uploadId != client.uploadId) {
        return;
    }
    if (piece.totalSize != client.uploadTotal || piece.contentMask != client.uploadMask ||
        piece.offset != client.upload.size()) {
        refuse("out-of-order");
        return;
    }
    client.upload.insert(client.upload.end(), piece.data.begin(), piece.data.end());
    if (client.upload.size() == client.uploadTotal) {
        FinishCheckpointUpload(client);
    }
}

void Server::FinishCheckpointUpload(ClientState& client) {
    CheckpointUploadAck ack;
    ack.uploadId = client.uploadId;
    const uint32_t mask = client.uploadMask;
    std::vector<uint8_t> block;
    block.swap(client.upload);
    client.uploadId = 0;
    ServerWorld world;
    std::string error;
    if (hasTransfer_ && transfer_.served) {
        Logf("event=checkpoint-failed trigger=simulator-close upload=%u reason=served-transfer-active", ack.uploadId);
    } else if (!WorldFromStockBlock(block, mask, world, error)) {
        Logf("event=checkpoint-failed trigger=simulator-close upload=%u reason=%s", ack.uploadId, error.c_str());
    } else {
        if (hasTransfer_ && transfer_.checkpoint) {
            Logf("event=checkpoint-superseded transfer=%llu upload=%u",
                 static_cast<unsigned long long>(transfer_.transferId), ack.uploadId);
            AbortTransfer(DisconnectReason::Aborted);
        }
        if (mask != world_.contentMask) {
            Logf("event=checkpoint-content-mask upload=%u simulator=0x%04x previous=0x%04x", ack.uploadId, mask,
                 world_.contentMask);
        }
        world.path = checkpointPath_;
        KeepOwnMods(world, "simulator-close");
        world_ = std::move(world);
        if (command_.config.checkpointSeconds != 0) {
            nextCheckpointMs_ = CurrentTimeMs() + command_.config.checkpointSeconds * 1000ull;
        }
        if (!SaveCheckpoint(world_, checkpointPath_, saveLayout_, error)) {
            Logf("event=checkpoint-write-failed trigger=simulator-close upload=%u path=%s error=%s", ack.uploadId,
                 checkpointPath_.string().c_str(), error.c_str());
        } else {
            ++checkpointsSaved_;
            savedAtMs_ = static_cast<int64_t>(CurrentTimeMs());
            ack.saved = true;
            Logf("event=checkpoint-saved trigger=simulator-close upload=%u path=%s bytes=%zu chunks=%zu "
                 "directories=%zu sha256=%s content-mask=0x%04x",
                 ack.uploadId, checkpointPath_.string().c_str(), world_.snapshot.block.size(),
                 world_.snapshot.chunks.size(), world_.stats.directories, world_.snapshot.sha256.c_str(),
                 world_.contentMask);
        }
    }
    Send(client, Channel::Control, EncodeCheckpointUploadAck(ack), true);
    if (ack.saved) {
        RefreshMenu();
        resources_.OnGameEvent("checkpoint_saved", {ScriptString("simulator-close")});
    }
}

void Server::DrainForShutdownCheckpoint() {
    const uint64_t deadline = CurrentTimeMs() + 30000;
    uint64_t nextTimeoutCheck = CurrentTimeMs() + 1000;
    while ((hasTransfer_ || checkpointWanted_) && CurrentTimeMs() < deadline) {
        ENetEvent event;
        const int result = enet_host_service(host_, &event, 5);
        if (result < 0) {
            break;
        }
        if (result > 0) {
            HandleEvent(event);
        }
        const uint64_t now = CurrentTimeMs();
        ProcessScheduledSends(now);
        if (now >= nextTimeoutCheck) {
            CheckTimeouts(now);
            nextTimeoutCheck = now + 1000;
        }
        if (checkpointWanted_ && !hasTransfer_ && pendingJoiners_.empty() && awaitingReadyTransfer_ == 0) {
            RequestCheckpoint("shutdown");
        }
    }
    if (hasTransfer_ || checkpointWanted_) {
        Logf("event=checkpoint-failed reason=shutdown-timeout");
        AbortTransfer(DisconnectReason::ServerShutdown);
    }
}

void Server::SendPause(const ClientState& client, uint16_t actorId, uint64_t gameplaySnapshot,
                       Channel channel) {
    if (!hasTransfer_) {
        return;
    }
    SnapshotControl pause{};
    pause.transferId = transfer_.transferId;
    pause.actorId = actorId;
    pause.phase = SnapshotPhase::Pause;
    pause.sequence = 0;
    pause.gameplaySequence = gameplaySnapshot;
    Send(client, channel, EncodeSnapshotControl(pause), true);
    Logf("event=snapshot-pause-sent transfer=%llu actor=%u gameplay-seq=%llu",
         static_cast<unsigned long long>(pause.transferId), actorId,
         static_cast<unsigned long long>(gameplaySnapshot));
}

// Stock save chunk acknowledgement (RPC2): only the ACTIVE transfer's bound
// joiner may ack, only the explicit host target, only with the exact empty
// payload, and only after at least one chunk was relayed. Validated acks
// return to the Ready host on reliable Bulk with the source actor preserved;
// they never reach ordinary gameplay and never mark readiness.
void Server::HandleSaveAck(ClientState& client, const SessionRecord& record,
                           const StockEvent& stock) {
    const uint16_t id = IdFor(client);
    const uint64_t transferId = hasTransfer_ ? transfer_.transferId : 0;
    if (!hasTransfer_ || transfer_.joinerTransport != id ||
        record.state != SessionState::Loading || record.transferId != transferId) {
        Reject(client, DisconnectReason::Malformed, "save ack outside active transfer");
        return;
    }
    if (!stock.payload.empty()) {
        Reject(client, DisconnectReason::Malformed, "save ack payload must be empty");
        return;
    }
    if (transfer_.served) {
        HandleServedSaveAck(client, stock);
        return;
    }
    const SessionRecord* hostRecord = registry_.FindActor(1);
    if (!hostRecord || stock.targetCount != 1 ||
        stock.targetActors[0] != static_cast<int32_t>(hostRecord->actorId)) {
        Reject(client, DisconnectReason::Malformed, "save ack must target the host");
        return;
    }
    if (transfer_.chunksRelayed == 0) {
        Reject(client, DisconnectReason::Malformed, "save ack before any chunk");
        return;
    }
    const auto hostIt = clients_.find(transfer_.hostTransport);
    if (hostIt == clients_.end() || hostRecord->state != SessionState::Ready) {
        Reject(client, DisconnectReason::Malformed, "save ack target unavailable");
        return;
    }
    Send(hostIt->second, Channel::Bulk, EncodeStockEvent(stock), true);
    Logf("event=snapshot-ack transfer=%llu actor=%u",
         static_cast<unsigned long long>(transferId), stock.sourceActor);
}

// Stock save lifecycle control (RPC4 ProcessingStarted / RPC8
// SendingSaveGame): host-originated, exact empty payload, explicit bound-
// joiner target, phase-gated (RPC4 during Serializing; RPC8 anywhere from
// Serializing to LoadingOnClient, because stock sends it either right after
// RPC4 or after the first chunk).
// Forwarded to the joiner on reliable Bulk, never held as ordinary gameplay.
void Server::HandleSaveControlRpc(ClientState& client, const SessionRecord& record,
                                  const StockEvent& stock) {
    const uint16_t id = IdFor(client);
    const uint64_t transferId = hasTransfer_ ? transfer_.transferId : 0;
    if (!hasTransfer_ || transfer_.hostTransport != id || record.role != StockRole::Host) {
        Reject(client, DisconnectReason::Malformed, "save control outside active transfer");
        return;
    }
    if (!stock.payload.empty()) {
        Reject(client, DisconnectReason::Malformed, "save control payload must be empty");
        return;
    }
    if (stock.targetCount != 1 ||
        stock.targetActors[0] != static_cast<int32_t>(transfer_.joinerActor)) {
        Reject(client, DisconnectReason::Malformed, "save control must target the active joiner");
        return;
    }
    const auto* progress = coordinator_.Progress();
    if (stock.rpcId == kProcessingStartedRpcId) {
        if (progress->state != SnapshotState::Serializing) {
            Reject(client, DisconnectReason::Malformed, "save control rpc4 outside serialization");
            return;
        }
    } else if (progress->state != SnapshotState::Serializing &&
               progress->state != SnapshotState::TransferringChunks &&
               progress->state != SnapshotState::LoadingOnClient) {
        Reject(client, DisconnectReason::Malformed, "save control rpc8 outside transfer");
        return;
    }
    if (transfer_.checkpoint) {
        Logf("event=checkpoint-save-control transfer=%llu rpc=%u",
             static_cast<unsigned long long>(transferId), stock.rpcId);
        return;
    }
    const auto joinerIt = clients_.find(transfer_.joinerTransport);
    if (joinerIt == clients_.end()) {
        AbortTransfer(DisconnectReason::Aborted);
        return;
    }
    Send(joinerIt->second, Channel::Bulk, EncodeStockEvent(stock), true);
    Logf("event=snapshot-save-control transfer=%llu rpc=%u actor=%u",
         static_cast<unsigned long long>(transferId), stock.rpcId, stock.sourceActor);
}

void Server::HandleHostSaveRpc(ClientState& client, const StockEvent& stock) {
    const uint16_t id = IdFor(client);
    if (!hasTransfer_ || transfer_.hostTransport != id) {
        Reject(client, DisconnectReason::Malformed, "save rpc outside active transfer");
        return;
    }
    if (transfer_.checkpoint) {
        HandleCheckpointSaveRpc(client, stock);
        return;
    }
    const uint64_t now = CurrentTimeMs();
    const uint64_t transferId = transfer_.transferId;
    const auto joinerIt = clients_.find(transfer_.joinerTransport);
    if (joinerIt == clients_.end()) {
        AbortTransfer(DisconnectReason::Aborted);
        return;
    }
    const auto* progress = coordinator_.Progress();
    if (stock.rpcId == kSaveChunkCountRpcId) {
        if (progress->state != SnapshotState::Serializing) {
            Reject(client, DisconnectReason::Malformed, "save count outside serialization");
            return;
        }
        uint32_t chunks = 0;
        uint32_t uncompressedSize = 0;
        if (!DecodeStockChunkCount(stock.payload, chunks, uncompressedSize)) {
            Reject(client, DisconnectReason::Malformed, "invalid save count framing");
            AbortTransfer(DisconnectReason::Malformed);
            return;
        }
        if (!coordinator_.Serializing(transferId, chunks, uncompressedSize, now)) {
            Reject(client, DisconnectReason::Malformed, "invalid save count");
            AbortTransfer(DisconnectReason::Malformed);
            return;
        }
        transfer_.hostSaveCut = true;
        // Relay the exact stock count payload to the joiner on Bulk.
        StockEvent relay{};
        relay.rpcId = kSaveChunkCountRpcId;
        relay.sourceActor = stock.sourceActor;
        relay.payload = stock.payload;
        const auto encoded = EncodeStockEvent(relay);
        Send(joinerIt->second, Channel::Bulk, encoded, true);
        Logf("event=snapshot-save-count transfer=%llu chunks=%u second=%u",
             static_cast<unsigned long long>(transferId), chunks, uncompressedSize);
        ReleaseDeferredNonHost();
        // The save is complete, so the room plays on while it travels and
        // loads. What happens meanwhile is held for the joiner.
        ResumeRoom();
        return;
    }
    if (progress->state != SnapshotState::TransferringChunks) {
        Reject(client, DisconnectReason::Malformed, "save chunk outside transfer");
        return;
    }
    if (!coordinator_.PushChunk(transferId, stock.payload, now)) {
        Reject(client, DisconnectReason::Malformed, "invalid save chunk framing or overflow");
        AbortTransfer(DisconnectReason::Malformed);
        return;
    }
    // The coordinator validated and buffered the exact stock bytes; add the
    // explicit transport index the stock wire lacks and relay on Bulk.
    SnapshotData data{};
    data.transferId = transferId;
    data.chunkIndex = transfer_.chunksRelayed;
    data.chunkCount = progress->expectedChunks;
    data.payload = stock.payload;
    transfer_.chunksRelayed += 1;
    const auto encoded = EncodeSnapshotData(data);
    if (encoded.empty()) {
        Reject(client, DisconnectReason::Malformed, "save chunk envelope overflow");
        AbortTransfer(DisconnectReason::Malformed);
        return;
    }
    // Test-only diagnostic: chunk i is scheduled at now + delay*i; default 0
    // sends immediately. Timestamped queue, never a blocking sleep.
    const uint64_t dueMs =
        now + static_cast<uint64_t>(command_.snapshotChunkDelayMs) * data.chunkIndex;
    scheduledSends_.push_back(ScheduledSend{dueMs, transfer_.joinerTransport, Channel::Bulk,
                                            encoded, transferId});
    Logf("event=snapshot-chunk transfer=%llu index=%u bytes=%llu",
         static_cast<unsigned long long>(transferId), data.chunkIndex,
         static_cast<unsigned long long>(stock.payload.size()));
}

void Server::OnSnapshotControl(ClientState& client, const ENetPacket* packet) {
    const uint16_t id = IdFor(client);
    SnapshotControl control;
    if (!DecodeSnapshotControl(packet->data, packet->dataLength, control)) {
        Reject(client, DisconnectReason::Malformed, "invalid snapshot control");
        return;
    }
    const uint64_t now = CurrentTimeMs();
    if (!hasTransfer_) {
        // Stale/replayed control after completion or abort: log and drop.
        Logf("event=snapshot-reject transport=%u phase=%u reason=no-active-transfer", id,
             static_cast<unsigned>(control.phase));
        return;
    }
    const uint64_t transferId = transfer_.transferId;
    switch (control.phase) {
    case SnapshotPhase::Paused: {
        if (id != transfer_.hostTransport) {
            Logf("event=snapshot-reject transport=%u phase=2 reason=not-host", id);
            return;
        }
        if (!coordinator_.Paused(transferId, control.previousSpeed, control.sequence, now)) {
            Logf("event=snapshot-reject transport=%u phase=2 reason=stale-sequence seq=%llu",
                 id, static_cast<unsigned long long>(control.sequence));
            return;
        }
        Logf("event=snapshot-paused transfer=%llu seq=%llu prev-speed=%d gameplay=%llu",
             static_cast<unsigned long long>(transferId),
             static_cast<unsigned long long>(control.sequence), control.previousSpeed,
             static_cast<unsigned long long>(control.gameplaySequence));
        if (control.gameplaySequence < transfer_.hostGameplaySnapshot) {
            Logf("event=snapshot-barrier-mismatch transfer=%llu expected=%llu got=%llu",
                 static_cast<unsigned long long>(transferId),
                 static_cast<unsigned long long>(transfer_.hostGameplaySnapshot),
                 static_cast<unsigned long long>(control.gameplaySequence));
            AbortTransfer(DisconnectReason::SnapshotMismatch);
            return;
        }
        if (!coordinator_.Drain(transferId, control.sequence + 1, now)) {
            AbortTransfer(DisconnectReason::Aborted);
            return;
        }
        Logf("event=snapshot-drain transfer=%llu seq=%llu",
             static_cast<unsigned long long>(transferId),
             static_cast<unsigned long long>(control.sequence + 1));
        // All preceding reliable gameplay has arrived; permit the original
        // authorization through the stock host save path. The replay is
        // save-path traffic: it travels on the Bulk channel so it never
        // pollutes the gameplay sequence barrier.
        ReplayAuthorization();
        break;
    }
    case SnapshotPhase::Loaded: {
        if (id != transfer_.joinerTransport) {
            Logf("event=snapshot-reject transport=%u phase=4 reason=not-joiner", id);
            return;
        }
        if (coordinator_.Progress()->state != SnapshotState::LoadingOnClient) {
            Logf("event=snapshot-reject transport=%u phase=4 reason=not-loading", id);
            return;
        }
        if (!coordinator_.Loaded(transferId, control.compressedSize, control.digest, now)) {
            Logf("event=snapshot-load-mismatch transfer=%llu bytes=%llu",
                 static_cast<unsigned long long>(transferId),
                 static_cast<unsigned long long>(control.compressedSize));
            AbortTransfer(DisconnectReason::SnapshotMismatch);
            return;
        }
        Logf("event=snapshot-loaded transfer=%llu bytes=%llu sha256=%s",
             static_cast<unsigned long long>(transferId),
             static_cast<unsigned long long>(control.compressedSize),
             HexDigest(control.digest).c_str());
        if (transfer_.served) {
            // Loaded travels on Control and the last ack on Gameplay, so
            // either can arrive first; the join finishes once both did.
            transfer_.servedLoaded = true;
            if (transfer_.chunksAcked == transfer_.chunksRelayed) {
                FinishServedTransfer();
            }
            break;
        }
        SendResume(transfer_.joinerTransport);
        transfer_.joinerLoaded = true;
        FinishJoinTransfer();
        break;
    }
    case SnapshotPhase::Resumed: {
        if (id != transfer_.hostTransport) {
            Logf("event=snapshot-reject transport=%u phase=6 reason=not-host", id);
            return;
        }
        // The simulator resumes long before the joiner has loaded, so its
        // answer can outlive a transfer the joiner ended.
        if (control.transferId != transferId || !transfer_.hostSaveCut || transfer_.hostResumed) {
            Logf("event=snapshot-reject transport=%u phase=6 reason=stale-transfer", id);
            return;
        }
        Logf("event=snapshot-resumed transfer=%llu",
             static_cast<unsigned long long>(transferId));
        transfer_.hostResumed = true;
        FinishJoinTransfer();
        break;
    }
    case SnapshotPhase::Abort: {
        // Client-originated abort: only the bound host or joiner of the
        // active transfer may fail the transfer (e.g. the driver failing
        // closed on a speed-read or drain failure). The validated server
        // cleanup path restores every paused client and clears the transfer.
        if (id != transfer_.hostTransport && id != transfer_.joinerTransport) {
            Logf("event=snapshot-reject transport=%u phase=7 reason=unexpected-transport",
                 id);
            return;
        }
        const DisconnectReason reason =
            control.reason != DisconnectReason::None ? control.reason
                                                     : DisconnectReason::Aborted;
        Logf("event=snapshot-abort-request transport=%u transfer=%llu reason=%u", id,
             static_cast<unsigned long long>(transferId), static_cast<unsigned>(reason));
        AbortTransfer(reason);
        break;
    }
    default:
        Logf("event=snapshot-reject transport=%u phase=%u reason=unexpected-phase", id,
             static_cast<unsigned>(control.phase));
        break;
    }
}

void Server::SendResume(uint16_t transportId) {
    const auto it = clients_.find(transportId);
    if (!hasTransfer_ || it == clients_.end()) {
        return;
    }
    const SessionRecord* record = SessionFor(it->second);
    SnapshotControl resume{};
    resume.transferId = transfer_.transferId;
    resume.actorId = record ? record->actorId : 0;
    resume.phase = SnapshotPhase::Resume;
    resume.sequence = coordinator_.Progress()->sequence;
    // The room's speed rather than what the simulator read as it stopped: a
    // change on its way to it then would leave the joiner at the old one.
    resume.previousSpeed = roomSpeed_.speed;
    Send(it->second, Channel::Control, EncodeSnapshotControl(resume), true);
    Logf("event=snapshot-resume-sent transfer=%llu actor=%u prev-speed=%d",
         static_cast<unsigned long long>(resume.transferId), resume.actorId, resume.previousSpeed);
}

// Everyone who was playing when the join began: the simulator and the other
// loaded games, not the joiner.
void Server::ResumeRoom() {
    SendResume(transfer_.hostTransport);
    for (auto& [otherId, other] : clients_) {
        if (otherId == transfer_.hostTransport || otherId == transfer_.joinerTransport) {
            continue;
        }
        const SessionRecord* otherRecord = SessionFor(other);
        if (otherRecord && otherRecord->state == SessionState::Ready) {
            SendResume(otherId);
        }
    }
}

// A join is over once the simulator plays again and the joiner has loaded,
// whichever comes last.
void Server::FinishJoinTransfer() {
    if (transfer_.hostResumed && transfer_.joinerLoaded &&
        coordinator_.Resumed(transfer_.transferId, CurrentTimeMs())) {
        CompleteTransfer();
    }
}

void Server::CompleteTransfer() {
    if (!hasTransfer_) {
        return;
    }
    const uint16_t joinerTransport = transfer_.joinerTransport;
    const uint64_t completedId = transfer_.transferId;
    // Resume acknowledgment received: accept the joiner's SessionReady
    // (arrived early or now), which releases its held gameplay in order. The
    // next queued transfer waits until that ready is applied or the joiner is
    // gone, so a late ready can never land in the middle of a new transfer.
    hasTransfer_ = false;
    transfer_ = ActiveTransfer{};
    if (ApplyPendingReadiesInternal() || clients_.count(joinerTransport) == 0) {
        StartNextQueued();
    } else {
        awaitingReadyTransfer_ = completedId;
    }
}

void Server::StartNextQueued() {
    while (!pendingJoiners_.empty()) {
        const PendingJoiner next = pendingJoiners_.front();
        pendingJoiners_.pop_front();
        const auto it = clients_.find(next.transportId);
        if (it == clients_.end()) {
            continue;
        }
        const SessionRecord* record = SessionFor(it->second);
        if (!record || record->sessionId != next.sessionId ||
            record->state == SessionState::Disconnected) {
            continue;
        }
        BeginTransfer(it->second, *record, next.authorization);
        return;
    }
}

void Server::AbortTransfer(DisconnectReason reason, uint16_t skipTransportId) {
    if (!hasTransfer_) {
        return;
    }
    const uint64_t transferId = transfer_.transferId;
    // A transfer that ends because its joiner or its host left needs no
    // retry: the joiner is gone, or the handover that follows covers it.
    const uint16_t retryTransport =
        transfer_.checkpoint || skipTransportId != 0 ? uint16_t{0} : transfer_.joinerTransport;
    if (transfer_.checkpoint) {
        // A failed checkpoint waits for the next trigger: retrying at once
        // would pause the simulator again before it has resumed.
        checkpointWanted_ = false;
    }
    const auto* progress = coordinator_.Progress();
    const int32_t previousSpeed = progress->previousSpeed;
    coordinator_.Abort(transferId, reason);
    SnapshotControl abortControl{};
    abortControl.transferId = transferId;
    abortControl.phase = SnapshotPhase::Abort;
    abortControl.reason = reason;
    abortControl.previousSpeed = previousSpeed;
    const auto sendAbort = [&](uint16_t transportId) {
        if (transportId == skipTransportId) {
            return;
        }
        const auto it = clients_.find(transportId);
        if (it == clients_.end()) {
            return;
        }
        const SessionRecord* record = SessionFor(it->second);
        abortControl.actorId = record ? record->actorId : 0;
        Send(it->second, Channel::Control, EncodeSnapshotControl(abortControl), true);
    };
    sendAbort(transfer_.hostTransport);
    sendAbort(transfer_.joinerTransport);
    for (auto& [otherId, other] : clients_) {
        if (transfer_.served || transfer_.checkpoint) {
            break;
        }
        if (otherId == transfer_.hostTransport || otherId == transfer_.joinerTransport) {
            continue;
        }
        const SessionRecord* otherRecord = SessionFor(other);
        if (otherRecord && otherRecord->state == SessionState::Ready) {
            sendAbort(otherId);
        }
    }
    // Clear pending sends and the joiner's held gameplay; the failed client
    // loses the transfer binding, so it can never become ready through this
    // transfer.
    scheduledSends_.erase(
        std::remove_if(scheduledSends_.begin(), scheduledSends_.end(),
                       [transferId](const ScheduledSend& send) {
                           return send.transferId == transferId;
                       }),
        scheduledSends_.end());
    heldGameplay_.erase(transfer_.joinerTransport);
    heldJoinerEvents_.erase(transfer_.joinerTransport);
    registry_.ClearTransfer(transfer_.joinerSession);
    pendingReadies_.erase(
        std::remove_if(pendingReadies_.begin(), pendingReadies_.end(),
                       [this](const SessionReady& ready) {
                           return ready.sessionId == transfer_.joinerSession;
                       }),
        pendingReadies_.end());
    Logf("event=snapshot-abort transfer=%llu reason=%u",
         static_cast<unsigned long long>(transferId), static_cast<unsigned>(reason));
    hasTransfer_ = false;
    transfer_ = ActiveTransfer{};
    awaitingReadyTransfer_ = 0;
    ReleaseDeferredNonHost();
    if (const auto failed = clients_.find(retryTransport); failed != clients_.end()) {
        RetryFailedJoin(failed->second, reason);
    }
    // Refusing the failed joiner can already have started the next one.
    if (!hasTransfer_) {
        StartNextQueued();
    }
}

void Server::RetryFailedJoin(ClientState& client, DisconnectReason reason) {
    const uint16_t transportId = IdFor(client);
    const SessionRecord* record = SessionFor(client);
    if (!record || record->state == SessionState::Disconnected || client.rejected) {
        return;
    }
    const SessionRecord ended = *record;
    const bool candidate = world_.Loaded() && !HasReadyHost() && ended.actorId == 1;
    ++client.loadFailures;
    Logf("event=join-failed session=%llu actor=%u reason=%u attempt=%u candidate=%d",
         static_cast<unsigned long long>(ended.sessionId), ended.actorId, static_cast<uint16_t>(reason),
         client.loadFailures, candidate ? 1 : 0);
    if (client.loadFailures >= kMaxLoadAttempts) {
        // Ending the session here frees actor 1 at once when it held it.
        Reject(client, DisconnectReason::Aborted, "world load failed");
        EndClientSession(client, reason);
        return;
    }
    if (candidate) {
        HandOverWorld(0);
        return;
    }
    SessionEnded notice;
    notice.sessionId = ended.sessionId;
    notice.actorId = ended.actorId;
    notice.reason = DisconnectReason::SimulatorChanged;
    Send(client, Channel::Control, EncodeSessionEnded(notice), true);
    Logf("event=session-ended session=%llu actor=%u reason=%u",
         static_cast<unsigned long long>(ended.sessionId), ended.actorId,
         static_cast<uint16_t>(DisconnectReason::SimulatorChanged));
    // No reservation: the game asks for a new session at once and must find
    // its slot free in a full room.
    registry_.Abandon(transportId);
    sync_.Forget(ended.actorId);
    client.sessionId = 0;
    client.awaitingFreshSnapshot = false;
    client.authorizationPayload.clear();
    client.handoverPending = true;
    client.handoverEventsDropped = 0;
    client.joinAdmitted = true;
    BroadcastSessionEnded(ended, reason, transportId);
    BroadcastPresence(PresenceChange::Left, ended.actorId, reason);
}

void Server::CheckSimulatorCandidate(uint64_t now) {
    const SessionRecord* first = world_.Loaded() && !HasReadyHost() ? registry_.FindActor(1) : nullptr;
    const bool idle = first && first->state != SessionState::Disconnected &&
                      !(hasTransfer_ && transfer_.joinerSession == first->sessionId);
    if (!idle) {
        candidateSession_ = 0;
        return;
    }
    if (candidateSession_ != first->sessionId) {
        candidateSession_ = first->sessionId;
        candidateIdleSinceMs_ = now;
        return;
    }
    if (now - candidateIdleSinceMs_ <= kSimulatorCandidateIdleMs) {
        return;
    }
    candidateSession_ = 0;
    Logf("event=simulator-candidate-timeout session=%llu actor=1",
         static_cast<unsigned long long>(first->sessionId));
    if (const auto it = clients_.find(first->transportId); it != clients_.end()) {
        RetryFailedJoin(it->second, DisconnectReason::Timeout);
    }
}

void Server::ProcessScheduledSends(uint64_t now) {
    if (scheduledSends_.empty()) {
        return;
    }
    std::vector<ScheduledSend> due;
    scheduledSends_.erase(
        std::remove_if(scheduledSends_.begin(), scheduledSends_.end(),
                       [&](const ScheduledSend& send) {
                           if (send.dueMs <= now) {
                               due.push_back(send);
                               return true;
                           }
                           return false;
                       }),
        scheduledSends_.end());
    for (const auto& send : due) {
        const auto it = clients_.find(send.transportId);
        if (it == clients_.end()) {
            continue;
        }
        Send(it->second, send.channel, send.payload, true);
    }
}

bool Server::HoldGameplayFor(uint16_t transportId, const std::vector<uint8_t>& encoded) {
    const SessionRecord* record = registry_.FindTransport(transportId);
    if (!record || record->state != SessionState::Loading) {
        return false;
    }
    // The joiner stays Loading after the host resumes until its SessionReady
    // applies; it keeps holding through that gap.
    const bool activeJoiner = hasTransfer_ && record->transferId == transfer_.transferId;
    const bool awaitingReady =
        awaitingReadyTransfer_ != 0 && record->transferId == awaitingReadyTransfer_;
    if (!activeJoiner && !awaitingReady) {
        return false;
    }
    if (activeJoiner && !transfer_.hostSaveCut) {
        // Sent before the host serialized, so already part of the snapshot.
        Logf("event=snapshot-gameplay-in-save transport=%u", transportId);
        return true;
    }
    auto& held = heldGameplay_[transportId];
    if (heldOverflowTransport_ == transportId || held.messages.size() >= kMaxHeldGameplayForJoiner ||
        held.bytes + encoded.size() > kMaxHeldGameplayBytesPerClient) {
        // A dropped event would desync the joiner's world; FailHeldOverflow
        // fails the joiner once the caller's delivery loop ends.
        if (heldOverflowTransport_ != transportId) {
            Logf("event=snapshot-gameplay-held-full transport=%u", transportId);
        }
        heldOverflowTransport_ = transportId;
        return true;
    }
    held.messages.push_back(encoded);
    held.bytes += encoded.size();
    Logf("event=snapshot-gameplay-held transport=%u held=%u", transportId,
         static_cast<unsigned>(held.messages.size()));
    return true;
}

void Server::FailHeldOverflow() {
    const uint16_t transportId = heldOverflowTransport_;
    if (transportId == 0) {
        return;
    }
    heldOverflowTransport_ = 0;
    if (hasTransfer_ && transfer_.joinerTransport == transportId) {
        AbortTransfer(DisconnectReason::TooLarge);
        return;
    }
    const auto it = clients_.find(transportId);
    if (it != clients_.end()) {
        Reject(it->second, DisconnectReason::TooLarge, "held gameplay overflow before ready");
    }
}

void Server::ReleaseHeldGameplay(uint16_t transportId) {
    const auto it = heldGameplay_.find(transportId);
    if (it == heldGameplay_.end()) {
        return;
    }
    const auto clientIt = clients_.find(transportId);
    if (clientIt != clients_.end()) {
        for (const auto& encoded : it->second.messages) {
            Send(clientIt->second, Channel::Gameplay, encoded, true);
        }
    }
    Logf("event=snapshot-gameplay-released transport=%u released=%u", transportId,
         static_cast<unsigned>(it->second.messages.size()));
    heldGameplay_.erase(it);
}

void Server::ApplyPendingReadies() {
    ApplyPendingReadiesInternal();
}

bool Server::ApplyPendingReadiesInternal() {
    const auto* progress = coordinator_.Progress();
    if (progress->state != SnapshotState::Ready) {
        return false;
    }
    bool applied = false;
    std::vector<uint16_t> readyTransports;
    for (auto it = pendingReadies_.begin(); it != pendingReadies_.end();) {
        if (it->transferId != progress->transferId) {
            ++it;
            continue;
        }
        const SessionRecord* pending = registry_.FindActor(it->actorId);
        if (pending && pending->sessionId == it->sessionId) {
            ReleaseHeldGameplay(pending->transportId);
        }
        if (registry_.MarkReady(it->sessionId, it->transferId)) {
            applied = true;
            Logf("event=session-ready session=%llu actor=%u",
                 static_cast<unsigned long long>(it->sessionId), it->actorId);
            Logf("event=snapshot-complete transfer=%llu actor=%u",
                 static_cast<unsigned long long>(it->transferId), it->actorId);
            if (const SessionRecord* record = registry_.FindActor(it->actorId)) {
                OnSessionBecameReady(record->transportId, it->actorId);
                readyTransports.push_back(record->transportId);
            }
        }
        it = pendingReadies_.erase(it);
    }
    // Replay the joiner's own events that followed its queued ready, in
    // arrival order, through the normal Ready path.
    for (const uint16_t transportId : readyTransports) {
        const auto heldIt = heldJoinerEvents_.find(transportId);
        if (heldIt == heldJoinerEvents_.end()) {
            continue;
        }
        HeldGameplay held = std::move(heldIt->second);
        heldJoinerEvents_.erase(heldIt);
        Logf("event=snapshot-joiner-events-released transport=%u released=%u", transportId,
             static_cast<unsigned>(held.messages.size()));
        for (auto& bytes : held.messages) {
            if (!ReplayStockEvent(transportId, bytes)) {
                break;
            }
        }
    }
    return applied;
}

bool Server::ReplayStockEvent(uint16_t transportId, std::vector<uint8_t>& bytes) {
    const auto clientIt = clients_.find(transportId);
    const SessionRecord* record = clientIt == clients_.end() ? nullptr : SessionFor(clientIt->second);
    if (!record || record->state != SessionState::Ready || clientIt->second.rejected) {
        return false;
    }
    ENetPacket replay{};
    replay.data = bytes.data();
    replay.dataLength = bytes.size();
    OnStockEvent(clientIt->second, &replay);
    return true;
}

void Server::ReleaseDeferredNonHost() {
    if (deferredNonHost_.empty()) {
        return;
    }
    std::vector<DeferredEvent> deferred = std::move(deferredNonHost_);
    deferredNonHost_.clear();
    deferredNonHostBytes_ = 0;
    Logf("event=snapshot-nonhost-released count=%u", static_cast<unsigned>(deferred.size()));
    for (auto& event : deferred) {
        ReplayStockEvent(event.transportId, event.bytes);
    }
}

void Server::OnSessionRequest(ClientState& client, const ENetPacket* packet) {
    const uint16_t id = IdFor(client);
    SessionRequest request;
    if (!DecodeSessionRequest(packet->data, packet->dataLength, request)) {
        Reject(client, DisconnectReason::Malformed, "invalid session request");
        return;
    }
    if (SessionFor(client) != nullptr || client.resourcesPending || client.sessionHeldForMods) {
        Reject(client, DisconnectReason::Malformed, "duplicate session request");
        return;
    }
    // A server with its own world is the only host: every game joins. This
    // comes before the secrets, so a game that asks to host reads why.
    if (request.role == StockRole::Host && world_.Loaded()) {
        Reject(client, DisconnectReason::HostConflict, "this server runs its own world; join it");
        return;
    }
    if (request.role == StockRole::Host && !ListensOnLoopback(command_.config)) {
        Reject(client, DisconnectReason::PermissionDenied,
               "no game hosts on this server; its owner must set world= in server.conf");
        return;
    }
    // The game proves it knows the password with this connection's challenge.
    if (!command_.config.joinPassword.empty() &&
        !SameDigest(JoinProof(command_.config.joinPassword, serverId_, client.joinChallenge), request.joinProof)) {
        Reject(client, DisconnectReason::AuthFailed, ReasonText(DisconnectReason::AuthFailed));
        return;
    }
    client.identifiers.clear();
    for (const std::string& identifier :
         {LicenseIdentifier(request.identityProof), SteamIdentifier(request.steamId), client.ipIdentifier}) {
        if (!identifier.empty()) {
            client.identifiers.push_back(identifier);
        }
    }
    std::string bannedIdentifier;
    if (const BanEntry* ban = bans_.Find(client.identifiers, &bannedIdentifier)) {
        Logf("event=ban-refused transport=%u identifier=%s", id, bannedIdentifier.c_str());
        Reject(client, DisconnectReason::Banned, "banned: " + ban->reason);
        return;
    }
    if (!AdmitsDlc(client, request)) {
        return;
    }
    if (request.resourceProtocol != kResourceProtocolVersion) {
        Reject(client, DisconnectReason::ResourceMismatch, "resource protocol mismatch");
        return;
    }
    if (!IsZeroDigest(request.expectedResourceSet) &&
        request.expectedResourceSet != resources_.SetHash()) {
        Reject(client, DisconnectReason::ResourceMismatch, "resource set mismatch");
        return;
    }
    if (!HasPlayerSlot(request)) {
        Reject(client, DisconnectReason::ServerFull, ReasonText(DisconnectReason::ServerFull));
        return;
    }
    if (RefuseOlderGame(client)) {
        return;
    }
    if (!client.modsActive) {
        client.sessionHeldForMods = true;
        client.heldRequest = request;
        client.sessionlessSinceMs = CurrentTimeMs();
        Logf("event=session-held transport=%u reason=mods", id);
        return;
    }
    ContinueSessionRequest(client, request);
}

void Server::ContinueSessionRequest(ClientState& client, const SessionRequest& request) {
    if (!AdmitJoin(client)) {
        return;
    }
    const uint16_t id = IdFor(client);
    client.sessionlessSinceMs = CurrentTimeMs();
    // The manifest and every client chunk travel on reliable ordered Bulk so
    // chunks can never overtake their manifest. Source text is never logged.
    client.resourcesPending = true;
    client.resourcesUndelivered = true;
    client.pendingRequest = request;
    Send(client, Channel::Bulk, resources_.EncodedManifest(), true);
    for (const std::vector<uint8_t>& chunk : resources_.EncodedChunks()) {
        Send(client, Channel::Bulk, chunk, true);
    }
    Logf("event=resource-manifest-sent transport=%u set=%s resources=%zu chunks=%zu", id,
         HexDigest(resources_.SetHash()).c_str(), resources_.ResourceCount(),
         resources_.EncodedChunks().size());
}

void Server::OnModFileRequest(ClientState& client, const ENetPacket* packet) {
    ModFileRequest request;
    if (!DecodeModFileRequest(packet->data, packet->dataLength, request)) {
        Reject(client, DisconnectReason::Malformed, "invalid mod file request");
        return;
    }
    if (request.setHash != modSetHash_) {
        Reject(client, DisconnectReason::ModMismatch, "mod file request for another mod set");
        return;
    }
    if (!AdmitJoin(client)) {
        return;
    }
    ModUpload& upload = modUploads_[IdFor(client)];
    for (const Sha256Digest& file : request.files) {
        if (modIndex_.find(file) == modIndex_.end()) {
            Reject(client, DisconnectReason::Malformed, "unknown mod file");
            return;
        }
        if (upload.queue.size() + upload.filesSent >= modIndex_.size()) {
            Reject(client, DisconnectReason::RateLimited, "too many mod file requests");
            return;
        }
        upload.queue.push_back(file);
    }
    upload.done = false;
    Logf("event=mod-files-requested transport=%u files=%zu queued=%zu", IdFor(client), request.files.size(),
         upload.queue.size());
}

void Server::OnModsInstalled(ClientState& client, const ENetPacket* packet) {
    const uint16_t id = IdFor(client);
    ModsInstalled installed;
    if (!DecodeModsInstalled(packet->data, packet->dataLength, installed)) {
        Reject(client, DisconnectReason::Malformed, "invalid mods installed");
        return;
    }
    if (installed.setHash != modSetHash_) {
        Logf("event=mods-mismatch transport=%u reason=set", id);
        Reject(client, DisconnectReason::ModMismatch, "your game runs a different mod set than the server");
        return;
    }
    if (installed.status != ModsStatus::Active) {
        const bool restart = installed.status == ModsStatus::RestartRequired;
        Logf("event=mods-mismatch transport=%u reason=%s detail=%s", id, restart ? "restart" : "failed",
             installed.detail.c_str());
        Reject(client, DisconnectReason::ModMismatch,
               restart ? "restart the game to load the server's mods" : "the server's mods could not be installed");
        return;
    }
    if (client.modsActive) {
        return;
    }
    client.modsActive = true;
    // The game is past its slowest part and joins once its menu is up: it gets
    // the whole deadline for that. Once per connection, so a stranger gains
    // one more deadline at most.
    client.sessionlessSinceMs = CurrentTimeMs();
    Logf("event=mods-active transport=%u set=%s mods=%zu", id, HexDigest(modSetHash_).c_str(), mods_.mods.size());
    if (client.sessionHeldForMods) {
        client.sessionHeldForMods = false;
        ContinueSessionRequest(client, client.heldRequest);
    }
}

void Server::PumpModUploads() {
    constexpr size_t kMaxQueuedCommands = 256;
    for (auto it = modUploads_.begin(); it != modUploads_.end();) {
        const auto clientIt = clients_.find(it->first);
        if (clientIt == clients_.end() || clientIt->second.rejected) {
            it = modUploads_.erase(it);
            continue;
        }
        ClientState& client = clientIt->second;
        ModUpload& upload = it->second;
        bool failed = false;
        while (enet_list_size(&client.peer->outgoingCommands) +
                   enet_list_size(&client.peer->outgoingSendReliableCommands) <
               kMaxQueuedCommands) {
            if (!upload.active) {
                if (upload.queue.empty()) {
                    break;
                }
                upload.current = upload.queue.front();
                upload.queue.pop_front();
                const ModFileSource& source = modIndex_.at(upload.current);
                upload.file = std::ifstream(source.path, std::ios::binary);
                upload.size = source.size;
                upload.offset = 0;
                upload.active = true;
                if (!upload.file) {
                    Logf("event=mod-upload-failed transport=%u path=%s", it->first,
                         source.path.generic_string().c_str());
                    failed = true;
                    break;
                }
            }
            ModFileChunk chunk;
            chunk.file = upload.current;
            chunk.offset = upload.offset;
            chunk.totalSize = upload.size;
            const uint64_t take = (std::min)(static_cast<uint64_t>(kMaxModChunkBytes), upload.size - upload.offset);
            chunk.data.resize(static_cast<size_t>(take));
            if (take != 0) {
                upload.file.read(reinterpret_cast<char*>(chunk.data.data()), static_cast<std::streamsize>(take));
                if (static_cast<uint64_t>(upload.file.gcount()) != take) {
                    Logf("event=mod-upload-failed transport=%u reason=short-read", it->first);
                    failed = true;
                    break;
                }
            }
            Send(client, Channel::Bulk, EncodeModFileChunk(chunk), true);
            upload.offset += take;
            upload.bytesSent += take;
            upload.undelivered = true;
            if (upload.offset == upload.size) {
                upload.active = false;
                upload.file.close();
                ++upload.filesSent;
            }
        }
        if (failed) {
            Reject(client, DisconnectReason::Aborted, "a mod file changed on the server");
            it = modUploads_.erase(it);
            continue;
        }
        if (upload.undelivered) {
            client.sessionlessSinceMs = CurrentTimeMs();
            upload.undelivered = !enet_list_empty(&client.peer->outgoingCommands) ||
                                 !enet_list_empty(&client.peer->outgoingSendReliableCommands) ||
                                 !enet_list_empty(&client.peer->sentReliableCommands);
        }
        if (!upload.active && upload.queue.empty() && upload.filesSent != 0 && !upload.done) {
            upload.done = true;
            Logf("event=mod-upload-done transport=%u files=%u bytes=%llu", it->first, upload.filesSent,
                 static_cast<unsigned long long>(upload.bytesSent));
        }
        ++it;
    }
}

void Server::OnResourceReady(ClientState& client, const ENetPacket* packet) {
    ResourceReady ready;
    if (!DecodeResourceReady(packet->data, packet->dataLength, ready) || !client.resourcesPending) {
        Reject(client, DisconnectReason::Malformed, "unexpected resource ready");
        return;
    }
    if (ready.setHash != resources_.SetHash()) {
        Reject(client, DisconnectReason::ResourceMismatch,
               "resource ready does not match the server resource set");
        return;
    }
    client.resourcesPending = false;
    Logf("event=resource-ready transport=%u", IdFor(client));
    AcceptSession(client, client.pendingRequest);
}

bool Server::HasPlayerSlot(const SessionRequest& request) const {
    // max_players is a server policy on top of the registry's 8-actor range.
    // Disconnected reservations still occupy their actor, so probe the
    // 2..max_players window directly. Token reconnects bypass the gate; the
    // registry itself validates the token and reclaims the reserved actor.
    if (request.role != StockRole::Client || request.reconnectToken != 0) {
        return true;
    }
    // A server with its own world gives actor 1 to a player too.
    const uint16_t first = world_.Loaded() ? 1 : 2;
    for (uint16_t actor = first; actor <= static_cast<uint16_t>(command_.config.maxPlayers); ++actor) {
        if (registry_.FindActor(actor) == nullptr) {
            return true;
        }
    }
    return false;
}

void Server::AcceptSession(ClientState& client, const SessionRequest& request) {
    const uint16_t id = IdFor(client);
    // The room may have been paused while it fetched mods and resources.
    if (RefuseOlderGame(client)) {
        return;
    }
    if (!HasPlayerSlot(request)) {
        Reject(client, DisconnectReason::ServerFull, ReasonText(DisconnectReason::ServerFull));
        return;
    }
    SessionRecord record;
    DisconnectReason reason = DisconnectReason::None;
    if (!registry_.Assign(id, request, CurrentTimeMs(), record, reason)) {
        Reject(client, reason, ReasonText(reason));
        return;
    }
    client.sessionId = record.sessionId;
    client.joinAdmitted = false;
    const bool reclaimed = request.reconnectToken != 0;
    client.awaitingFreshSnapshot = reclaimed && record.role == StockRole::Client;
    Logf("event=%s session=%llu actor=%u role=%s transport=%u",
         reclaimed ? "session-reclaimed" : "session-assigned", record.sessionId,
         record.actorId, RoleText(record.role), id);
    SessionAccepted accepted;
    accepted.sessionId = record.sessionId;
    accepted.requestNonce = request.requestNonce;
    accepted.actorId = record.actorId;
    accepted.role = record.role;
    accepted.reconnectToken = record.reconnectToken;
    accepted.resourceSet = resources_.SetHash();
    Send(client, Channel::Control, EncodeSessionAccepted(accepted), true);
    std::vector<std::string> taken;
    for (const auto& [otherId, other] : clients_) {
        const SessionRecord* otherRecord = SessionFor(other);
        if (otherId != id && otherRecord && otherRecord->state != SessionState::Disconnected) {
            taken.push_back(other.displayName);
        }
    }
    client.displayName = DisplayPlayerName(client.requestedName, record.actorId, taken);
    Logf("event=player-name actor=%u name=%s", record.actorId, client.displayName.c_str());
    BroadcastPresence(PresenceChange::Joined, record.actorId, DisconnectReason::None);
}

void Server::OnSessionReady(ClientState& client, const ENetPacket* packet, uint8_t channel) {
    SessionReady ready;
    if (!DecodeSessionReady(packet->data, packet->dataLength, ready)) {
        Reject(client, DisconnectReason::Malformed, "invalid session ready");
        return;
    }
    const SessionRecord* record = SessionFor(client);
    if (!record || record->sessionId != ready.sessionId || record->actorId != ready.actorId) {
        Reject(client, DisconnectReason::Malformed,
               "session ready does not match this transport");
        return;
    }
    // ENet orders only within a channel. A joiner's ready must share the
    // Gameplay channel with its events: on Control, events sent after it can
    // overtake it under loss or jitter and be dropped as pre-ready traffic.
    const bool onGameplay = channel == static_cast<uint8_t>(Channel::Gameplay);
    if (onGameplay != (record->role != StockRole::Host)) {
        Reject(client, DisconnectReason::Malformed, "session ready on wrong channel");
        return;
    }
    if (record->role == StockRole::Host) {
        if (!registry_.MarkReady(ready.sessionId, ready.transferId)) {
            Reject(client, DisconnectReason::Malformed, "session ready rejected");
            return;
        }
        Logf("event=session-ready session=%llu actor=%u", ready.sessionId, ready.actorId);
        OnSessionBecameReady(IdFor(client), ready.actorId);
        return;
    }
    // Players may only become ready through a completed snapshot: the ready
    // must carry the nonzero transfer id this session is bound to, and the
    // transfer must be complete (or still completing, in which case the ready
    // is stashed and applied in order after the resume acknowledgment).
    if (ready.transferId == 0 || record->state != SessionState::Loading ||
        record->transferId != ready.transferId) {
        Reject(client, DisconnectReason::Malformed, "session ready rejected");
        return;
    }
    bool alreadyPending = false;
    for (const SessionReady& pending : pendingReadies_) {
        if (pending.sessionId == ready.sessionId) {
            alreadyPending = true;
            break;
        }
    }
    if (!alreadyPending) {
        pendingReadies_.push_back(ready);
        Logf("event=snapshot-ready-queued transfer=%llu session=%llu",
             static_cast<unsigned long long>(ready.transferId),
             static_cast<unsigned long long>(ready.sessionId));
    }
    // Completes immediately when the transfer already finished; if the next
    // queued transfer was deferred for this ready, it may start now.
    const auto* progress = coordinator_.Progress();
    if (progress->state == SnapshotState::Ready && progress->transferId == ready.transferId &&
        ApplyPendingReadiesInternal() && awaitingReadyTransfer_ == ready.transferId) {
        awaitingReadyTransfer_ = 0;
        StartNextQueued();
    }
}

void Server::OnSessionEndedMessage(ClientState& client, const ENetPacket* packet) {
    SessionEnded ended;
    if (!DecodeSessionEnded(packet->data, packet->dataLength, ended)) {
        Reject(client, DisconnectReason::Malformed, "invalid session ended");
        return;
    }
    const SessionRecord* record = SessionFor(client);
    if (!record || record->sessionId != ended.sessionId || record->actorId != ended.actorId) {
        Reject(client, DisconnectReason::Malformed,
               "session ended does not match this transport");
        return;
    }
    EndClientSession(client, ended.reason);
}

void Server::OnDisconnectMessage(ClientState& client, const ENetPacket* packet) {
    const uint16_t id = IdFor(client);
    Disconnect disconnect;
    if (!DecodeDisconnect(packet->data, packet->dataLength, disconnect)) {
        Reject(client, DisconnectReason::Malformed, "invalid disconnect");
        return;
    }
    Logf("event=client-disconnect-request transport=%u reason=%u message=%s", id,
         static_cast<uint16_t>(disconnect.reason), disconnect.message.c_str());
    EndClientSession(client, disconnect.reason);
    enet_peer_disconnect(client.peer, 0);
}

int Server::InterceptDatagram(ENetHost* host, ENetEvent* /*event*/) {
    if (!g_interceptServer || !IsServerQueryDatagram(host->receivedData, host->receivedDataLength)) {
        return 0;
    }
    g_interceptServer->AnswerServerQuery(host->receivedAddress, host->receivedData, host->receivedDataLength);
    return 1;
}

void Server::AnswerServerQuery(const ENetAddress& from, const uint8_t* data, size_t size) {
    ServerInfo info;
    uint32_t firstFormatChallenge = 0;
    const bool firstFormat = DecodeServerQuery(data, size, firstFormatChallenge);
    if (firstFormat) {
        info.challenge = firstFormatChallenge;
    } else if (!DecodeServerStatusQuery(data, size, info.challenge, info.token)) {
        return;
    }
    // Only the master, answering a heartbeat of this run, knows the token.
    // Somebody else's heartbeat in this server's name brings another one.
    if (info.token != 0 && (!command_.config.publicListing || info.token != listingToken_)) {
        return;
    }
    // The master's check is not held up by a flood of everyone else's queries.
    if (info.token == 0 && !queryReplies_.Take(1, kQueryRepliesPerSecond, kQueryReplyBurst, CurrentTimeMs())) {
        return;
    }
    info.protocolVersion = kProtocolVersion;
    info.buildId = kBuildId;
    info.maxPlayers = static_cast<uint8_t>(command_.config.maxPlayers);
    info.players = static_cast<uint8_t>((std::min)(registry_.ActivePlayerCount(), static_cast<size_t>(info.maxPlayers)));
    info.flags = static_cast<uint8_t>((command_.config.joinPassword.empty() ? 0 : kServerInfoPassword) |
                                      kServerInfoServerSpeed);
    info.name = command_.config.serverName;
    info.release = kVersion;
    info.dlcKnown = true;
    info.requiredDlc = command_.config.requiredDlc;
    const auto reply = firstFormat ? EncodeServerInfo(info) : EncodeServerStatus(info);
    ENetBuffer buffer;
    buffer.data = const_cast<uint8_t*>(reply.data());
    buffer.dataLength = reply.size();
    if (!reply.empty() && enet_socket_send(host_->socket, &from, &buffer, 1) > 0) {
        ++queryRepliesSent_;
        if (info.token != 0 && !masterChecked_) {
            masterChecked_ = true;
            Logf("event=master-check detail=the server list reached this server");
        }
    }
}

namespace {
// The address this PC has on the network its packets to remote leave
// through, which is the one a router's port forward has to name. A PC on
// cable and on Wi-Fi has two, and it changes when the PC moves from one to
// the other. Empty when the system does not say.
std::string LocalAddressTowards(const ENetAddress& remote) {
    const ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if (socket == ENET_SOCKET_NULL) {
        return {};
    }
    std::string text;
    ENetAddress local{};
    char ip[64] = {};
    // Connecting a datagram socket sends nothing: it only picks the route.
    if (enet_socket_connect(socket, &remote) == 0 && enet_socket_get_address(socket, &local) == 0 &&
        enet_address_get_host_ip(&local, ip, sizeof(ip)) == 0 && std::string(ip) != "0.0.0.0") {
        text = ip;
    }
    enet_socket_destroy(socket);
    return text;
}
} // namespace

void Server::SendMasterHeartbeat(uint64_t now, bool bye) {
    if (!bye && (!masterResolved_ || now - masterResolvedAtMs_ >= kMasterResolveMs)) {
        const std::string& master = command_.config.masterServer;
        const size_t colon = master.rfind(':');
        ENetAddress address{};
        if (enet_address_set_host(&address, master.substr(0, colon).c_str()) == 0) {
            address.port = static_cast<enet_uint16>(std::stoi(master.substr(colon + 1)));
            masterAddress_ = address;
            masterResolved_ = true;
            masterResolvedAtMs_ = now;
        } else if (!masterResolved_) {
            Logf("event=master-resolve-failed master=%s", master.c_str());
            return;
        }
    }
    if (!masterResolved_) {
        return;
    }
    const auto datagram = bye ? EncodeServerBye(listingToken_)
                              : EncodeServerHeartbeat(kProtocolVersion, kBuildId, listingToken_);
    ENetBuffer buffer;
    buffer.data = const_cast<uint8_t*>(datagram.data());
    buffer.dataLength = datagram.size();
    const int sent = enet_socket_send(host_->socket, &masterAddress_, &buffer, 1);
    Logf("event=%s sent=%d", bye ? "master-bye" : "master-heartbeat", sent > 0 ? 1 : 0);
    // The list answers each heartbeat with a question to this server's port,
    // from outside. After a minute without one the owner is told once: the
    // heartbeats leave, and what comes back is stopped by the router or the
    // firewall, so the server is not on the list.
    if (!bye && sent > 0 && !masterChecked_ && ++heartbeatsUnchecked_ == kMasterUnreachableHeartbeats) {
        const std::string local = LocalAddressTowards(masterAddress_);
        Logf("event=master-unreachable detail=the server list did not reach this server in a minute, so it is not "
             "listed: forward UDP port %u on your router to this PC%s and allow prisonmp_server in the firewall",
             command_.config.listenPort,
             local.empty() ? "" : (" (its address on your network is " + local + " right now)").c_str());
    }
}

void Server::RunSyncRound() {
    std::vector<SyncFinding> findings;
    // A transfer pauses every world and holds the joiner's gameplay, so no
    // round opens until it completes.
    if (hasTransfer_) {
        sync_.CloseRound(findings);
        LogSyncFindings(findings);
        return;
    }
    const uint32_t probeId = sync_.BeginRound(findings);
    LogSyncFindings(findings);
    uint32_t probed = 0;
    for (auto& entry : clients_) {
        ClientState& client = entry.second;
        const SessionRecord* record = SessionFor(client);
        if (client.rejected || !record || record->state != SessionState::Ready) {
            continue;
        }
        SyncProbe probe;
        probe.probeId = probeId;
        probe.gameplayCount = client.gameplaySent.count;
        probe.gameplayDigest = client.gameplaySent.digest;
        sync_.Expect(record->actorId, client.gameplaySent);
        Send(client, Channel::Gameplay, EncodeSyncProbe(probe), true);
        ++probed;
    }
    Logf("event=sync-round probe=%u clients=%u", probeId, probed);
}

void Server::OnSyncReport(ClientState& client, const ENetPacket* packet) {
    SyncReport report;
    if (!DecodeSyncReport(packet->data, packet->dataLength, report) ||
        (report.probeId == 0 && report.stockError.empty())) {
        Reject(client, DisconnectReason::Malformed, "invalid sync report");
        return;
    }
    const SessionRecord* record = SessionFor(client);
    if (!record) {
        Logf("event=sync-report-ignored transport=%u reason=no-session", IdFor(client));
        return;
    }
    if (report.probeId == 0) {
        if (!client.stockErrorLogged) {
            client.stockErrorLogged = true;
            Logf("event=sync-stock-error actor=%u cause=%s", record->actorId, report.stockError.c_str());
        }
        return;
    }
    std::vector<SyncFinding> findings;
    if (!sync_.OnReport(record->actorId, report, findings)) {
        Logf("event=sync-report-late actor=%u probe=%u", record->actorId, report.probeId);
        return;
    }
    LogSyncFindings(findings);
}

void Server::LogSyncFindings(const std::vector<SyncFinding>& findings) {
    for (const auto& finding : findings) {
        switch (finding.kind) {
        case SyncFindingKind::StreamMismatch:
            Logf("event=sync-stream-mismatch probe=%u actor=%u expected-count=%llu reported-count=%llu",
                 finding.probeId, finding.actor, static_cast<unsigned long long>(finding.expectedCount),
                 static_cast<unsigned long long>(finding.reportedCount));
            break;
        case SyncFindingKind::Missing:
            Logf("event=sync-report-missing probe=%u actor=%u", finding.probeId, finding.actor);
            break;
        case SyncFindingKind::ValueDiverged:
        case SyncFindingKind::ValueRecovered:
            Logf("event=%s probe=%u actor=%u value=%s host=%lld client=%lld rounds=%u",
                 finding.kind == SyncFindingKind::ValueDiverged ? "desync-suspect" : "desync-cleared",
                 finding.probeId, finding.actor, SyncValueKeyName(finding.key),
                 static_cast<long long>(finding.reference), static_cast<long long>(finding.value),
                 finding.rounds);
            break;
        }
    }
}

void Server::EndClientSession(ClientState& client, DisconnectReason reason) {
    const uint16_t transportId = IdFor(client);
    const SessionRecord* record = SessionFor(client);
    if (record && record->state != SessionState::Disconnected) {
        const uint64_t sessionId = record->sessionId;
        const uint16_t actorId = record->actorId;
        const bool wasReady = record->state == SessionState::Ready;
        sync_.Forget(actorId);
        // Snapshot teardown before the record disconnects: a lost joiner
        // aborts its transfer (host speed restored, reassembly cleared); a
        // lost host aborts every dependent transfer and drops the queue.
        if (hasTransfer_ &&
            (transportId == transfer_.joinerTransport || transportId == transfer_.hostTransport)) {
            const bool hostLoss = transportId == transfer_.hostTransport;
            if (hostLoss) {
                Logf("event=snapshot-queue-dropped count=%u",
                     static_cast<unsigned>(pendingJoiners_.size()));
                pendingJoiners_.clear();
            }
            AbortTransfer(DisconnectReason::Aborted, transportId);
        }
        pendingJoiners_.erase(
            std::remove_if(pendingJoiners_.begin(), pendingJoiners_.end(),
                           [transportId](const PendingJoiner& pending) {
                               return pending.transportId == transportId;
                           }),
            pendingJoiners_.end());
        pendingReadies_.erase(
            std::remove_if(pendingReadies_.begin(), pendingReadies_.end(),
                           [sessionId](const SessionReady& ready) {
                               return ready.sessionId == sessionId;
                           }),
            pendingReadies_.end());
        heldGameplay_.erase(transportId);
        heldJoinerEvents_.erase(transportId);
        for (auto it = deferredNonHost_.begin(); it != deferredNonHost_.end();) {
            if (it->transportId == transportId) {
                deferredNonHostBytes_ -= it->bytes.size();
                it = deferredNonHost_.erase(it);
            } else {
                ++it;
            }
        }
        const bool hostLoss = record->role == StockRole::Host;
        // Only actor 1 can simulate. When it leaves a server world before it
        // was elected, keeping it reserved for the reclaim grace would leave
        // everyone else waiting on a simulator that may never come back, so
        // the world is handed over as if the simulator had left: actor 1 is
        // free at once and the first player back takes it.
        const bool firstPlayerLoss = !hostLoss && actorId == 1 && world_.Loaded();
        if (hostLoss) {
            pendingJoiners_.clear();
        }
        // A deferred queued transfer resumes when the awaited completing
        // joiner is gone (its ready will never arrive).
        if (!firstPlayerLoss && !hasTransfer_ && awaitingReadyTransfer_ != 0) {
            awaitingReadyTransfer_ = 0;
            StartNextQueued();
        }
        registry_.Disconnect(transportId, CurrentTimeMs());
        Logf("event=session-ended session=%llu actor=%u reason=%u", sessionId, actorId,
             static_cast<uint16_t>(reason));
        BroadcastSessionEnded(*record, reason, transportId);
        BroadcastPresence(PresenceChange::Left, actorId, reason);
        if (wasReady) {
            resources_.OnPlayerLeft(actorId);
            RefreshMenu();
            if (roomSpeed_.speed == 0 && MayChangeSpeed(client)) {
                TellWhoCanResume();
            }
        }
        if (hostLoss && world_.Loaded()) {
            resources_.OnGameEvent("simulator_left", {ScriptInteger(actorId)});
        }
        if (hostLoss) {
            EndWorldForHostLoss(transportId);
        } else if (firstPlayerLoss) {
            Logf("event=first-player-lost session=%llu reason=not-simulator", sessionId);
            HandOverWorld(transportId);
        } else if (!hasTransfer_ && awaitingReadyTransfer_ == 0 && !pendingJoiners_.empty()) {
            StartNextQueued();
        }
    }
}

// The host owns the world, so its loss ends every player's session: each gets
// its own SessionEnded and a Disconnect with HostUnavailable, queued ahead of
// a graceful transport close, and the registry drops every record so tokens
// cannot reclaim into a world without a host and a new host can start at once.
void Server::EndWorldForHostLoss(uint16_t hostTransportId) {
    if (world_.Loaded()) {
        HandOverWorld(hostTransportId);
        return;
    }
    size_t players = 0;
    for (auto& [id, other] : clients_) {
        const SessionRecord* record = SessionFor(other);
        if (id == hostTransportId || !record || record->state == SessionState::Disconnected) {
            continue;
        }
        SessionEnded ended;
        ended.sessionId = record->sessionId;
        ended.actorId = record->actorId;
        ended.reason = DisconnectReason::HostUnavailable;
        Send(other, Channel::Control, EncodeSessionEnded(ended), true);
        Disconnect disconnect;
        disconnect.clientId = id;
        disconnect.reason = DisconnectReason::HostUnavailable;
        disconnect.message = "host left";
        Send(other, Channel::Control, EncodeDisconnect(disconnect), true);
        enet_peer_disconnect_later(other.peer, 0);
        Logf("event=session-ended session=%llu actor=%u reason=%u", record->sessionId,
             record->actorId, static_cast<uint16_t>(DisconnectReason::HostUnavailable));
        ++players;
    }
    pendingReadies_.clear();
    heldGameplay_.clear();
    heldJoinerEvents_.clear();
    deferredNonHost_.clear();
    deferredNonHostBytes_ = 0;
    awaitingReadyTransfer_ = 0;
    registry_.ClearWorld();
    Logf("event=world-cleared reason=host-loss players=%zu", players);
}

// The server owns the world, so losing the simulator loses at most what it
// played since the last checkpoint. Every other player's session ends with
// SimulatorChanged on a transport that stays open: each game asks for a new
// session in place, the first one back becomes actor 1 and loads the
// server's world, is elected the simulator, and the rest load its world.
// With no transport to skip (0) it starts the election over for everyone.
void Server::HandOverWorld(uint16_t hostTransportId) {
    size_t players = 0;
    std::vector<uint16_t> readyLeft;
    for (auto& [id, other] : clients_) {
        const SessionRecord* record = SessionFor(other);
        if (id == hostTransportId || !record || record->state == SessionState::Disconnected) {
            continue;
        }
        if (record->state == SessionState::Ready) {
            readyLeft.push_back(record->actorId);
        }
        SessionEnded ended;
        ended.sessionId = record->sessionId;
        ended.actorId = record->actorId;
        ended.reason = DisconnectReason::SimulatorChanged;
        Send(other, Channel::Control, EncodeSessionEnded(ended), true);
        Logf("event=session-ended session=%llu actor=%u reason=%u", record->sessionId,
             record->actorId, static_cast<uint16_t>(DisconnectReason::SimulatorChanged));
        other.sessionId = 0;
        other.awaitingFreshSnapshot = false;
        other.authorizationPayload.clear();
        other.handoverPending = true;
        other.handoverEventsDropped = 0;
        other.joinAdmitted = true;
        ++players;
    }
    pendingReadies_.clear();
    heldGameplay_.clear();
    heldJoinerEvents_.clear();
    deferredNonHost_.clear();
    deferredNonHostBytes_ = 0;
    awaitingReadyTransfer_ = 0;
    pendingJoiners_.clear();
    registry_.ClearWorld();
    Logf("event=handover-begin players=%zu world=%s sha256=%s", players, world_.source.c_str(),
         world_.snapshot.sha256.c_str());
    for (const uint16_t actor : readyLeft) {
        resources_.OnPlayerLeft(actor);
    }
    RefreshMenu();
}

// The simulator's world changed as a whole while it kept simulating. Every
// other player's session ends with SimulatorChanged on a transport that stays
// open, as in a handover, but the world and its simulator stay: each game
// asks for a new session in place and loads the simulator's world.
void Server::ReloadOtherPlayers(uint16_t hostTransportId, const char* why) {
    size_t players = 0;
    for (auto& [id, other] : clients_) {
        const SessionRecord* record = SessionFor(other);
        if (id == hostTransportId || !record || record->state == SessionState::Disconnected || other.rejected) {
            continue;
        }
        // A join in flight loads what the simulator saves for it.
        if (hasTransfer_ && !transfer_.checkpoint && transfer_.joinerTransport == id) {
            continue;
        }
        const SessionRecord ended = *record;
        SessionEnded notice;
        notice.sessionId = ended.sessionId;
        notice.actorId = ended.actorId;
        notice.reason = DisconnectReason::SimulatorChanged;
        Send(other, Channel::Control, EncodeSessionEnded(notice), true);
        Logf("event=session-ended session=%llu actor=%u reason=%u",
             static_cast<unsigned long long>(ended.sessionId), ended.actorId,
             static_cast<uint16_t>(DisconnectReason::SimulatorChanged));
        registry_.Abandon(id);
        sync_.Forget(ended.actorId);
        other.sessionId = 0;
        other.awaitingFreshSnapshot = false;
        other.authorizationPayload.clear();
        other.handoverPending = true;
        other.handoverEventsDropped = 0;
        other.joinAdmitted = true;
        heldGameplay_.erase(id);
        heldJoinerEvents_.erase(id);
        BroadcastSessionEnded(ended, DisconnectReason::SimulatorChanged, id);
        BroadcastPresence(PresenceChange::Left, ended.actorId, DisconnectReason::SimulatorChanged);
        if (ended.state == SessionState::Ready) {
            resources_.OnPlayerLeft(ended.actorId);
        }
        ++players;
    }
    Logf("event=world-reload players=%zu reason=%s", players, why);
}

void Server::OnTransportGone(uint16_t transportId, DisconnectReason reason) {
    const auto it = clients_.find(transportId);
    if (it == clients_.end()) {
        return;
    }
    // When the transport is already gone from ENet's view (disconnect event or
    // ENet's own timeout) this is a no-op; when we detected the loss through
    // heartbeat silence it force-resets the lingering peer so the server
    // stops pinging a dead port.
    enet_peer_disconnect_now(it->second.peer, 0);
    EndClientSession(it->second, reason);
    if (!it->second.quiet) {
        Logf("event=transport-disconnect transport=%u reason=%u", transportId,
             static_cast<uint16_t>(reason));
    }
    peerToId_.erase(it->second.peer);
    it->second.peer->data = nullptr;
    modUploads_.erase(transportId);
    clients_.erase(it);
}

void Server::CheckTimeouts(uint64_t now) {
    std::vector<uint16_t> expired;
    for (auto& [id, client] : clients_) {
        const uint64_t limit = client.ready ? 15000 : 5000;
        if (now - client.lastSeen > limit) {
            expired.push_back(id);
        }
    }
    for (const uint16_t id : expired) {
        if (!clients_.at(id).quiet) {
            Logf("event=transport-timeout transport=%u", id);
        }
        OnTransportGone(id, DisconnectReason::Timeout);
    }
    CheckSessionDeadlines(now);
    CheckHandshakes(now);
    LogRefusals(now);
    // Snapshot phase timeouts; an expired transfer aborts with its public
    // reason and full cleanup (both paths no-op without an active transfer).
    coordinator_.Tick(now);
    if (hasTransfer_ && coordinator_.Progress()->state == SnapshotState::Aborted) {
        AbortTransfer(coordinator_.Progress()->abortReason);
    }
    CheckSimulatorCandidate(now);
    // Grace expiry releases reserved actors. Tokens inside the returned
    // records are never logged.
    for (const SessionRecord& record : registry_.Expire(now)) {
        Logf("event=session-expired session=%llu actor=%u", record.sessionId,
             record.actorId);
    }
}

void Server::CheckSessionDeadlines(uint64_t now) {
    const uint32_t seconds = command_.config.sessionDeadlineSeconds;
    if (seconds == 0) {
        return;
    }
    for (auto& [id, client] : clients_) {
        if (SessionFor(client) != nullptr) {
            client.sessionlessSinceMs = now;
        } else if (client.resourcesPending && client.resourcesUndelivered) {
            client.sessionlessSinceMs = now;
            client.resourcesUndelivered = !enet_list_empty(&client.peer->outgoingCommands) ||
                                          !enet_list_empty(&client.peer->outgoingSendReliableCommands) ||
                                          !enet_list_empty(&client.peer->sentReliableCommands);
        } else if (!client.rejected && now > client.sessionlessSinceMs + seconds * 1000ull) {
            Logf("event=session-deadline transport=%u ip=%s", id,
                 client.ipIdentifier.empty() ? "none" : client.ipIdentifier.c_str());
            Reject(client, DisconnectReason::Timeout, "no session within " + std::to_string(seconds) + " seconds");
        }
    }
}

void Server::CheckHandshakes(uint64_t now) {
    for (size_t slot = 0; slot < handshakes_.size(); ++slot) {
        ENetPeer& peer = host_->peers[slot];
        Handshake& handshake = handshakes_[slot];
        if (peer.state != ENET_PEER_STATE_ACKNOWLEDGING_CONNECT) {
            handshake = Handshake{};
        } else if (handshake.sinceMs == 0 || handshake.connectId != peer.connectID) {
            handshake.connectId = peer.connectID;
            handshake.sinceMs = now;
        } else if (now >= handshake.sinceMs + kHandshakeTimeoutMs) {
            char address[64] = {};
            const bool named = enet_address_get_host_ip(&peer.address, address, sizeof(address)) == 0;
            ++expiredHandshakes_[named ? IpIdentifier(ipKey_, address) : std::string("none")];
            enet_peer_reset(&peer);
            handshake = Handshake{};
        }
    }
}

void Server::LogRefusals(uint64_t now) {
    for (const AddressRefusals& refusals : addressLimiter_.Report(now)) {
        Logf("event=address-limited ip=%s limit=%s max=%u refused=%u",
             refusals.identifier.empty() ? "none" : refusals.identifier.c_str(), AddressLimitName(refusals.limit),
             addressLimiter_.Maximum(refusals.limit), refusals.refused);
    }
    if (expiredHandshakes_.empty() || now < handshakesLoggedMs_ + kHandshakeReportMs) {
        return;
    }
    // Handshakes that never finish may carry a forged address, so this is one
    // line with the address seen most, not a line for each.
    uint32_t count = 0;
    auto most = expiredHandshakes_.begin();
    for (auto it = expiredHandshakes_.begin(); it != expiredHandshakes_.end(); ++it) {
        count += it->second;
        most = it->second > most->second ? it : most;
    }
    Logf("event=handshakes-expired count=%u addresses=%zu most=%s", count, expiredHandshakes_.size(),
         most->first.c_str());
    expiredHandshakes_.clear();
    handshakesLoggedMs_ = now;
}

void Server::BroadcastSessionEnded(const SessionRecord& record, DisconnectReason reason,
                                   uint16_t exceptTransportId) {
    SessionEnded ended;
    ended.sessionId = record.sessionId;
    ended.actorId = record.actorId;
    ended.reason = reason;
    const auto encoded = EncodeSessionEnded(ended);
    for (auto& [otherId, other] : clients_) {
        if (otherId == exceptTransportId) {
            continue;
        }
        const SessionRecord* otherRecord = SessionFor(other);
        if (otherRecord && otherRecord->state != SessionState::Disconnected) {
            Send(other, Channel::Control, encoded, true);
        }
    }
}

uint16_t Server::IdFor(const ClientState& client) const {
    return static_cast<uint16_t>(reinterpret_cast<uintptr_t>(client.peer->data));
}

const SessionRecord* Server::SessionFor(const ClientState& client) const {
    return registry_.FindTransport(IdFor(client));
}

void Server::Send(const ClientState& client, Channel channel,
                  const std::vector<uint8_t>& payload, bool reliable) {
    if (payload.empty() || payload.size() > kMaxPacketBytes) {
        return;
    }
    ENetPacket* packet =
        enet_packet_create(payload.data(), payload.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
    if (packet) {
        enet_peer_send(client.peer, static_cast<enet_uint8>(channel), packet);
        if (channel == Channel::Gameplay && reliable) {
            const auto it = clients_.find(IdFor(client));
            if (it != clients_.end()) {
                it->second.gameplaySent.Add(payload.data(), payload.size());
            }
        }
    }
}

void Server::Reject(ClientState& client, DisconnectReason reason, const std::string& message) {
    const uint16_t id = IdFor(client);
    if (!client.quiet) {
        Logf("event=reject transport=%u reason=%u message=%s", id,
             static_cast<uint16_t>(reason), message.c_str());
    }
    Disconnect disconnect;
    disconnect.clientId = id;
    disconnect.reason = reason;
    disconnect.message = message;
    Send(client, Channel::Control, EncodeDisconnect(disconnect), true);
    enet_host_flush(host_);
    client.disconnectAtMs = CurrentTimeMs() + 300;
    client.disconnectData = static_cast<uint16_t>(reason);
    client.rejected = true;
}

void Server::LogStockRefusal(const ClientState& client, const StockEvent& stock, const char* verdict,
                             const char* action) {
    const SessionRecord* record = SessionFor(client);
    const StockRpcLimits limits = StockRpcLimitsFor(stock.rpcId);
    Logf("event=stock-rpc-refused transport=%u actor=%u role=%s rpc=%u name=%s size=%llu limit=%u verdict=%s action=%s",
         IdFor(client), record ? record->actorId : 0u, record ? RoleText(record->role) : "none", stock.rpcId,
         limits.name, static_cast<unsigned long long>(stock.payload.size()), limits.maxPayloadBytes, verdict, action);
}

void Server::RejectStockEvent(ClientState& client, const StockEvent& stock, const char* verdict,
                              DisconnectReason reason, const std::string& message, const std::string& playerText) {
    LogStockRefusal(client, stock, verdict, "disconnected");
    if (const SessionRecord* record = SessionFor(client)) {
        SendChatTo(record->actorId, "The server closed the connection: your game sent " + playerText + " (" +
                                        StockRpcLimitsFor(stock.rpcId).name + ", " + std::to_string(stock.rpcId) + ").");
    }
    Reject(client, reason, message);
}

void Server::AttachResources() {
    ResourceHostActions actions;
    actions.log = [this](const std::string& line) { Logf("%s", line.c_str()); };
    actions.sendToReadyClients = [this](const ResourceEvent& event) { SendToReadyClients(event); };
    actions.requestGameSpeed = [this](const std::string& resource, int32_t speed) {
        return ApplyResourceSpeed(resource, speed, "resource " + resource);
    };
    actions.readyActors = [this] { return ReadyActors(); };
    actions.sendScriptEvent = [this](int32_t target, const ScriptEvent& event) {
        return SendScriptEvent(target, event);
    };
    actions.sendStateChange = [this](const StateBagChange& change) { SendStateChange(change); };
    actions.resourceEnded = [this](const std::string& resource) {
        for (MenuText* text : {&menuName_, &menuMessage_}) {
            if (text->resource == resource) {
                *text = MenuText{};
            }
        }
        RefreshMenu();
    };
    actions.control = [this](const std::string& resource, const std::string& kind, const ScriptValue& argument) {
        if (kind == "setMenuName" || kind == "setMenuMessage") {
            return SetMenuText(resource, kind == "setMenuMessage", argument);
        }
        if (kind != "kickPlayer" && kind != "banPlayer") {
            return false;
        }
        int64_t actor = 0;
        std::string reason;
        for (size_t i = 0; i < argument.tableKeys.size() && i < argument.tableValues.size(); ++i) {
            const ScriptValue& key = argument.tableKeys[i];
            const ScriptValue& value = argument.tableValues[i];
            if (key.type != ScriptValueType::String) {
                continue;
            }
            if (key.stringValue == "actor" && value.type == ScriptValueType::Integer) {
                actor = value.integerValue;
            } else if (key.stringValue == "reason" && value.type == ScriptValueType::String) {
                reason = value.stringValue;
            }
        }
        if (actor < 1 || actor > kMaxActorId || !ValidReason(reason)) {
            return false;
        }
        std::string error;
        if (!RemovePlayer(static_cast<uint16_t>(actor), reason, kind == "banPlayer", resource, error)) {
            Logf("event=resource-player-control-failed resource=%s kind=%s error=%s", resource.c_str(), kind.c_str(),
                 error.c_str());
            return false;
        }
        return true;
    };
    actions.query = [this](const std::string& kind, const ScriptValue& argument, ScriptValue& out) {
        return ScriptQuery(kind, argument, out);
    };
    actions.simulatorEval = [this](const std::string& resource, const std::string& source,
                                   const std::string& resultEvent) {
        return RequestSimulatorEval(resource, source, resultEvent);
    };
    actions.requestCheckpoint = [this](const std::string&) {
        if (!world_.Loaded() || !HasReadyHost()) {
            return false;
        }
        RequestCheckpoint("script");
        return true;
    };
    actions.reloadPlayers = [this](const std::string&) {
        if (!world_.Loaded() || !HasReadyHost()) {
            return false;
        }
        ReloadOtherPlayers(registry_.HostTransport(), "script");
        return true;
    };
    resources_.Attach(std::move(actions));
}

void Server::StartAdminWeb() {
    if (command_.config.adminWebHost.empty()) {
        return;
    }
    std::array<uint8_t, 32> secret{};
    std::string error;
    if (!LoadOrCreateSecret(command_.config.adminTokenPath, secret, error)) {
        Logf("error=admin-web detail=%s", error.c_str());
        return;
    }
    Sha256Digest asDigest{};
    std::copy(secret.begin(), secret.end(), asDigest.begin());
    if (!adminWeb_.Start(command_.config.adminWebHost, command_.config.adminWebPort, DigestHex(asDigest),
                         [this](const HttpRequest& request) { return AdminRequest(request); }, error)) {
        Logf("error=admin-web detail=%s", error.c_str());
        return;
    }
    Logf("event=admin-web url=http://%s:%u/ token-file=%s", command_.config.adminWebHost.c_str(), adminWeb_.Port(),
         command_.config.adminTokenPath.c_str());
    if (!adminWeb_.Loopback()) {
        Logf("event=admin-web-warning detail=the panel is reachable beyond this PC over plain HTTP; prefer a VPN "
             "or an SSH tunnel");
    }
}

HttpResponse Server::AdminRequest(const HttpRequest& request) {
    HttpResponse response;
    if (request.path == "/" && request.method == "GET") {
        response.contentType = "text/html; charset=utf-8";
        response.body = AdminPageHtml();
        return response;
    }
    if (request.path == "/api/state" && request.method == "GET") {
        response.body = AdminStateJson();
        return response;
    }
    if (request.path == "/api/log" && request.method == "GET") {
        const std::string afterText = QueryValue(request.query, "after");
        uint64_t after = 0;
        if (!afterText.empty() && afterText.size() <= 19 &&
            std::all_of(afterText.begin(), afterText.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            after = std::stoull(afterText);
        }
        std::string lines;
        for (const auto& [seq, line] : logRing_) {
            if (seq > after) {
                lines += (lines.empty() ? "" : ",") + std::string("[") + std::to_string(seq) + "," + JsonString(line) + "]";
            }
        }
        response.body = "{\"next\":" + std::to_string(logSeq_) + ",\"lines\":[" + lines + "]}";
        return response;
    }
    if (request.path == "/api/command" && request.method == "POST") {
        ScriptValue body;
        std::string line;
        if (JsonToScriptValue(request.body, body) && body.type == ScriptValueType::Table) {
            for (size_t i = 0; i < body.tableKeys.size() && i < body.tableValues.size(); ++i) {
                if (body.tableKeys[i].type == ScriptValueType::String && body.tableKeys[i].stringValue == "line" &&
                    body.tableValues[i].type == ScriptValueType::String) {
                    line = body.tableValues[i].stringValue;
                }
            }
        }
        if (line.empty() || line.size() > kMaxOperatorLineBytes || line.find('\n') != std::string::npos) {
            response.status = 400;
            response.body = "{\"error\":\"send {\\\"line\\\": \\\"a console command\\\"}\"}";
            return response;
        }
        const uint64_t before = logSeq_;
        Logf("event=admin-web-command line=%s", line.c_str());
        RunConsoleLine(line);
        response.body = "{\"ok\":true,\"from\":" + std::to_string(before) + "}";
        return response;
    }
    response.status = request.path == "/" || request.path.rfind("/api/", 0) == 0 ? 405 : 404;
    response.body = "{\"error\":\"not found\"}";
    return response;
}

std::string Server::AdminStateJson() const {
    std::string players;
    for (const PresencePlayer& player : Roster()) {
        std::string identifiers;
        if (const std::vector<std::string>* list = IdentifiersOf(player.actorId)) {
            for (const std::string& identifier : *list) {
                identifiers += (identifiers.empty() ? "" : ",") + JsonString(identifier);
            }
        }
        players += (players.empty() ? "" : ",") + std::string("{\"actor\":") + std::to_string(player.actorId) +
                   ",\"name\":" + JsonString(player.name) + ",\"role\":" + JsonString(RoleText(player.role)) +
                   ",\"ready\":" + (player.ready ? "true" : "false") + ",\"identifiers\":[" + identifiers +
                   "],\"address\":" + JsonString(AddressOf(player.actorId)) + "}";
    }
    std::string bans;
    for (const auto& [identifier, entry] : bans_.Entries()) {
        bans += (bans.empty() ? "" : ",") + std::string("{\"identifier\":") + JsonString(identifier) +
                ",\"since\":" + std::to_string(entry.unixSeconds) + ",\"reason\":" + JsonString(entry.reason) + "}";
    }
    std::string resources;
    for (const auto& [name, state] : resources_.Status()) {
        resources += (resources.empty() ? "" : ",") + std::string("{\"name\":") + JsonString(name) +
                     ",\"state\":" + JsonString(ResourceRunStateName(state)) + "}";
    }
    std::string speeds;
    for (const int32_t speed : kRoomSpeeds) {
        speeds += (speeds.empty() ? "" : ",") + std::to_string(speed);
    }
    return "{\"server\":{\"name\":" + JsonString(command_.config.serverName) +
           ",\"port\":" + std::to_string(command_.config.listenPort) +
           ",\"maxPlayers\":" + std::to_string(command_.config.maxPlayers) +
           ",\"version\":" + JsonString(kVersion) + ",\"protocol\":" + std::to_string(kProtocolVersion) +
           ",\"uptimeSeconds\":" + std::to_string((CurrentTimeMs() - startedMs_) / 1000) +
           ",\"world\":" + JsonString(world_.Loaded() ? world_.path.filename().u8string() : std::string("none")) +
           ",\"checkpoints\":" + std::to_string(checkpointsSaved_) + ",\"speed\":" + std::to_string(roomSpeed_.speed) +
           ",\"speeds\":[" + speeds + "],\"paused\":" + JsonString(PausedText()) +
           "},\"players\":[" + players +
           "],\"bans\":[" + bans + "],\"resources\":[" + resources + "],\"logNext\":" + std::to_string(logSeq_) + "}";
}

void Server::PollOperatorConsole() {
    for (const OperatorInput& input : console_.Poll()) {
        if (input.overlong) {
            Logf("event=console-error error=line exceeds %zu bytes", kMaxOperatorLineBytes);
            continue;
        }
        RunConsoleLine(input.line);
        if (quitRequested_) {
            return;
        }
    }
}

void Server::RunConsoleLine(const std::string& rawLine) {
    if (rawLine.find_first_not_of(" \r") == std::string::npos) {
        return;
    }
    OperatorCommand command;
    std::string error;
    if (!ParseOperatorCommand(rawLine, command, error)) {
        std::string line = rawLine;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        line.erase(0, line.find_first_not_of(' '));
        if (line[0] == '/') {
            line.erase(0, 1);
        }
        if (resources_.OnCommand(0, line)) {
            Logf("event=console-command name=%s", line.substr(0, line.find(' ')).c_str());
            return;
        }
        Logf("event=console-error error=%s", error.c_str());
        return;
    }
    const char* verb = "status";
    bool ok = true;
    switch (command.kind) {
    case OperatorCommandKind::Status:
        LogStatus();
        return;
    case OperatorCommandKind::Players:
        LogPlayers();
        return;
    case OperatorCommandKind::Kick:
    case OperatorCommandKind::Ban: {
        const bool ban = command.kind == OperatorCommandKind::Ban;
        if (!(command.identifier.empty() ? RemovePlayer(command.actor, command.text, ban, "console", error)
                                         : BanIdentifier(command.identifier, command.text, "console", error))) {
            Logf("event=console-error error=%s", error.c_str());
        }
        return;
    }
    case OperatorCommandKind::Unban:
        if (!Unban(command.text)) {
            Logf("event=console-error error=%s is not banned", command.text.c_str());
        }
        return;
    case OperatorCommandKind::Op:
    case OperatorCommandKind::Deop: {
        std::string done;
        if (SetOp(command.text, command.kind == OperatorCommandKind::Op, 0, "", done, error)) {
            Logf("event=console-command result=ok detail=%s", done.c_str());
        } else {
            Logf("event=console-error error=%s", error.c_str());
        }
        return;
    }
    case OperatorCommandKind::Speed:
        if (!SetServerSpeed(command.speed, "console", "", error)) {
            Logf("event=console-error error=%s", error.c_str());
        }
        return;
    case OperatorCommandKind::Bans:
        Logf("event=bans count=%zu", bans_.Entries().size());
        for (const auto& [identifier, entry] : bans_.Entries()) {
            Logf("event=ban identifier=%s since=%llu reason=%s", identifier.c_str(),
                 static_cast<unsigned long long>(entry.unixSeconds), entry.reason.c_str());
        }
        return;
    case OperatorCommandKind::Aces: {
        const std::vector<std::string> lines = access_.Describe();
        Logf("event=aces count=%zu", lines.size() + ops_.Entries().size());
        for (const std::string& line : lines) {
            Logf("event=ace %s", line.c_str());
        }
        for (const auto& [license, entry] : ops_.Entries()) {
            Logf("event=ace add_principal identifier.%s %s source=op since=%llu name=%s", license.c_str(), kAdminGroup,
                 static_cast<unsigned long long>(entry.unixSeconds), entry.reason.c_str());
        }
        return;
    }
    case OperatorCommandKind::Ace:
        if (access_.Apply(command.ace, error)) {
            Logf("event=ace-changed line=%s", rawLine.c_str());
            RefreshMenu();
            SendSpeedStatus();
        } else {
            Logf("event=console-error error=%s", error.c_str());
        }
        return;
    case OperatorCommandKind::Say:
        SendChat(0, command.text);
        return;
    case OperatorCommandKind::World:
        LogWorld();
        return;
    case OperatorCommandKind::WorldSave:
        SaveWorld(command.text);
        return;
    case OperatorCommandKind::WorldReset:
    case OperatorCommandKind::WorldLoad:
    case OperatorCommandKind::WorldMap:
        if (!AnnounceWorldReset("console", "", command.kind == OperatorCommandKind::WorldReset ? std::string() : command.text,
                                command.kind == OperatorCommandKind::WorldMap, error)) {
            Logf("event=console-error error=%s", error.c_str());
        }
        return;
    case OperatorCommandKind::WorldList: {
        std::string names;
        for (const std::string& prison : PrisonNames()) {
            names += (names.empty() ? "" : ", ") + prison;
        }
        Logf("event=world-list prisons=%s", names.empty() ? "none" : names.c_str());
        return;
    }
    case OperatorCommandKind::Checkpoint:
        RequestCheckpoint("console");
        return;
    case OperatorCommandKind::Quit:
        Logf("event=console-quit");
        quitRequested_ = true;
        return;
    case OperatorCommandKind::RestartServer:
        Logf("event=console-restart");
        quitRequested_ = true;
        restartRequested_ = true;
        return;
    case OperatorCommandKind::Start:
        verb = "start";
        ok = resources_.Start(command.resource, error);
        break;
    case OperatorCommandKind::Stop:
        verb = "stop";
        ok = resources_.Stop(command.resource, error);
        break;
    case OperatorCommandKind::Restart:
        verb = "restart";
        ok = resources_.Restart(command.resource, error);
        break;
    }
    if (ok) {
        if (command.kind == OperatorCommandKind::Restart) {
            Logf("event=console-command command=%s resource=%s result=ok note=%s", verb, command.resource.c_str(),
                 kRestartNote);
        } else {
            Logf("event=console-command command=%s resource=%s result=ok", verb, command.resource.c_str());
        }
    } else {
        Logf("event=console-command command=%s resource=%s result=error error=%s", verb,
             command.resource.c_str(), error.c_str());
    }
}

void Server::LogWorld() {
    if (!world_.Loaded()) {
        Logf("event=world source=none");
        if (!ListensOnLoopback(command_.config)) {
            Logf("event=world-missing detail=nobody can play here until world= in server.conf names a .prison file");
        }
        return;
    }
    if (!world_.note.empty()) {
        Logf("event=checkpoint-ignored reason=%s", world_.note.c_str());
    }
    if (world_.clearedFailure != -1 || world_.clearedCalls != 0) {
        Logf("event=world-failure-cleared condition=%d ceo-calls=%d", world_.clearedFailure, world_.clearedCalls);
    }
    Logf("event=world source=%s path=%s bytes=%llu directories=%zu data=%zu binary=%zu compressed=%zu "
         "chunks=%zu sha256=%s content-mask=0x%04x failure-conditions=%s",
         world_.source.c_str(), world_.path.string().c_str(), static_cast<unsigned long long>(world_.sourceBytes),
         world_.stats.directories, world_.stats.data, world_.snapshot.uncompressedBytes,
         world_.snapshot.block.size(), world_.snapshot.chunks.size(), world_.snapshot.sha256.c_str(),
         world_.contentMask, command_.config.failureConditions ? "world" : "off");
    Logf("event=world-options %s", DescribeWorldOptions(world_.root).c_str());
}

void Server::SaveWorld(const std::string& path) {
    size_t skipped = 0;
    std::string error;
    if (!SaveServerWorld(world_, path, skipped, error)) {
        Logf("event=world-save path=%s result=error error=%s", path.c_str(), error.c_str());
        return;
    }
    Logf("event=world-save path=%s result=ok skipped-data=%zu", path.c_str(), skipped);
}

bool Server::WorldResetBusy() const {
    if (hasTransfer_ || checkpointWanted_ || !pendingJoiners_.empty() || awaitingReadyTransfer_ != 0) {
        return true;
    }
    return std::any_of(clients_.begin(), clients_.end(),
                       [](const auto& entry) { return entry.second.uploadId != 0; });
}

// Players read it in the chat before their prison is gone: the reset itself
// runs kWorldResetDelayMs later, after the save it asks for, and waits for a
// join or another save to end.
std::vector<std::string> Server::PrisonNames() const {
    std::vector<std::string> names;
    if (command_.config.worldPath.empty()) {
        return names;
    }
    std::error_code ec;
    const std::filesystem::path folder = std::filesystem::path(command_.config.worldPath).parent_path();
    for (std::filesystem::directory_iterator it(folder.empty() ? std::filesystem::path(".") : folder, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == ".prison") {
            names.push_back(it->path().stem().string());
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

// name with or without ".prison", in the folder of the server's world only.
bool Server::FindPrison(const std::string& name, std::filesystem::path& out) const {
    if (command_.config.worldPath.empty()) {
        return false;
    }
    const std::filesystem::path folder = std::filesystem::path(command_.config.worldPath).parent_path();
    std::error_code ec;
    for (const std::string& file : {name, name + ".prison"}) {
        const std::filesystem::path path = folder / file;
        if (path.extension() == ".prison" && std::filesystem::is_regular_file(path, ec)) {
            out = path;
            return true;
        }
    }
    return false;
}

bool Server::AnnounceWorldReset(const std::string& by, const std::string& name, const std::string& prison,
                                bool mapOnly, std::string& error) {
    error.clear();
    std::filesystem::path file;
    if (!world_.Loaded() || command_.config.worldPath.empty()) {
        error = "the server has no world file to start over from";
    } else if (worldResetAtMs_ != 0) {
        error = "the prison is about to start over already";
    } else if (!prison.empty() && !FindPrison(prison, file)) {
        error = "the server's worlds folder has no prison called " + prison;
    }
    if (!error.empty()) {
        Logf("event=world-reset result=skipped by=%s reason=%s", by.c_str(), error.c_str());
        return false;
    }
    worldResetAtMs_ = CurrentTimeMs() + kWorldResetDelayMs;
    worldResetBy_ = by;
    worldResetTries_ = 0;
    worldResetFile_ = file;
    worldResetMapOnly_ = mapOnly && !file.empty();
    Logf("event=world-reset result=announced by=%s file=%s%s", by.c_str(),
         file.empty() ? "own" : file.filename().string().c_str(), worldResetMapOnly_ ? " map-only=1" : "");
    // What is kept aside is the prison as it is now, not as it was at the
    // last timer checkpoint: the simulator saves it first, and the reset
    // waits for that save and does not happen without it. With nobody
    // simulating, the server's own copy is the prison.
    worldResetNeedsSave_ = HasReadyHost();
    worldResetSavesBefore_ = checkpointsSaved_;
    if (worldResetNeedsSave_) {
        RequestCheckpoint("reset");
    }
    const std::string seconds = std::to_string(kWorldResetDelayMs / 1000) + " seconds";
    SendChat(0, (file.empty()         ? "The prison starts over in " + seconds
                 : worldResetMapOnly_ ? "The server changes to the map of " + file.stem().string() +
                                            ", as a new prison, in " + seconds
                                      : "The server changes to the prison " + file.stem().string() + " in " + seconds) +
                    (name.empty() ? std::string() : ", asked by " + name) + ". The server keeps the old one.");
    return true;
}

// The prison starts over from the world file. The live prison stays next to
// the checkpoint in its kept folder, named by date and time (KeptCheckpointPath),
// and every player loads the file's world as after a
// handover: the first one back simulates it.
bool Server::ResetWorld(const std::string& by, std::string& error) {
    error.clear();
    if (!world_.Loaded() || command_.config.worldPath.empty()) {
        error = "the server has no world file to start over from";
    } else if (WorldResetBusy()) {
        error = "a player is joining or the prison is being saved, try again in a moment";
    }
    if (!error.empty()) {
        Logf("event=world-reset result=skipped by=%s reason=%s", by.c_str(), error.c_str());
        return false;
    }
    std::filesystem::path kept;
    std::error_code ec;
    const bool live = !checkpointPath_.empty() && std::filesystem::exists(checkpointPath_, ec);
    if (live) {
        const std::string what = worldResetFile_.empty()
                                     ? std::string("reset")
                                     : (worldResetMapOnly_ ? "map " : "load ") + worldResetFile_.stem().string();
        kept = KeptCheckpointPath(checkpointPath_, saveLayout_, what,
                                  static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                                                            std::chrono::system_clock::now().time_since_epoch())
                                                            .count()));
        std::filesystem::rename(checkpointPath_, kept, ec);
        if (ec) {
            error = "cannot keep the live prison as " + kept.string() + ": " + ec.message();
            Logf("event=world-reset result=error by=%s error=%s", by.c_str(), error.c_str());
            return false;
        }
    }
    // The live checkpoint is out of the way, so the loader reads the file: the
    // server's own world, or the prison asked for. Checkpoints go on to the
    // same place, so a restart carries on with what was loaded.
    // The loader is told the file to read. The layout is not taken from
    // this copy of the settings, which would call any named file Beside:
    // everything below saves with saveLayout_, the server's own.
    ServerConfig config = command_.config;
    config.checkpointPath = checkpointPath_.string();
    if (!worldResetFile_.empty()) {
        config.worldPath = worldResetFile_.string();
    }
    ServerWorld fresh;
    bool modsRewritten = false;
    MapImportReport mapReport;
    if (!LoadServerWorld(config, fresh, error, worldResetMapOnly_ ? &mapReport : nullptr) || !fresh.Loaded() ||
        !SetWorldMods(fresh, mods_, modsRewritten, error)) {
        if (error.empty()) {
            error = "the world file did not load";
        }
        if (live) {
            std::filesystem::rename(kept, checkpointPath_, ec);
        }
        Logf("event=world-reset result=error by=%s error=%s", by.c_str(), error.c_str());
        return false;
    }
    // Another prison than the server's own is written as the checkpoint at
    // once: a restart before anybody played it would otherwise go back to
    // the prison of server.conf.
    if (!worldResetFile_.empty() && !checkpointPath_.empty()) {
        std::string saveError;
        if (!SaveCheckpoint(fresh, checkpointPath_, saveLayout_, saveError)) {
            std::filesystem::remove(checkpointPath_, ec);
            if (live) {
                std::filesystem::rename(kept, checkpointPath_, ec);
            }
            error = "cannot write the checkpoint: " + saveError;
            Logf("event=world-reset result=error by=%s error=%s", by.c_str(), error.c_str());
            return false;
        }
    }
    if (modsRewritten) {
        Logf("event=world-mods detail=the prison named other mods than this server runs; it now names the server's %zu",
             mods_.mods.size());
    }
    world_ = std::move(fresh);
    checkpointWanted_ = false;
    if (worldResetMapOnly_) {
        // What was built is there, in a new prison; the counts say what the
        // save had besides.
        Logf("event=world-map file=%s %s", worldResetFile_.filename().string().c_str(),
             DescribeMapImport(mapReport).c_str());
    }
    Logf("event=world-reset result=ok by=%s kept=%s sha256=%s file=%s", by.c_str(),
         live ? kept.string().c_str() : "none", world_.snapshot.sha256.c_str(),
         worldResetFile_.empty() ? "own" : worldResetFile_.filename().string().c_str());
    HandOverWorld(0);
    return true;
}

void Server::LogStatus() {
    size_t sessions = 0;
    size_t ready = 0;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state != SessionState::Disconnected) {
            ++sessions;
            if (record->state == SessionState::Ready) {
                ++ready;
            }
        }
    }
    const auto status = resources_.Status();
    Logf("event=status sessions=%zu ready=%zu transfer=%d resources=%zu speed=%d%s", sessions, ready,
         hasTransfer_ ? 1 : 0, status.size(), roomSpeed_.speed,
         roomSpeed_.speed == 0 ? (" " + PausedText()).c_str() : "");
    for (const auto& [name, state] : status) {
        Logf("event=resource-status resource=%s state=%s", name.c_str(), ResourceRunStateName(state));
    }
}

void Server::OnSessionBecameReady(uint16_t transportId, uint16_t actorId) {
    const auto it = clients_.find(transportId);
    if (it == clients_.end()) {
        return;
    }
    it->second.loadFailures = 0;
    // Older releases of this protocol play here, but nothing tells their
    // players that a newer one is out: the launchers up to 0.3.1 do not look.
    if (command_.config.updateNotice && !it->second.release.empty() && it->second.release[0] >= '0' &&
        it->second.release[0] <= '9' && NewerRelease(kVersion, it->second.release)) {
        Logf("event=update-notice actor=%u release=%s", actorId, it->second.release.c_str());
        SendChatTo(actorId, OlderReleaseNotice(it->second.release, kVersion, kDownloadShort));
    }
    if (!hostLicense_.empty() && !it->second.toldHost &&
        std::find(it->second.identifiers.begin(), it->second.identifiers.end(), hostLicense_) !=
            it->second.identifiers.end()) {
        it->second.toldHost = true;
        Logf("event=host-admin-joined actor=%u", actorId);
        SendChatTo(actorId, "This server runs on your PC, so you are an admin here. /help lists what you can type.");
    }
    ElectSimulator(it->second);
    const SessionRecord* readyRecord = SessionFor(it->second);
    if (readyRecord && readyRecord->role == StockRole::Host) {
        SendServerSpeed(it->second);
    }
    for (const ResourceEvent& start : resources_.ClientStartEvents()) {
        Send(it->second, Channel::Control, EncodeResourceEvent(start), true);
    }
    for (const StateBagChange& change : resources_.StateSnapshot()) {
        Send(it->second, Channel::Control, EncodeStateBagChange(change), true);
    }
    for (const ScriptEvent& change : resources_.ObjectStateSnapshot()) {
        Send(it->second, Channel::Control, EncodeScriptEvent(change), true);
    }
    RefreshMenu();
    SendMenuTo(it->second);
    BroadcastPresence(PresenceChange::Ready, actorId, DisconnectReason::None);
    it->second.speedStatus.reset();
    SendSpeedStatus();
    if (roomSpeed_.speed == 0) {
        SendChatTo(actorId, MayChangeSpeed(it->second)
                                ? "The game is paused. A speed button under the clock or /speed 1 resumes it."
                                : "The game is paused. An admin can resume it.");
    }
    resources_.OnPlayerReady(actorId);
}

bool Server::MayChangeSpeed(const ClientState& client) const {
    return access_.IsAllowed(client.identifiers, "command.speed");
}

void Server::StoreRoomSpeed(int32_t speed, const std::string& by) {
    if (speed != roomSpeed_.speed) {
        roomSpeed_ = {speed, static_cast<uint64_t>(std::time(nullptr)), by};
        if (world_.Loaded() && !SaveRoomSpeed(checkpointPath_, saveLayout_, roomSpeed_)) {
            Logf("error=speed-not-saved path=%s", checkpointPath_.u8string().c_str());
        }
    }
    SendSpeedStatus();
}

std::string Server::PausedText() const {
    if (roomSpeed_.speed != 0) {
        return {};
    }
    return "paused since " + FormatLogTime(roomSpeed_.sinceUnixSeconds * 1000).substr(0, 19) + "Z by " + roomSpeed_.by;
}

std::string Server::SpeedRefusal(int32_t speed) const {
    if (OlderGamesKnowSpeed(speed)) {
        return {};
    }
    std::string names;
    size_t older = 0;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        const bool inRoom = client.handoverPending || (record && record->state != SessionState::Disconnected);
        if (!inRoom || client.rejected || (client.features & kFeatureSpeedStatus) != 0) {
            continue;
        }
        if (++older <= 2) {
            names += (names.empty() ? "" : ", ") + client.displayName;
        }
    }
    if (older == 0) {
        return {};
    }
    if (older > 2) {
        names += " and " + std::to_string(older - 2) + " more";
    }
    return "every game here needs PrisonMP 0.2.1 for that; to update: " + names;
}

bool Server::RefuseOlderGame(ClientState& client) {
    if (OlderGamesKnowSpeed(roomSpeed_.speed) || (client.features & kFeatureSpeedStatus) != 0) {
        return false;
    }
    Logf("event=older-game-refused transport=%u speed=%d", IdFor(client), roomSpeed_.speed);
    const std::string state = roomSpeed_.speed == 0 ? "is paused" : "runs at " + std::to_string(roomSpeed_.speed) + "x";
    Reject(client, DisconnectReason::ProtocolMismatch,
           "The game on this server " + state + ", which your PrisonMP cannot follow. Update it from " +
               kDownloadShort + ", or come back when the game runs at normal speed.");
    return true;
}

void Server::TellWhoCanResume() {
    bool anyone = false;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (!record || record->state != SessionState::Ready || client.rejected) {
            continue;
        }
        if (MayChangeSpeed(client)) {
            return;
        }
        anyone = true;
    }
    if (anyone) {
        SendChat(0, "The game stays paused until an admin is back or the server resumes it.");
    }
}

void Server::SendSpeedStatus() {
    for (auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if ((client.features & kFeatureSpeedStatus) == 0 || client.rejected || !record ||
            record->state != SessionState::Ready) {
            continue;
        }
        const SpeedStatus status{roomSpeed_.speed, MayChangeSpeed(client)};
        if (client.speedStatus == status) {
            continue;
        }
        client.speedStatus = status;
        Send(client, Channel::Control, EncodeSpeedStatus(status), true);
        Logf("event=speed-status-sent actor=%u speed=%d may-change=%d", record->actorId, status.speed,
             status.mayChange ? 1 : 0);
    }
}

// The player holding actor 1 of the server's world loaded it like everyone
// else; once ready it becomes the stock host and simulates. Later joins take
// the coordinated host path from its live world.
void Server::ElectSimulator(ClientState& client) {
    const SessionRecord* record = SessionFor(client);
    if (!world_.Loaded() || !record || record->actorId != 1 || record->role != StockRole::Client ||
        !registry_.PromoteToHost(record->sessionId)) {
        return;
    }
    RoleChanged changed;
    changed.sessionId = record->sessionId;
    changed.actorId = record->actorId;
    changed.role = StockRole::Host;
    Send(client, Channel::Control, EncodeRoleChanged(changed), true);
    Logf("event=simulator-elected session=%llu actor=%u transport=%u", record->sessionId,
         record->actorId, IdFor(client));
    resources_.OnGameEvent("simulator_elected", {ScriptInteger(record->actorId)});
}

bool Server::HasReadyHost() const {
    const uint16_t hostTransport = registry_.HostTransport();
    const auto hostIt = clients_.find(hostTransport);
    if (hostTransport == 0 || hostIt == clients_.end()) {
        return false;
    }
    const SessionRecord* hostRecord = SessionFor(hostIt->second);
    return hostRecord && hostRecord->state == SessionState::Ready &&
           hostRecord->role == StockRole::Host;
}

std::vector<PresencePlayer> Server::Roster() const {
    std::vector<PresencePlayer> players;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (!record || record->state == SessionState::Disconnected || client.displayName.empty()) {
            continue;
        }
        PresencePlayer player;
        player.actorId = record->actorId;
        player.role = record->role;
        player.ready = record->state == SessionState::Ready;
        player.name = client.displayName;
        players.push_back(std::move(player));
    }
    std::sort(players.begin(), players.end(),
              [](const PresencePlayer& a, const PresencePlayer& b) { return a.actorId < b.actorId; });
    return players;
}

void Server::BroadcastPresence(PresenceChange change, uint16_t actorId, DisconnectReason reason) {
    Presence presence;
    presence.change = change;
    presence.actorId = actorId;
    presence.reason = reason;
    presence.players = Roster();
    const std::vector<uint8_t> encoded = EncodePresence(presence);
    if (encoded.empty()) {
        Logf("error=presence-encode change=%u actor=%u", static_cast<unsigned>(change), actorId);
        return;
    }
    uint32_t recipients = 0;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state != SessionState::Disconnected && !client.rejected) {
            Send(client, Channel::Control, encoded, true);
            ++recipients;
        }
    }
    static constexpr const char* kChangeNames[] = {"roster", "joined", "ready", "left"};
    Logf("event=presence change=%s actor=%u reason=%u players=%zu recipients=%u",
         kChangeNames[static_cast<size_t>(change)], actorId, static_cast<uint16_t>(reason),
         presence.players.size(), recipients);
}

// Chat from a player with an active session. Text rules are the shared ones;
// a malformed message rejects the client, a burst beyond the bucket is
// dropped, and a client that keeps flooding is rejected for rate.
void Server::OnChat(ClientState& client, const ENetPacket* packet) {
    Chat chat;
    if (!DecodeChat(packet->data, packet->dataLength, chat)) {
        Reject(client, DisconnectReason::Malformed, "invalid chat");
        return;
    }
    const SessionRecord* record = SessionFor(client);
    if (!record && client.handoverPending) {
        // Typed while its game joins again after a handover.
        Logf("event=chat-dropped transport=%u reason=rejoining", IdFor(client));
        return;
    }
    if (!record || record->state == SessionState::Disconnected) {
        Reject(client, DisconnectReason::Malformed, "chat requires a session");
        return;
    }
    const uint32_t perMinute = command_.config.chatLinesPerMinute;
    const double burst = (std::max)(command_.config.chatBurst, 1u);
    if (perMinute != 0 && !client.chat.Take(1, perMinute / 60.0, burst, CurrentTimeMs())) {
        ++client.chatDropped;
        Logf("event=chat-dropped actor=%u reason=rate dropped=%u", record->actorId, client.chatDropped);
        if (client.chatDropped == 1) {
            // Told once for a run of dropped lines, so the answer is no flood itself.
            SendChatTo(record->actorId, "Slow down: this server takes " + std::to_string(perMinute) +
                                            " chat lines a minute. Your last line was not sent.");
        }
        if (client.chatDropped >= kMaxChatDropsInRow) {
            Reject(client, DisconnectReason::RateLimited, "chat rate limit");
        }
        return;
    }
    client.chatDropped = 0;
    if (!chat.text.empty() && chat.text[0] == '/') {
        const uint16_t actorId = record->actorId;
        const std::string line = chat.text.substr(1);
        const bool handled = RunPlayerCommand(actorId, line) || resources_.OnCommand(actorId, line);
        Logf("event=command actor=%u name=%s handled=%d", actorId, line.substr(0, line.find(' ')).c_str(),
             handled ? 1 : 0);
        return;
    }
    if (!resources_.OnChatMessage(record->actorId, chat.text)) {
        Logf("event=chat-cancelled actor=%u", record->actorId);
        return;
    }
    SendChat(record->actorId, chat.text);
}

void Server::OnScriptEvent(ClientState& client, const ENetPacket* packet) {
    ScriptEvent event;
    if (!DecodeScriptEvent(packet->data, packet->dataLength, event) || event.actorId != 0) {
        Reject(client, DisconnectReason::Malformed, "invalid script event");
        return;
    }
    // A simulator's answer is bounded by the requests the server made, so
    // it skips the script event rate limit.
    if (event.name == kSimulatorResultName) {
        OnSimulatorResult(client, event);
        return;
    }
    if (event.name == kSimulatorGameEventName) {
        OnSimulatorGameEvent(client, event);
        return;
    }
    const SessionRecord* record = SessionFor(client);
    if (!record || record->state != SessionState::Ready) {
        Logf("event=script-event-dropped transport=%u reason=not-ready name=%s", IdFor(client), event.name.c_str());
        return;
    }
    const uint64_t now = CurrentTimeMs();
    if (!client.scriptEvents.Take(1, kScriptEventsPerSecond, kScriptEventBurst, now) ||
        !client.scriptBytes.Take(static_cast<double>(packet->dataLength), kScriptBytesPerSecond, kScriptBytesBurst,
                                 now)) {
        ++client.scriptDropped;
        Logf("event=script-event-dropped actor=%u reason=rate dropped=%u", record->actorId, client.scriptDropped);
        if (client.scriptDropped >= kMaxScriptDropsInRow) {
            Reject(client, DisconnectReason::RateLimited, "script event rate limit");
        }
        return;
    }
    client.scriptDropped = 0;
    const uint16_t actorId = record->actorId;
    if (!resources_.OnClientEvent(actorId, event)) {
        Logf("event=script-event-dropped actor=%u reason=unknown-resource name=%s", actorId, event.name.c_str());
        return;
    }
    Logf("event=script-event actor=%u name=%s args=%zu", actorId, event.name.c_str(), event.args.size());
}

bool Server::SendScriptEvent(int32_t target, const ScriptEvent& event) {
    const std::vector<uint8_t> encoded = EncodeScriptEvent(event);
    if (encoded.empty()) {
        Logf("error=script-event-encode name=%s", event.name.c_str());
        return false;
    }
    bool sent = false;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state == SessionState::Ready && !client.rejected &&
            (target < 0 || record->actorId == target)) {
            Send(client, Channel::Control, encoded, true);
            sent = true;
        }
    }
    return sent;
}

namespace {

bool SameMenuValue(const ScriptValue& a, const ScriptValue& b) {
    return a.type == b.type && a.boolValue == b.boolValue && a.integerValue == b.integerValue &&
           a.stringValue == b.stringValue;
}

} // namespace

std::map<std::pair<uint16_t, std::string>, ScriptValue> Server::MenuState() const {
    std::map<std::pair<uint16_t, std::string>, ScriptValue> state;
    ScriptValue yes;
    yes.type = ScriptValueType::Bool;
    yes.boolValue = true;
    const std::string& name = menuName_.text.empty() ? command_.config.serverName : menuName_.text;
    const std::string& message = menuMessage_.text.empty() ? command_.config.serverMessage : menuMessage_.text;
    state[{uint16_t{0}, kMenuNameKey}] = ScriptString(name);
    if (!message.empty()) {
        state[{uint16_t{0}, kMenuMessageKey}] = ScriptString(message);
    }
    if (savedAtMs_) {
        state[{uint16_t{0}, kMenuSavedKey}] = ScriptInteger(*savedAtMs_);
    }
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (!record || record->state != SessionState::Ready || client.rejected) {
            continue;
        }
        if (access_.IsAllowed(client.identifiers, kMenuAdminObject)) {
            state[{record->actorId, kMenuAdminKey}] = yes;
        }
        if (world_.Loaded() && access_.IsAllowed(client.identifiers, "command.checkpoint")) {
            state[{record->actorId, kMenuCheckpointKey}] = yes;
        }
    }
    return state;
}

void Server::RefreshMenu() {
    std::map<std::pair<uint16_t, std::string>, ScriptValue> state = MenuState();
    for (const auto& [where, value] : menuSent_) {
        if (state.find(where) == state.end()) {
            StateBagChange gone;
            gone.bag = where.first;
            gone.key = where.second;
            SendStateChange(gone);
        }
    }
    for (const auto& [where, value] : state) {
        const auto sent = menuSent_.find(where);
        if (sent == menuSent_.end() || !SameMenuValue(sent->second, value)) {
            StateBagChange change;
            change.bag = where.first;
            change.key = where.second;
            change.present = true;
            change.value = value;
            SendStateChange(change);
        }
    }
    menuSent_ = std::move(state);
}

void Server::SendMenuTo(ClientState& client) {
    for (const auto& [where, value] : menuSent_) {
        StateBagChange change;
        change.bag = where.first;
        change.key = where.second;
        change.present = true;
        change.value = value;
        Send(client, Channel::Control, EncodeStateBagChange(change), true);
    }
}

bool Server::SetMenuText(const std::string& resource, bool message, const ScriptValue& text) {
    const bool clear = text.type == ScriptValueType::Nil;
    if (!clear && (text.type != ScriptValueType::String ||
                   !(message ? ValidMenuMessage(text.stringValue) : ValidMenuName(text.stringValue)))) {
        return false;
    }
    (message ? menuMessage_ : menuName_) = clear ? MenuText{} : MenuText{resource, text.stringValue};
    Logf("event=menu-text-set kind=%s resource=%s bytes=%zu", message ? "message" : "name", resource.c_str(),
         text.stringValue.size());
    RefreshMenu();
    return true;
}

void Server::SendStateChange(const StateBagChange& change) {
    const std::vector<uint8_t> encoded = EncodeStateBagChange(change);
    if (encoded.empty()) {
        return;
    }
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state == SessionState::Ready && !client.rejected) {
            Send(client, Channel::Control, encoded, true);
        }
    }
}

namespace {

// A world store path: at each level the rest of the path as a data key wins
// (keys such as "ObjectId.next" hold dots), then the next dotted segment as
// a subdirectory. Returns the directory reached and, when the path ends on a
// data key, that data.
const Directory* WalkWorldPath(const Directory& root, std::string_view path, const DirectoryData** data) {
    const Directory* current = &root;
    *data = nullptr;
    while (!path.empty()) {
        if (const DirectoryData* found = current->FindData(path)) {
            *data = found;
            return current;
        }
        const size_t dot = path.find('.');
        const Directory* next = current->FindSubdir(path.substr(0, dot));
        if (next == nullptr) {
            return nullptr;
        }
        current = next;
        path = dot == std::string_view::npos ? std::string_view() : path.substr(dot + 1);
    }
    return current;
}

ScriptValue DataValue(const DirectoryData& data) {
    ScriptValue value;
    switch (data.type) {
    case DirectoryType::Int:
        return ScriptInteger(data.intValue);
    case DirectoryType::UInt16:
        return ScriptInteger(data.uint16Value);
    case DirectoryType::Bool:
        value.type = ScriptValueType::Bool;
        value.boolValue = data.boolValue;
        return value;
    case DirectoryType::Float:
        value.type = ScriptValueType::Number;
        value.numberValue = static_cast<double>(data.floatValue);
        return value;
    case DirectoryType::Double:
        value.type = ScriptValueType::Number;
        value.numberValue = data.doubleValue;
        return value;
    case DirectoryType::String:
        return ScriptString(data.stringValue.substr(0, kMaxScriptPayloadStringBytes));
    default:
        return ScriptNil();
    }
}

} // namespace

bool Server::ScriptQuery(const std::string& kind, const ScriptValue& argument, ScriptValue& out) const {
    if (kind == "players") {
        out = ScriptValue{};
        out.type = ScriptValueType::Table;
        for (const uint16_t actor : ReadyActors()) {
            out.tableKeys.push_back(ScriptInteger(static_cast<int64_t>(out.tableKeys.size() + 1)));
            out.tableValues.push_back(ScriptInteger(actor));
        }
        return true;
    }
    if (kind == "gameSpeed") {
        out = ScriptInteger(roomSpeed_.speed);
        return true;
    }
    if (kind == "playerIdentifiers") {
        if (argument.type != ScriptValueType::Integer || argument.integerValue < 1 ||
            argument.integerValue > kMaxActorId) {
            return false;
        }
        const std::vector<std::string>* list = IdentifiersOf(static_cast<uint16_t>(argument.integerValue));
        if (list == nullptr) {
            return false;
        }
        out = ScriptValue{};
        out.type = ScriptValueType::Table;
        for (const std::string& identifier : *list) {
            out.tableKeys.push_back(ScriptInteger(static_cast<int64_t>(out.tableKeys.size() + 1)));
            out.tableValues.push_back(ScriptString(identifier));
        }
        return true;
    }
    if (kind == "isAllowed") {
        int64_t actor = -1;
        std::string object;
        for (size_t i = 0; i < argument.tableKeys.size() && i < argument.tableValues.size(); ++i) {
            const ScriptValue& key = argument.tableKeys[i];
            const ScriptValue& value = argument.tableValues[i];
            if (key.type == ScriptValueType::String && key.stringValue == "actor" &&
                value.type == ScriptValueType::Integer) {
                actor = value.integerValue;
            } else if (key.type == ScriptValueType::String && key.stringValue == "object" &&
                       value.type == ScriptValueType::String) {
                object = value.stringValue;
            }
        }
        bool allowed = false;
        if (actor == 0) {
            allowed = ValidAceObject(object);
        } else if (actor >= 1 && actor <= kMaxActorId) {
            const std::vector<std::string>* list = IdentifiersOf(static_cast<uint16_t>(actor));
            allowed = list != nullptr && access_.IsAllowed(*list, object);
        }
        out = ScriptValue{};
        out.type = ScriptValueType::Bool;
        out.boolValue = allowed;
        return true;
    }
    if (kind == "playerName") {
        for (const auto& [id, client] : clients_) {
            const SessionRecord* record = SessionFor(client);
            if (record && record->state != SessionState::Disconnected &&
                argument.type == ScriptValueType::Integer && record->actorId == argument.integerValue) {
                out = ScriptString(client.displayName);
                return true;
            }
        }
        return false;
    }
    if (argument.type != ScriptValueType::String || !world_.Loaded()) {
        return false;
    }
    const std::string& key = argument.stringValue;
    if (kind == "worldInfo") {
        if (key == "source") {
            out = ScriptString(world_.source);
        } else if (key == "sha256") {
            out = ScriptString(world_.snapshot.sha256);
        } else if (key == "bytes") {
            out = ScriptInteger(static_cast<int64_t>(world_.snapshot.block.size()));
        } else if (key == "directories") {
            out = ScriptInteger(static_cast<int64_t>(world_.stats.directories));
        } else if (key == "contentMask") {
            out = ScriptInteger(world_.contentMask);
        } else if (key == "checkpoints") {
            out = ScriptInteger(static_cast<int64_t>(checkpointsSaved_));
        } else {
            return false;
        }
        return true;
    }
    const DirectoryData* data = nullptr;
    const Directory* directory = WalkWorldPath(world_.root, key, &data);
    if (directory == nullptr) {
        return false;
    }
    if (kind == "worldValue") {
        if (data == nullptr) {
            return false;
        }
        out = DataValue(*data);
        return out.type != ScriptValueType::Nil;
    }
    if (kind == "worldCount") {
        if (data != nullptr) {
            return false;
        }
        out = ScriptInteger(static_cast<int64_t>(directory->subdirs.size()));
        return true;
    }
    return false;
}

void Server::SendChat(uint16_t actorId, const std::string& text) {
    Chat chat;
    chat.actorId = actorId;
    chat.text = text;
    const std::vector<uint8_t> encoded = EncodeChat(chat);
    if (encoded.empty()) {
        Logf("event=chat-refused actor=%u reason=invalid-text", actorId);
        return;
    }
    uint32_t recipients = 0;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state != SessionState::Disconnected && !client.rejected) {
            Send(client, Channel::Control, encoded, true);
            ++recipients;
        }
    }
    Logf("event=chat actor=%u recipients=%u text=%s", actorId, recipients, text.c_str());
}

void Server::SendChatTo(uint16_t recipient, const std::string& text) {
    Chat chat;
    chat.text = text;
    const std::vector<uint8_t> encoded = EncodeChat(chat);
    if (encoded.empty()) {
        Logf("event=chat-refused actor=0 reason=invalid-text");
        return;
    }
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state != SessionState::Disconnected && !client.rejected && record->actorId == recipient) {
            Send(client, Channel::Control, encoded, true);
            Logf("event=chat-private to=%u text=%s", recipient, text.c_str());
            return;
        }
    }
}

bool Server::Unban(const std::string& identifier) {
    if (!bans_.Remove(identifier)) {
        return false;
    }
    std::string saveError;
    if (!bans_.Save(saveError)) {
        Logf("event=bans-save-failed error=%s", saveError.c_str());
    }
    Logf("event=unbanned identifier=%s", identifier.c_str());
    return true;
}

bool Server::SetOp(const std::string& target, bool grant, uint16_t byActor, const std::string& byName,
                   std::string& done, std::string& error) {
    const bool byLicense = ValidLicense(target);
    if (!byLicense && ValidIdentifier(target)) {
        error = "Only a license: identifier is proven. Use that one, the player's number or name.";
        return false;
    }
    const bool byNumber = target.size() == 1 && target[0] >= '0' && target[0] <= '9';
    std::string byWhom;
    std::string license = byLicense ? target : std::string();
    std::string name = target;
    size_t matches = 0;
    uint16_t number = 0;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (!record || record->state == SessionState::Disconnected || client.rejected) {
            continue;
        }
        std::string own;
        for (const std::string& identifier : client.identifiers) {
            if (ValidLicense(identifier)) {
                own = identifier;
            }
        }
        if (record->actorId == byActor) {
            byWhom = own;
        }
        if (byLicense ? own == target
                      : byNumber ? record->actorId == target[0] - '0' : client.displayName == target) {
            ++matches;
            license = own;
            number = record->actorId;
            name = client.displayName + " (player " + std::to_string(number) +
                   (own.empty() ? "" : ", license ending " + own.substr(own.size() - 6)) + ")";
        }
    }
    if (!byLicense && matches != 1) {
        error = matches == 0 ? (byNumber ? "There is no player " : "Nobody here is called ") + target + "."
                             : std::to_string(matches) + " players are called " + target + ". Use the player's number.";
        return false;
    }
    if (license.empty()) {
        error = name + " has no license, so the server could not know them again.";
        return false;
    }
    const BanEntry* entry = ops_.Find(license);
    const bool configured = access_.HasLink("identifier." + license, kAdminGroup);
    if (grant) {
        if (entry || configured) {
            error = name + " is already an admin.";
            return false;
        }
        if (!access_.GroupAllowsAnything(kAdminGroup)) {
            error = "group.admin may do nothing yet. Add this line to server.conf: add_ace group.admin command allow";
            return false;
        }
        if (!byLicense && !byNumber) {
            error = name + ": anyone can pick that name. If you are sure who it is, use " +
                    (byActor == 0 ? "op " : "/op ") + std::to_string(number) + ".";
            return false;
        }
    } else {
        if (byActor != 0 && license == byWhom) {
            error = "You cannot take your own admin rights away. Another admin or the console can.";
            return false;
        }
        if (!entry) {
            error = license == hostLicense_ && !hostLicense_.empty()
                        ? name + " is this server's host. host_admin=0 in server.conf ends that."
                    : configured ? name + " is an admin through add_principal. Take that line out of server.conf."
                                 : name + " is not an admin.";
            return false;
        }
        if (matches == 0) {
            name = entry->reason;
        }
    }
    const uint64_t now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
    std::vector<uint16_t> told;
    std::string plainName = "unknown";
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state != SessionState::Disconnected && !client.rejected &&
            std::find(client.identifiers.begin(), client.identifiers.end(), license) != client.identifiers.end()) {
            told.push_back(record->actorId);
            plainName = client.displayName;
        }
    }
    if (!(grant ? ops_.Add(license, now, plainName, error) : ops_.Remove(license, error))) {
        Logf("event=ops-save-failed error=%s", error.c_str());
        error = "Nothing changed: the server could not save its admin list. See its log.";
        return false;
    }
    if (grant) {
        access_.Grant(license);
    } else {
        access_.Revoke(license);
    }
    RefreshMenu();
    Logf("event=%s identifier=%s name=%s by=%s", grant ? "op-granted" : "op-revoked", license.c_str(), name.c_str(),
         byActor == 0 ? "console" : ("actor:" + std::to_string(byActor)).c_str());
    // The speed buttons come and go with the right.
    SendSpeedStatus();
    const std::string who = byName.empty() ? "The server" : byName;
    for (const uint16_t actor : told) {
        SendChatTo(actor, grant        ? who + " made you an admin."
                          : configured ? who + " took back your op. You are still an admin through server.conf."
                                       : who + " took your admin rights away.");
    }
    done = name + (grant ? " is now an admin." : configured ? " is still an admin through add_principal." : " is no longer an admin.");
    return true;
}

bool Server::SetServerSpeed(int32_t speed, const std::string& by, const std::string& name, std::string& error) {
    if (!IsRoomSpeed(speed)) {
        error = "speed needs " + RoomSpeedChoices();
        return false;
    }
    error = SpeedRefusal(speed);
    if (!error.empty()) {
        return false;
    }
    const bool wasPaused = roomSpeed_.speed == 0;
    const std::string setter = name.empty() ? "the " + by : name;
    if (hasTransfer_) {
        error = "a player is joining; set the speed again in a moment";
        return false;
    }
    if (HasReadyHost()) {
        if (!ApplyResourceSpeed("", speed, setter)) {
            error = "the speed could not be sent";
            return false;
        }
    } else {
        StoreRoomSpeed(speed, setter);
    }
    Logf("event=server-speed speed=%d by=%s", speed, by.c_str());
    const std::string who = name.empty() ? "" : " by " + name;
    if (speed == 0) {
        SendChat(0, "Game paused" + who + ". An admin can resume it.");
    } else {
        SendChat(0, (wasPaused ? "Game resumed at " : "Game speed set to ") + std::to_string(speed) + "x" + who + ".");
    }
    return true;
}

bool Server::RunPlayerCommand(uint16_t actor, const std::string& line) {
    const std::string verb = line.substr(0, line.find(' '));
    const bool help = verb == "help";
    if (!help && FindBuiltInCommand(verb) == nullptr) {
        return false;
    }
    const std::vector<CommandInfo> resourceCommands = help ? resources_.Commands() : std::vector<CommandInfo>();
    if (std::any_of(resourceCommands.begin(), resourceCommands.end(),
                    [](const CommandInfo& command) { return command.name == "help"; })) {
        return false; // The server's own resource answers it.
    }
    std::string name;
    std::vector<std::string> identifiers;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state != SessionState::Disconnected && !client.rejected && record->actorId == actor) {
            name = client.displayName;
            identifiers = client.identifiers;
        }
    }
    if (help) {
        std::vector<std::string> entries;
        for (const CommandInfo& command : resourceCommands) {
            if (FindBuiltInCommand(command.name) == nullptr &&
                (!command.restricted || access_.IsAllowed(identifiers, "command." + command.name))) {
                entries.push_back(HelpEntry(command.name, "", command.description));
            }
        }
        for (const BuiltInCommand& command : BuiltInCommands()) {
            if (access_.IsAllowed(identifiers, std::string("command.") + command.verb)) {
                entries.push_back(HelpEntry(command.verb, command.arguments, command.description));
            }
        }
        for (const std::string& text : HelpLines(entries, ParseHelpRequest(line))) {
            SendChatTo(actor, text);
        }
        return true;
    }
    if (!access_.IsAllowed(identifiers, "command." + verb)) {
        Logf("event=player-command actor=%u name=%s result=denied", actor, verb.c_str());
        SendChatTo(actor, "You are not allowed to use /" + verb + ".");
        return true;
    }
    const std::string by = "actor:" + std::to_string(actor);
    OperatorCommand command;
    std::string error;
    std::string done;
    bool ok = ParseOperatorCommand(line, command, error);
    if (ok) {
        switch (command.kind) {
        case OperatorCommandKind::Speed:
            ok = SetServerSpeed(command.speed, by, name, error);
            break;
        case OperatorCommandKind::Say:
            SendChat(0, command.text);
            break;
        case OperatorCommandKind::Kick:
        case OperatorCommandKind::Ban: {
            const bool ban = command.kind == OperatorCommandKind::Ban;
            if (!command.identifier.empty()) {
                ok = BanIdentifier(command.identifier, command.text, by, error);
                done = "Banned " + command.identifier + ".";
                break;
            }
            ok = RemovePlayer(command.actor, command.text, ban, by, error);
            done = std::string(ban ? "Banned" : "Kicked") + " player " + std::to_string(command.actor) + ".";
            break;
        }
        case OperatorCommandKind::Unban:
            ok = Unban(command.text);
            error = command.text + " is not banned";
            done = "Unbanned " + command.text + ".";
            break;
        case OperatorCommandKind::Op:
        case OperatorCommandKind::Deop:
            ok = SetOp(command.text, command.kind == OperatorCommandKind::Op, actor, name, done, error);
            break;
        case OperatorCommandKind::Checkpoint:
            RequestCheckpoint("admin");
            done = "Checkpoint requested.";
            break;
        case OperatorCommandKind::WorldReset:
        case OperatorCommandKind::WorldLoad:
        case OperatorCommandKind::WorldMap:
            ok = AnnounceWorldReset(by, name, command.kind == OperatorCommandKind::WorldReset ? std::string() : command.text,
                                    command.kind == OperatorCommandKind::WorldMap, error);
            break;
        case OperatorCommandKind::WorldList: {
            for (const std::string& prison : PrisonNames()) {
                done += (done.empty() ? "Prisons on the server: " : ", ") + prison;
            }
            if (done.empty()) {
                done = "The server's worlds folder has no prison to load.";
            } else if (done.size() > 200) {
                done = done.substr(0, 197) + "...";
            }
            break;
        }
        case OperatorCommandKind::Start:
            ok = resources_.Start(command.resource, error);
            done = "Started " + command.resource + ".";
            break;
        case OperatorCommandKind::Stop:
            ok = resources_.Stop(command.resource, error);
            done = "Stopped " + command.resource + ".";
            break;
        case OperatorCommandKind::Restart:
            ok = resources_.Restart(command.resource, error);
            done = "Restarted " + command.resource + ". " + kRestartNote;
            break;
        case OperatorCommandKind::RestartServer:
            ok = false;
            error = "/restart needs the name of a resource. Only the console and the admin panel restart the server.";
            break;
        default:
            ok = false;
            error = "/" + verb + " is not available in game";
            break;
        }
    }
    if (ok) {
        Logf("event=player-command actor=%u name=%s result=ok", actor, verb.c_str());
        if (!done.empty()) {
            SendChatTo(actor, done);
        }
    } else {
        Logf("event=player-command actor=%u name=%s result=error error=%s", actor, verb.c_str(), error.c_str());
        SendChatTo(actor, error);
    }
    return true;
}

void Server::LogPlayers() {
    const std::vector<PresencePlayer> players = Roster();
    Logf("event=players count=%zu", players.size());
    for (const PresencePlayer& player : players) {
        std::string identifiers;
        if (const std::vector<std::string>* list = IdentifiersOf(player.actorId)) {
            for (const std::string& identifier : *list) {
                identifiers += (identifiers.empty() ? "" : ",") + identifier;
            }
        }
        Logf("event=player actor=%u role=%s ready=%d name=%s identifiers=%s", player.actorId, RoleText(player.role),
             player.ready ? 1 : 0, player.name.c_str(), identifiers.empty() ? "none" : identifiers.c_str());
    }
    // Addresses go to this window only, never to the log file or the panel's log.
    for (const PresencePlayer& player : players) {
        const std::string address = AddressOf(player.actorId);
        std::cout << "  player " << player.actorId << " address " << (address.empty() ? "unknown" : address)
                  << " (shown here only, not logged)\n";
    }
    std::cout.flush();
}

std::string Server::AddressOf(uint16_t actor) const {
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state != SessionState::Disconnected && record->actorId == actor && !client.rejected) {
            return client.address;
        }
    }
    return {};
}

const std::vector<std::string>* Server::IdentifiersOf(uint16_t actor) const {
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state != SessionState::Disconnected && record->actorId == actor && !client.rejected) {
            return &client.identifiers;
        }
    }
    return nullptr;
}

bool Server::RemovePlayer(uint16_t actor, const std::string& reason, bool ban, const std::string& by,
                          std::string& error) {
    for (auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (!record || record->state == SessionState::Disconnected || record->actorId != actor || client.rejected) {
            continue;
        }
        if (ban) {
            if (client.identifiers.empty()) {
                error = "player " + std::to_string(actor) + " has no identifier to ban";
                return false;
            }
            if (!AddBans(client.identifiers, reason, by, error)) {
                return false;
            }
        }
        Logf("event=player-removed actor=%u name=%s by=%s ban=%d reason=%s", actor, client.displayName.c_str(),
             by.c_str(), ban ? 1 : 0, reason.c_str());
        Reject(client, ban ? DisconnectReason::Banned : DisconnectReason::Kicked,
               (ban ? "banned: " : "kicked: ") + reason);
        return true;
    }
    error = "no player " + std::to_string(actor);
    return false;
}

bool Server::AddBans(const std::vector<std::string>& identifiers, const std::string& reason, const std::string& by,
                     std::string& error) {
    const uint64_t now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
    for (const std::string& identifier : identifiers) {
        if (!bans_.Add(identifier, now, reason, error)) {
            return false;
        }
        Logf("event=banned identifier=%s by=%s reason=%s", identifier.c_str(), by.c_str(), reason.c_str());
    }
    std::string saveError;
    if (!bans_.Save(saveError)) {
        Logf("event=bans-save-failed error=%s", saveError.c_str());
    }
    return true;
}

bool Server::BanIdentifier(const std::string& identifier, const std::string& reason, const std::string& by,
                           std::string& error) {
    if (!AddBans({identifier}, reason, by, error)) {
        return false;
    }
    for (auto& [id, client] : clients_) {
        const bool has = client.ipIdentifier == identifier ||
                         std::find(client.identifiers.begin(), client.identifiers.end(), identifier) !=
                             client.identifiers.end();
        if (has && !client.rejected) {
            Reject(client, DisconnectReason::Banned, "banned: " + reason);
        }
    }
    return true;
}

namespace {

// Where the game keeps the identity key of the Windows user who runs this
// server; empty on a system without that place.
std::filesystem::path OwnPlayerKeyPath() {
#ifdef _WIN32
    wchar_t* value = nullptr;
    size_t length = 0;
    std::filesystem::path path;
    if (_wdupenv_s(&value, &length, L"LOCALAPPDATA") == 0 && value != nullptr && length > 1) {
        path = std::filesystem::path(value) / L"PrisonMP" / L"identity.key";
    }
    free(value);
    return path;
#else
    return {};
#endif
}

} // namespace

bool Server::LoadAccess() {
    std::array<uint8_t, 32> secret{};
    std::string error;
    if (!LoadOrCreateSecret(command_.config.identityPath, secret, error)) {
        Logf("error=server-identity detail=%s", error.c_str());
        return false;
    }
    std::copy(secret.begin(), secret.end(), serverId_.begin());
    if (!LoadOrCreateSecret(command_.config.ipKeyPath, ipKey_, error)) {
        Logf("error=ip-key detail=%s", error.c_str());
        return false;
    }
    for (const AceCommand& command : command_.config.aceCommands) {
        if (!access_.Apply(command, error)) {
            Logf("error=permissions detail=%s", error.c_str());
            return false;
        }
    }
    if (!bans_.Load(command_.config.bansPath, error)) {
        Logf("error=bans detail=%s", error.c_str());
        return false;
    }
    const std::filesystem::path opsPath = command_.config.opsPath.empty()
                                              ? std::filesystem::path(command_.config.bansPath).parent_path() / "ops.txt"
                                              : std::filesystem::path(command_.config.opsPath);
    if (!ops_.Load(opsPath, error)) {
        Logf("error=ops detail=%s", error.c_str());
        return false;
    }
    for (const auto& [license, entry] : ops_.Entries()) {
        access_.Grant(license);
    }
    if (command_.config.hostAdmin) {
        const std::filesystem::path keyPath = command_.config.hostKeyPath.empty()
                                                  ? OwnPlayerKeyPath()
                                                  : std::filesystem::path(command_.config.hostKeyPath);
        std::string problem = "this system has no player key; name one with host_key_path=";
        const std::string license = keyPath.empty() ? std::string() : LicenseOfKeyFile(keyPath, serverId_, problem);
        if (license.empty()) {
            // The server runs all the same; its owner has the console.
            Logf("event=host-admin state=off reason=%s", problem.c_str());
        } else {
            // An admin group nobody wrote a rule for gets every command, as
            // the line the docs name would give it. A group with rules of
            // its own, a deny alone too, is left as its owner made it.
            const bool rule = !access_.GroupHasRules(kAdminGroup);
            AceCommand link{AceCommand::Kind::AddPrincipal, "identifier." + license, kAdminGroup, true};
            AceCommand allow{AceCommand::Kind::AddAce, kAdminGroup, "command", true};
            if (!access_.Apply(link, error) || (rule && !access_.Apply(allow, error))) {
                Logf("error=permissions detail=%s", error.c_str());
                return false;
            }
            hostLicense_ = license;
            Logf("event=host-admin state=on identifier=%s admin-rule=%s%s", license.c_str(), rule ? "added" : "kept",
                 access_.GroupAllowsAnything(kAdminGroup) ? "" : " note=group.admin-allows-nothing");
        }
    }
    Logf("event=access identity=%s rules=%zu bans=%zu bans-path=%s ops=%zu ops-path=%s",
         command_.config.identityPath.c_str(), access_.Describe().size(), bans_.Entries().size(),
         command_.config.bansPath.c_str(), ops_.Entries().size(), opsPath.u8string().c_str());
    return true;
}

std::vector<uint16_t> Server::ReadyActors() const {
    std::vector<uint16_t> actors;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state == SessionState::Ready) {
            actors.push_back(record->actorId);
        }
    }
    return actors;
}

void Server::SendToReadyClients(const ResourceEvent& event) {
    const std::vector<uint8_t> encoded = EncodeResourceEvent(event);
    if (encoded.empty()) {
        Logf("error=resource-event-encode resource=%s", event.resource.c_str());
        return;
    }
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->state == SessionState::Ready) {
            Send(client, Channel::Control, encoded, true);
        }
    }
}

bool Server::ApplyResourceSpeed(const std::string& resource, int32_t speed, const std::string& by) {
    if (hasTransfer_) {
        Logf("event=resource-speed-refused resource=%s reason=transfer-active", resource.c_str());
        return false;
    }
    if (const std::string refusal = SpeedRefusal(speed); !refusal.empty()) {
        Logf("event=resource-speed-refused resource=%s reason=older-game detail=%s", resource.c_str(), refusal.c_str());
        return false;
    }
    const ClientState* host = nullptr;
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record && record->role == StockRole::Host && record->state == SessionState::Ready) {
            host = &client;
            break;
        }
    }
    if (host == nullptr) {
        Logf("event=resource-speed-refused resource=%s reason=no-ready-host", resource.c_str());
        return false;
    }
    ResourceEvent control;
    control.resource = resource;
    control.kind = ResourceEventKind::Custom;
    control.name = kResourceSpeedControlName;
    control.value.type = ScriptValueType::Integer;
    control.value.integerValue = speed;
    const std::vector<uint8_t> encoded = EncodeResourceEvent(control);
    Send(*host, Channel::Control, encoded, true);
    for (const auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (&client != host && record && record->state == SessionState::Ready) {
            Send(client, Channel::Control, encoded, true);
        }
    }
    Logf("event=resource-speed-sent resource=%s speed=%d", resource.c_str(), speed);
    StoreRoomSpeed(speed, by);
    return true;
}

// A request made while a snapshot or checkpoint transfer runs waits for the
// transfer to end (the simulator is paused and serializing), then goes out
// in order; the answer then comes as for any other request.
bool Server::RequestSimulatorEval(const std::string& resource, const std::string& source,
                                  const std::string& resultEvent) {
    const char* refusal = nullptr;
    ScriptEvent request;
    if (!world_.Loaded()) {
        refusal = "no-world";
    } else if (!HasReadyHost() || clients_.find(registry_.HostTransport()) == clients_.end()) {
        refusal = "no-ready-simulator";
    } else if (simulatorEvals_.size() + waitingSimulatorEvals_.size() >= kMaxPendingSimulatorEvals) {
        refusal = "too-many-pending";
    } else if (!MakeSimulatorEval(nextSimulatorEvalId_, source, request) || EncodeScriptEvent(request).empty()) {
        refusal = "invalid-source";
    }
    if (refusal != nullptr) {
        Logf("event=simulator-eval-refused resource=%s reason=%s", resource.c_str(), refusal);
        return false;
    }
    if (hasTransfer_ || !waitingSimulatorEvals_.empty()) {
        waitingSimulatorEvals_.push_back(
            WaitingSimulatorEval{resource, source, resultEvent, CurrentTimeMs() + kSimulatorEvalTransferWaitMs});
        Logf("event=simulator-eval-deferred resource=%s reason=transfer-active waiting=%zu", resource.c_str(),
             waitingSimulatorEvals_.size());
        return true;
    }
    SendSimulatorEval(resource, source, resultEvent);
    return true;
}

void Server::SendSimulatorEval(const std::string& resource, const std::string& source,
                               const std::string& resultEvent) {
    const auto hostIt = clients_.find(registry_.HostTransport());
    const uint32_t id = nextSimulatorEvalId_;
    ScriptEvent request;
    MakeSimulatorEval(id, source, request);
    nextSimulatorEvalId_ = nextSimulatorEvalId_ == UINT32_MAX ? 1 : nextSimulatorEvalId_ + 1;
    Send(hostIt->second, Channel::Control, EncodeScriptEvent(request), true);
    simulatorEvals_.push_back(
        PendingSimulatorEval{id, resource, resultEvent, hostIt->first, CurrentTimeMs() + kSimulatorEvalTimeoutMs});
    Logf("event=simulator-eval-sent resource=%s id=%u transport=%u bytes=%zu", resource.c_str(), id, hostIt->first,
         source.size());
}

// Sends the requests that waited for a transfer once none runs; a request
// fails when its wait ran out or the simulator is gone.
void Server::SendWaitingSimulatorEvals(uint64_t now) {
    while (!waitingSimulatorEvals_.empty()) {
        const WaitingSimulatorEval waiting = waitingSimulatorEvals_.front();
        const char* reason = nullptr;
        if (now >= waiting.deadlineMs) {
            reason = "timed out waiting for a world transfer";
        } else if (hasTransfer_) {
            return;
        } else if (!world_.Loaded() || !HasReadyHost() || clients_.find(registry_.HostTransport()) == clients_.end()) {
            reason = "simulator left";
        }
        waitingSimulatorEvals_.pop_front();
        if (reason == nullptr) {
            SendSimulatorEval(waiting.resource, waiting.source, waiting.resultEvent);
            continue;
        }
        Logf("event=simulator-eval-failed resource=%s id=0 reason=%s", waiting.resource.c_str(), reason);
        ScriptValue ok;
        ok.type = ScriptValueType::Bool;
        ok.boolValue = false;
        resources_.OnSimulatorResult(waiting.resultEvent, {ok, ScriptString(reason)});
    }
}

void Server::OnSimulatorGameEvent(ClientState& client, const ScriptEvent& event) {
    std::string name;
    std::vector<ScriptValue> values;
    if (!ParseSimulatorGameEvent(event, name, values)) {
        Reject(client, DisconnectReason::Malformed, "invalid simulator game event");
        return;
    }
    const uint16_t transport = IdFor(client);
    if (!HasReadyHost() || registry_.HostTransport() != transport) {
        Logf("event=simulator-game-event-dropped transport=%u name=%s reason=not-simulator", transport, name.c_str());
        return;
    }
    if (!client.simulatorEvents.Take(1, kMaxSimulatorGameEventsPerSecond, kMaxSimulatorGameEventsPerSecond,
                                     CurrentTimeMs())) {
        Logf("event=simulator-game-event-dropped transport=%u name=%s reason=rate", transport, name.c_str());
        return;
    }
    Logf("event=simulator-game-event name=%s values=%zu", name.c_str(), values.size());
    resources_.OnGameEvent(name, values);
}

void Server::OnSimulatorResult(ClientState& client, const ScriptEvent& event) {
    uint32_t id = 0;
    std::vector<ScriptValue> args;
    const uint16_t transport = IdFor(client);
    if (!ParseSimulatorResult(event, id, args)) {
        Reject(client, DisconnectReason::Malformed, "invalid simulator result");
        return;
    }
    const auto it = std::find_if(simulatorEvals_.begin(), simulatorEvals_.end(), [&](const PendingSimulatorEval& p) {
        return p.id == id && p.transport == transport;
    });
    if (it == simulatorEvals_.end()) {
        Logf("event=simulator-result-dropped transport=%u id=%u reason=not-pending", transport, id);
        return;
    }
    const PendingSimulatorEval pending = *it;
    simulatorEvals_.erase(it);
    Logf("event=simulator-result resource=%s id=%u ok=%d values=%zu", pending.resource.c_str(), id,
         args[0].boolValue ? 1 : 0, args.size() - 1);
    resources_.OnSimulatorResult(pending.resultEvent, args);
}

// A request fails when its answer is late or the game it went to is no
// longer the ready simulator (left, lost or replaced).
void Server::ExpireSimulatorEvals(uint64_t now) {
    std::vector<std::pair<PendingSimulatorEval, const char*>> failed;
    for (auto it = simulatorEvals_.begin(); it != simulatorEvals_.end();) {
        const char* reason = nullptr;
        if (now >= it->deadlineMs) {
            reason = "timed out";
        } else if (registry_.HostTransport() != it->transport || !HasReadyHost()) {
            reason = "simulator left";
        }
        if (reason == nullptr) {
            ++it;
            continue;
        }
        failed.emplace_back(*it, reason);
        it = simulatorEvals_.erase(it);
    }
    for (const auto& [pending, reason] : failed) {
        Logf("event=simulator-eval-failed resource=%s id=%u reason=%s", pending.resource.c_str(), pending.id,
             reason);
        ScriptValue ok;
        ok.type = ScriptValueType::Bool;
        ok.boolValue = false;
        resources_.OnSimulatorResult(pending.resultEvent, {ok, ScriptString(reason)});
    }
}

// The authority's own speed controls go nowhere, so whatever speed its game
// had (a player-hosted prison may even be paused) is replaced by the
// server's speed the moment it becomes the ready authority.
void Server::SendServerSpeed(ClientState& authority) {
    ResourceEvent control;
    control.kind = ResourceEventKind::Custom;
    control.name = kResourceSpeedControlName;
    control.value.type = ScriptValueType::Integer;
    control.value.integerValue = roomSpeed_.speed;
    Send(authority, Channel::Control, EncodeResourceEvent(control), true);
    Logf("event=server-speed-sent transport=%u speed=%d", IdFor(authority), roomSpeed_.speed);
}

void Server::Shutdown() {
    if (!host_) {
        return;
    }
    // Notify session identity first, then the transport disconnect. enet
    // clears a peer's unsent queues when disconnecting, so everything must
    // be flushed to the wire before any disconnect command is queued.
    for (auto& [id, client] : clients_) {
        const SessionRecord* record = SessionFor(client);
        if (record) {
            SessionEnded ended;
            ended.sessionId = record->sessionId;
            ended.actorId = record->actorId;
            ended.reason = DisconnectReason::ServerShutdown;
            Send(client, Channel::Control, EncodeSessionEnded(ended), true);
        }
    }
    for (auto& [id, client] : clients_) {
        Disconnect disconnect;
        disconnect.clientId = id;
        disconnect.reason = DisconnectReason::ServerShutdown;
        disconnect.message = "server shutdown";
        Send(client, Channel::Control, EncodeDisconnect(disconnect), true);
    }
    enet_host_flush(host_);
    // Bounded delivery window: give the notifications a head start so the
    // disconnect commands below cannot overtake them.
    const uint64_t notifyDeadline = CurrentTimeMs() + 300;
    ENetEvent event;
    while (CurrentTimeMs() < notifyDeadline && enet_host_service(host_, &event, 10) > 0) {
        if (event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
    }
    for (auto& [id, client] : clients_) {
        enet_peer_disconnect(client.peer, 0);
    }
    enet_host_flush(host_);
    const uint64_t deadline = CurrentTimeMs() + 250;
    while (CurrentTimeMs() < deadline && enet_host_service(host_, &event, 5) > 0) {
        if (event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
    }
    enet_host_destroy(host_);
    host_ = nullptr;
    clients_.clear();
    peerToId_.clear();
}

} // namespace prisonmp
