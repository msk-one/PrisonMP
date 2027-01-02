#include "game_runtime.h"
#include "game_session.h"
#include "required_signatures.h"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::AssignedIdentity;
using prisonmp::ControlKind;
using prisonmp::ControlMessage;
using prisonmp::DecodeControlMessage;
using prisonmp::DisconnectReason;
using prisonmp::EncodeControlMessage;
using prisonmp::GameRuntime;
using prisonmp::GameSessionAdapter;
using prisonmp::SessionPhase;
using prisonmp::SessionEnded;
using prisonmp::SessionReady;
using prisonmp::SessionRequest;
using prisonmp::SnapshotPhase;
using prisonmp::StandaloneMode;
using prisonmp::StandaloneOptions;
using prisonmp::StockLeaveSource;
using prisonmp::StockRole;
using prisonmp::ValidateSessionAccept;

constexpr uint64_t kToken = 0x00C0FFEE12345678ull;
constexpr uint32_t kNonce1 = 0xAABBCCDDu;
constexpr uint32_t kNonce2 = 0x11223344u;
constexpr uint64_t kSession1 = 7;
constexpr uint64_t kSession2 = 9;

PRISONMP_TEST(game_session_forwarding_readiness_decisions) {
    using prisonmp::DecideStockForwarding;
    using prisonmp::ForwardingDecision;
    using prisonmp::SessionPhase;
    using prisonmp::StockRole;

    // Readiness: accepted identity + ENet acceptance + joined phase.
    Check(DecideStockForwarding(StockRole::Client, 2, kSession1, true, SessionPhase::Joined) ==
          ForwardingDecision::Forward);
    Check(DecideStockForwarding(StockRole::Host, 1, kSession1, true, SessionPhase::Joined) ==
          ForwardingDecision::Forward);
    // Fail closed before/without acceptance: wrong actor, no session, no ENet,
    // not joined, unknown role.
    Check(DecideStockForwarding(StockRole::Client, 0, kSession1, true, SessionPhase::Joined) ==
          ForwardingDecision::Drop);
    Check(DecideStockForwarding(StockRole::Client, 9, kSession1, true, SessionPhase::Joined) ==
          ForwardingDecision::Drop);
    Check(DecideStockForwarding(StockRole::Client, 2, 0, true, SessionPhase::Joined) == ForwardingDecision::Drop);
    Check(DecideStockForwarding(StockRole::Client, 2, kSession1, false, SessionPhase::Joined) ==
          ForwardingDecision::Drop);
    Check(DecideStockForwarding(StockRole::Client, 2, kSession1, true, SessionPhase::AwaitingAccepted) ==
          ForwardingDecision::Drop);
    Check(DecideStockForwarding(StockRole::Client, 2, kSession1, true, SessionPhase::Idle) ==
          ForwardingDecision::Drop);
    Check(DecideStockForwarding(StockRole::Unknown, 2, kSession1, true, SessionPhase::Joined) ==
          ForwardingDecision::Drop);
}

PRISONMP_TEST(game_session_room_traffic_needs_a_session) {
    using prisonmp::SessionPhase;
    Check(!prisonmp::AdmitsRoomTraffic(SessionPhase::Idle));
    Check(prisonmp::AdmitsRoomTraffic(SessionPhase::AwaitingAccepted));
    Check(prisonmp::AdmitsRoomTraffic(SessionPhase::Joined));
}

PRISONMP_TEST(game_session_reconnect_test_schedule_once) {
    using prisonmp::ReconnectTestSchedule;

    ReconnectTestSchedule schedule;
    Check(!schedule.Armed());
    Check(!schedule.PollDue(1000));
    Check(schedule.Arm(1000));
    Check(!schedule.Arm(2000)); // arm exactly once
    Check(schedule.Armed());
    Check(!schedule.Fired());
    Check(!schedule.PollDue(2999)); // default delay 2000 ms
    Check(schedule.PollDue(3000));
    Check(schedule.Fired());
    Check(!schedule.PollDue(4000)); // fires exactly once
    Check(!schedule.PollDue(5000));

    ReconnectTestSchedule custom;
    custom.SetDelayMs(50);
    Check(custom.Arm(10));
    Check(!custom.PollDue(59));
    Check(custom.PollDue(60));
    Check(!custom.PollDue(61));
}

PRISONMP_TEST(game_session_no_begin_join_before_worker_ready) {
    using prisonmp::MaySubmitBeginManagedJoin;

    // Everything ready except the worker: must not submit.
    Check(!MaySubmitBeginManagedJoin(true, true, false, false));
    // Worker ready but no accepted handshake / no manager / already sent.
    Check(!MaySubmitBeginManagedJoin(false, true, true, false));
    Check(!MaySubmitBeginManagedJoin(true, false, true, false));
    Check(!MaySubmitBeginManagedJoin(true, true, true, true));
    // All preconditions met.
    Check(MaySubmitBeginManagedJoin(true, true, true, false));
}

PRISONMP_TEST(game_session_validate_standalone_hello_accepted) {
    using prisonmp::HelloAccepted;
    using prisonmp::ValidateStandaloneHelloAccepted;

    HelloAccepted valid;
    valid.protocolVersion = prisonmp::kProtocolVersion;
    valid.buildId = prisonmp::kBuildId;
    valid.clientId = 2;
    valid.serverName = "PrisonMP";
    Check(ValidateStandaloneHelloAccepted(valid));

    HelloAccepted wrongVersion = valid;
    wrongVersion.protocolVersion = 2;
    Check(!ValidateStandaloneHelloAccepted(wrongVersion));

    HelloAccepted wrongBuild = valid;
    wrongBuild.buildId = prisonmp::kBuildId + 1;
    Check(!ValidateStandaloneHelloAccepted(wrongBuild));

    HelloAccepted noClient = valid;
    noClient.clientId = 0;
    Check(!ValidateStandaloneHelloAccepted(noClient));
}

PRISONMP_TEST(game_session_required_signatures_present) {
    // Regression gate for wiring/signature drift: every name the proxy wiring
    // resolves (hooks and direct calls) must exist in the pinned table.
    Check(prisonmp::RequiredSignaturesPresent());
}

// ---------------------------------------------------------------------------
// Standalone mode parsing
// ---------------------------------------------------------------------------

bool Parse(const std::vector<std::string>& args, StandaloneOptions& out, std::string& error) {
    return prisonmp::ParseStandaloneOptions(args, out, error);
}

PRISONMP_TEST(game_session_parse_defaults_to_none) {
    StandaloneOptions options;
    std::string error;
    Check(Parse({}, options, error));
    Check(options.mode == StandaloneMode::None);
    Check(!options.reconnectTest);
    Check(options.host == "127.0.0.1");
    Check(options.port == 27150);
}

// Host mode made the game the authority against a local server that had no
// world of its own. Every server now owns its world and every game joins it,
// so the flags fail with a clear message.
PRISONMP_TEST(game_session_parse_rejects_host_mode) {
    StandaloneOptions options;
    std::string error;
    Check(!Parse({"--prisonmp-host"}, options, error));
    Check(error == "--prisonmp-host is no longer supported (use --prisonmp-connect=HOST:PORT)");
    Check(options.mode == StandaloneMode::None);
    Check(!Parse({"--prisonmp-connect=127.0.0.1:27150", "--prisonmp-host-key=hk"}, options, error));
    Check(error == "--prisonmp-host-key is no longer supported");
}

PRISONMP_TEST(game_session_parse_connect_endpoint) {
    StandaloneOptions options;
    std::string error;
    Check(Parse({"--prisonmp-connect=192.168.1.2:28000"}, options, error));
    Check(options.mode == StandaloneMode::Connect);
    Check(options.host == "192.168.1.2");
    Check(options.port == 28000);
}

PRISONMP_TEST(game_session_parse_connect_rejects_bad_endpoints) {
    const std::vector<std::vector<std::string>> cases = {
        {"--prisonmp-connect=missing-colon"},
        {"--prisonmp-connect=:27150"},
        {"--prisonmp-connect=127.0.0.1:"},
        {"--prisonmp-connect=127.0.0.1:0"},
        {"--prisonmp-connect=127.0.0.1:65536"},
        {"--prisonmp-connect=127.0.0.1:abc"},
        {"--prisonmp-connect=127.0.0.1:123x"},
    };
    for (const auto& args : cases) {
        StandaloneOptions options;
        std::string error;
        Check(!Parse(args, options, error));
        Check(!error.empty());
    }
}

PRISONMP_TEST(game_session_parse_join_secrets) {
    StandaloneOptions options;
    std::string error;
    Check(Parse({"--prisonmp-connect=10.0.0.2:27150", "--prisonmp-password=pw"}, options, error));
    Check(options.joinPassword == "pw");
    const std::vector<std::vector<std::string>> bad = {
        {"--prisonmp-connect=10.0.0.2:27150", "--prisonmp-password="},
        {"--prisonmp-connect=10.0.0.2:27150", "--prisonmp-password=a", "--prisonmp-password=b"},
        {"--prisonmp-connect=10.0.0.2:27150", "--prisonmp-password=" + std::string(65, 'p')},
        {"--prisonmp-stock-compat", "--prisonmp-password=pw"},
        {"--prisonmp-password=pw"},
    };
    for (const auto& args : bad) {
        Check(!Parse(args, options, error));
        Check(!error.empty());
    }
}

PRISONMP_TEST(game_session_parse_launcher_and_package) {
    StandaloneOptions options;
    std::string error;
    Check(Parse({"--prisonmp-connect=10.0.0.2:27150", "--prisonmp-launcher=0.2.0", "--prisonmp-package=installer"},
                options, error));
    Check(options.launcherRelease == "0.2.0" && options.package == prisonmp::PackageKind::Installer);
    Check(Parse({"--prisonmp-connect=10.0.0.2:27150", "--prisonmp-package=zip"}, options, error));
    Check(options.launcherRelease.empty() && options.package == prisonmp::PackageKind::Zip);
    // Nothing a player could lose the game over.
    Check(Parse({"--prisonmp-connect=10.0.0.2:27150", "--prisonmp-launcher=a b", "--prisonmp-package=usb"}, options,
                error));
    Check(options.launcherRelease.empty() && options.package == prisonmp::PackageKind::Unknown);
    Check(!Parse({"--prisonmp-launcher=0.2.0", "--prisonmp-launcher=0.2.0"}, options, error));
    Check(!Parse({"--prisonmp-package=zip", "--prisonmp-package=zip"}, options, error));
}

// A server of another version refuses the Hello, before any join began.
PRISONMP_TEST(game_session_version_refusal_is_shown_once_possible) {
    using prisonmp::NextRefusalStep;
    using prisonmp::RefusalStep;
    using prisonmp::RefusesVersion;
    for (const auto reason : {prisonmp::DisconnectReason::ProtocolMismatch, prisonmp::DisconnectReason::BuildMismatch,
                              prisonmp::DisconnectReason::Malformed}) {
        Check(RefusesVersion(reason, false) && !RefusesVersion(reason, true));
    }
    Check(!RefusesVersion(prisonmp::DisconnectReason::ServerFull, false));
    Check(!RefusesVersion(prisonmp::DisconnectReason::RateLimited, false));

    // While the game starts there is nothing to show it in.
    Check(NextRefusalStep(prisonmp::SessionPhase::Idle, false, false) == RefusalStep::Wait);
    Check(NextRefusalStep(prisonmp::SessionPhase::Idle, false, true) == RefusalStep::BeginAndReject);
    // The server was updated under a player in the room.
    Check(NextRefusalStep(prisonmp::SessionPhase::Joined, false, true) == RefusalStep::Wait);
    Check(NextRefusalStep(prisonmp::SessionPhase::Idle, true, true) == RefusalStep::Reject);
    Check(NextRefusalStep(prisonmp::SessionPhase::AwaitingAccepted, false, true) == RefusalStep::Reject);
}

// The stock-compat mode ran the game's own online client; it is gone and
// the flag fails with a clear message instead of an unknown-argument error.
PRISONMP_TEST(game_session_parse_rejects_stock_compat_mode) {
    StandaloneOptions options;
    std::string error;
    Check(!Parse({"--prisonmp-stock-compat"}, options, error));
    Check(error == "--prisonmp-stock-compat is no longer supported");
    Check(options.mode == StandaloneMode::None);
}

PRISONMP_TEST(game_session_parse_reconnect_test_requires_connect) {
    StandaloneOptions options;
    std::string error;
    Check(!Parse({"--prisonmp-reconnect-test"}, options, error));
    Check(Parse({"--prisonmp-connect=127.0.0.1:27150", "--prisonmp-reconnect-test"}, options, error));
    Check(options.mode == StandaloneMode::Connect);
    Check(options.reconnectTest);
}

bool ParseIni(const std::string& text, StandaloneOptions& out, std::string& error) {
    std::vector<std::string> args;
    return prisonmp::ProxyIniArguments(text, args, error) && Parse(args, out, error);
}

PRISONMP_TEST(game_session_ini_connect_and_off) {
    StandaloneOptions options;
    std::string error;
    Check(ParseIni("# PrisonMP\r\nmode=connect\r\nserver=127.0.0.1:27150\r\npassword=pw-1\r\n", options, error));
    Check(options.mode == StandaloneMode::Connect);
    Check(options.joinPassword == "pw-1");
    Check(!ParseIni("mode=host\npassword=pw\n", options, error));
    Check(error == "prisonmp.ini: mode=host is no longer supported (use mode=connect with server=HOST:PORT)");
    Check(!ParseIni("mode=connect\nserver=127.0.0.1:27150\nhost_key=hk\n", options, error));
    Check(error == "prisonmp.ini line 3: unknown key 'host_key'");
    // An open server: install writes no password, older ones wrote an empty one.
    for (const std::string& password : {std::string(), std::string("password=\n"), std::string("password =  \r\n")}) {
        Check(ParseIni("mode=connect\nserver=127.0.0.1:27150\n" + password + "name=Warden\n", options, error));
        Check(options.joinPassword.empty() && options.mode == StandaloneMode::Connect && options.playerName == "Warden");
    }
    Check(ParseIni("mode = connect\nserver = 10.0.0.5:28000\npassword = pw\n\n", options, error));
    Check(options.mode == StandaloneMode::Connect);
    Check(options.host == "10.0.0.5" && options.port == 28000 && options.joinPassword == "pw");
    Check(ParseIni("mode=off\n", options, error));
    Check(options.mode == StandaloneMode::None);
    Check(ParseIni("", options, error));
    Check(options.mode == StandaloneMode::None);
}

PRISONMP_TEST(game_session_ini_rejects_bad_files) {
    const std::vector<std::string> bad = {
        "mode=connect\n",
        "mode=connect\nmode=connect\nserver=1.2.3.4:27150\n",
        "mode=lan\n",
        "colour=blue\n",
        "mode\n",
        "mode=connect\nserver=nope\n",
        "mode=connect\nserver=1.2.3.4:27150\nhost_key=hk\n",
        "server=1.2.3.4:27150\n",
    };
    for (const std::string& text : bad) {
        StandaloneOptions options;
        std::string error;
        Check(!ParseIni(text, options, error));
        Check(!error.empty());
    }
}

PRISONMP_TEST(game_session_parse_rejects_conflicts_and_duplicates) {
    const std::vector<std::vector<std::string>> cases = {
        {"--prisonmp-connect=127.0.0.1:27150", "--prisonmp-connect=127.0.0.1:27151"},
        {"--prisonmp-connect=127.0.0.1:27150", "--prisonmp-stock-compat"},
        {"--prisonmp-unknown-flag"},
    };
    for (const auto& args : cases) {
        StandaloneOptions options;
        std::string error;
        Check(!Parse(args, options, error));
        Check(!error.empty());
    }
}

PRISONMP_TEST(game_session_parse_ignores_foreign_arguments) {
    StandaloneOptions options;
    std::string error;
    Check(Parse({"-fullscreen", "some-path", "--prisonmp-connect=127.0.0.1:27150", "extra"}, options, error));
    Check(options.mode == StandaloneMode::Connect);
}

// ---------------------------------------------------------------------------
// Binary control message codec (custom RPC 144 payloads; never logged as text)
// ---------------------------------------------------------------------------

bool RoundTrip(const ControlMessage& message) {
    std::vector<uint8_t> encoded;
    if (!EncodeControlMessage(message, encoded)) {
        return false;
    }
    ControlMessage decoded;
    if (!DecodeControlMessage(encoded.data(), encoded.size(), decoded)) {
        return false;
    }
    return decoded.kind == message.kind && decoded.sessionId == message.sessionId &&
           decoded.requestNonce == message.requestNonce && decoded.actorId == message.actorId &&
           decoded.role == message.role && decoded.reconnectToken == message.reconnectToken &&
           decoded.reason == message.reason &&
           decoded.snapshot.transferId == message.snapshot.transferId &&
           decoded.snapshot.actorId == message.snapshot.actorId &&
           decoded.snapshot.phase == message.snapshot.phase &&
           decoded.snapshot.sequence == message.snapshot.sequence &&
           decoded.snapshot.previousSpeed == message.snapshot.previousSpeed &&
           decoded.snapshot.compressedSize == message.snapshot.compressedSize &&
           decoded.snapshot.digest == message.snapshot.digest &&
           decoded.snapshot.reason == message.snapshot.reason &&
           decoded.snapshot.gameplaySequence == message.snapshot.gameplaySequence;
}

PRISONMP_TEST(game_session_control_roundtrip_all_kinds) {
    ControlMessage begin;
    begin.kind = ControlKind::BeginManagedJoin;
    Check(RoundTrip(begin));

    ControlMessage accepted;
    accepted.kind = ControlKind::SessionAccepted;
    accepted.sessionId = kSession1;
    accepted.requestNonce = kNonce1;
    accepted.actorId = 2;
    accepted.role = StockRole::Client;
    accepted.reconnectToken = kToken;
    Check(RoundTrip(accepted));

    ControlMessage ended;
    ended.kind = ControlKind::SessionEnded;
    ended.sessionId = kSession1;
    ended.actorId = 2;
    ended.reason = DisconnectReason::HostUnavailable;
    Check(RoundTrip(ended));

    ControlMessage rejected;
    rejected.kind = ControlKind::SessionRejected;
    rejected.reason = DisconnectReason::ServerFull;
    Check(RoundTrip(rejected));

    ControlMessage snapshot;
    snapshot.kind = ControlKind::SnapshotControl;
    snapshot.snapshot.transferId = 0x1122334455667788ull;
    snapshot.snapshot.actorId = 4;
    snapshot.snapshot.phase = SnapshotPhase::Pause;
    snapshot.snapshot.sequence = 9;
    snapshot.snapshot.previousSpeed = -2;
    snapshot.snapshot.compressedSize = 123456;
    snapshot.snapshot.digest.fill(0xAB);
    snapshot.snapshot.reason = DisconnectReason::None;
    snapshot.snapshot.gameplaySequence = 42;
    Check(RoundTrip(snapshot));
}

