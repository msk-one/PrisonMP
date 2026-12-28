#include "game_session.h"

#include "prisonmp/chat.h"
#include "prisonmp/client_options.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <charconv>
#include <cstring>
#include <map>
#include <utility>

namespace prisonmp {
namespace {

constexpr uint8_t kControlMagic[4] = {'P', 'M', 'P', 'C'};

void PutU8(std::vector<uint8_t>& out, uint8_t value) {
    out.push_back(value);
}

void PutU16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

void PutU32(std::vector<uint8_t>& out, uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<uint8_t>((value >> shift) & 0xFF));
    }
}

void PutU64(std::vector<uint8_t>& out, uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8) {
        out.push_back(static_cast<uint8_t>((value >> shift) & 0xFF));
    }
}

class Cursor {
public:
    Cursor(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    bool U8(uint8_t& value) {
        if (offset_ + 1 > size_) {
            return false;
        }
        value = data_[offset_];
        offset_ += 1;
        return true;
    }

    bool U16(uint16_t& value) {
        if (offset_ + 2 > size_) {
            return false;
        }
        value = static_cast<uint16_t>(data_[offset_]) |
                static_cast<uint16_t>(static_cast<uint16_t>(data_[offset_ + 1]) << 8);
        offset_ += 2;
        return true;
    }

    bool U32(uint32_t& value) {
        if (offset_ + 4 > size_) {
            return false;
        }
        value = 0;
        for (unsigned i = 0; i < 4; ++i) {
            value |= static_cast<uint32_t>(data_[offset_ + i]) << (i * 8);
        }
        offset_ += 4;
        return true;
    }

    bool U64(uint64_t& value) {
        if (offset_ + 8 > size_) {
            return false;
        }
        value = 0;
        for (unsigned i = 0; i < 8; ++i) {
            value |= static_cast<uint64_t>(data_[offset_ + i]) << (i * 8);
        }
        offset_ += 8;
        return true;
    }

    bool Finish() const { return offset_ == size_; }

    bool Skip(size_t count) {
        if (offset_ + count > size_) {
            return false;
        }
        offset_ += count;
        return true;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t offset_ = 0;
};

bool IsKnownReason(uint16_t value) {
    return value <= static_cast<uint16_t>(DisconnectReason::MissingDlc);
}

const char* SessionFailureText(DisconnectReason reason) {
    switch (reason) {
    case DisconnectReason::Timeout:
        return "session failed: timeout";
    case DisconnectReason::ServerShutdown:
        return "session failed: server-shutdown";
    case DisconnectReason::InvalidSession:
        return "session failed: invalid-session";
    case DisconnectReason::ServerFull:
        return "session failed: server-full";
    case DisconnectReason::HostConflict:
        return "session failed: host-conflict";
    case DisconnectReason::HostUnavailable:
        return "session failed: host-unavailable";
    case DisconnectReason::SnapshotMismatch:
        return "session failed: snapshot-mismatch";
    case DisconnectReason::ResourceMismatch:
        return "session failed: resource-mismatch";
    case DisconnectReason::PermissionDenied:
        return "session failed: permission-denied";
    case DisconnectReason::Aborted:
        return "session failed: aborted";
    case DisconnectReason::AuthFailed:
        return "session failed: auth-failed";
    case DisconnectReason::SimulatorChanged:
        return "session failed: simulator-changed";
    case DisconnectReason::ModMismatch:
        return "session failed: mod-mismatch";
    case DisconnectReason::Kicked:
        return "session failed: kicked";
    case DisconnectReason::Banned:
        return "session failed: banned";
    case DisconnectReason::MissingDlc:
        return "session failed: missing-dlc";
    case DisconnectReason::Malformed:
        return "session failed: malformed-response";
    default:
        return "session failed";
    }
}

} // namespace

bool ParseStandaloneOptions(const std::vector<std::string>& args, StandaloneOptions& out, std::string& error) {
    out = StandaloneOptions{};
    error.clear();

    bool seenConnect = false;
    bool seenReconnect = false;
    bool seenPassword = false;
    bool seenName = false;
    bool seenSteamId = false;
    bool seenLauncher = false;
    bool seenPackage = false;
    std::string connectValue;
    std::string passwordValue;

    for (const auto& arg : args) {
        if (arg.rfind("--prisonmp-", 0) != 0) {
            continue;
        }
        if (arg == "--prisonmp-host") {
            error = "--prisonmp-host is no longer supported (use --prisonmp-connect=HOST:PORT)";
            return false;
        } else if (arg.rfind("--prisonmp-connect=", 0) == 0) {
            if (seenConnect) {
                error = "duplicate --prisonmp-connect";
                return false;
            }
            seenConnect = true;
            connectValue = arg.substr(std::string("--prisonmp-connect=").size());
        } else if (arg == "--prisonmp-stock-compat") {
            error = "--prisonmp-stock-compat is no longer supported";
            return false;
        } else if (arg == "--prisonmp-reconnect-test") {
            if (seenReconnect) {
                error = "duplicate --prisonmp-reconnect-test";
                return false;
            }
            seenReconnect = true;
        } else if (arg.rfind("--prisonmp-password=", 0) == 0) {
            if (seenPassword) {
                error = "duplicate --prisonmp-password";
                return false;
            }
            seenPassword = true;
            passwordValue = arg.substr(std::string("--prisonmp-password=").size());
        } else if (arg.rfind("--prisonmp-host-key=", 0) == 0) {
            error = "--prisonmp-host-key is no longer supported";
            return false;
        } else if (arg.rfind("--prisonmp-name=", 0) == 0) {
            if (seenName) {
                error = "duplicate --prisonmp-name";
                return false;
            }
            seenName = true;
            out.playerName = CleanPlayerName(arg.substr(std::string("--prisonmp-name=").size()));
        } else if (arg.rfind("--prisonmp-steamid=", 0) == 0) {
            if (seenSteamId) {
                error = "duplicate --prisonmp-steamid";
                return false;
            }
            seenSteamId = true;
            const std::string value = arg.substr(std::string("--prisonmp-steamid=").size());
            if (!value.empty() && value.size() <= 20 && value[0] != '0' &&
                std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                errno = 0;
                const unsigned long long parsed = std::strtoull(value.c_str(), nullptr, 10);
                out.steamId = errno == 0 ? static_cast<uint64_t>(parsed) : 0;
            }
        } else if (arg.rfind("--prisonmp-launcher=", 0) == 0) {
            if (seenLauncher) {
                error = "duplicate --prisonmp-launcher";
                return false;
            }
            seenLauncher = true;
            const std::string value = arg.substr(std::string("--prisonmp-launcher=").size());
            out.launcherRelease = IsReleaseText(value) ? value : std::string();
        } else if (arg.rfind("--prisonmp-package=", 0) == 0) {
            if (seenPackage) {
                error = "duplicate --prisonmp-package";
                return false;
            }
            seenPackage = true;
            const std::string value = arg.substr(std::string("--prisonmp-package=").size());
            out.package = value == PackageKindName(PackageKind::Installer) ? PackageKind::Installer
                          : value == PackageKindName(PackageKind::Zip)     ? PackageKind::Zip
                                                                           : PackageKind::Unknown;
        } else {
            error = "unknown argument: " + arg;
            return false;
        }
    }

    if (seenReconnect && !seenConnect) {
        error = "--prisonmp-reconnect-test requires --prisonmp-connect";
        return false;
    }
    if (seenPassword && (passwordValue.empty() || passwordValue.size() > kMaxJoinSecretBytes)) {
        error = "--prisonmp-password takes 1-64 characters";
        return false;
    }
    if (seenPassword && !seenConnect) {
        error = "--prisonmp-password requires --prisonmp-connect";
        return false;
    }
    if (seenConnect) {
        std::string host;
        uint16_t port = 0;
        if (!ParseClientEndpoint(connectValue, host, port)) {
            error = "invalid --prisonmp-connect endpoint (expected HOST:PORT)";
            return false;
        }
        out.mode = StandaloneMode::Connect;
        out.host = std::move(host);
        out.port = port;
    }
    out.reconnectTest = seenReconnect;
    out.joinPassword = std::move(passwordValue);
    return true;
}

bool ProxyIniArguments(std::string_view text, std::vector<std::string>& out, std::string& error) {
    out.clear();
    error.clear();
    const auto trim = [](std::string_view value) {
        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
            value.remove_prefix(1);
        }
        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
            value.remove_suffix(1);
        }
        return value;
    };
    std::map<std::string, std::string> values;
    size_t lineNumber = 0;
    while (!text.empty()) {
        const size_t newline = text.find('\n');
        const std::string_view line = trim(text.substr(0, newline));
        text = newline == std::string_view::npos ? std::string_view() : text.substr(newline + 1);
        ++lineNumber;
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "prisonmp.ini line " + std::to_string(lineNumber) + ": ";
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            error = where + "expected key=value";
            return false;
        }
        const std::string key(trim(line.substr(0, equals)));
        if (key != "mode" && key != "server" && key != "password" && key != "name") {
            error = where + "unknown key '" + key + "'";
            return false;
        }
        if (!values.emplace(key, std::string(trim(line.substr(equals + 1)))).second) {
            error = where + "duplicate key '" + key + "'";
            return false;
        }
    }
    const auto mode = values.find("mode");
    if (mode == values.end()) {
        if (!values.empty()) {
            error = "prisonmp.ini needs mode=connect or mode=off";
            return false;
        }
        return true;
    }
    if (mode->second == "off") {
        return true;
    }
    const auto server = values.find("server");
    if (mode->second == "host") {
        error = "prisonmp.ini: mode=host is no longer supported (use mode=connect with server=HOST:PORT)";
        return false;
    }
    if (mode->second == "connect") {
        if (server == values.end()) {
            error = "prisonmp.ini: mode=connect needs server=HOST:PORT";
            return false;
        }
        out.push_back("--prisonmp-connect=" + server->second);
    } else {
        error = "prisonmp.ini: unknown mode '" + mode->second + "' (expected connect or off)";
        return false;
    }
    // An open server has no password, so an empty one is none.
    if (const auto password = values.find("password"); password != values.end() && !password->second.empty()) {
        out.push_back("--prisonmp-password=" + password->second);
    }
    if (const auto name = values.find("name"); name != values.end()) {
        out.push_back("--prisonmp-name=" + name->second);
    }
    return true;
}