PRISONMP_TEST(game_session_control_rejects_garbage) {
    ControlMessage message;
    std::vector<uint8_t> encoded;

    // Bad magic: never decodes as a control payload.
    Check(EncodeControlMessage(ControlMessage{}, encoded));
    std::vector<uint8_t> badMagic = encoded;
    badMagic[0] = 'X';
    Check(!DecodeControlMessage(badMagic.data(), badMagic.size(), message));

    // Unknown kind.
    std::vector<uint8_t> badKind = encoded;
    badKind[4] = 0x7F;
    Check(!DecodeControlMessage(badKind.data(), badKind.size(), message));

    // Truncations at every prefix must fail.
    for (size_t size = 0; size < encoded.size(); ++size) {
        Check(!DecodeControlMessage(encoded.data(), size, message));
    }

    // Trailing bytes rejected.
    encoded.push_back(0);
    Check(!DecodeControlMessage(encoded.data(), encoded.size(), message));

    // Out-of-range enums rejected.
    ControlMessage accepted;
    accepted.kind = ControlKind::SessionAccepted;
    accepted.sessionId = kSession1;
    accepted.requestNonce = kNonce1;
    accepted.actorId = 2;
    accepted.role = StockRole::Client;
    accepted.reconnectToken = kToken;
    std::vector<uint8_t> bytes;
    Check(EncodeControlMessage(accepted, bytes));
    bytes[19] = 0x09; // role byte beyond Host/Client
    Check(!DecodeControlMessage(bytes.data(), bytes.size(), message));
}

PRISONMP_TEST(game_session_control_rejects_bad_accepted_fields) {
    ControlMessage accepted;
    accepted.kind = ControlKind::SessionAccepted;
    accepted.sessionId = kSession1;
    accepted.requestNonce = kNonce1;
    accepted.actorId = 2;
    accepted.role = StockRole::Client;
    accepted.reconnectToken = kToken;

    const std::vector<uint8_t> kActors = {0, 9};
    for (uint8_t actor : kActors) {
        std::vector<uint8_t> bytes;
        Check(EncodeControlMessage(accepted, bytes));
        bytes[17] = actor; // actorId low byte (magic+kind+sessionId+nonce = 17)
        ControlMessage decoded;
        Check(!DecodeControlMessage(bytes.data(), bytes.size(), decoded));
    }
}

// ---------------------------------------------------------------------------
// SessionAccepted validation against pending state
// ---------------------------------------------------------------------------

ControlMessage AcceptedNotice(StockRole role, uint32_t nonce, uint16_t actor, uint64_t token) {
    ControlMessage notice;
    notice.kind = ControlKind::SessionAccepted;
    notice.sessionId = kSession1;
    notice.requestNonce = nonce;
    notice.actorId = actor;
    notice.role = role;
    notice.reconnectToken = token;
    return notice;
}

PRISONMP_TEST(game_session_validate_accept_accepts_matching_notice) {
    Check(ValidateSessionAccept(StockRole::Host, kNonce1, AcceptedNotice(StockRole::Host, kNonce1, 1, kToken)));
    Check(ValidateSessionAccept(StockRole::Client, kNonce1, AcceptedNotice(StockRole::Client, kNonce1, 2, kToken)));
}

PRISONMP_TEST(game_session_validate_accept_rejects_mismatch) {
    Check(!ValidateSessionAccept(StockRole::Host, kNonce1, AcceptedNotice(StockRole::Host, kNonce2, 1, kToken)));
    Check(!ValidateSessionAccept(StockRole::Host, kNonce1, AcceptedNotice(StockRole::Client, kNonce1, 2, kToken)));
    Check(!ValidateSessionAccept(StockRole::Host, kNonce1, AcceptedNotice(StockRole::Host, kNonce1, 0, kToken)));
    Check(!ValidateSessionAccept(StockRole::Host, kNonce1, AcceptedNotice(StockRole::Host, kNonce1, 1, 0)));
    ControlMessage noSession = AcceptedNotice(StockRole::Host, kNonce1, 1, kToken);
    noSession.sessionId = 0;
    Check(!ValidateSessionAccept(StockRole::Host, kNonce1, noSession));
}

// ---------------------------------------------------------------------------
// GameRuntime identity lifecycle (assigned identity, token secrecy helpers)
// ---------------------------------------------------------------------------

PRISONMP_TEST(game_runtime_identity_lifecycle) {
    GameRuntime runtime;
    runtime.SetIdentity({2, kSession1, kToken});
    Check(runtime.Identity().actorId == 2);
    Check(runtime.Identity().sessionId == kSession1);
    Check(runtime.Identity().reconnectToken == kToken);

    runtime.ReleaseSessionKeepToken();
    Check(runtime.Identity().actorId == 0);
    Check(runtime.Identity().sessionId == 0);
    Check(runtime.Identity().reconnectToken == kToken);

    runtime.ClearIdentity();
    Check(runtime.Identity().reconnectToken == 0);
}

PRISONMP_TEST(game_runtime_identity_copy_out_isolation) {
    GameRuntime runtime;
    runtime.SetIdentity({2, kSession1, kToken});
    // Identity() returns a copy: mutating the caller's copy must not affect
    // the stored identity (copy-out cross-thread access contract).
    AssignedIdentity copy = runtime.Identity();
    copy.actorId = 9;
    copy.sessionId = 0;
    copy.reconnectToken = 0;
    Check(copy.actorId == 9);
    Check(runtime.Identity().actorId == 2);
    Check(runtime.Identity().sessionId == kSession1);
    Check(runtime.Identity().reconnectToken == kToken);
}

PRISONMP_TEST(game_session_default_nonce_source_is_nonconstant) {
    GameRuntime runtime;
    runtime.Configure(StandaloneMode::Connect, false, {});
    GameSessionAdapter::Dependencies deps;
    GameSessionAdapter adapter(runtime, std::move(deps));
    adapter.OnUserHostingAction();
    SessionRequest first;
    Check(adapter.PollSessionRequest(first));
    adapter.OnSessionRejected(DisconnectReason::Timeout);
    adapter.OnUserHostingAction();
    SessionRequest second;
    Check(adapter.PollSessionRequest(second));
    Check(first.requestNonce != second.requestNonce);
}

PRISONMP_TEST(game_runtime_submit_forwards_bounded_payloads) {
    GameRuntime runtime;
    std::vector<uint8_t> received;
    runtime.Configure(StandaloneMode::Connect, true,
                      [&](const std::vector<uint8_t>& bytes) { received = bytes; });
    const std::vector<uint8_t> payload = {1, 2, 3, 0, 255};
    runtime.SubmitGameControl(payload);
    Check(received == payload);
    received.clear();
    runtime.SubmitGameControl({});
    Check(received.empty());
}

PRISONMP_TEST(game_runtime_mode_flags) {
    GameRuntime runtime;
    runtime.Configure(StandaloneMode::Connect, true, {});
    Check(runtime.Mode() == StandaloneMode::Connect);
    Check(runtime.ReconnectTestEnabled());
    Check(runtime.StandaloneSessionEnabled());
    runtime.Configure(StandaloneMode::None, false, {});
    Check(!runtime.ReconnectTestEnabled());
    Check(!runtime.StandaloneSessionEnabled());
}

// ---------------------------------------------------------------------------
// GameSessionAdapter state machine with injected game hooks
// ---------------------------------------------------------------------------

struct FakeGameCalls {
    int managedJoinCalls = 0;
    int resetCalls = 0;
    int releaseCalls = 0;
    std::vector<std::tuple<bool, int32_t, std::string>> roomResults;
};

struct AdapterFixture {
    GameRuntime runtime;
    FakeGameCalls calls;
    GameSessionAdapter* adapter = nullptr;
    std::vector<uint32_t> nonces = {kNonce1, kNonce2};
    size_t nonceIndex = 0;

    AdapterFixture() {
        runtime.Configure(StandaloneMode::Connect, false, {});
        GameSessionAdapter::Dependencies deps;
        deps.runManagedJoin = [&] { ++calls.managedJoinCalls; };
        deps.deliverRoomResult = [&](bool isHost, int32_t status, const std::string& message) {
            calls.roomResults.emplace_back(isHost, status, message);
        };
        deps.resetSessionState = [&] { ++calls.resetCalls; };
        deps.releaseAuthority = [&] { ++calls.releaseCalls; };
        adapter = new GameSessionAdapter(runtime, std::move(deps));
        adapter->SetNonceGenerator([&] {
            return nonces[nonceIndex < nonces.size() ? nonceIndex++ : nonces.size() - 1];
        });
        adapter->SetAwaitingTimeoutMs(15000);
    }

    ~AdapterFixture() { delete adapter; }
};

PRISONMP_TEST(game_session_no_session_traffic_before_handshake) {
    using prisonmp::MaySendSessionTraffic;

    // No peer at all.
    Check(!MaySendSessionTraffic(false, false));
    Check(!MaySendSessionTraffic(false, true));
    // Reconnect-with-token-pending shape: peer object exists but the new
    // handshake has not been accepted yet - must not send.
    Check(!MaySendSessionTraffic(true, false));
    // Connected peer with validated HelloAccepted.
    Check(MaySendSessionTraffic(true, true));
}

PRISONMP_TEST(game_session_reconnect_test_ends_after_session_ended) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, true, {});
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    // First (and only) reconnect: drop, reclaim with the token, re-accept.
    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->PollReconnectTransport(1000));
    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    Check(request.reconnectToken == kToken);
    ControlMessage notice = AcceptedNotice(StockRole::Client, kNonce2, 2, kToken);
    notice.sessionId = kSession2;
    fixture.adapter->OnSessionAccepted(notice);
    Check(fixture.adapter->Phase() == SessionPhase::Joined);

    // A server-driven SessionEnded after the permitted reconnect must not
    // re-arm: no second reconnect, token released, identity cleared.
    ControlMessage ended;
    ended.kind = ControlKind::SessionEnded;
    ended.sessionId = kSession2;
    ended.actorId = 2;
    ended.reason = DisconnectReason::HostUnavailable;
    fixture.adapter->OnSessionEnded(ended);

    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.runtime.Identity().reconnectToken == 0);
    Check(!fixture.adapter->PollReconnectTransport(2000));
    Check(fixture.calls.resetCalls == 1);
    Check(fixture.calls.roomResults.size() == 3); // two successes + one failure callback
}

PRISONMP_TEST(game_session_reconnect_test_survives_stock_leave) {
    GameRuntime runtime;
    runtime.Configure(StandaloneMode::Connect, true, {});
    FakeGameCalls calls;
    prisonmp::ReconnectTestSchedule schedule;
    GameSessionAdapter::Dependencies deps;
    deps.deliverRoomResult = [&](bool isHost, int32_t status, const std::string& message) {
        calls.roomResults.emplace_back(isHost, status, message);
    };
    deps.resetSessionState = [&] { ++calls.resetCalls; };
    deps.reconnectTestPending = [&] { return schedule.Armed() && !schedule.Fired(); };
    GameSessionAdapter adapter(runtime, std::move(deps));
    std::vector<uint32_t> nonces = {kNonce1, kNonce2};
    size_t nonceIndex = 0;
    adapter.SetNonceGenerator([&] {
        return nonces[nonceIndex < nonces.size() ? nonceIndex++ : nonces.size() - 1];
    });
    adapter.SetAwaitingTimeoutMs(15000);

    adapter.OnBeginManagedJoin();
    adapter.OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    Check(adapter.Phase() == SessionPhase::Joined);
    Check(runtime.Identity().reconnectToken == kToken);
    Check(schedule.Arm(1000)); // armed by the proxy after the accepted callback

    // A stock Leave fires on the game thread before the scheduled test
    // disconnect. In reconnect-test mode the pending test state/token must
    // survive it so the timer-driven disconnect can still fire exactly once.
    adapter.OnUserLeave();
    Check(adapter.Phase() == SessionPhase::Joined);
    Check(runtime.Identity().actorId == 2);
    Check(runtime.Identity().reconnectToken == kToken);

    Check(!schedule.PollDue(2999));
    Check(schedule.PollDue(3000)); // the single due disconnect
    adapter.OnTransportDropped();
    Check(adapter.PollReconnectTransport(3001));
    SessionRequest request;
    Check(adapter.PollSessionRequest(request));
    Check(request.reconnectToken == kToken);
    Check(request.requestNonce == kNonce2);

    ControlMessage notice = AcceptedNotice(StockRole::Client, kNonce2, 2, kToken);
    notice.sessionId = kSession2;
    adapter.OnSessionAccepted(notice);
    Check(adapter.Phase() == SessionPhase::Joined);

    // After the one reconnect, subsequent normal leaves clean up normally.
    adapter.OnUserLeave();
    Check(adapter.Phase() == SessionPhase::Idle);
    Check(runtime.Identity().reconnectToken == 0);
}

PRISONMP_TEST(game_session_adapter_connect_begin_sends_request_after_pending) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
    Check(fixture.adapter->Role() == StockRole::Client);
    Check(fixture.calls.managedJoinCalls == 1);

    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    Check(request.role == StockRole::Client);
    Check(request.requestNonce == kNonce1);
    Check(request.reconnectToken == 0);
    Check(!fixture.adapter->PollSessionRequest(request));
}

PRISONMP_TEST(game_session_adapter_host_action_sends_host_request) {
    AdapterFixture fixture;
    fixture.adapter->OnUserHostingAction();
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
    Check(fixture.adapter->Role() == StockRole::Host);

    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    Check(request.role == StockRole::Host);
    Check(fixture.calls.managedJoinCalls == 0);
}

PRISONMP_TEST(game_session_adapter_user_join_action_uses_stock_transition) {
    AdapterFixture fixture;
    fixture.adapter->OnUserJoinAction();
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
    Check(fixture.adapter->Role() == StockRole::Client);
    // The stock manager join original already ran; the adapter must not run
    // a second managed join transition.
    Check(fixture.calls.managedJoinCalls == 0);
    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    Check(request.role == StockRole::Client);
}

PRISONMP_TEST(game_session_adapter_accepted_client_never_claims_readiness) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    SessionRequest ignoredRequest;
    fixture.adapter->PollSessionRequest(ignoredRequest);
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    Check(fixture.adapter->Phase() == SessionPhase::Joined);
    Check(fixture.runtime.Identity().actorId == 2);
    Check(fixture.runtime.Identity().sessionId == kSession1);
    Check(fixture.runtime.Identity().reconnectToken == kToken);
    Check(fixture.calls.roomResults.size() == 1);
    Check(std::get<0>(fixture.calls.roomResults[0]) == false);
    Check(std::get<1>(fixture.calls.roomResults[0]) == 0);

    SessionReady ready;
    Check(!fixture.adapter->PollHostReady(ready));
}

PRISONMP_TEST(game_session_adapter_host_ready_only_after_stock_callback) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, false, {});
    fixture.adapter->OnUserHostingAction();
    SessionRequest ignoredRequest;
    fixture.adapter->PollSessionRequest(ignoredRequest);
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Host, kNonce1, 1, kToken));

    Check(fixture.adapter->Phase() == SessionPhase::Joined);
    Check(fixture.calls.roomResults.size() == 1);
    Check(std::get<0>(fixture.calls.roomResults[0]) == true);
    Check(std::get<1>(fixture.calls.roomResults[0]) == 0);

    SessionReady ready;
    Check(fixture.adapter->PollHostReady(ready));
    Check(ready.sessionId == kSession1);
    Check(ready.actorId == 1);
    Check(ready.transferId == 0);
    Check(!fixture.adapter->PollHostReady(ready));
}

PRISONMP_TEST(game_session_adapter_accept_nonce_mismatch_fails_closed) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce2, 2, kToken));

    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.roomResults.size() == 1);
    Check(std::get<1>(fixture.calls.roomResults[0]) != 0);
    Check(fixture.calls.resetCalls == 1);
    Check(fixture.runtime.Identity().reconnectToken == 0);
}

PRISONMP_TEST(game_session_adapter_rejection_while_awaiting_resets) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionRejected(DisconnectReason::HostUnavailable);
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.roomResults.size() == 1);
    Check(std::get<1>(fixture.calls.roomResults[0]) != 0);
    Check(fixture.calls.resetCalls == 1);
}

PRISONMP_TEST(game_session_adapter_ended_releases_identity_in_normal_mode) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    ControlMessage ended;
    ended.kind = ControlKind::SessionEnded;
    ended.sessionId = kSession1;
    ended.actorId = 2;
    ended.reason = DisconnectReason::HostUnavailable;
    fixture.adapter->OnSessionEnded(ended);

    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.resetCalls == 1);
    Check(fixture.runtime.Identity().reconnectToken == 0);
    Check(!fixture.adapter->PollReconnectTransport(1000));
}

PRISONMP_TEST(game_session_adapter_reconnect_test_reuses_token_exactly_once) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, true, {});
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->PollReconnectTransport(1000));
    Check(!fixture.adapter->PollReconnectTransport(2000));

    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    Check(request.reconnectToken == kToken);
    Check(request.requestNonce == kNonce2); // fresh nonce for the reconnect request

    ControlMessage notice = AcceptedNotice(StockRole::Client, kNonce2, 2, kToken);
    notice.sessionId = kSession2;
    fixture.adapter->OnSessionAccepted(notice);
    Check(fixture.adapter->Phase() == SessionPhase::Joined);

    fixture.adapter->OnTransportDropped();
    Check(!fixture.adapter->PollReconnectTransport(3000));
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.runtime.Identity().reconnectToken == 0);
}

PRISONMP_TEST(game_session_adapter_ended_in_reconnect_mode_arms_single_reconnect) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, true, {});
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    ControlMessage ended;
    ended.kind = ControlKind::SessionEnded;
    ended.sessionId = kSession1;
    ended.actorId = 2;
    ended.reason = DisconnectReason::HostUnavailable;
    fixture.adapter->OnSessionEnded(ended);

    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.runtime.Identity().reconnectToken == kToken);
    Check(fixture.adapter->PollReconnectTransport(100));
    Check(!fixture.adapter->PollReconnectTransport(200));
}