bool EncodeControlMessage(const ControlMessage& message, std::vector<uint8_t>& out) {
    out.clear();
    out.reserve(32);
    out.insert(out.end(), std::begin(kControlMagic), std::end(kControlMagic));
    PutU8(out, static_cast<uint8_t>(message.kind));
    switch (message.kind) {
    case ControlKind::BeginManagedJoin:
        break;
    case ControlKind::ConfirmSpeed:
        break;
    case ControlKind::TransportDropped:
        PutU32(out, message.transport);
        break;
    case ControlKind::ApplyJoinerSpeed:
        if (message.speed < 0 || message.speed > kMaxStockGameSpeed) {
            return false;
        }
        PutU32(out, static_cast<uint32_t>(message.speed));
        break;
    case ControlKind::SessionAccepted:
        PutU64(out, message.sessionId);
        PutU32(out, message.requestNonce);
        PutU16(out, message.actorId);
        PutU8(out, static_cast<uint8_t>(message.role));
        PutU64(out, message.reconnectToken);
        break;
    case ControlKind::SessionEnded:
        PutU64(out, message.sessionId);
        PutU16(out, message.actorId);
        PutU16(out, static_cast<uint16_t>(message.reason));
        break;
    case ControlKind::SessionRejected:
        PutU16(out, static_cast<uint16_t>(message.reason));
        break;
    case ControlKind::SnapshotControl: {
        const auto encoded = EncodeSnapshotControl(message.snapshot);
        if (encoded.empty()) {
            return false;
        }
        PutU32(out, static_cast<uint32_t>(encoded.size()));
        out.insert(out.end(), encoded.begin(), encoded.end());
        break;
    }
    }
    return out.size() <= kMaxControlPayloadBytes;
}