PRISONMP_TEST(game_session_adapter_user_leave_releases_identity_without_error_ui) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, true, {});
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    fixture.adapter->OnUserLeave();
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.runtime.Identity().reconnectToken == 0);
    // The accepted success was already delivered; leaving must not add an
    // error callback or a reset (the stock leave path handled both).
    Check(fixture.calls.roomResults.size() == 1);
    Check(std::get<1>(fixture.calls.roomResults[0]) == 0);
    Check(fixture.calls.resetCalls == 0);
}

// Loading or starting another prison ends the session on the server: the
// transport thread sends SessionEnded once and the connection stays. Without
// it the server kept the player in the room and sent it the server world's
// events, which the game applied to its own prison.
PRISONMP_TEST(game_session_adapter_user_leave_ends_the_server_session) {
    AdapterFixture fixture;
    SessionEnded leave;
    Check(!fixture.adapter->PollSessionLeave(leave));
    fixture.adapter->OnBeginManagedJoin();
    ControlMessage notice = AcceptedNotice(StockRole::Client, kNonce1, 2, kToken);
    notice.sessionId = kSession2;
    fixture.adapter->OnSessionAccepted(notice);
    fixture.adapter->OnJoinerWorldLoaded();
    Check(!fixture.adapter->PollSessionLeave(leave));

    Check(fixture.adapter->OnUserLeave(StockLeaveSource::Other));
    Check(fixture.adapter->PollSessionLeave(leave));
    Check(leave.sessionId == kSession2);
    Check(leave.actorId == 2);
    Check(leave.reason == DisconnectReason::None);
    Check(!fixture.adapter->PollSessionLeave(leave));

    // A leave without a session (the startup menu's own Leave) sends nothing.
    Check(fixture.adapter->OnUserLeave(StockLeaveSource::Other));
    Check(!fixture.adapter->PollSessionLeave(leave));

    // The menu rotating behind a joiner that waits for its world is not a leave.
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce2, 3, kToken));
    Check(!fixture.adapter->OnUserLeave(StockLeaveSource::MapClose));
    Check(!fixture.adapter->PollSessionLeave(leave));
}

// A leave the transport could not send yet is dropped with the transport: the
// server ends that session itself, and a stale SessionEnded on the next
// connection would not match it.
PRISONMP_TEST(game_session_adapter_transport_drop_discards_unsent_leave) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    fixture.adapter->OnJoinerWorldLoaded();
    Check(fixture.adapter->OnUserLeave(StockLeaveSource::Other));
    fixture.adapter->OnTransportDropped();
    SessionEnded leave;
    Check(!fixture.adapter->PollSessionLeave(leave));
}

PRISONMP_TEST(game_session_adapter_menu_map_close_keeps_joiner_before_world) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();

    // The main menu rotates its background prison while
    // the joiner waits for the snapshot, and the stock map close calls Leave.
    // That is not the player leaving.
    Check(fixture.adapter->KeepsSessionOnMapClose());
    Check(!fixture.adapter->OnUserLeave(StockLeaveSource::MapClose));
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);

    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    Check(!fixture.adapter->OnUserLeave(StockLeaveSource::MapClose));
    Check(fixture.adapter->Phase() == SessionPhase::Joined);
    Check(fixture.runtime.Identity().actorId == 2);
    Check(fixture.runtime.Identity().reconnectToken == kToken);

    // Once the snapshot world is loaded, closing the map closes that world.
    fixture.adapter->OnJoinerWorldLoaded();
    Check(!fixture.adapter->KeepsSessionOnMapClose());
    Check(fixture.adapter->OnUserLeave(StockLeaveSource::MapClose));
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.runtime.Identity().reconnectToken == 0);
}

PRISONMP_TEST(game_session_adapter_other_leave_releases_joiner_before_world) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    Check(fixture.adapter->OnUserLeave(StockLeaveSource::Other));
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.runtime.Identity().reconnectToken == 0);
}

PRISONMP_TEST(game_session_adapter_world_loaded_resets_for_next_join) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    fixture.adapter->OnJoinerWorldLoaded();
    Check(fixture.adapter->OnUserLeave(StockLeaveSource::MapClose));

    fixture.adapter->OnBeginManagedJoin();
    Check(!fixture.adapter->OnUserLeave(StockLeaveSource::MapClose));
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
}

PRISONMP_TEST(game_session_adapter_host_map_close_releases_session) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, false, {});
    fixture.adapter->OnUserHostingAction();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Host, kNonce1, 1, kToken));
    Check(fixture.adapter->Phase() == SessionPhase::Joined);

    Check(fixture.adapter->OnUserLeave(StockLeaveSource::MapClose));
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
}

PRISONMP_TEST(game_session_adapter_timeout_while_awaiting) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    Check(!fixture.adapter->Tick(0));
    Check(!fixture.adapter->Tick(15000));
    Check(fixture.adapter->Tick(15001));
    Check(!fixture.adapter->Tick(20000));

    fixture.adapter->OnSessionRejected(DisconnectReason::Timeout);
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.resetCalls == 1);
    Check(fixture.calls.roomResults.size() == 1);
}

PRISONMP_TEST(game_session_adapter_resource_progress_holds_the_awaiting_timeout) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    Check(!fixture.adapter->Tick(0));
    fixture.adapter->OnResourceProgress(10000);
    Check(!fixture.adapter->Tick(20000));
    fixture.adapter->OnResourceProgress(24000);
    Check(!fixture.adapter->Tick(39000));
    Check(fixture.adapter->Tick(39001));
    fixture.adapter->OnResourceProgress(40000);
    Check(!fixture.adapter->Tick(60000));
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
}

PRISONMP_TEST(game_session_adapter_resource_progress_outside_a_request_arms_nothing) {
    AdapterFixture fixture;
    fixture.adapter->OnResourceProgress(5000);
    Check(!fixture.adapter->Tick(30000));
    fixture.adapter->OnBeginManagedJoin();
    Check(!fixture.adapter->Tick(30000));
    Check(fixture.adapter->Tick(45001));
}

// The first join survives its connection: a request that has not gone out
// waits for the next one, and one that has goes out again a few times. Only
// then does the join fail with the dialog.
PRISONMP_TEST(game_session_adapter_transport_drop_while_awaiting_normal_mode) {
    AdapterFixture fixture;
    SessionRequest request;
    fixture.adapter->OnTransportConnected();
    fixture.adapter->OnBeginManagedJoin();
    for (int round = 0; round < 5; ++round) {
        fixture.adapter->OnTransportDropped();
    }
    for (uint32_t sent = 0; sent <= prisonmp::kFirstJoinRetries; ++sent) {
        Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
        Check(fixture.adapter->WantsIdleTransport());
        Check(fixture.calls.roomResults.empty());
        fixture.adapter->OnTransportConnected();
        Check(fixture.adapter->PollSessionRequest(request));
        Check(request.reconnectToken == 0 && request.requestNonce == (sent == 0 ? kNonce1 : kNonce2));
        Check(!fixture.adapter->PollSessionRequest(request));
        fixture.adapter->OnTransportDropped();
    }
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.roomResults.size() == 1);
    Check(fixture.calls.resetCalls == 1);
    Check(!fixture.adapter->PollReconnectTransport(500));
}

// A game that took minutes to start: the server dropped its connection while
// the game thread was still busy, and the network thread is connected again.
// The game thread then reads the begin and the old drop, one after the other.
PRISONMP_TEST(game_session_adapter_late_drop_notice_leaves_the_join_alone) {
    for (const bool requestSentFirst : {false, true}) {
        AdapterFixture fixture;
        fixture.adapter->OnTransportConnected();
        const uint32_t dropped = fixture.adapter->Transport();
        fixture.adapter->OnTransportConnected();
        fixture.adapter->OnBeginManagedJoin();
        SessionRequest request;
        if (requestSentFirst) {
            Check(fixture.adapter->PollSessionRequest(request));
        }
        fixture.adapter->OnTransportDropped(dropped);
        Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
        Check(fixture.adapter->PollSessionRequest(request) == !requestSentFirst);
        Check(request.requestNonce == kNonce1);
        fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
        Check(fixture.adapter->Phase() == SessionPhase::Joined);
        Check(fixture.calls.resetCalls == 0);
        Check(fixture.calls.roomResults.size() == 1 && std::get<1>(fixture.calls.roomResults[0]) == 0);

        // The connection the session is on still counts.
        fixture.adapter->OnTransportDropped(fixture.adapter->Transport());
        Check(fixture.adapter->PollReconnectTransport(1000));
    }
}

// The join is still bounded in time while the server stays away.
PRISONMP_TEST(game_session_adapter_first_join_without_a_server_times_out) {
    AdapterFixture fixture;
    SessionRequest request;
    fixture.adapter->OnTransportConnected();
    fixture.adapter->OnBeginManagedJoin();
    Check(!fixture.adapter->Tick(1000));
    Check(fixture.adapter->PollSessionRequest(request));
    fixture.adapter->OnTransportDropped();
    Check(!fixture.adapter->Tick(16000));
    Check(fixture.adapter->Tick(16001));
    fixture.adapter->OnSessionRejected(DisconnectReason::Timeout);
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.roomResults.size() == 1);
}

PRISONMP_TEST(game_session_adapter_reconnect_drop_while_awaiting_fails_terminal) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, true, {});
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->PollReconnectTransport(1000));
    fixture.adapter->OnTransportDropped(); // second drop while re-awaiting
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.roomResults.size() == 2);
    Check(fixture.runtime.Identity().reconnectToken == 0);
    Check(!fixture.adapter->PollReconnectTransport(2000));
}

// Ordinary joiners (no test flag) reclaim their session after a transport
// loss: the token survives, no failure UI runs, and the reclaim request
// carries the token with a fresh nonce.
PRISONMP_TEST(game_session_adapter_joiner_auto_reconnects_without_test_flag) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    fixture.adapter->OnJoinerWorldLoaded();

    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->Phase() == SessionPhase::Joined);
    Check(fixture.runtime.Identity().reconnectToken == kToken);
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.adapter->PollReconnectTransport(1000));
    Check(!fixture.adapter->PollReconnectTransport(1001));
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);

    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    Check(request.reconnectToken == kToken);
    Check(request.requestNonce == kNonce2);
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce2, 2, kToken));
    Check(fixture.adapter->Phase() == SessionPhase::Joined);
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.calls.roomResults.size() == 2);
    Check(std::get<1>(fixture.calls.roomResults[1]) == 0);
}

// Failed reclaim attempts back off 0, 1, 2 and 4 s from when the drop is
// first polled. A drop after the last attempt turns into a rejoin with no
// token, and the game stops and says why only when that runs out of its
// window.
PRISONMP_TEST(game_session_adapter_auto_reconnect_backs_off_then_fails) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    fixture.adapter->OnJoinerWorldLoaded();

    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->PollReconnectTransport(1000));
    fixture.adapter->OnTransportDropped();
    Check(!fixture.adapter->PollReconnectTransport(1500));
    Check(!fixture.adapter->PollReconnectTransport(2499));
    Check(fixture.adapter->PollReconnectTransport(2500));
    fixture.adapter->OnTransportDropped();
    Check(!fixture.adapter->PollReconnectTransport(3000));
    Check(!fixture.adapter->PollReconnectTransport(4999));
    Check(fixture.adapter->PollReconnectTransport(5000));
    fixture.adapter->OnTransportDropped();
    Check(!fixture.adapter->PollReconnectTransport(6000));
    Check(!fixture.adapter->PollReconnectTransport(9999));
    Check(fixture.adapter->PollReconnectTransport(10000));
    Check(fixture.calls.resetCalls == 0);

    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.runtime.Identity().reconnectToken == 0);
    Check(fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.calls.roomResults.size() == 1);
    Check(!fixture.adapter->PollReconnectTransport(60000));

    Check(!fixture.adapter->Tick(11000));
    Check(!fixture.adapter->Tick(11000 + prisonmp::kRejoinWindowMs));
    Check(fixture.adapter->Tick(11001 + prisonmp::kRejoinWindowMs));
    fixture.adapter->OnSessionRejected(DisconnectReason::Timeout);
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(!fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.calls.roomResults.size() == 1);
    Check(fixture.adapter->Status().state == prisonmp::ConnectionState::Stopped);
    Check(fixture.adapter->Status().reason == DisconnectReason::Timeout);
}

// Reaching Ready again restores the full attempt budget, so a long session
// survives repeated drops; an accept without Ready does not.
PRISONMP_TEST(game_session_adapter_auto_reconnect_rearms_after_ready) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    fixture.adapter->OnJoinerWorldLoaded();

    uint64_t now = 1000;
    for (int round = 0; round < 6; ++round) {
        fixture.adapter->OnTransportDropped();
        Check(fixture.adapter->PollReconnectTransport(now));
        fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce2, 2, kToken));
        Check(fixture.adapter->Phase() == SessionPhase::Joined);
        fixture.adapter->OnJoinerWorldLoaded();
        now += 60000;
    }
    Check(fixture.calls.resetCalls == 0);

    for (int round = 0; round < 4; ++round) {
        fixture.adapter->OnTransportDropped();
        Check(fixture.adapter->PollReconnectTransport(now) == (round == 0));
        if (round != 0) {
            now += 10000;
            Check(fixture.adapter->PollReconnectTransport(now));
        }
        fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce2, 2, kToken));
        Check(fixture.adapter->Phase() == SessionPhase::Joined);
    }
    // The reclaim budget is spent: the token goes and a rejoin takes over.
    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.runtime.Identity().reconnectToken == 0);
}

PRISONMP_TEST(game_session_adapter_host_drop_still_ends_session) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, false, {});
    fixture.adapter->OnUserHostingAction();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Host, kNonce1, 1, kToken));
    Check(fixture.adapter->Phase() == SessionPhase::Joined);

    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.runtime.Identity().reconnectToken == 0);
    Check(fixture.calls.resetCalls == 1);
    Check(!fixture.adapter->PollReconnectTransport(1000));
}

// Leaving to the menu while a reclaim is pending or in flight cancels it and
// releases the token.
PRISONMP_TEST(game_session_adapter_user_leave_cancels_auto_reconnect) {
    {
        AdapterFixture fixture;
        fixture.adapter->OnBeginManagedJoin();
        fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
        fixture.adapter->OnJoinerWorldLoaded();
        fixture.adapter->OnTransportDropped();
        Check(fixture.adapter->OnUserLeave(StockLeaveSource::Other));
        Check(fixture.adapter->Phase() == SessionPhase::Idle);
        Check(fixture.runtime.Identity().reconnectToken == 0);
        Check(!fixture.adapter->PollReconnectTransport(1000));
    }
    {
        AdapterFixture fixture;
        fixture.adapter->OnBeginManagedJoin();
        fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
        fixture.adapter->OnJoinerWorldLoaded();
        fixture.adapter->OnTransportDropped();
        Check(fixture.adapter->PollReconnectTransport(1000));
        Check(fixture.adapter->OnUserLeave(StockLeaveSource::Other));
        Check(fixture.adapter->Phase() == SessionPhase::Idle);
        Check(fixture.runtime.Identity().reconnectToken == 0);
        SessionRequest request;
        Check(!fixture.adapter->PollSessionRequest(request));
        fixture.adapter->OnTransportDropped();
        Check(!fixture.adapter->PollReconnectTransport(2000));
    }
}

PRISONMP_TEST(game_session_idle_reconnect_backoff_doubles_and_resets) {
    prisonmp::IdleReconnectBackoff backoff;
    Check(!backoff.PollDue(0));
    Check(!backoff.PollDue(999));
    Check(backoff.PollDue(1000));
    Check(!backoff.PollDue(2999));
    Check(backoff.PollDue(3000));
    Check(!backoff.PollDue(6999));
    Check(backoff.PollDue(7000));
    Check(backoff.PollDue(15000));
    Check(!backoff.PollDue(29999));
    Check(backoff.PollDue(30000));
    Check(!backoff.PollDue(44999));
    Check(backoff.PollDue(45000));

    backoff.Reset();
    Check(!backoff.PollDue(50000));
    Check(!backoff.PollDue(50999));
    Check(backoff.PollDue(51000));
}

// The proxy may reconnect a transport on its own only while no session or
// reclaim owns it: idle, or a first host/join request still waiting to go out.
PRISONMP_TEST(game_session_adapter_idle_transport_wanted_only_without_session) {
    AdapterFixture fixture;
    Check(fixture.adapter->WantsIdleTransport());
    fixture.adapter->OnBeginManagedJoin();
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
    Check(fixture.adapter->WantsIdleTransport());
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    fixture.adapter->OnJoinerWorldLoaded();
    Check(!fixture.adapter->WantsIdleTransport());

    uint64_t now = 1000;
    for (uint32_t attempt = 0; attempt < prisonmp::kAutoReconnectMaxAttempts; ++attempt) {
        fixture.adapter->OnTransportDropped();
        Check(!fixture.adapter->WantsIdleTransport());
        Check(fixture.adapter->PollReconnectTransport(now) == (attempt == 0));
        if (attempt != 0) {
            now += 10000;
            Check(fixture.adapter->PollReconnectTransport(now));
        }
        Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
        Check(!fixture.adapter->WantsIdleTransport());
    }
    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.adapter->WantsIdleTransport());
}

PRISONMP_TEST(game_session_adapter_test_reconnect_owns_idle_transport) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, true, {});
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    ControlMessage ended;
    ended.kind = ControlKind::SessionEnded;
    ended.sessionId = kSession1;
    ended.actorId = 2;
    ended.reason = DisconnectReason::HostUnavailable;
    fixture.adapter->OnSessionEnded(ended);
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(!fixture.adapter->WantsIdleTransport());
    Check(fixture.adapter->PollReconnectTransport(100));
    Check(!fixture.adapter->WantsIdleTransport());
}

PRISONMP_TEST(game_session_adapter_idle_entries_are_inert) {
    AdapterFixture fixture;
    fixture.adapter->OnTransportDropped();
    fixture.adapter->OnUserLeave();
    fixture.adapter->OnSessionRejected(DisconnectReason::Timeout);
    ControlMessage ended;
    ended.kind = ControlKind::SessionEnded;
    ended.sessionId = kSession1;
    ended.actorId = 2;
    fixture.adapter->OnSessionEnded(ended);
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.roomResults.empty());
    Check(fixture.calls.resetCalls == 0);
}