bool DecodeControlMessage(const uint8_t* data, size_t size, ControlMessage& out) {
    if (!data || size < 5 || std::memcmp(data, kControlMagic, sizeof(kControlMagic)) != 0) {
        return false;
    }
    Cursor cursor(data + sizeof(kControlMagic), size - sizeof(kControlMagic));
    uint8_t kindRaw = 0;
    if (!cursor.U8(kindRaw)) {
        return false;
    }
    const auto kind = static_cast<ControlKind>(kindRaw);
    ControlMessage decoded;
    decoded.kind = kind;
    switch (kind) {
    case ControlKind::BeginManagedJoin:
        break;
    case ControlKind::ConfirmSpeed:
        break;
    case ControlKind::TransportDropped:
        if (!cursor.U32(decoded.transport)) {
            return false;
        }
        break;
    case ControlKind::ApplyJoinerSpeed: {
        uint32_t speed = 0;
        if (!cursor.U32(speed) || speed > static_cast<uint32_t>(kMaxStockGameSpeed)) {
            return false;
        }
        decoded.speed = static_cast<int32_t>(speed);
        break;
    }
    case ControlKind::SessionAccepted: {
        uint8_t roleRaw = 0;
        if (!cursor.U64(decoded.sessionId) || !cursor.U32(decoded.requestNonce) ||
            !cursor.U16(decoded.actorId) || !cursor.U8(roleRaw) || !cursor.U64(decoded.reconnectToken)) {
            return false;
        }
        if (decoded.sessionId == 0 || decoded.actorId == 0 || decoded.actorId > kMaxActorId ||
            decoded.reconnectToken == 0) {
            return false;
        }
        if (roleRaw != static_cast<uint8_t>(StockRole::Host) &&
            roleRaw != static_cast<uint8_t>(StockRole::Client)) {
            return false;
        }
        decoded.role = static_cast<StockRole>(roleRaw);
        break;
    }
    case ControlKind::SessionEnded: {
        uint16_t reasonRaw = 0;
        if (!cursor.U64(decoded.sessionId) || !cursor.U16(decoded.actorId) || !cursor.U16(reasonRaw)) {
            return false;
        }
        if (decoded.actorId == 0 || decoded.actorId > kMaxActorId || !IsKnownReason(reasonRaw)) {
            return false;
        }
        decoded.reason = static_cast<DisconnectReason>(reasonRaw);
        break;
    }
    case ControlKind::SessionRejected: {
        uint16_t reasonRaw = 0;
        if (!cursor.U16(reasonRaw)) {
            return false;
        }
        if (!IsKnownReason(reasonRaw)) {
            return false;
        }
        decoded.reason = static_cast<DisconnectReason>(reasonRaw);
        break;
    }
    case ControlKind::SnapshotControl: {
        uint32_t payloadSize = 0;
        if (!cursor.U32(payloadSize) || payloadSize == 0 || payloadSize > kMaxControlPayloadBytes ||
            payloadSize > size - (sizeof(kControlMagic) + 1 + 4)) {
            return false;
        }
        const size_t used = sizeof(kControlMagic) + 1 + 4;
        if (!DecodeSnapshotControl(data + used, payloadSize, decoded.snapshot)) {
            return false;
        }
        cursor.Skip(payloadSize);
        break;
    }
    default:
        return false;
    }
    if (!cursor.Finish()) {
        return false;
    }
    out = decoded;
    return true;
}