PRISONMP_TEST(game_session_adapter_ended_for_other_session_is_traced_only) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    ControlMessage other;
    other.kind = ControlKind::SessionEnded;
    other.sessionId = 4242; // not our session
    other.actorId = 3;
    other.reason = DisconnectReason::None;
    fixture.adapter->OnSessionEnded(other);

    Check(fixture.adapter->Phase() == SessionPhase::Joined);
    Check(fixture.calls.roomResults.size() == 1); // only the zero-status success
    Check(fixture.calls.resetCalls == 0);
}

} // namespace

// The stock room callback can emit RPC 5 while it is still executing; if the
// proxy has not bound standalone forwarding yet, the RPC falls through to
// stock Photon. Binding must happen after
// validated acceptance but BEFORE the callback runs; host readiness must
// still only become claimable after the callback returns.
PRISONMP_TEST(game_session_adapter_binds_forwarding_before_stock_callback_runs) {
    GameRuntime runtime;
    runtime.Configure(StandaloneMode::Connect, false, {});
    GameSessionAdapter* adapterPtr = nullptr;
    bool bindCalled = false;
    bool callbackSawBinding = false;
    bool hostReadyDuringCallback = true;
    AssignedIdentity boundIdentity{};
    StockRole boundRole = StockRole::Unknown;

    GameSessionAdapter::Dependencies deps;
    deps.runManagedJoin = [] {};
    deps.bindStandaloneForwarding = [&](const AssignedIdentity& identity, StockRole role) {
        bindCalled = true;
        boundIdentity = identity;
        boundRole = role;
    };
    deps.deliverRoomResult = [&](bool, int32_t, const std::string&) {
        // Simulate the stock callback emitting/forwarding an RPC while it is
        // still executing: forwarding must already be bound at this point.
        callbackSawBinding = bindCalled;
        SessionReady ready;
        hostReadyDuringCallback = adapterPtr->PollHostReady(ready);
    };
    deps.resetSessionState = [] {};
    GameSessionAdapter adapter(runtime, std::move(deps));
    adapterPtr = &adapter;
    adapter.SetNonceGenerator([] { return kNonce1; });

    adapter.OnUserHostingAction();
    SessionRequest ignoredRequest;
    Check(adapter.PollSessionRequest(ignoredRequest));
    adapter.OnSessionAccepted(AcceptedNotice(StockRole::Host, kNonce1, 1, kToken));

    Check(bindCalled);
    Check(callbackSawBinding); // fails with the old call order
    Check(boundIdentity.actorId == 1 && boundIdentity.sessionId == kSession1);
    Check(boundIdentity.reconnectToken == kToken);
    Check(boundRole == StockRole::Host);
    Check(!hostReadyDuringCallback); // readiness is never asserted early
    SessionReady ready;
    Check(adapter.PollHostReady(ready)); // ...and becomes claimable after it returns
    Check(ready.sessionId == kSession1 && ready.actorId == 1 && ready.transferId == 0);
}

// The failure path must never bind forwarding: a rejected/malformed accept
// goes through the error callback and reset, with no binding in between.
PRISONMP_TEST(game_session_adapter_failure_never_binds_forwarding) {
    GameRuntime runtime;
    runtime.Configure(StandaloneMode::Connect, false, {});
    bool bindCalled = false;

    GameSessionAdapter::Dependencies deps;
    deps.runManagedJoin = [] {};
    deps.bindStandaloneForwarding = [&](const AssignedIdentity&, StockRole) {
        bindCalled = true;
    };
    deps.deliverRoomResult = [](bool, int32_t, const std::string&) {};
    deps.resetSessionState = [] {};
    GameSessionAdapter adapter(runtime, std::move(deps));
    adapter.SetNonceGenerator([] { return kNonce1; });

    adapter.OnBeginManagedJoin();
    SessionRequest ignoredRequest;
    Check(adapter.PollSessionRequest(ignoredRequest));
    // Wrong nonce: malformed accept, must fail closed.
    adapter.OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce2, 2, kToken));
    Check(!bindCalled);
    Check(adapter.Phase() == SessionPhase::Idle);
}

// Source checks read the proxy sources through the root injected by CMake.
std::string ReadSourceFile(const std::string& relativePath) {
    std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/" + relativePath,
                     std::ios::binary);
    if (!in) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

// A PrisonMP game never builds the game's Photon interface: the manager's
// constructor gets PrisonMP's own in its buffer, a stock launch keeps the
// stock one, and nothing calls the stock worker allocator any more. The
// interface is attached at manager capture and again after each session
// reset, whose stock stop detaches it.
PRISONMP_TEST(game_proxy_builds_its_own_network_interface) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const auto bodyOf = [&source](const std::string& head) {
        const size_t at = source.find(head);
        Check(at != std::string::npos);
        return at == std::string::npos ? std::string() : source.substr(at, source.find("\n}\n", at) - at);
    };
    const std::string hook = bodyOf("void* __fastcall InterfaceConstructorHook(void* buffer)");
    const size_t stockAt = hook.find("if (!g_runtime.StandaloneSessionEnabled())");
    const size_t originalAt = hook.find("return g_interfaceConstructor(buffer);");
    const size_t ownAt = hook.find("new (buffer) prisonmp::PrisonMPInterface(MakeInterfaceCallbacks())");
    Check(stockAt != std::string::npos && originalAt != std::string::npos && ownAt != std::string::npos);
    Check(stockAt < originalAt && originalAt < ownAt);
    Check(source.find("CreateNamedHook(\"InterfaceConstructor\", &InterfaceConstructorHook, &g_interfaceConstructor)") !=
          std::string::npos);
    Check(source.find("InterfaceWorkerInit") == std::string::npos);
    Check(source.find("TransportWorker") == std::string::npos);

    // Hosting and joining games both run on PrisonMP's interface, so both
    // attach it; a detached interface drops every send and dispatches nothing.
    const std::string attachGuard = "if (g_runtime.StandaloneSessionEnabled()) {\n";
    const std::string captured = bodyOf("void EnsureManagerCaptured(void* manager) {");
    const size_t capturedAt = captured.find("AttachInterface(\"manager-captured\")");
    Check(capturedAt != std::string::npos);
    Check(captured.rfind(attachGuard, capturedAt) != std::string::npos);
    const std::string reset = bodyOf("void RunManagerReset(const char* when) {");
    const size_t resetAt = reset.find("g_managerReset(manager)");
    const size_t attachAt = reset.find("AttachInterface(\"reset\")");
    Check(resetAt != std::string::npos && attachAt != std::string::npos && resetAt < attachAt);
    Check(reset.rfind(attachGuard, attachAt) > resetAt);
    Check(source.find("StandaloneMode::Connect) {\n        AttachInterface(") == std::string::npos);
    Check(source.find("StandaloneMode::Connect) {\n            AttachInterface(") == std::string::npos);

    bool destroyRequired = false;
    bool constructorRequired = false;
    for (const std::string_view name : prisonmp::kRequiredSignatureNames) {
        destroyRequired = destroyRequired || name == "GameStringDestroy";
        constructorRequired = constructorRequired || name == "InterfaceConstructor";
    }
    Check(destroyRequired && constructorRequired);
    const std::string signatures = ReadSourceFile("shared/include/prisonmp/game_signatures.h");
    Check(signatures.find("{\"GameStringDestroy\", 0xED220u, ") != std::string::npos);
    Check(signatures.find("{\"InterfaceConstructor\", 0x1257C0u, ") != std::string::npos);
    for (const char* gone : {"PhotonSend", "ReceiveDispatch", "InterfaceService", "LocalPlayerNumber", "RoomView",
                             "RawRoomStart", "RawRoomJoin", "RawSetPlayerName", "InterfaceWorkerInit"}) {
        Check(signatures.find(std::string("{\"") + gone + "\", 0x") == std::string::npos);
    }
}

// Every message into the game goes through PrisonMP's interface with its
// RPC id as a full 32-bit integer; nothing narrows it to a byte on the way.
PRISONMP_TEST(game_proxy_passes_receive_ids_as_32_bit_integers) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(source.find("void DispatchStockToGame(int32_t rpcId, int sender, const std::vector<uint8_t>& payload, uint64_t roomEpoch)") !=
          std::string::npos);
    Check(source.find("iface->DispatchRoom(rpcId, sender,") != std::string::npos);
    Check(source.find("iface->Dispatch(kCustomRpcId, 0,") != std::string::npos);
    Check(source.find("iface->Dispatch(kGameSpeedChangeRpcId, 0,") != std::string::npos);
    Check(source.find("static_cast<uint8_t>(stock.rpcId)") == std::string::npos);
    Check(source.find("g_receiveDispatch") == std::string::npos);
}

PRISONMP_TEST(game_proxy_snapshot_control_routed_through_standalone_receive) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(!source.empty());
    const size_t standaloneAt = source.find("void HandleStandaloneReceive(const ENetEvent& event) {");
    Check(standaloneAt != std::string::npos);
    const std::string standaloneBody = source.substr(standaloneAt, source.find("\n}\n", standaloneAt) - standaloneAt);

    // SnapshotControl: decoded in the standalone handler, filtered by the
    // local actor, submitted through the RPC 144 control path, evidenced.
    Check(standaloneBody.find("MessageType::SnapshotControl") != std::string::npos);
    Check(standaloneBody.find("event=snapshot-control-received") != std::string::npos);
    Check(standaloneBody.find("SubmitControlMessage(message);") != std::string::npos);
    // SnapshotData save envelopes and the save-path-aware StockEvent branch.
    Check(standaloneBody.find("MessageType::SnapshotData") != std::string::npos);
    Check(standaloneBody.find("event=save-count-received") != std::string::npos);
    // The old stock-compat receive path is gone.
    Check(source.find("HandleLegacyReceive") == std::string::npos);
}

// The ConfirmSpeed control is local-only (never sent to the server): it
// rides the same internal RPC 144 dispatch queue as a marker behind a queued
// stock speed change so the game thread can confirm actual application.
PRISONMP_TEST(game_session_control_confirm_speed_roundtrip) {
    ControlMessage confirm;
    confirm.kind = ControlKind::ConfirmSpeed;
    std::vector<uint8_t> encoded;
    Check(EncodeControlMessage(confirm, encoded));
    ControlMessage decoded;
    Check(DecodeControlMessage(encoded.data(), encoded.size(), decoded));
    Check(decoded.kind == ControlKind::ConfirmSpeed);
}

// Diagnostic-hook integration: the
// GameSpeedCallback observation MinHook patches the pinned entry, so a
// speed reader that re-reads the patched prologue fails its byte check and
// the driver aborts at prior-speed-read before any speed operation. The
// reader must derive the global from the PRESERVED ORIGINAL instructions
// (the MinHook trampoline, whose RIP-relative displacement MinHook rewrites
// to preserve the target), never from the hooked entry point.
PRISONMP_TEST(game_proxy_speed_reader_uses_preserved_original_callback) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(!source.empty());
    const size_t readerAt = source.find("bool ReadStockGameSpeed(int32_t* speedOut) {");
    Check(readerAt != std::string::npos);
    const size_t readerEnd = source.find("\n}\n", readerAt);
    Check(readerEnd != std::string::npos);
    const std::string readerBody = source.substr(readerAt, readerEnd - readerAt);
    // The reader must use the preserved original (trampoline) pointer and
    // must NOT consult the patched g_addresses entry for its prologue bytes.
    Check(readerBody.find("g_gameSpeedCallback") != std::string::npos);
    Check(readerBody.find("FindSignatureAddress(\"GameSpeedCallback\")") == std::string::npos);
    // The trampoline pointer must be declared before the reader (no
    // declaration-order hole), and the observation hook must be installed.
    Check(source.find("g_gameSpeedCallback = nullptr") < readerAt);
    Check(source.find("CreateNamedHook(\"GameSpeedCallback\"") != std::string::npos);
}

// Load-completion wiring pin: the per-chunk SaveReceive hook must NOT signal
// completion; the only completion evidence is the pinned SaveDecompressContinuation
// observation wired to the driver's decompress-success entry point.
PRISONMP_TEST(game_proxy_load_completion_wired_to_decompress_success) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(!source.empty());
    const size_t hookAt = source.find("void __fastcall SaveReceiveHook(");
    Check(hookAt != std::string::npos);
    const size_t hookEnd = source.find("\n}\n", hookAt);
    const std::string hookBody = source.substr(hookAt, hookEnd - hookAt);
    Check(hookBody.find("Decompress") == std::string::npos);
    Check(hookBody.find("OnStockSaveDecompressed") == std::string::npos);
    Check(source.find("CreateNamedHook(\"SaveDecompressContinuation\"") != std::string::npos);
    Check(source.find("OnSaveDecompressSucceeded") != std::string::npos);
}

// World-load gate pin: the sole Loaded release is the pinned, correlated
// SaveWorldLoad hook (exact original args forwarded, AL observed after the
// trampoline), with continuation-block correlation and an outermost guard so
// ordinary/foreign or nested loads cannot satisfy the gate.
PRISONMP_TEST(game_proxy_world_load_gate_wiring_and_correlation) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(!source.empty());
    Check(source.find("CreateNamedHook(\"SaveWorldLoad\"") != std::string::npos);
    Check(source.find("g_correlatedLoadBlock") != std::string::npos);
    Check(source.find("g_worldLoadObserving") != std::string::npos);
    Check(source.find("OnWorldLoadSucceeded") != std::string::npos);
    Check(source.find("OnWorldLoadFailed") != std::string::npos);
}

// Every stock send that reaches the interface counts toward the outbound
// drain gate exactly once, before it is forwarded or dropped.
PRISONMP_TEST(game_proxy_interface_send_counts_each_actual_send_once) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t at = source.find("void InterfaceSend(int32_t id, const void* options, const void* payload) {");
    Check(at != std::string::npos);
    const std::string body = source.substr(at, source.find("\n}\n", at) - at);
    const size_t incrementAt = body.find("g_actualStockSends.fetch_add(1)");
    const size_t forwardAt = body.find("ForwardStockEvent(id, options, payload)");
    Check(incrementAt != std::string::npos && forwardAt != std::string::npos && incrementAt < forwardAt);
    Check(body.find("g_actualStockSends.fetch_add") == body.rfind("g_actualStockSends.fetch_add"));
    Check(source.find("callbacks.send = &InterfaceSend;") != std::string::npos);
}

// Stock authority is "single-player, or local
// Photon actor == 1" (manager vtable+0x38, 0x3C3FC0). The local actor comes
// from the Photon interface getter (vtable+0x58, 0x126130), which returns -1
// unless the stock room join ran. Standalone suppresses that join, so the
// host acted as a client and re-sent every authority action to actor 1.
// Once standalone forwarding is bound, the getter must report the
// server-assigned actor; otherwise the stock value stands.
PRISONMP_TEST(standalone_local_player_number_reports_bound_actor) {
    using prisonmp::StandaloneLocalPlayerNumber;
    Check(StandaloneLocalPlayerNumber(true, 1, true, -1) == 1);
    Check(StandaloneLocalPlayerNumber(true, 2, false, -1) == 2);
    Check(StandaloneLocalPlayerNumber(true, 8, false, -1) == 8);
    Check(StandaloneLocalPlayerNumber(false, 1, true, -1) == -1);
    Check(StandaloneLocalPlayerNumber(false, 2, false, 5) == 5);
    Check(StandaloneLocalPlayerNumber(true, 0, false, -1) == -1);
    Check(StandaloneLocalPlayerNumber(true, 9, false, -1) == -1);
}

// Actor 1 of a server's own world is a player until the server elects it:
// it must not pass the stock authority check (local number 1) before that.
PRISONMP_TEST(standalone_local_player_number_simulator_candidate) {
    using prisonmp::StandaloneLocalPlayerNumber;
    Check(StandaloneLocalPlayerNumber(true, 1, false, -1) == prisonmp::kSimulatorCandidatePlayerNumber);
    Check(prisonmp::kSimulatorCandidatePlayerNumber != 1);
    Check(StandaloneLocalPlayerNumber(true, 1, true, -1) == 1);
    Check(StandaloneLocalPlayerNumber(true, 3, true, -1) == 3);
}

// On the elected simulator the stock speed buttons and keys
// wrote the world's speed directly (no RPC 96), so the server could not drop
// them. The authority check answers false at exactly those three pinned call
// sites while a session is active, and a watchdog puts any other drift back
// to the server's speed.
PRISONMP_TEST(game_proxy_fixed_speed_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(!source.empty());
    Check(source.find("CreateNamedHook(\"ManagerIsAuthority\", &ManagerIsAuthorityHook") != std::string::npos);
    for (const char* site : {"{\"SpeedButtonAuthorityCheck\", 0x14}", "{\"SpeedKeyAuthorityCheck\", 0x14}",
                             "{\"PauseKeyAuthorityCheck\", 0x0D}", "{\"ResumeKeyAuthorityCheck\", 0x14}"}) {
        Check(source.find(site) != std::string::npos);
    }
    // The buttons themselves: drawn and pressed as SpeedStrip says, and a
    // press is only ever a chat command, never the game's own speed change.
    Check(source.find("CreateNamedHook(\"ClockButtonRender\", &ClockButtonRenderHook") != std::string::npos);
    Check(source.find("CreateNamedHook(\"ClockButtonEvent\", &ClockButtonEventHook") != std::string::npos);
    const size_t eventAt = source.find("void __fastcall ClockButtonEventHook(");
    Check(eventAt != std::string::npos);
    const std::string event = source.substr(eventAt, source.find("\n}\n", eventAt) - eventAt);
    const size_t pressAt = event.find("g_windowButtonEvent(window, input);");
    Check(event.find("SpeedStripMode::Game") < pressAt && pressAt != std::string::npos);
    Check(event.find("g_clockButtonEvent(", pressAt) == std::string::npos);
    Check(event.find("QueueChatLine(", pressAt) != std::string::npos);
    Check(source.find("g_speedStrip.OnSessionReset();") != std::string::npos);
    // A paused room does not simulate, whatever the game does to its speed.
    const size_t simulateAt = source.find("void __fastcall WorldSimulateHook(");
    const std::string simulate = source.substr(simulateAt, source.find("\n}\n", simulateAt) - simulateAt);
    const size_t heldAt = simulate.find("SpeedControlsLocked() && g_serverSpeed.load() == 0");
    Check(heldAt != std::string::npos && heldAt < simulate.find("g_worldSimulate(world, dt);"));
    const size_t hookAt = source.find("bool __fastcall ManagerIsAuthorityHook(");
    Check(hookAt != std::string::npos);
    const std::string body = source.substr(hookAt, source.find("\n}\n", hookAt) - hookAt);
    Check(body.find("g_managerIsAuthority(self)") != std::string::npos);
    Check(body.find("SpeedControlsLocked()") != std::string::npos);
    Check(body.find("_ReturnAddress()") != std::string::npos);
    Check(body.find("g_speedControlReturns") != std::string::npos);
    const size_t loopAt = source.find("DriveSnapshotTransfer(server);\n            EnforceServerSpeed();");
    Check(loopAt != std::string::npos);
    const size_t applyAt = source.find("void ApplyServerResourceSpeed(");
    const std::string apply = source.substr(applyAt, source.find("\n}\n", applyAt) - applyAt);
    Check(apply.find("g_serverSpeed = speed;") != std::string::npos);
}