bool ValidateSessionAccept(StockRole pendingRole, uint32_t pendingNonce, const ControlMessage& accepted) {
    if (accepted.kind != ControlKind::SessionAccepted) {
        return false;
    }
    if (pendingRole != StockRole::Host && pendingRole != StockRole::Client) {
        return false;
    }
    if (accepted.role != pendingRole || accepted.requestNonce != pendingNonce) {
        return false;
    }
    if (accepted.sessionId == 0 || accepted.actorId == 0 || accepted.actorId > kMaxActorId ||
        accepted.reconnectToken == 0) {
        return false;
    }
    return true;
}

bool SessionFailureRetries(DisconnectReason reason) {
    return reason == DisconnectReason::Timeout || reason == DisconnectReason::ServerShutdown ||
           reason == DisconnectReason::InvalidSession || reason == DisconnectReason::ServerFull;
}

bool EndsOwnSession(const AssignedIdentity& identity, uint64_t endedSessionId) {
    return identity.sessionId != 0 && identity.sessionId == endedSessionId;
}

bool ValidateStandaloneHelloAccepted(const HelloAccepted& accepted) {
    if (accepted.protocolVersion != kProtocolVersion) {
        return false;
    }
    if (accepted.buildId != kBuildId) {
        return false;
    }
    if (accepted.clientId == 0) {
        return false;
    }
    return true;
}

bool MaySubmitBeginManagedJoin(bool enetAccepted, bool managerCaptured, bool workerReady, bool alreadySubmitted) {
    return enetAccepted && managerCaptured && workerReady && !alreadySubmitted;
}

bool MaySendSessionTraffic(bool peerPresent, bool enetAccepted) {
    return peerPresent && enetAccepted;
}

bool MaySendChat(bool peerPresent, bool enetAccepted, SessionPhase phase, uint64_t sessionId) {
    return MaySendSessionTraffic(peerPresent, enetAccepted) && phase == SessionPhase::Joined && sessionId != 0;
}

int32_t StandaloneLocalPlayerNumber(bool forwardingBound, uint16_t actorId, bool authority,
                                    int32_t stockValue) {
    if (!forwardingBound || actorId == 0 || actorId > kMaxActorId) {
        return stockValue;
    }
    if (actorId == 1 && !authority) {
        return kSimulatorCandidatePlayerNumber;
    }
    return actorId;
}

const StockRoomView& StandaloneRoomView() {
    static const StockRoomView view = {{
        {"PrisonMP", 8, 15},
        {"PrisonMP", 8, 15},
        {"standalone", 10, 15},
    }};
    return view;
}

bool ShouldStartJoinerQueue(StockRole role, bool queueStarted) {
    return role == StockRole::Client && !queueStarted;
}

ForwardingDecision DecideStockForwarding(StockRole role, uint16_t actor, uint64_t sessionId, bool enetAccepted,
                                         SessionPhase phase) {
    if (role != StockRole::Host && role != StockRole::Client) {
        return ForwardingDecision::Drop;
    }
    if (actor == 0 || actor > kMaxActorId || sessionId == 0) {
        return ForwardingDecision::Drop;
    }
    if (!enetAccepted || phase != SessionPhase::Joined) {
        return ForwardingDecision::Drop;
    }
    return ForwardingDecision::Forward;
}

bool RefusesVersion(DisconnectReason reason, bool helloAccepted) {
    return !helloAccepted && (reason == DisconnectReason::ProtocolMismatch ||
                              reason == DisconnectReason::BuildMismatch || reason == DisconnectReason::Malformed);
}

bool RefusesForGood(DisconnectReason reason, bool helloAccepted) {
    return RefusesVersion(reason, helloAccepted) ||
           (!helloAccepted && (reason == DisconnectReason::Banned || reason == DisconnectReason::MissingDlc));
}

RefusalStep NextRefusalStep(SessionPhase phase, bool rejoining, bool joinReady) {
    if (phase == SessionPhase::AwaitingAccepted || rejoining) {
        return RefusalStep::Reject;
    }
    return phase == SessionPhase::Idle && joinReady ? RefusalStep::BeginAndReject : RefusalStep::Wait;
}

bool RefusesJoin(DisconnectReason reason) { return reason != DisconnectReason::Timeout; }

bool AdmitsRoomTraffic(SessionPhase phase) { return phase != SessionPhase::Idle; }

bool ReconnectTestSchedule::Arm(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (armed_) {
        return false;
    }
    armed_ = true;
    dueMs_ = nowMs + delayMs_;
    return true;
}

bool ReconnectTestSchedule::PollDue(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!armed_ || fired_ || nowMs < dueMs_) {
        return false;
    }
    fired_ = true;
    return true;
}

bool ReconnectTestSchedule::Armed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return armed_;
}

bool ReconnectTestSchedule::Fired() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return fired_;
}

bool IdleReconnectBackoff::PollDue(uint64_t nowMs, uint64_t maxDelayMs) {
    delayMs_ = std::min(delayMs_, maxDelayMs);
    if (!armed_) {
        armed_ = true;
        dueMs_ = nowMs + delayMs_;
        return false;
    }
    if (nowMs < dueMs_ && dueMs_ - nowMs <= maxDelayMs) {
        return false;
    }
    delayMs_ = std::min(delayMs_ * 2, maxDelayMs);
    dueMs_ = nowMs + delayMs_;
    return true;
}

void IdleReconnectBackoff::Reset() {
    armed_ = false;
    delayMs_ = kIdleReconnectFirstDelayMs;
}

GameSessionAdapter::GameSessionAdapter(GameRuntime& runtime, Dependencies dependencies)
    : runtime_(runtime), deps_(std::move(dependencies)) {
    if (!nonceGen_) {
        // Nonconstant per-process default: a per-instance xorshift seeded from
        // the adapter address (varies per process); tests inject their own.
        uint32_t state = 0x2C179AC1u ^ static_cast<uint32_t>(reinterpret_cast<uintptr_t>(this));
        if (state == 0) {
            state = 0x9E3779B9u;
        }
        nonceGen_ = [state]() mutable {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            return state;
        };
    }
}

GameSessionAdapter::Action GameSessionAdapter::EnterAwaitingLocked(StockRole role) {
    phase_ = SessionPhase::AwaitingAccepted;
    role_ = role;
    nonce_ = nonceGen_();
    requestDue_ = true;
    firstJoinRetries_ = 0;
    hostReadyDue_ = false;
    awaitingDeadlineArmed_ = false;
    timeoutFired_ = false;
    joinerWorldLoaded_ = false;
    autoReconnectAttempts_ = 0;
    autoReconnectDueArmed_ = false;
    stopped_ = false;
    return Action{};
}

GameSessionAdapter::Action GameSessionAdapter::FailLocked(DisconnectReason reason, bool keepToken) {
    // A game that is in the server's prison keeps it and waits for the player:
    // the stock failure popup says "failed to join" and leaves a dead world
    // behind. Another version also gets the popup, which says where to update,
    // and cannot rejoin.
    const bool inPrison = role_ == StockRole::Client && inRoom_ && !runtime_.ReconnectTestEnabled();
    const bool otherVersion =
        reason == DisconnectReason::ProtocolMismatch || reason == DisconnectReason::BuildMismatch;
    const bool keepsPrison = inPrison && !otherVersion;
    Action action;
    action.deliverFailure = !keepsPrison;
    action.failureReason = reason;
    action.reset = !keepsPrison;
    action.releaseAuthority = keepsPrison;
    action.clearIdentity = true;
    // The test-only reconnect runs exactly once: after reconnectUsed_ no
    // failure path (including server-driven SessionEnded) may keep the token
    // or re-arm the pending reconnect.
    action.keepToken = keepToken && !reconnectUsed_ && runtime_.Identity().reconnectToken != 0;
    reconnectPending_ = action.keepToken;
    autoReconnectAttempts_ = 0;
    autoReconnectDueArmed_ = false;
    phase_ = SessionPhase::Idle;
    requestDue_ = false;
    hostReadyDue_ = false;
    awaitingDeadlineArmed_ = false;
    inRoom_ = keepsPrison;
    stopped_ = inPrison;
    stoppedReason_ = reason;
    ClearRejoinLocked();
    return action;
}

bool GameSessionAdapter::BeginRejoinLocked(DisconnectReason reason, Action& action) {
    if (role_ != StockRole::Client || !inRoom_ || rejoinExpired_ || runtime_.ReconnectTestEnabled() ||
        !SessionFailureRetries(reason)) {
        return false;
    }
    // No failure callback and no stock reset: the game keeps its world, as
    // after a handover, and the next attempt runs the managed join whose
    // stock JoinRoom resets the manager's network state.
    rejoining_ = true;
    rejoinPending_ = true;
    rejoinDueArmed_ = false;
    rejoinReason_ = reason;
    phase_ = SessionPhase::Idle;
    requestDue_ = false;
    hostReadyDue_ = false;
    awaitingDeadlineArmed_ = false;
    timeoutFired_ = false;
    reconnectPending_ = false;
    autoReconnectAttempts_ = 0;
    autoReconnectDueArmed_ = false;
    action = Action{};
    action.clearIdentity = true;
    action.releaseAuthority = true;
    return true;
}

void GameSessionAdapter::ClearRejoinLocked() {
    if (rejoinBeginInFlight_) {
        rejoinBeginInFlight_ = false;
        dropNextBegin_ = true;
    }
    rejoining_ = false;
    rejoinPending_ = false;
    rejoinDueArmed_ = false;
    rejoinAttempts_ = 0;
    rejoinClockArmed_ = false;
    rejoinExpired_ = false;
    rejoinReason_ = DisconnectReason::None;
}

void GameSessionAdapter::Apply(const Action& action, DisconnectReason reason) {
    if (action.runManagedJoin && deps_.runManagedJoin) {
        deps_.runManagedJoin();
    }
    if (action.deliverFailure && deps_.deliverRoomResult) {
        deps_.deliverRoomResult(role_ == StockRole::Host, static_cast<int32_t>(reason),
                                SessionFailureText(reason));
    }
    if (action.reset && deps_.resetSessionState) {
        deps_.resetSessionState();
    }
    if (action.clearIdentity) {
        if (action.keepToken) {
            runtime_.ReleaseSessionKeepToken();
        } else {
            runtime_.ClearIdentity();
        }
    }
    if (action.releaseAuthority && deps_.releaseAuthority) {
        deps_.releaseAuthority();
    }
}