// A player who leaves for a prison of their own takes neither the room's speed
// nor its pause along: the buttons, the keys and the simulation are the game's
// again. Only the session's own state may say so, because the forwarding stays
// ready after a leave.
PRISONMP_TEST(game_proxy_leaves_the_rooms_speed_behind) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const auto body = [&source](const std::string& head) {
        const size_t at = source.find(head);
        Check(at != std::string::npos);
        return source.substr(at, source.find("\n}\n", at) - at);
    };
    const std::string locked = body("bool SpeedControlsLocked() {");
    Check(locked.find("g_inRoom.load()") != std::string::npos);
    Check(locked.find("g_standaloneForwardingReady") == std::string::npos);
    const std::string leave = body("void __fastcall LeaveHook(");
    const size_t keptAt = leave.find("event=leave-kept-session");
    Check(keptAt != std::string::npos && leave.find("g_inRoom = false;") > keptAt);
    Check(leave.find("g_inRoom = false;") != std::string::npos);
    const size_t bindAt = source.find("deps.bindStandaloneForwarding =");
    const size_t resetAt = source.find("deps.resetSessionState =");
    Check(bindAt != std::string::npos && resetAt != std::string::npos);
    Check(source.find("g_inRoom = true;", bindAt) < resetAt);
    Check(source.find("g_inRoom = false;", resetAt) < source.find("deps.reconnectTestPending =", resetAt));
}

PRISONMP_TEST(game_proxy_typeless_object_load_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(!source.empty());
    Check(source.find("CreateNamedHook(\"ReadNewObject\", &ReadNewObjectHook, &g_readNewObject)") != std::string::npos);
    Check(source.find("ResolveDirectCall(\"PlainWorldObjectCreate\", plainCreate)") != std::string::npos);
    Check(source.find("kPlainWorldObjectSize = 0x238") != std::string::npos);
    Check(source.find("kWorldObjectLoadSlot = 0x100") != std::string::npos);
    Check(source.find("kWorldObjectTypeOffset = 0x40") != std::string::npos);
    const size_t hookAt = source.find("void* __fastcall ReadNewObjectHook(");
    Check(hookAt != std::string::npos);
    const std::string body = source.substr(hookAt, source.find("\n}\n", hookAt) - hookAt);
    Check(body.find("g_readNewObject(directory)") < body.find("g_worldObjectConstructor("));
    Check(body.find("g_worldObjectConstructor(") < body.find("kWorldObjectLoadSlot"));
    Check(body.find("kWorldObjectLoadSlot") < body.find("kWorldObjectTypeOffset) = 0"));
    Check(body.find("StandaloneSessionEnabled()") != std::string::npos);
}

PRISONMP_TEST(game_proxy_client_shakedown_waits_for_count_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(!source.empty());
    Check(source.find("CreateNamedHook(\"ClientContrabandUpdate\", &ClientContrabandUpdateHook, &g_clientContrabandUpdate)") !=
          std::string::npos);
    Check(source.find("kContrabandShakedownOffset = 0x60") != std::string::npos);
    Check(source.find("kContrabandRemainingOffset = 0x68") != std::string::npos);
    const size_t at = source.find("void __fastcall ClientContrabandUpdateHook(");
    Check(at != std::string::npos);
    const std::string body = source.substr(at, source.find("\n}\n", at) - at);
    Check(body.find("StandaloneSessionEnabled()") != std::string::npos);
    Check(body.find("g_shakedownCountSeen = true") < body.find("*remaining = 1;"));
    Check(body.find("*remaining = 1;") < body.find("*remaining = 0;"));
}

PRISONMP_TEST(game_proxy_world_simulation_waits_for_session_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(!source.empty());
    Check(source.find("CreateNamedHook(\"WorldSimulate\", &WorldSimulateHook, &g_worldSimulate)") != std::string::npos);
    Check(source.find("ResolveDirectCall(\"WorldUpdateDispatch\", updateDispatch)") != std::string::npos);
    Check(source.find("RelativeCallTarget(updateDispatch + 0x22)") != std::string::npos);
    const size_t at = source.find("void __fastcall WorldSimulateHook(");
    Check(at != std::string::npos);
    const std::string body = source.substr(at, source.find("\n}\n", at) - at);
    Check(body.find("StandaloneSessionEnabled()") != std::string::npos);
    Check(body.find("g_standaloneForwardingReady.load()") != std::string::npos);
    Check(body.find("g_worldSimulate(world, dt)") < body.find("g_worldClientUpdate(world, dt)"));
}

// A game started for a server that never answered, or whose session is over:
// the prison the player opens next is their own. It runs, and the join the
// game was started for does not begin behind their back.
PRISONMP_TEST(game_proxy_own_prison_runs_and_a_late_server_does_not_take_the_game) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(!source.empty());
    const size_t simulateAt = source.find("void __fastcall WorldSimulateHook(");
    const std::string simulate = source.substr(simulateAt, source.find("\n}\n", simulateAt) - simulateAt);
    Check(simulate.find("g_ownPrison.load()") != std::string::npos &&
          simulate.find("g_ownPrison.load()") < simulate.find("g_worldSimulate(world, dt);"));
    // The prison behind the main menu runs, whatever the session does. Any
    // other map that is built ends that.
    Check(simulate.find("g_menuPrison.load() ||") != std::string::npos &&
          simulate.find("g_menuPrison.load() ||") < simulate.find("g_worldSimulate(world, dt);"));
    Check(source.find("std::atomic<bool> g_menuPrison{true};") != std::string::npos);
    // The chat is out of sight from the start of a join to the server's
    // prison on screen.
    const size_t hostAt = source.find("void __fastcall HostHook(");
    const std::string host = source.substr(hostAt, source.find("\n}\n", hostAt) - hostAt);
    Check(host.find("g_joinBegun = true;") != std::string::npos &&
          host.find("g_joinBegun = true;") < host.find("g_host(self, a, b, c);"));
    Check(source.find("prisonmp::ChatOverlay::SetHidden(g_joinBegun.load() && !g_serverWorldLoaded.load());") !=
          std::string::npos);
    const size_t leaveAt = source.find("void __fastcall LeaveHook(");
    Check(leaveAt != std::string::npos);
    const std::string leave = source.substr(leaveAt, source.find("\n}\n", leaveAt) - leaveAt);
    Check(leave.find("g_joinBegun = false;") > leave.find("event=leave-kept-session") &&
          leave.find("g_joinBegun = false;") != std::string::npos);
    // Only a leave that ends the session for this game, not one the session is kept through.
    const size_t keptAt = leave.find("event=leave-kept-session");
    const size_t ownAt = leave.find("g_ownPrison = true;");
    Check(keptAt != std::string::npos && ownAt != std::string::npos && keptAt < ownAt);
    const size_t droppedAt = leave.find("!g_startupJoinDropped.exchange(true)");
    Check(droppedAt != std::string::npos && ownAt < droppedAt);
    // The menu changing the prison behind it is nobody going on alone: the
    // game goes on waiting for its server.
    const size_t attractAt = leave.find("if (g_attractMapClose.load()) {");
    const size_t elseAt = leave.find("} else {", attractAt);
    Check(attractAt != std::string::npos && elseAt != std::string::npos && attractAt < elseAt && elseAt < ownAt);
    Check(leave.find("event=menu-prison-changed") > attractAt && leave.find("event=menu-prison-changed") < elseAt);
    const size_t closeAt = source.find("void __fastcall CloseMapHook(");
    const std::string close = source.substr(closeAt, source.find("\n}\n", closeAt) - closeAt);
    const size_t markAt = close.find("const bool outer = g_attractMapClose.exchange(attract);");
    Check(markAt != std::string::npos && markAt < close.find("g_closeMap(app, leaveNetwork);") &&
          close.find("g_closeMap(app, leaveNetwork);") < close.find("g_attractMapClose = outer;"));
    Check(close.find("const bool attract = ClosedByAttractScreen();") < markAt &&
          close.find("g_menuPrison = attract;") > close.find("g_attractMapClose = outer;"));
    Check(source.find("RelativeCallTarget(attractCall) == module + kLoadMap &&") != std::string::npos);
    // Dropped only when the server has not answered at all: a join that waits for the mod scan goes on.
    Check(leave.find("!g_beginJoinSubmitted.load() &&") != std::string::npos &&
          leave.find("!g_enetAccepted.load() && !g_startupJoinDropped.exchange(true)") != std::string::npos);
    Check(source.find("const bool maySubmit = !g_startupJoinDropped.load() &&") != std::string::npos);
    Check(source.find("&& !g_refused.load() && !g_startupJoinDropped.load();") != std::string::npos);
    // A session that binds takes the prison back.
    const size_t boundAt = source.find("g_standaloneForwardingReady = true;\n        g_ownPrison = false;");
    Check(boundAt != std::string::npos);
}

// Accept on the game's "Mods Updated" box never saves the menu's or the
// server's prison over the player's autosave, and never reloads mods under
// the server's set. A session that the game's own mods reload ends says so.
PRISONMP_TEST(game_proxy_mods_updated_box_is_harmless_in_a_session) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(source.find("CreateNamedHook(\"ModsUpdatedAccept\", &ModsUpdatedAcceptHook, &g_modsUpdatedAccept)") !=
          std::string::npos);
    const size_t acceptAt = source.find("void __fastcall ModsUpdatedAcceptHook(");
    Check(acceptAt != std::string::npos);
    const std::string accept = source.substr(acceptAt, source.find("\n}\n", acceptAt) - acceptAt);
    Check(accept.find("!g_ownPrison.load() || prisonmp::game_mods::ServerSetInPlace()") != std::string::npos);
    // The box still closes, through the slot the game's own code ends on.
    Check(accept.find("table[3])(box);") < accept.find("return;") &&
          accept.find("return;") < accept.find("g_modsUpdatedAccept(modSystem, box);"));
    const std::string mods = ReadSourceFile("client/src/game_mods.cpp");
    Check(mods.find("return g_shared.scannedWithSet || g_shared.switchArmed;") != std::string::npos);
    Check(mods.find("return g_mapReloadDepth > 0;") != std::string::npos);
    const size_t leaveAt = source.find("void __fastcall LeaveHook(");
    const std::string leave = source.substr(leaveAt, source.find("\n}\n", leaveAt) - leaveAt);
    const size_t saidAt = leave.find("event=session-left reason=game-mods-reload");
    Check(saidAt != std::string::npos && saidAt < leave.find("g_inRoom = false;") &&
          leave.find("g_inRoom.load() && prisonmp::game_mods::InGameReload()") < saidAt);
}

PRISONMP_TEST(game_proxy_staff_budget_limit_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(source.find("CreateNamedHook(\"StaffBudgetAllows\", &StaffBudgetAllowsHook, &g_staffBudgetAllows)") !=
          std::string::npos);
    Check(source.find("(accepted.features & prisonmp::kFeatureNoStaffBudgetLimit) != 0") != std::string::npos);
    const size_t at = source.find("bool __fastcall StaffBudgetAllowsHook(");
    Check(at != std::string::npos);
    const std::string body = source.substr(at, source.find("\n}\n", at) - at);
    Check(body.find("ServerPrisonLoaded() && g_noStaffBudgetLimit.load()") < body.find("return true;"));
    Check(body.find("return true;") < body.find("return g_staffBudgetAllows(finance, dailyChange);"));
    // An older server sends no such bit, and a game never claims it.
    Check((prisonmp::kFeatures & prisonmp::kFeatureNoStaffBudgetLimit) == 0);
}

// Each message handed to the game leaves one receive-dispatch line, the
// per-message trace the live checks count after every session reset.
PRISONMP_TEST(game_proxy_logs_each_delivery_to_the_game) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t at = source.find("callbacks.delivered = [](int32_t id, int32_t sender) {");
    Check(at != std::string::npos);
    const std::string body = source.substr(at, source.find("\n    };", at) - at);
    Check(body.find("Postf(\"event=receive-dispatch id=%d sender=%d tid=%lu\", id, sender, GetCurrentThreadId());") !=
          std::string::npos);
}

PRISONMP_TEST(game_proxy_local_player_number_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t at = source.find("callbacks.localPlayerNumber = [](int32_t stockValue) {");
    Check(at != std::string::npos);
    const std::string body = source.substr(at, source.find("\n    };", at) - at);
    Check(body.find("StandaloneLocalPlayerNumber(") != std::string::npos);
    Check(body.find("g_standaloneForwardingReady") != std::string::npos);
    Check(body.find("stockValue);") != std::string::npos);
}

// The stock RPC1 SetNumSaveDataChunks codec
// (host 0x3E57E0, joiner 0x3E5DB0) mixes the host's 15 content flags with the
// sizes at +0x30 and +0x50 of the room view returned by manager vtable+0x58
// and divides by their sum on the joiner. Standalone never joins a Photon
// room, so both sizes were zero and the joiner divided by zero. Every
// PrisonMP client must report the same non-empty room view.
namespace {
int32_t StockRoomCodecDivisor(const prisonmp::StockRoomView& view) {
    return static_cast<int32_t>(view.strings[1].size + view.strings[2].size);
}
int32_t StockEncodeContentMask(const prisonmp::StockRoomView& view, int32_t chunks, int32_t mask) {
    const uint32_t b = static_cast<uint32_t>(view.strings[2].size);
    const uint32_t c = static_cast<uint32_t>(StockRoomCodecDivisor(view));
    const uint32_t mixed = b * c * c + static_cast<uint32_t>(chunks);
    return static_cast<int32_t>(((static_cast<uint32_t>(mask) + 0x1650u) * c) ^ mixed ^ c);
}
int32_t StockDecodeContentMask(const prisonmp::StockRoomView& view, int32_t chunks, int32_t second) {
    const uint32_t b = static_cast<uint32_t>(view.strings[2].size);
    const uint32_t c = static_cast<uint32_t>(StockRoomCodecDivisor(view));
    const uint32_t mixed = c * c * b + static_cast<uint32_t>(chunks);
    const int32_t value = static_cast<int32_t>(mixed ^ c ^ static_cast<uint32_t>(second));
    return value / static_cast<int32_t>(c) - 0x1650;
}
} // namespace

PRISONMP_TEST(standalone_room_view_matches_stock_layout_and_round_trips_content_mask) {
    const prisonmp::StockRoomView& view = prisonmp::StandaloneRoomView();
    const auto* base = reinterpret_cast<const uint8_t*>(&view);
    Check(sizeof(prisonmp::StockRoomView) == 0x60);
    Check(reinterpret_cast<const uint8_t*>(&view.strings[1].size) - base == 0x30);
    Check(reinterpret_cast<const uint8_t*>(&view.strings[2].size) - base == 0x50);
    for (const auto& text : view.strings) {
        Check(text.capacity == 15);
        Check(text.size > 0 && text.size <= 15);
        Check(text.data[text.size] == '\0');
    }
    Check(&prisonmp::StandaloneRoomView() == &view);
    Check(StockRoomCodecDivisor(view) > 0);
    for (int32_t chunks = 1; chunks <= 4; ++chunks) {
        for (int32_t mask = 0; mask < (1 << 15); ++mask) {
            const int32_t second = StockEncodeContentMask(view, chunks, mask);
            if (StockDecodeContentMask(view, chunks, second) != mask) {
                Check(false);
                return;
            }
        }
    }
}

PRISONMP_TEST(game_proxy_room_view_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t at = source.find("callbacks.roomView = []() -> const void* {");
    Check(at != std::string::npos);
    const std::string body = source.substr(at, source.find("\n    };", at) - at);
    const size_t readyAt = body.find("if (!g_standaloneForwardingReady.load()) {");
    const size_t stockAt = body.find("return nullptr;");
    const size_t viewAt = body.find("return &prisonmp::StandaloneRoomView();");
    Check(readyAt != std::string::npos && stockAt != std::string::npos && viewAt != std::string::npos);
    Check(readyAt < stockAt && stockAt < viewAt);
}

// Both chunks arrived and stock logged "Now
// decompressing", but the manager's save compression queue (+0x540) held the
// job with no thread: stock manager Start (vtable slot 0, 0x3C3DB0) starts
// that thread, and standalone joiners never run Start because it would
// re-initialize the Photon worker without the loopback address.
PRISONMP_TEST(joiner_save_queue_starts_only_for_unstarted_client) {
    using prisonmp::ShouldStartJoinerQueue;
    using prisonmp::StockRole;
    Check(ShouldStartJoinerQueue(StockRole::Client, false));
    Check(!ShouldStartJoinerQueue(StockRole::Client, true));
    Check(!ShouldStartJoinerQueue(StockRole::Host, false));
    Check(!ShouldStartJoinerQueue(StockRole::Unknown, false));
}

PRISONMP_TEST(game_proxy_joiner_save_queue_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t fnAt = source.find("void EnsureJoinerManagerQueues(");
    Check(fnAt != std::string::npos);
    const std::string body = source.substr(fnAt, source.find("\n}\n", fnAt) - fnAt);
    Check(body.find("\"ManagerStartSaveQueue\"") != std::string::npos);
    Check(body.find("ShouldStartJoinerQueue(") != std::string::npos);
    const size_t helperAt = source.find("bool StartStockManagerQueue(");
    Check(helperAt != std::string::npos);
    const std::string helper =
        source.substr(helperAt, source.find("\n}\n", helperAt) - helperAt);
    Check(helper.find("0x15F7A0") != std::string::npos);
    const size_t bindAt = source.find("deps.bindStandaloneForwarding");
    Check(bindAt != std::string::npos);
    Check(source.find("EnsureJoinerManagerQueues(role)", bindAt) != std::string::npos);
    bool required = false;
    for (const std::string_view name : prisonmp::kRequiredSignatureNames) {
        required = required || name == "ManagerStartSaveQueue";
    }
    Check(required);
}