void GameSessionAdapter::OnBeginManagedJoin() {
    Action action;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        rejoinBeginInFlight_ = false;
        if (dropNextBegin_) {
            // The player left, or the session failed for good, after the
            // rejoin asked for this join.
            dropNextBegin_ = false;
            return;
        }
        if (phase_ != SessionPhase::Idle) {
            return;
        }
        action = EnterAwaitingLocked(StockRole::Client);
    }
    // Pending state exists before the join transition runs and before any
    // SessionRequest can leave the transport loop.
    action.runManagedJoin = true;
    Apply(action, DisconnectReason::None);
}

void GameSessionAdapter::OnUserHostingAction() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (phase_ != SessionPhase::Idle) {
            return;
        }
        EnterAwaitingLocked(StockRole::Host);
    }
}

void GameSessionAdapter::OnUserJoinAction() {
    // The stock join transition already ran (the manager join hook invoked
    // us); only the local pending state is missing here.
    std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ != SessionPhase::Idle) {
        return;
    }
    EnterAwaitingLocked(StockRole::Client);
}

void GameSessionAdapter::OnSessionAccepted(const ControlMessage& notice) {
    Action action;
    DisconnectReason failureReason = DisconnectReason::None;
    bool isHost = false;
    bool deliverSuccess = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (phase_ != SessionPhase::AwaitingAccepted) {
            return;
        }
        isHost = role_ == StockRole::Host;
        if (!ValidateSessionAccept(role_, nonce_, notice)) {
            // Fail before any local success; the failure is surfaced through
            // the verified error callback and a clear trace, never as success.
            failureReason = DisconnectReason::Malformed;
            action = FailLocked(failureReason, false);
        } else {
            runtime_.SetIdentity({notice.actorId, notice.sessionId, notice.reconnectToken});
            phase_ = SessionPhase::Joined;
            requestDue_ = false;
            deliverSuccess = true;
        }
    }
    if (deliverSuccess) {
        // Bind stock forwarding readiness before the stock callback runs:
        // the callback itself can emit stock RPCs (live: the joiner's
        // AuthoriseConnection id 5), which must be forwarded, not dropped to
        // stock Photon. Host readiness is still only claimable after the
        // callback returns (and the session is still joined).
        if (deps_.bindStandaloneForwarding) {
            deps_.bindStandaloneForwarding(runtime_.Identity(), isHost ? StockRole::Host
                                                                       : StockRole::Client);
        }
        if (deps_.deliverRoomResult) {
            deps_.deliverRoomResult(isHost, 0, "");
        }
        if (isHost) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (phase_ == SessionPhase::Joined) {
                hostReadyDue_ = true;
            }
        }
        return;
    }
    Apply(action, failureReason);
}

void GameSessionAdapter::OnSessionRejected(DisconnectReason reason) {
    Action action;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (phase_ == SessionPhase::AwaitingAccepted) {
            if (!BeginRejoinLocked(reason, action)) {
                action = FailLocked(reason, false);
            }
        } else if (phase_ == SessionPhase::Idle && rejoinPending_ && rejoinExpired_) {
            // The rejoin ran out of its window: the player is told what
            // ended the session, not that the last wait timed out.
            reason = rejoinReason_;
            action = FailLocked(reason, false);
        } else if (phase_ == SessionPhase::Idle && rejoinPending_ && !SessionFailureRetries(reason)) {
            // The server came back as one this game cannot join.
            action = FailLocked(reason, false);
        } else {
            return;
        }
    }
    Apply(action, reason);
}

void GameSessionAdapter::OnSessionEnded(const ControlMessage& notice) {
    Action action;
    DisconnectReason reason = notice.reason == DisconnectReason::None ? DisconnectReason::Aborted
                                                                      : notice.reason;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (phase_ != SessionPhase::Joined || notice.sessionId != runtime_.Identity().sessionId) {
            return;
        }
        if (reason == DisconnectReason::SimulatorChanged && role_ == StockRole::Client) {
            // The server keeps the world and this transport: join again in
            // place through the same managed join a fresh join runs. Its
            // stock JoinRoom resets the manager's network state (a promoted
            // former client that skipped it crashes in its first ServerTick,
            // 0x1C3910), and the new accept then
            // delivers the join callback, which sends AuthoriseConnection.
            runtime_.ClearIdentity();
            EnterAwaitingLocked(StockRole::Client);
            action.runManagedJoin = true;
            action.releaseAuthority = true;
        } else if (!BeginRejoinLocked(reason, action)) {
            action = FailLocked(reason, runtime_.ReconnectTestEnabled());
        }
    }
    Apply(action, reason);
}

void GameSessionAdapter::OnJoinerWorldLoaded() {
    std::lock_guard<std::mutex> lock(mutex_);
    joinerWorldLoaded_ = true;
    autoReconnectAttempts_ = 0;
    inRoom_ = true;
    stopped_ = false;
    ClearRejoinLocked();
}

bool GameSessionAdapter::KeepsSessionOnMapClose() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return role_ == StockRole::Client && phase_ != SessionPhase::Idle && !joinerWorldLoaded_;
}