// After a complete join with speed 1 applied,
// the joiner sim stayed static. Stock manager Start (0x3C3DB0) first starts
// the +0x1C8 queue that the RPC9 DirectoryData handler (0x3CE390) pushes host
// world updates into, then sets +0x3D8. On the joiner that queue had no
// thread and its backlog grew from 6799 to 6844 in 3 s; the host's was empty.
PRISONMP_TEST(game_proxy_joiner_directory_queue_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t fnAt = source.find("void EnsureJoinerManagerQueues(");
    Check(fnAt != std::string::npos);
    const std::string body = source.substr(fnAt, source.find("\n}\n", fnAt) - fnAt);
    const size_t directoryAt = body.find("\"ManagerStartDirectoryQueue\"");
    const size_t saveAt = body.find("\"ManagerStartSaveQueue\"");
    Check(directoryAt != std::string::npos);
    Check(saveAt != std::string::npos && directoryAt < saveAt);
    Check(body.find("0x1C8") != std::string::npos);
    Check(body.find("manager[0x3D8] = 1") != std::string::npos);
    bool required = false;
    for (const std::string_view name : prisonmp::kRequiredSignatureNames) {
        required = required || name == "ManagerStartDirectoryQueue";
    }
    Check(required);
    const std::string signatures = ReadSourceFile("shared/include/prisonmp/game_signatures.h");
    Check(signatures.find("{\"ManagerStartDirectoryQueue\", 0x3C3DDDu, "
                          "\"48 8D 8F C8 01 00 00 E8 ? ? ? ? C6 87 D8 03 00 00 01\"}") !=
          std::string::npos);
}

// Stock manager Start (0x3C3DB0) also registers the shared sounds, for the
// simulator that sends them and for the games that play them.
PRISONMP_TEST(game_proxy_shared_sounds_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const auto bodyOf = [&source](const char* start) {
        const size_t at = source.find(start);
        Check(at != std::string::npos);
        return source.substr(at, source.find("\n}\n", at) - at);
    };
    // After both queues and outside their role checks.
    const std::string queues = bodyOf("void EnsureJoinerManagerQueues(");
    const size_t call = queues.find("\n    EnsureSharedSounds(manager);");
    Check(call != std::string::npos && queues.find("save-queue-started") < call);
    const std::string start = bodyOf("void EnsureSharedSounds(");
    Check(start.find("kSharedSounds = 0x930") != std::string::npos);
    Check(start.find("kRegistered = 0x28") != std::string::npos);
    Check(start.find("return;") < start.find("\"ManagerStartSharedSounds\""));
}

// After a complete join the joiner's clock
// stayed frozen. The save is serialized at speed 0, and the injected RPC96
// GameSpeedChange only applies on the authority, so the joiner never ran the
// stock GameSpeedCallback. The joiner applies the host's prior speed with a
// local-only control that runs the callback on the game thread.
PRISONMP_TEST(game_session_control_apply_joiner_speed_roundtrip) {
    ControlMessage apply;
    apply.kind = ControlKind::ApplyJoinerSpeed;
    apply.speed = 3;
    std::vector<uint8_t> encoded;
    Check(EncodeControlMessage(apply, encoded));
    ControlMessage decoded;
    Check(DecodeControlMessage(encoded.data(), encoded.size(), decoded));
    Check(decoded.kind == ControlKind::ApplyJoinerSpeed);
    Check(decoded.speed == 3);
    apply.speed = -1;
    Check(!EncodeControlMessage(apply, encoded));
    encoded.back() = 0xFF;
    Check(!DecodeControlMessage(encoded.data(), encoded.size(), decoded));
}

PRISONMP_TEST(game_proxy_joiner_speed_uses_stock_callback) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t driveAt = source.find("void DriveSnapshotTransfer(");
    Check(driveAt != std::string::npos);
    const std::string drive = source.substr(driveAt, source.find("\n}\n", driveAt) - driveAt);
    Check(drive.find("ControlKind::ApplyJoinerSpeed") != std::string::npos);
    const size_t caseAt = source.find("case prisonmp::ControlKind::ApplyJoinerSpeed:");
    Check(caseAt != std::string::npos);
    const std::string body = source.substr(caseAt, source.find("break;", caseAt) - caseAt);
    Check(body.find("GameSpeedCallbackHook(") != std::string::npos);
}

// The standalone proxy verifies the delivered client resource set and
// answers ResourceReady before the server may accept its session. A failed
// verification disconnects with ResourceMismatch; nothing received is run.
PRISONMP_TEST(game_proxy_resource_delivery_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t fnAt = source.find("void HandleResourceDelivery(");
    Check(fnAt != std::string::npos);
    const std::string body = source.substr(fnAt, source.find("\n}\n", fnAt) - fnAt);
    Check(body.find("g_resources.OnManifest(") != std::string::npos);
    Check(body.find("g_resources.OnChunk(") != std::string::npos);
    Check(body.find("EncodeResourceReady(") != std::string::npos);
    Check(body.find("DisconnectReason::ResourceMismatch") != std::string::npos);
    const size_t receiveAt = source.find("void HandleStandaloneReceive(");
    Check(receiveAt != std::string::npos);
    const std::string receive =
        source.substr(receiveAt, source.find("\n}\n", receiveAt) - receiveAt);
    Check(receive.find("MessageType::ResourceManifest") != std::string::npos);
    Check(receive.find("MessageType::ResourceChunk") != std::string::npos);
    const size_t requestAt = source.find("EncodeSessionRequest(request)");
    Check(requestAt != std::string::npos);
    const size_t resetAt = source.rfind("g_resources = prisonmp::ResourceReceiver{};", requestAt);
    Check(resetAt != std::string::npos && requestAt - resetAt < 600);
}

// The standalone proxy runs verified client entries through the
// shared ClientResourceHost and applies an authorized server speed control
// through the same stock paths as the snapshot resume (RPC96 dispatch on the
// host, the joiner-speed control on joiners). The host is reset with every
// SessionRequest and armed only after the set is verified.
PRISONMP_TEST(game_proxy_resource_event_wiring) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t receiveAt = source.find("void HandleStandaloneReceive(");
    Check(receiveAt != std::string::npos);
    const std::string receive = source.substr(receiveAt, source.find("\n}\n", receiveAt) - receiveAt);
    Check(receive.find("MessageType::ResourceEvent") != std::string::npos);
    Check(receive.find("g_resourceHost.OnEvent(") != std::string::npos);
    const size_t deliveryAt = source.find("void HandleResourceDelivery(");
    Check(deliveryAt != std::string::npos);
    const std::string delivery = source.substr(deliveryAt, source.find("\n}\n", deliveryAt) - deliveryAt);
    const size_t readyAt = delivery.find("g_resourceReadySent = true;");
    const size_t armAt = delivery.find("g_resourceHost.SetResources(g_resources.Resources());");
    Check(readyAt != std::string::npos && armAt != std::string::npos && readyAt < armAt);
    const size_t requestAt = source.find("EncodeSessionRequest(request)");
    const size_t resetAt = source.rfind("g_resourceHost.Reset();", requestAt);
    Check(resetAt != std::string::npos && requestAt - resetAt < 600);
    Check(source.find("    g_serverSpeed = speed;\n    ApplySpeedHere(speed);") != std::string::npos);
    const size_t speedAt = source.find("void ApplySpeedHere(");
    Check(speedAt != std::string::npos);
    const std::string speed = source.substr(speedAt, source.find("\n}\n", speedAt) - speedAt);
    Check(speed.find("LocalIsAuthority()") != std::string::npos);
    const size_t authorityAt = source.find("bool LocalIsAuthority() {");
    Check(authorityAt != std::string::npos);
    const std::string authority =
        source.substr(authorityAt, source.find("\n}\n", authorityAt) - authorityAt);
    Check(authority.find("StandaloneMode") == std::string::npos);
    Check(authority.find("g_localAuthority") != std::string::npos);
    Check(speed.find("SubmitStockGameSpeed(speed);") != std::string::npos);
    Check(speed.find("ControlKind::ApplyJoinerSpeed") != std::string::npos);
}

// A default game client (no PrisonMP mode) opens no custom
// connection. The only ENet client loop is RunEnetClient, it is the only place
// that connects, and it starts only behind the mode != None gate.
PRISONMP_TEST(game_proxy_default_mode_opens_no_connection) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    size_t calls = 0;
    for (size_t at = source.find("RunEnetClient();"); at != std::string::npos;
         at = source.find("RunEnetClient();", at + 1)) {
        ++calls;
    }
    Check(calls == 1);
    const size_t gateAt = source.find("if (g_options.mode != prisonmp::StandaloneMode::None) {\n        RunEnetClient();");
    Check(gateAt != std::string::npos);
    Check(source.find("Postf(\"event=stock-mode-no-enet\");", gateAt) != std::string::npos);
    const size_t loopAt = source.find("void RunEnetClient() {");
    Check(loopAt != std::string::npos);
    const size_t loopEnd = source.find("\n}\n", loopAt);
    for (const char* call : {"enet_host_connect(", "enet_host_create("}) {
        for (size_t at = source.find(call); at != std::string::npos; at = source.find(call, at + 1)) {
            Check(at > loopAt && at < loopEnd);
        }
    }
}

// ForwardStockEvent ran on the game's Photon queue
// thread and called enet_peer_send while the network thread serviced the same
// ENet host. ENet is not thread-safe; the host's reliable gameplay stream
// stalled live (server received 206 of 765 forwarded events) and the host
// timed out during the snapshot pause. Game threads now only queue encoded
// events; the network thread alone sends them.
PRISONMP_TEST(outbound_gameplay_queue_fifo_and_bounds) {
    prisonmp::OutboundGameplayQueue queue(3, 10);
    Check(queue.Push({1, 2, 3}));
    Check(queue.Push({4, 5, 6}));
    Check(!queue.Push({7, 8, 9, 10, 11}));
    Check(queue.Push({7}));
    Check(!queue.Push({8}));
    Check(queue.Dropped() == 2);
    const auto drained = queue.Drain();
    Check(drained.size() == 3);
    Check((drained[0] == std::vector<uint8_t>{1, 2, 3}));
    Check((drained[1] == std::vector<uint8_t>{4, 5, 6}));
    Check(drained[2] == std::vector<uint8_t>{7});
    Check(queue.Drain().empty());
    Check(queue.Push({9, 9, 9}));
    queue.Clear();
    Check(queue.Drain().empty());
    Check(!queue.Push({}));
}

PRISONMP_TEST(outbound_gameplay_queue_concurrent_producers_keep_order) {
    static constexpr uint8_t kProducers = 4;
    static constexpr uint32_t kPerProducer = 2000;
    prisonmp::OutboundGameplayQueue queue(kProducers * kPerProducer, 1u << 20);
    std::vector<std::thread> producers;
    for (uint8_t p = 0; p < kProducers; ++p) {
        producers.emplace_back([&queue, p] {
            for (uint32_t i = 0; i < kPerProducer; ++i) {
                std::vector<uint8_t> item{p, static_cast<uint8_t>(i), static_cast<uint8_t>(i >> 8)};
                while (!queue.Push(item)) {
                }
            }
        });
    }
    std::vector<uint32_t> next(kProducers, 0);
    uint32_t received = 0;
    bool ordered = true;
    while (received < kProducers * kPerProducer) {
        for (const auto& item : queue.Drain()) {
            const uint32_t seq = static_cast<uint32_t>(item[1]) | (static_cast<uint32_t>(item[2]) << 8);
            ordered = ordered && item.size() == 3 && item[0] < kProducers && seq == next[item[0]];
            ++next[item[0]];
            ++received;
        }
    }
    for (auto& producer : producers) {
        producer.join();
    }
    Check(ordered);
    Check(queue.Drain().empty());
    Check(queue.Dropped() == 0);
}

PRISONMP_TEST(game_proxy_enet_calls_stay_on_network_thread) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t fnAt = source.find("bool ForwardStockEvent(");
    Check(fnAt != std::string::npos);
    const std::string forward = source.substr(fnAt, source.find("\n}\n", fnAt) - fnAt);
    Check(forward.find("enet_") == std::string::npos);
    Check(forward.find("g_gameplayOutbound.Push(") != std::string::npos);
    const size_t loopAt = source.find("void RunEnetClient() {");
    Check(loopAt != std::string::npos);
    const std::string loop = source.substr(loopAt, source.find("\n}\n", loopAt) - loopAt);
    const size_t drainAt = loop.find("SendQueuedGameplay(server);");
    Check(drainAt != std::string::npos);
    Check(drainAt < loop.find("DriveStandaloneSession(server);"));
    const size_t disconnectAt = loop.find("case ENET_EVENT_TYPE_DISCONNECT:");
    Check(disconnectAt != std::string::npos);
    Check(loop.find("g_gameplayOutbound.Clear();", disconnectAt) != std::string::npos);
    const size_t sendAt = source.find("void SendQueuedGameplay(ENetPeer* server) {");
    Check(sendAt != std::string::npos);
    const std::string send = source.substr(sendAt, source.find("\n}\n", sendAt) - sendAt);
    Check(send.find("g_gameplayOutbound.Drain()") != std::string::npos);
    Check(send.find("Channel::Gameplay") != std::string::npos);
}


// The transport-drop path ran the stock ManagerReset and
// room callback on the network thread while the game thread was inside the
// stock manager (host crash at EXE+0x1260a6 reading a cleared manager+0x118).
// A dropped transport is now a local-only control handled on the game thread.
PRISONMP_TEST(game_session_control_transport_dropped_roundtrip) {
    ControlMessage dropped;
    dropped.kind = ControlKind::TransportDropped;
    dropped.transport = 70000;
    std::vector<uint8_t> encoded;
    Check(EncodeControlMessage(dropped, encoded));
    ControlMessage decoded;
    Check(DecodeControlMessage(encoded.data(), encoded.size(), decoded));
    Check(decoded.kind == ControlKind::TransportDropped);
    Check(decoded.transport == 70000);
}

// The server's Timeout only says that the connection held no session for too
// long. Every other reason answers the join.
PRISONMP_TEST(game_session_server_timeout_does_not_refuse_the_join) {
    Check(!prisonmp::RefusesJoin(DisconnectReason::Timeout));
    for (const DisconnectReason reason : {DisconnectReason::AuthFailed, DisconnectReason::ServerFull, DisconnectReason::Banned,
                                          DisconnectReason::ModMismatch, DisconnectReason::ServerShutdown}) {
        Check(prisonmp::RefusesJoin(reason));
    }
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(source.find("!prisonmp::RefusesJoin(disconnect.reason)") != std::string::npos);
    Check(source.find("dropped.transport = g_adapter ? g_adapter->Transport() : 0;") != std::string::npos);
    Check(source.find("g_adapter->OnTransportConnected();") != std::string::npos);
}

PRISONMP_TEST(game_proxy_transport_drop_runs_on_game_thread) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const std::string direct = "g_adapter->OnTransportDropped(message.transport);";
    const size_t directAt = source.find(direct);
    Check(directAt != std::string::npos);
    Check(source.find(direct, directAt + 1) == std::string::npos);
    const size_t caseAt = source.find("case prisonmp::ControlKind::TransportDropped:");
    Check(caseAt != std::string::npos);
    Check(directAt > caseAt && directAt < source.find("break;", caseAt));
    const size_t loopAt = source.find("void RunEnetClient() {");
    Check(loopAt != std::string::npos);
    const std::string loop = source.substr(loopAt, source.find("\n}\n", loopAt) - loopAt);
    const size_t disconnectAt = loop.find("case ENET_EVENT_TYPE_DISCONNECT:");
    Check(disconnectAt != std::string::npos);
    const std::string disconnect = loop.substr(disconnectAt, loop.find("default:", disconnectAt) - disconnectAt);
    Check(disconnect.find("ControlKind::TransportDropped") != std::string::npos);
    Check(disconnect.find("PollReconnectTransport(") == std::string::npos);
    Check(loop.find("g_adapter->PollReconnectTransport(") != std::string::npos);
}

// Firing 2 s after the room callback would land inside the joiner's
// snapshot transfer, so the reconnect test arms
// only once the joiner has sent its post-snapshot SessionReady.
PRISONMP_TEST(game_proxy_reconnect_test_arms_after_joiner_ready) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const std::string arm = "g_reconnectTestSchedule.Arm(";
    const size_t armAt = source.find(arm);
    Check(armAt != std::string::npos);
    Check(source.find(arm, armAt + 1) == std::string::npos);
    const size_t driveAt = source.find("void DriveSnapshotTransfer(ENetPeer* server) {");
    Check(driveAt != std::string::npos);
    const size_t driveEnd = source.find("\n}\n", driveAt);
    Check(armAt > driveAt && armAt < driveEnd);
    Check(armAt > source.find("EncodeSessionReady(ready)", driveAt));
}


// ManagerReset clears the interface pointer at +0x118
// that the stock interface service loop (vtable method 0x125E20) is iterating,
// and the session failure/end callbacks run inside that loop (crash at
// EXE+0x1260A6, host and joiner). A reset requested inside the loop waits for
// the outermost service call on the same thread to return.
PRISONMP_TEST(service_reentry_guard_defers_reset_until_outermost_exit) {
    prisonmp::ServiceReentryGuard guard;
    Check(guard.RequestReset());
    guard.Enter();
    Check(!guard.RequestReset());
    guard.Enter();
    Check(!guard.Leave());
    Check(guard.Leave());
    Check(!guard.Leave());
    guard.Enter();
    Check(!guard.Leave());
    Check(guard.RequestReset());
}

PRISONMP_TEST(game_proxy_session_reset_runs_outside_interface_service) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t resetAt = source.find("deps.resetSessionState = [] {");
    Check(resetAt != std::string::npos);
    const std::string reset = source.substr(resetAt, source.find("\n    };", resetAt) - resetAt);
    Check(reset.find("g_serviceGuard.RequestReset()") != std::string::npos);
    Check(reset.find("g_managerReset(") == std::string::npos);
    Check(source.find("callbacks.serviceBegin = [] { g_serviceGuard.Enter(); };") != std::string::npos);
    const size_t endAt = source.find("callbacks.serviceEnd = [] {");
    Check(endAt != std::string::npos);
    const std::string end = source.substr(endAt, source.find("\n    };", endAt) - endAt);
    const size_t leaveAt = end.find("g_serviceGuard.Leave()");
    const size_t runAt = end.find("RunManagerReset(\"after-service\")");
    Check(leaveAt != std::string::npos && runAt != std::string::npos && leaveAt < runAt);
    Check(source.find("g_managerReset(") == source.rfind("g_managerReset("));
}