bool GameSessionAdapter::OnUserLeave(StockLeaveSource source) {
    // In the explicit reconnect test, a stock Leave can fire on the game
    // thread after the schedule was armed but before the scheduled test
    // disconnect. Preserve the pending test state and token so the existing
    // timer-driven OnTransportDropped/PollReconnectTransport path still runs
    // exactly once. Normal abandonment (and any leave once the test reconnect
    // is done or in normal modes) still releases the identity here.
    if (source == StockLeaveSource::MapClose && KeepsSessionOnMapClose()) {
        return false;
    }
    const bool preserve = runtime_.ReconnectTestEnabled() && deps_.reconnectTestPending &&
                          deps_.reconnectTestPending();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (preserve) {
            requestDue_ = false;
            hostReadyDue_ = false;
            awaitingDeadlineArmed_ = false;
            return true;
        }
        const AssignedIdentity identity = runtime_.Identity();
        if (phase_ != SessionPhase::Idle && identity.sessionId != 0) {
            leaveDue_ = true;
            leave_ = SessionEnded{};
            leave_.sessionId = identity.sessionId;
            leave_.actorId = identity.actorId;
        }
        phase_ = SessionPhase::Idle;
        requestDue_ = false;
        hostReadyDue_ = false;
        awaitingDeadlineArmed_ = false;
        reconnectPending_ = false;
        autoReconnectAttempts_ = 0;
        autoReconnectDueArmed_ = false;
        inRoom_ = false;
        stopped_ = false;
        ClearRejoinLocked();
    }
    // Normal abandonment releases the identity, including the reconnect token.
    runtime_.ClearIdentity();
    return true;
}

bool GameSessionAdapter::PollSessionRequest(SessionRequest& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!requestDue_) {
        return false;
    }
    requestDue_ = false;
    requestTransport_ = transport_;
    out = SessionRequest{};
    out.role = role_;
    out.requestNonce = nonce_;
    out.resourceProtocol = 1;
    out.reconnectToken = runtime_.Identity().reconnectToken;
    return true;
}

bool GameSessionAdapter::PollSessionLeave(SessionEnded& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!leaveDue_) {
        return false;
    }
    leaveDue_ = false;
    out = leave_;
    return true;
}

bool GameSessionAdapter::PollHostReady(SessionReady& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!hostReadyDue_) {
        return false;
    }
    hostReadyDue_ = false;
    if (phase_ != SessionPhase::Joined || role_ != StockRole::Host) {
        return false;
    }
    out = SessionReady{};
    out.sessionId = runtime_.Identity().sessionId;
    out.actorId = runtime_.Identity().actorId;
    out.transferId = 0;
    return true;
}

bool GameSessionAdapter::PollReconnectTransport(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!reconnectPending_) {
        return false;
    }
    if (runtime_.ReconnectTestEnabled()) {
        // Defense in depth: the single test reconnect is consumed once even if
        // a failure path ever re-arms reconnectPending_.
        if (reconnectUsed_) {
            return false;
        }
        reconnectUsed_ = true;
    } else {
        if (!autoReconnectDueArmed_) {
            autoReconnectDueArmed_ = true;
            autoReconnectDueMs_ = nowMs + kAutoReconnectDelaysMs[autoReconnectAttempts_];
        }
        if (nowMs < autoReconnectDueMs_) {
            return false;
        }
        autoReconnectDueArmed_ = false;
        ++autoReconnectAttempts_;
    }
    reconnectPending_ = false;
    phase_ = SessionPhase::AwaitingAccepted;
    nonce_ = nonceGen_();
    requestDue_ = true;
    awaitingDeadlineArmed_ = true;
    awaitingSinceMs_ = nowMs;
    timeoutFired_ = false;
    return true;
}

void GameSessionAdapter::OnTransportConnected() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++transport_;
}

uint32_t GameSessionAdapter::Transport() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return transport_;
}

void GameSessionAdapter::OnTransportDropped() {
    OnTransportDropped(Transport());
}

void GameSessionAdapter::OnTransportDropped(uint32_t transport) {
    Action action;
    DisconnectReason reason = DisconnectReason::Timeout;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!requestDue_ && requestTransport_ > transport) {
            return;
        }
        leaveDue_ = false;
        if (phase_ != SessionPhase::AwaitingAccepted && phase_ != SessionPhase::Joined) {
            return;
        }
        const bool firstJoin = phase_ == SessionPhase::AwaitingAccepted && role_ == StockRole::Client && !inRoom_ &&
                               runtime_.Identity().reconnectToken == 0;
        if (firstJoin && requestDue_) {
            // Still to go out, on the next connection.
            return;
        }
        if (firstJoin && firstJoinRetries_ < kFirstJoinRetries) {
            ++firstJoinRetries_;
            nonce_ = nonceGen_();
            requestDue_ = true;
            return;
        }
        bool reclaim = false;
        if (runtime_.Identity().reconnectToken != 0) {
            if (runtime_.ReconnectTestEnabled()) {
                reclaim = !reconnectUsed_;
            } else if (role_ == StockRole::Client &&
                       autoReconnectAttempts_ < kAutoReconnectMaxAttempts) {
                // Ordinary joiners keep the token and reclaim; a host drop
                // still ends the session.
                reclaim = true;
                autoReconnectDueArmed_ = false;
            }
        }
        if (reclaim) {
            reconnectPending_ = true;
            action.releaseAuthority = true;
        } else if (!BeginRejoinLocked(reason, action)) {
            action = FailLocked(reason, false);
        }
    }
    Apply(action, reason);
}