// An idle host lost its transport in the menu and never
// reconnected, and the join timeout only ran while a peer existed, so hosting
// afterwards hung with the clock stopped and no dialog.
PRISONMP_TEST(game_proxy_idle_transport_reconnects_and_join_timeout_runs_without_peer) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t loopAt = source.find("void RunEnetClient() {");
    Check(loopAt != std::string::npos);
    const std::string loop = source.substr(loopAt, source.find("\n}\n", loopAt) - loopAt);
    Check(loop.find("g_adapter->WantsIdleTransport()") != std::string::npos);
    Check(loop.find("idleReconnect.PollDue(") != std::string::npos);
    const size_t connectAt = loop.find("case ENET_EVENT_TYPE_CONNECT:");
    Check(connectAt != std::string::npos);
    const std::string connect = loop.substr(connectAt, loop.find("break;", connectAt) - connectAt);
    // The delays start over once the server accepts the hello, not when the
    // transport connects: a game refused as it connects backs off.
    Check(connect.find("idleReconnect.Reset();") == std::string::npos);
    const size_t receiveAt = loop.find("HandleStandaloneReceive(event);");
    const size_t acceptedAt = loop.find("if (g_enetAccepted.load()) {", receiveAt);
    const size_t resetAt = loop.find("idleReconnect.Reset();");
    Check(receiveAt != std::string::npos && acceptedAt != std::string::npos && resetAt != std::string::npos);
    Check(receiveAt < acceptedAt && acceptedAt < resetAt);
    const size_t serviceAt = loop.find("enet_host_service(");
    const size_t tickAt = loop.find("g_adapter->Tick(");
    Check(serviceAt != std::string::npos && tickAt != std::string::npos && tickAt > serviceAt);
    const size_t driveAt = source.find("void DriveStandaloneSession(ENetPeer* server) {");
    Check(driveAt != std::string::npos);
    const std::string drive = source.substr(driveAt, source.find("\n}\n", driveAt) - driveAt);
    Check(drive.find("Tick(") == std::string::npos);
}

// The RPC 144 callback is reachable from
// remote senders (legacy custom events, stock Photon actors). Only sender 0,
// the local ENet worker, may submit internal control messages.
PRISONMP_TEST(game_proxy_control_messages_only_from_local_sender) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t callbackAt = source.find("void CustomRpcCallback(int sender, std::string value) {");
    Check(callbackAt != std::string::npos);
    const std::string callback =
        source.substr(callbackAt, source.find("\n}\n", callbackAt) - callbackAt);
    const size_t guardAt = callback.find("if (sender != 0) {");
    const size_t dispatchAt = callback.find("DispatchControlMessage(control);");
    Check(guardAt != std::string::npos && dispatchAt != std::string::npos && guardAt < dispatchAt);
    Check(callback.find("event=prisonmp-control-rejected") != std::string::npos);
}

// Under loss and jitter, joiner events sent right after
// its post-snapshot SessionReady overtook it (ENet orders only within one
// channel) and the server dropped them as pre-ready traffic.
// A menu rotation's stock Leave
// during the transfer stopped the received save from ever loading. The hook
// must decide before the stock Leave runs and skip it for a waiting joiner.
PRISONMP_TEST(game_proxy_menu_map_close_skips_stock_leave_for_waiting_joiner) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t hookAt = source.find("void __fastcall LeaveHook(");
    Check(hookAt != std::string::npos);
    const size_t keepAt = source.find("g_adapter->KeepsSessionOnMapClose()", hookAt);
    const size_t leaveAt = source.find("g_leave(self, a, b);", hookAt);
    Check(keepAt != std::string::npos && leaveAt != std::string::npos);
    Check(keepAt < leaveAt);
    const std::string guard = source.substr(keepAt, leaveAt - keepAt);
    Check(guard.find("return;") != std::string::npos);
}

PRISONMP_TEST(game_proxy_joiner_ready_shares_the_gameplay_channel) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t pollAt = source.find("g_snapshotDriver->PollSessionReady(&readyTransfer)");
    Check(pollAt != std::string::npos);
    const size_t sendAt = source.find("enet_peer_send(server, ", pollAt);
    Check(sendAt != std::string::npos);
    const std::string send = source.substr(sendAt, source.find(';', sendAt) - sendAt);
    Check(send.find("prisonmp::Channel::Gameplay") != std::string::npos);
}

// The server sends every player a SessionEnded for every session that ends
// (a leave, a kick, a timeout, a refused join). A game that aborted its own
// snapshot load on any of them never finished joining while somebody else
// left.
PRISONMP_TEST(game_session_ended_notice_is_own_only_for_this_session) {
    using prisonmp::EndsOwnSession;
    const AssignedIdentity identity{3, kSession1, kToken};
    Check(EndsOwnSession(identity, kSession1));
    Check(!EndsOwnSession(identity, kSession2));
    Check(!EndsOwnSession(identity, 0));
    Check(!EndsOwnSession(AssignedIdentity{}, 0));
    Check(!EndsOwnSession(AssignedIdentity{}, kSession1));
}

PRISONMP_TEST(game_proxy_other_session_end_never_aborts_the_local_load) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t branchAt = source.find("} else if (type == prisonmp::MessageType::SessionEnded) {");
    Check(branchAt != std::string::npos);
    const std::string branch =
        source.substr(branchAt, source.find("} else if (type == prisonmp::MessageType::StockEvent) {", branchAt) - branchAt);
    const size_t abortAt = branch.find("g_snapshotDriver->AbortLocal(");
    Check(abortAt != std::string::npos);
    Check(branch.find("g_snapshotDriver->AbortLocal(", abortAt + 1) == std::string::npos);
    const size_t guardAt = branch.rfind("if (", abortAt);
    Check(guardAt != std::string::npos);
    const std::string guard = branch.substr(guardAt, abortAt - guardAt);
    Check(guard.find("prisonmp::EndsOwnSession(g_runtime.Identity(), ended.sessionId)") != std::string::npos);
}

// An address ban is refused before the hello: the game says so once instead of
// sitting at the menu and asking again.
PRISONMP_TEST(game_session_connect_time_ban_is_final) {
    using prisonmp::RefusesForGood;
    Check(RefusesForGood(DisconnectReason::Banned, false));
    Check(!RefusesForGood(DisconnectReason::Banned, true));
    // Nor does asking again bring a DLC the game does not have.
    Check(RefusesForGood(DisconnectReason::MissingDlc, false));
    Check(!RefusesForGood(DisconnectReason::MissingDlc, true));
    Check(RefusesForGood(DisconnectReason::ProtocolMismatch, false));
    Check(!RefusesForGood(DisconnectReason::ServerFull, false));
}

PRISONMP_TEST(game_session_failure_retry_reasons) {
    using prisonmp::SessionFailureRetries;
    for (const DisconnectReason reason : {DisconnectReason::Timeout, DisconnectReason::ServerShutdown,
                                          DisconnectReason::InvalidSession, DisconnectReason::ServerFull}) {
        Check(SessionFailureRetries(reason));
    }
    for (uint16_t value = 0; value <= static_cast<uint16_t>(DisconnectReason::MissingDlc); ++value) {
        const auto reason = static_cast<DisconnectReason>(value);
        const bool retries = reason == DisconnectReason::Timeout || reason == DisconnectReason::ServerShutdown ||
                             reason == DisconnectReason::InvalidSession || reason == DisconnectReason::ServerFull;
        Check(SessionFailureRetries(reason) == retries);
    }
}

namespace {

ControlMessage OwnSessionEnded(const AdapterFixture& fixture, DisconnectReason reason) {
    ControlMessage ended;
    ended.kind = ControlKind::SessionEnded;
    ended.sessionId = fixture.runtime.Identity().sessionId;
    ended.actorId = fixture.runtime.Identity().actorId;
    ended.reason = reason;
    return ended;
}

// A game in the room: joined, world loaded, ready.
void JoinAndLoad(AdapterFixture& fixture, uint16_t actor = 2) {
    fixture.adapter->OnBeginManagedJoin();
    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, actor, kToken));
    fixture.adapter->OnJoinerWorldLoaded();
    Check(fixture.adapter->Phase() == SessionPhase::Joined);
}

} // namespace

// The server was stopped with games connected: each gets SessionEnded with
// ServerShutdown. The game keeps its world, shows no failure and runs no
// stock reset, drops authority and its token, and asks for a new session
// through the managed join once a transport is accepted again.
PRISONMP_TEST(game_session_server_shutdown_rejoins_when_the_server_is_back) {
    AdapterFixture fixture;
    JoinAndLoad(fixture, 1);

    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.adapter->Rejoining());
    Check(fixture.adapter->WantsIdleTransport());
    Check(fixture.calls.roomResults.size() == 1);
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.calls.releaseCalls == 1);
    Check(fixture.calls.managedJoinCalls == 1);
    Check(fixture.runtime.Identity().sessionId == 0);
    Check(fixture.runtime.Identity().reconnectToken == 0);
    SessionRequest none;
    Check(!fixture.adapter->PollSessionRequest(none));
    // The transport drop that follows the notice changes nothing.
    fixture.adapter->OnTransportDropped();
    Check(fixture.adapter->Rejoining());
    Check(!fixture.adapter->PollReconnectTransport(500));

    // The transport is accepted again at 40 s: the first attempt is due 1 s
    // later, once.
    Check(!fixture.adapter->PollRejoin(40000));
    Check(!fixture.adapter->PollRejoin(40999));
    Check(fixture.adapter->PollRejoin(41000));
    Check(!fixture.adapter->PollRejoin(41001));
    fixture.adapter->OnBeginManagedJoin();
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
    Check(fixture.calls.managedJoinCalls == 2);
    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    Check(request.role == StockRole::Client && request.reconnectToken == 0 && request.requestNonce == kNonce2);

    ControlMessage accepted = AcceptedNotice(StockRole::Client, kNonce2, 3, kToken);
    accepted.sessionId = kSession2;
    fixture.adapter->OnSessionAccepted(accepted);
    Check(fixture.adapter->Phase() == SessionPhase::Joined);
    Check(fixture.adapter->Rejoining());
    Check(fixture.calls.roomResults.size() == 2);
    Check(std::get<1>(fixture.calls.roomResults[1]) == 0);
    fixture.adapter->OnJoinerWorldLoaded();
    Check(!fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 0);
}

// The server comes back updated while a player waits to rejoin: the game stops
// trying and says why at once, not after five minutes.
PRISONMP_TEST(game_session_rejoin_ends_when_the_server_is_another_version) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));
    Check(fixture.adapter->Rejoining());
    // A reason that clears on its own does not end it.
    fixture.adapter->OnSessionRejected(DisconnectReason::ServerFull);
    Check(fixture.adapter->Rejoining() && fixture.calls.roomResults.size() == 1);

    fixture.adapter->OnSessionRejected(DisconnectReason::ProtocolMismatch);
    Check(!fixture.adapter->Rejoining());
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.roomResults.size() == 2);
    Check(std::get<1>(fixture.calls.roomResults[1]) == static_cast<int32_t>(DisconnectReason::ProtocolMismatch));
    Check(fixture.calls.resetCalls == 1);
    Check(!fixture.adapter->PollRejoin(60000));
}

// A game that never had the world of this server is not in the room: its
// join fails with the dialog, as before.
PRISONMP_TEST(game_session_server_shutdown_before_the_world_loaded_fails) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));

    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(!fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 1);
    Check(fixture.calls.roomResults.size() == 2);
    Check(std::get<1>(fixture.calls.roomResults[1]) == static_cast<int32_t>(DisconnectReason::ServerShutdown));
    Check(std::get<2>(fixture.calls.roomResults[1]) == "session failed: server-shutdown");
    Check(!fixture.adapter->PollRejoin(60000));
}

// The server was killed and is back before the reclaim attempts ran out: it
// no longer knows the token and refuses the reclaim. The game joins fresh.
PRISONMP_TEST(game_session_refused_reclaim_rejoins_without_the_token) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);

    fixture.adapter->OnTransportDropped();
    Check(fixture.calls.releaseCalls == 1);
    Check(fixture.adapter->PollReconnectTransport(1000));
    SessionRequest reclaim;
    Check(fixture.adapter->PollSessionRequest(reclaim));
    Check(reclaim.reconnectToken == kToken);
    fixture.adapter->OnSessionRejected(DisconnectReason::InvalidSession);

    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.adapter->Rejoining());
    Check(fixture.runtime.Identity().reconnectToken == 0);
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.calls.roomResults.size() == 1);
    Check(!fixture.adapter->PollReconnectTransport(2000));
    Check(!fixture.adapter->PollRejoin(3000));
    Check(fixture.adapter->PollRejoin(4000));
    fixture.adapter->OnBeginManagedJoin();
    SessionRequest fresh;
    Check(fixture.adapter->PollSessionRequest(fresh));
    Check(fresh.reconnectToken == 0);
}

// After a handover a rejoining game can be refused for a moment (a full
// room). It keeps asking with growing delays instead of sitting at the menu.
PRISONMP_TEST(game_session_refused_rejoin_retries_with_backoff) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::SimulatorChanged));
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
    Check(fixture.calls.releaseCalls == 1);
    Check(!fixture.adapter->Rejoining());

    uint64_t now = 100000;
    const uint64_t delays[] = {1000, 2000, 4000, 8000, 15000, 15000, 15000};
    int joins = fixture.calls.managedJoinCalls;
    for (const uint64_t delay : delays) {
        fixture.adapter->OnSessionRejected(DisconnectReason::ServerFull);
        Check(fixture.adapter->Phase() == SessionPhase::Idle);
        Check(fixture.adapter->Rejoining());
        Check(fixture.calls.roomResults.size() == 1);
        Check(fixture.calls.resetCalls == 0);
        Check(!fixture.adapter->PollRejoin(now));
        Check(!fixture.adapter->PollRejoin(now + delay - 1));
        Check(fixture.adapter->PollRejoin(now + delay));
        fixture.adapter->OnBeginManagedJoin();
        Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
        Check(fixture.calls.managedJoinCalls == ++joins);
        now += delay + 500;
    }
}

// Reasons that need the player or the operator are not retried. A game in the
// room keeps its world, shows no stock popup and waits for its player.
PRISONMP_TEST(game_session_final_reasons_never_rejoin) {
    for (const DisconnectReason reason :
         {DisconnectReason::Kicked, DisconnectReason::Banned, DisconnectReason::MissingDlc, DisconnectReason::AuthFailed,
          DisconnectReason::ModMismatch, DisconnectReason::ResourceMismatch, DisconnectReason::Aborted,
          DisconnectReason::Malformed, DisconnectReason::RateLimited, DisconnectReason::HostUnavailable}) {
        AdapterFixture fixture;
        JoinAndLoad(fixture);
        fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, reason));
        Check(fixture.adapter->Phase() == SessionPhase::Idle);
        Check(!fixture.adapter->Rejoining());
        Check(fixture.calls.resetCalls == 0);
        Check(fixture.calls.releaseCalls == 1);
        Check(fixture.calls.roomResults.size() == 1);
        Check(fixture.runtime.Identity().sessionId == 0);
        const prisonmp::ConnectionStatus status = fixture.adapter->Status();
        Check(status.state == prisonmp::ConnectionState::Stopped);
        Check(status.reason == reason);
        Check(status.canRejoin == (reason != DisconnectReason::Banned && reason != DisconnectReason::MissingDlc));
        Check(!fixture.adapter->PollRejoin(60000));
    }
}

// The server stays away: the game gives up a whole window after the session
// ended and only then stops, with the reason that ended it.
PRISONMP_TEST(game_session_rejoin_gives_up_after_its_window) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));

    Check(!fixture.adapter->Tick(1000));
    Check(!fixture.adapter->Tick(1000 + prisonmp::kRejoinWindowMs));
    Check(fixture.adapter->Rejoining());
    Check(fixture.adapter->Tick(1001 + prisonmp::kRejoinWindowMs));
    Check(!fixture.adapter->Tick(2000 + prisonmp::kRejoinWindowMs));
    fixture.adapter->OnSessionRejected(DisconnectReason::Timeout);

    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(!fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.calls.roomResults.size() == 1);
    Check(fixture.adapter->Status().state == prisonmp::ConnectionState::Stopped);
    Check(fixture.adapter->Status().reason == DisconnectReason::ServerShutdown);
    Check(fixture.adapter->Status().canRejoin);
    Check(!fixture.adapter->PollRejoin(10000 + prisonmp::kRejoinWindowMs));
}

// An attempt that is in flight when the window runs out may still succeed;
// its failure is final.
PRISONMP_TEST(game_session_rejoin_attempt_past_the_window_is_the_last) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));
    Check(!fixture.adapter->Tick(1000));
    Check(!fixture.adapter->PollRejoin(2000));
    Check(fixture.adapter->PollRejoin(3000));
    fixture.adapter->OnBeginManagedJoin();
    Check(!fixture.adapter->Tick(2000 + prisonmp::kRejoinWindowMs));

    fixture.adapter->OnSessionRejected(DisconnectReason::ServerFull);
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(!fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.adapter->Status().state == prisonmp::ConnectionState::Stopped);
    Check(fixture.adapter->Status().reason == DisconnectReason::ServerFull);
}

// The restart msk promised needs no exit: five and a half minutes away is
// well inside the wait.
PRISONMP_TEST(game_session_rejoin_outlasts_a_restart_of_several_minutes) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));
    Check(!fixture.adapter->Tick(1000));
    Check(!fixture.adapter->Tick(1000 + 10 * 60 * 1000));
    Check(fixture.adapter->Status().state == prisonmp::ConnectionState::Reconnecting);
    Check(fixture.adapter->Status().reason == DisconnectReason::ServerShutdown);
}

// The player of a stopped game asks to rejoin: one managed join, as after a
// restart. Kicked again, the game stops again instead of showing the popup.
PRISONMP_TEST(game_session_player_rejoins_from_a_kick) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);
    Check(!fixture.adapter->RequestRejoin());
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::Kicked));
    Check(fixture.adapter->RequestRejoin());
    Check(!fixture.adapter->RequestRejoin());
    Check(fixture.adapter->Status().state == prisonmp::ConnectionState::Reconnecting);
    Check(!fixture.adapter->PollRejoin(5000));
    Check(fixture.adapter->PollRejoin(6000));
    fixture.adapter->OnBeginManagedJoin();
    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    Check(request.reconnectToken == 0);

    fixture.adapter->OnSessionRejected(DisconnectReason::Kicked);
    Check(fixture.adapter->Status().state == prisonmp::ConnectionState::Stopped);
    Check(fixture.calls.roomResults.size() == 1);
    Check(fixture.calls.resetCalls == 0);

    Check(fixture.adapter->RequestRejoin());
    Check(!fixture.adapter->PollRejoin(8000));
    Check(fixture.adapter->PollRejoin(9000));
    fixture.adapter->OnBeginManagedJoin();
    ControlMessage accepted = AcceptedNotice(StockRole::Client, kNonce2, 3, kToken);
    accepted.sessionId = kSession2;
    fixture.adapter->OnSessionAccepted(accepted);
    fixture.adapter->OnJoinerWorldLoaded();
    Check(fixture.adapter->Status().state == prisonmp::ConnectionState::Ok);
}

PRISONMP_TEST(game_session_banned_and_left_games_do_not_rejoin) {
    AdapterFixture banned;
    JoinAndLoad(banned);
    banned.adapter->OnSessionEnded(OwnSessionEnded(banned, DisconnectReason::Banned));
    Check(!banned.adapter->RequestRejoin());

    AdapterFixture left;
    JoinAndLoad(left);
    left.adapter->OnSessionEnded(OwnSessionEnded(left, DisconnectReason::Kicked));
    Check(left.adapter->OnUserLeave(StockLeaveSource::MapClose));
    Check(left.adapter->Status().state == prisonmp::ConnectionState::Ok);
    Check(!left.adapter->RequestRejoin());
}

// A dropped link shows as reconnecting while the token reclaim runs; a
// handover does not.
PRISONMP_TEST(game_session_status_shows_a_reclaim_but_not_a_handover) {
    AdapterFixture dropped;
    JoinAndLoad(dropped);
    dropped.adapter->OnTransportDropped();
    Check(dropped.adapter->Status().state == prisonmp::ConnectionState::Reconnecting);
    Check(dropped.adapter->PollReconnectTransport(1000));
    Check(dropped.adapter->Status().state == prisonmp::ConnectionState::Reconnecting);

    AdapterFixture handover;
    JoinAndLoad(handover);
    handover.adapter->OnSessionEnded(OwnSessionEnded(handover, DisconnectReason::SimulatorChanged));
    Check(handover.adapter->Status().state == prisonmp::ConnectionState::Ok);
}

// A timeout control that was queued for an awaiting request must not end a
// rejoin that started in between.
PRISONMP_TEST(game_session_stale_timeout_does_not_end_a_waiting_rejoin) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));
    fixture.adapter->OnSessionRejected(DisconnectReason::Timeout);
    Check(fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.calls.roomResults.size() == 1);
}

// Loading or creating another prison while the game waits to rejoin is the
// player leaving: nothing pulls the game back into the server.
PRISONMP_TEST(game_session_user_leave_cancels_a_rejoin) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));
    Check(!fixture.adapter->KeepsSessionOnMapClose());
    Check(fixture.adapter->OnUserLeave(StockLeaveSource::MapClose));
    Check(!fixture.adapter->Rejoining());
    Check(!fixture.adapter->PollRejoin(60000));
    Check(!fixture.adapter->Tick(10000 + prisonmp::kRejoinWindowMs));

    // A later failure of a new first join is a plain failure again.
    fixture.adapter->OnBeginManagedJoin();
    fixture.adapter->OnSessionRejected(DisconnectReason::ServerFull);
    Check(!fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 1);
}

// The join a rejoin asked for is still on its way to the game thread when
// the player loads another prison: it is dropped when it arrives, and a
// later join of the player's own still works.
PRISONMP_TEST(game_session_user_leave_drops_a_rejoin_join_in_flight) {
    AdapterFixture fixture;
    JoinAndLoad(fixture);
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));
    Check(!fixture.adapter->PollRejoin(1000));
    Check(fixture.adapter->PollRejoin(2000));
    Check(fixture.adapter->OnUserLeave(StockLeaveSource::MapClose));

    fixture.adapter->OnBeginManagedJoin();
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.managedJoinCalls == 1);
    SessionRequest none;
    Check(!fixture.adapter->PollSessionRequest(none));

    fixture.adapter->OnBeginManagedJoin();
    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
    Check(fixture.calls.managedJoinCalls == 2);
}

// The server refuses a chat line from a transport with no session, and a
// refusal while the game waits for its new session would end the rejoin. A
// line typed while the server is away, or between two sessions, stays in the
// outbox until the game is joined again.
PRISONMP_TEST(game_session_chat_waits_for_a_session) {
    using prisonmp::MaySendChat;
    Check(MaySendChat(true, true, SessionPhase::Joined, kSession1));
    Check(!MaySendChat(true, true, SessionPhase::Idle, 0));
    Check(!MaySendChat(true, true, SessionPhase::AwaitingAccepted, 0));
    Check(!MaySendChat(true, true, SessionPhase::Joined, 0));
    Check(!MaySendChat(true, false, SessionPhase::Joined, kSession1));
    Check(!MaySendChat(false, true, SessionPhase::Joined, kSession1));

    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t loopAt = source.find("void RunEnetClient() {");
    Check(loopAt != std::string::npos);
    const std::string loop = source.substr(loopAt, source.find("\n}\n", loopAt) - loopAt);
    const size_t sendAt = loop.find("SendQueuedChat(server);");
    Check(sendAt != std::string::npos);
    Check(loop.find("SendQueuedChat(server);", sendAt + 1) == std::string::npos);
    const size_t guardAt = loop.rfind("if (", sendAt);
    Check(guardAt != std::string::npos);
    const std::string guard = loop.substr(guardAt, sendAt - guardAt);
    Check(guard.find("prisonmp::MaySendChat(") != std::string::npos);
    Check(guard.find("g_adapter->Phase()") != std::string::npos);
    Check(guard.find("g_runtime.Identity().sessionId") != std::string::npos);
}

// The reconnect test mode keeps its single token reconnect and never rejoins.
PRISONMP_TEST(game_session_reconnect_test_mode_never_rejoins) {
    AdapterFixture fixture;
    fixture.runtime.Configure(StandaloneMode::Connect, true, {});
    JoinAndLoad(fixture);
    fixture.adapter->OnSessionEnded(OwnSessionEnded(fixture, DisconnectReason::ServerShutdown));
    Check(!fixture.adapter->Rejoining());
    Check(fixture.calls.resetCalls == 1);
}

// While a game rejoins, a lost transport is retried every few seconds; the
// idle menu keeps its slower doubling.
PRISONMP_TEST(game_session_idle_reconnect_backoff_takes_a_lower_cap) {
    prisonmp::IdleReconnectBackoff backoff;
    const uint64_t cap = prisonmp::kRejoinReconnectMaxDelayMs;
    Check(!backoff.PollDue(0, cap));
    Check(backoff.PollDue(1000, cap));
    Check(backoff.PollDue(3000, cap));
    Check(!backoff.PollDue(6999, cap));
    Check(backoff.PollDue(7000, cap));
    Check(!backoff.PollDue(10999, cap));
    Check(backoff.PollDue(11000, cap));

    // A wait that was scheduled under the idle cap does not hold a rejoin.
    prisonmp::IdleReconnectBackoff slow;
    Check(!slow.PollDue(0));
    Check(slow.PollDue(1000));
    Check(slow.PollDue(3000));
    Check(slow.PollDue(7000));
    Check(slow.PollDue(15000));
    Check(!slow.PollDue(16000));
    Check(slow.PollDue(16000, cap));
    Check(!slow.PollDue(19999, cap));
    Check(slow.PollDue(20000, cap));
}

PRISONMP_TEST(game_proxy_rejoin_runs_the_first_join_again_on_an_accepted_transport) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t driveAt = source.find("void DriveStandaloneSession(ENetPeer* server) {");
    Check(driveAt != std::string::npos);
    const std::string drive = source.substr(driveAt, source.find("\n}\n", driveAt) - driveAt);
    const size_t pollAt = drive.find("g_adapter->PollRejoin(");
    Check(pollAt != std::string::npos);
    const size_t guardAt = drive.rfind("if (", pollAt);
    const std::string guard = drive.substr(guardAt, pollAt - guardAt);
    Check(guard.find("g_enetAccepted.load()") != std::string::npos);
    Check(guard.find("g_workerReady.load()") != std::string::npos);
    const size_t submitAt = drive.find("ControlKind::BeginManagedJoin", pollAt);
    Check(submitAt != std::string::npos);
    Check(submitAt < drive.find("PollSessionRequest(", pollAt));

    const size_t loopAt = source.find("void RunEnetClient() {");
    Check(loopAt != std::string::npos);
    const std::string loop = source.substr(loopAt, source.find("\n}\n", loopAt) - loopAt);
    const size_t idleAt = loop.find("idleReconnect.PollDue(");
    Check(idleAt != std::string::npos);
    const std::string idle = loop.substr(idleAt, loop.find("event=idle-reconnect-attempt", idleAt) - idleAt);
    Check(idle.find("kRejoinReconnectMaxDelayMs") != std::string::npos);
    Check(idle.find("enet_peer_timeout(peer, 0, prisonmp::kAutoReconnectConnectTimeoutMs") != std::string::npos);
}

// A simulator whose session ended, or whose transport dropped, must not
// keep the authority: the next session can give it any actor, and a game
// that still held it would upload its stale world when the new one loads.
PRISONMP_TEST(game_proxy_authority_ends_with_the_session) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t releaseAt = source.find("deps.releaseAuthority = [] {");
    Check(releaseAt != std::string::npos);
    const std::string release = source.substr(releaseAt, source.find("\n    };", releaseAt) - releaseAt);
    Check(release.find("g_localAuthority.exchange(false)") != std::string::npos);

    AdapterFixture fixture;
    JoinAndLoad(fixture, 1);
    fixture.adapter->OnTransportDropped();
    Check(fixture.calls.releaseCalls == 1);
}

// The simulator left: the session ends with SimulatorChanged and the game
// joins again in place through the managed join, with no stock failure
// callback, no failure reset and no reconnect token; the new accept delivers the join callback
// again (which makes the game send AuthoriseConnection and reload).
PRISONMP_TEST(game_session_simulator_changed_rejoins_in_place) {
    AdapterFixture fixture;
    fixture.adapter->OnBeginManagedJoin();
    SessionRequest first;
    Check(fixture.adapter->PollSessionRequest(first));
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Client, kNonce1, 2, kToken));
    Check(fixture.adapter->Phase() == SessionPhase::Joined);
    Check(fixture.calls.roomResults.size() == 1);

    ControlMessage ended;
    ended.kind = ControlKind::SessionEnded;
    ended.sessionId = fixture.runtime.Identity().sessionId;
    ended.actorId = 2;
    ended.reason = DisconnectReason::SimulatorChanged;
    fixture.adapter->OnSessionEnded(ended);

    Check(fixture.adapter->Phase() == SessionPhase::AwaitingAccepted);
    Check(fixture.calls.roomResults.size() == 1);
    Check(fixture.calls.resetCalls == 0);
    Check(fixture.calls.managedJoinCalls == 2);
    Check(fixture.runtime.Identity().reconnectToken == 0);
    SessionRequest again;
    Check(fixture.adapter->PollSessionRequest(again));
    Check(again.role == StockRole::Client && again.reconnectToken == 0 && again.requestNonce == kNonce2);

    ControlMessage accepted = AcceptedNotice(StockRole::Client, kNonce2, 1, kToken);
    accepted.sessionId = kSession2;
    fixture.adapter->OnSessionAccepted(accepted);
    Check(fixture.adapter->Phase() == SessionPhase::Joined);
    Check(fixture.runtime.Identity().actorId == 1);
    Check(fixture.calls.roomResults.size() == 2);
    Check(std::get<1>(fixture.calls.roomResults[1]) == 0);
}

// A host that gets SimulatorChanged (never sent today) still fails closed.
PRISONMP_TEST(game_session_simulator_changed_on_host_fails_closed) {
    AdapterFixture fixture;
    fixture.adapter->OnUserHostingAction();
    SessionRequest request;
    Check(fixture.adapter->PollSessionRequest(request));
    fixture.adapter->OnSessionAccepted(AcceptedNotice(StockRole::Host, kNonce1, 1, kToken));
    ControlMessage ended;
    ended.kind = ControlKind::SessionEnded;
    ended.sessionId = fixture.runtime.Identity().sessionId;
    ended.actorId = 1;
    ended.reason = DisconnectReason::SimulatorChanged;
    fixture.adapter->OnSessionEnded(ended);
    Check(fixture.adapter->Phase() == SessionPhase::Idle);
    Check(fixture.calls.resetCalls == 1);
}

// A game in a server world never runs its autosave timer, so the player's
// own saves\autosave.prison and continue_game.json keep their own prison.
// The timer (0x184D2D) and its caption ask CanAutosave first; the hook says
// no from the moment a server world finished loading until the next map
// close (loading or creating the player's own prison).
PRISONMP_TEST(game_proxy_holds_autosave_in_a_server_world) {
    const std::string signatures = ReadSourceFile("shared/include/prisonmp/game_signatures.h");
    Check(signatures.find("{\"CanAutosave\", 0x18CDE0u, \"40 53 48 83 EC 20 48 8B D9 48 8B 89 98 01 00 00") !=
          std::string::npos);
    bool required = false;
    for (const std::string_view name : prisonmp::kRequiredSignatureNames) {
        required = required || name == "CanAutosave";
    }
    Check(required);
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    Check(source.find("ok &= CreateNamedHook(\"CanAutosave\", &CanAutosaveHook, &g_canAutosave);") !=
          std::string::npos);
    const size_t hook = source.find("bool __fastcall CanAutosaveHook(void* app) {");
    Check(hook != std::string::npos);
    const std::string body = source.substr(hook, source.find("\n}\n", hook) - hook);
    Check(body.find("if (ServerPrisonLoaded()) {") != std::string::npos);
    Check(body.find("return false;") < body.find("return g_canAutosave(app);"));
    const size_t load = source.find("uint8_t __fastcall SaveWorldLoadHook(");
    const std::string loadBody = source.substr(load, source.find("\n}\n", load) - load);
    const size_t succeeded = loadBody.find("if (result != 0) {");
    Check(succeeded != std::string::npos &&
          loadBody.find("HoldAutosave(true);", succeeded) < loadBody.find("} else {", succeeded));
    const size_t close = source.find("void __fastcall CloseMapHook(void* app, bool leaveNetwork) {");
    const std::string closeBody = source.substr(close, source.find("\n}\n", close) - close);
    Check(closeBody.find("HoldAutosave(false);") < closeBody.find("g_closeMap(app, leaveNetwork);"));
}

PRISONMP_TEST(game_proxy_sends_the_session_leave_before_any_new_request) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t at = source.find("void DriveStandaloneSession(ENetPeer* server)");
    Check(at != std::string::npos);
    const std::string body = source.substr(at, source.find("\n}\n", at) - at);
    const size_t leaveAt = body.find("g_adapter->PollSessionLeave(leave)");
    const size_t sendAt = body.find("prisonmp::EncodeSessionEnded(leave)");
    const size_t resetAt = body.find("g_resourceHost.Reset();", leaveAt);
    const size_t requestAt = body.find("g_adapter->PollSessionRequest(request)");
    Check(leaveAt != std::string::npos && sendAt != std::string::npos && resetAt != std::string::npos &&
          requestAt != std::string::npos);
    Check(leaveAt < sendAt && sendAt < resetAt && resetAt < requestAt);
}

PRISONMP_TEST(game_proxy_counts_resource_data_as_session_progress) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t at = source.find("void HandleResourceDelivery(const ENetEvent& event, prisonmp::MessageType type)");
    Check(at != std::string::npos);
    const std::string body = source.substr(at, source.find("\n}\n", at) - at);
    const size_t rejectedAt = body.find("event=resource-rejected");
    const size_t progressAt = body.find("g_adapter->OnResourceProgress(prisonmp::CurrentTimeMs())");
    const size_t readyAt = body.find("if (g_resourceReadySent || !g_resources.Complete())");
    Check(rejectedAt != std::string::npos && progressAt != std::string::npos && readyAt != std::string::npos);
    Check(rejectedAt < progressAt && progressAt < readyAt);
}

// Loading another prison leaves the session, but room traffic already queued
// for the game thread, or still on its way, belongs to the world just left
// and must never reach the prison that loads next.
PRISONMP_TEST(game_proxy_drops_room_traffic_after_leaving) {
    const std::string source = ReadSourceFile("client/src/game_proxy.cpp");
    const size_t leaveAt = source.find("void __fastcall LeaveHook(void* self, bool a, bool b) {");
    Check(leaveAt != std::string::npos);
    const std::string leave = source.substr(leaveAt, source.find("\n}\n", leaveAt) - leaveAt);
    const size_t leftAt = leave.find("!g_adapter->OnUserLeave(source)");
    const size_t endAt = leave.find("iface->EndRoom(kCustomRpcId)");
    Check(leftAt != std::string::npos && endAt != std::string::npos && leftAt < endAt);

    // The epoch is read before the session check, so a message admitted just
    // before the leave carries the ended room's epoch and is refused.
    const size_t receiveAt = source.find("void HandleStandaloneReceive(const ENetEvent& event) {");
    Check(receiveAt != std::string::npos);
    const std::string receive = source.substr(receiveAt, source.find("\n}\n", receiveAt) - receiveAt);
    const size_t epochAt = receive.find("const uint64_t roomEpoch = RoomEpoch();");
    const size_t stockAt = receive.find("type == prisonmp::MessageType::StockEvent");
    const size_t gateAt = receive.find("prisonmp::AdmitsRoomTraffic(", stockAt);
    const size_t dispatchAt = receive.find("DispatchStockToGame(", stockAt);
    Check(epochAt != std::string::npos && stockAt != std::string::npos && gateAt != std::string::npos &&
          dispatchAt != std::string::npos);
    Check(epochAt < stockAt && gateAt < dispatchAt);
    size_t calls = 0;
    for (size_t at = receive.find("DispatchStockToGame("); at != std::string::npos;
         at = receive.find("DispatchStockToGame(", at + 1)) {
        ++calls;
        Check(receive.substr(at, receive.find(';', at) - at).find(", roomEpoch)") != std::string::npos);
    }
    Check(calls >= 4);
    const size_t toGameAt = source.find("void DispatchStockToGame(int32_t rpcId, int sender, const std::vector<uint8_t>& payload, uint64_t roomEpoch) {");
    Check(toGameAt != std::string::npos);
    const std::string toGame = source.substr(toGameAt, source.find("\n}\n", toGameAt) - toGameAt);
    Check(toGame.find("iface->DispatchRoom(rpcId, sender,") != std::string::npos);
    Check(toGame.find("iface->Dispatch(") == std::string::npos);
}