bool GameSessionAdapter::PollRejoin(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!rejoinPending_ || phase_ != SessionPhase::Idle) {
        return false;
    }
    if (!rejoinDueArmed_) {
        const size_t last = sizeof(kRejoinDelaysMs) / sizeof(kRejoinDelaysMs[0]) - 1;
        rejoinDueArmed_ = true;
        rejoinDueMs_ = nowMs + kRejoinDelaysMs[std::min<size_t>(rejoinAttempts_, last)];
    }
    if (nowMs < rejoinDueMs_) {
        return false;
    }
    rejoinPending_ = false;
    rejoinDueArmed_ = false;
    rejoinBeginInFlight_ = true;
    ++rejoinAttempts_;
    return true;
}

bool GameSessionAdapter::Rejoining() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return rejoining_;
}

ConnectionStatus GameSessionAdapter::Status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    ConnectionStatus status;
    if (stopped_) {
        status.state = ConnectionState::Stopped;
        status.reason = stoppedReason_;
        status.canRejoin = inRoom_ && stoppedReason_ != DisconnectReason::Banned &&
                           stoppedReason_ != DisconnectReason::MissingDlc;
    } else if (rejoining_) {
        status.state = ConnectionState::Reconnecting;
        status.reason = rejoinReason_;
    } else if (inRoom_ && !runtime_.ReconnectTestEnabled() &&
               (reconnectPending_ ||
                (phase_ == SessionPhase::AwaitingAccepted && runtime_.Identity().reconnectToken != 0))) {
        status.state = ConnectionState::Reconnecting;
        status.reason = DisconnectReason::Timeout;
    }
    return status;
}

bool GameSessionAdapter::RequestRejoin() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!stopped_ || !inRoom_ || phase_ != SessionPhase::Idle || stoppedReason_ == DisconnectReason::Banned ||
        stoppedReason_ == DisconnectReason::MissingDlc) {
        return false;
    }
    stopped_ = false;
    rejoining_ = true;
    rejoinPending_ = true;
    rejoinReason_ = stoppedReason_;
    // A fresh attempt gets its own waiting time: the last one may have run out.
    timeoutFired_ = false;
    return true;
}

bool GameSessionAdapter::WantsIdleTransport() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (reconnectPending_) {
        return false;
    }
    return phase_ == SessionPhase::Idle ||
           (phase_ == SessionPhase::AwaitingAccepted && runtime_.Identity().reconnectToken == 0);
}

void GameSessionAdapter::OnResourceProgress(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ == SessionPhase::AwaitingAccepted && !timeoutFired_) {
        awaitingDeadlineArmed_ = true;
        awaitingSinceMs_ = nowMs;
    }
}

bool GameSessionAdapter::Tick(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (rejoining_) {
        if (!rejoinClockArmed_) {
            rejoinClockArmed_ = true;
            rejoinSinceMs_ = nowMs;
        } else if (nowMs - rejoinSinceMs_ > kRejoinWindowMs) {
            rejoinExpired_ = true;
        }
        if (rejoinPending_ && rejoinExpired_ && phase_ == SessionPhase::Idle && !timeoutFired_) {
            timeoutFired_ = true;
            return true;
        }
    }
    if (phase_ != SessionPhase::AwaitingAccepted || timeoutFired_) {
        return false;
    }
    if (!awaitingDeadlineArmed_) {
        awaitingDeadlineArmed_ = true;
        awaitingSinceMs_ = nowMs;
        return false;
    }
    if (nowMs - awaitingSinceMs_ <= awaitingTimeoutMs_) {
        return false;
    }
    timeoutFired_ = true;
    return true;
}

SessionPhase GameSessionAdapter::Phase() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return phase_;
}

StockRole GameSessionAdapter::Role() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return role_;
}

void ServiceReentryGuard::Enter() {
    ++depth_;
}

bool ServiceReentryGuard::Leave() {
    if (depth_ > 0) {
        --depth_;
    }
    if (depth_ != 0 || !pending_) {
        return false;
    }
    pending_ = false;
    return true;
}

bool ServiceReentryGuard::RequestReset() {
    if (depth_ == 0) {
        return true;
    }
    pending_ = true;
    return false;
}

OutboundGameplayQueue::OutboundGameplayQueue(size_t maxItems, size_t maxBytes)
    : maxItems_(maxItems), maxBytes_(maxBytes) {}

bool OutboundGameplayQueue::Push(std::vector<uint8_t> encoded) {
    std::lock_guard lock(mutex_);
    if (encoded.empty() || items_.size() >= maxItems_ || encoded.size() > maxBytes_ - bytes_) {
        ++dropped_;
        return false;
    }
    bytes_ += encoded.size();
    items_.push_back(std::move(encoded));
    return true;
}

std::vector<std::vector<uint8_t>> OutboundGameplayQueue::Drain() {
    std::lock_guard lock(mutex_);
    std::vector<std::vector<uint8_t>> out;
    out.swap(items_);
    bytes_ = 0;
    return out;
}

void OutboundGameplayQueue::Clear() {
    std::lock_guard lock(mutex_);
    items_.clear();
    bytes_ = 0;
}

uint64_t OutboundGameplayQueue::Dropped() const {
    std::lock_guard lock(mutex_);
    return dropped_;
}

} // namespace prisonmp
