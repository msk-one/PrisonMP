#pragma once

#include "game_runtime.h"
#include "prisonmp/protocol.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

// Explicit proxy modes. Absence of every flag means ordinary stock launch:
// no custom ENet connection and no custom hosting redirection.
struct StandaloneOptions {
    StandaloneMode mode = StandaloneMode::None;
    bool reconnectTest = false;
    std::string host = "127.0.0.1";
    uint16_t port = kDefaultPort;
    std::string joinPassword;
    // Requested player name, already cleaned; empty lets the server pick.
    std::string playerName;
    // The SteamID64 the launcher read (claimed, not proven); 0 when unknown.
    uint64_t steamId = 0;
    // The launcher that started the game, empty without one, and the package
    // it came from.
    std::string launcherRelease;
    PackageKind package = PackageKind::Unknown;
};

// Parses --prisonmp-connect=HOST:PORT, --prisonmp-password=VALUE,
// --prisonmp-name=NAME (cleaned, never an error), --prisonmp-steamid=ID (a
// value that is not a SteamID64 is ignored), --prisonmp-launcher=RELEASE and
// --prisonmp-package=installer|zip (ignored when they are not one) and the test-only
// --prisonmp-reconnect-test (which requires connect mode).
// Unknown --prisonmp-* flags, the removed --prisonmp-host and
// --prisonmp-host-key, and duplicate flags fail closed with an error
// message; foreign arguments are ignored.
bool ParseStandaloneOptions(const std::vector<std::string>& args, StandaloneOptions& out, std::string& error);

// Turns prisonmp.ini (key=value lines, # comments; keys mode=connect|off,
// server=HOST:PORT, password, name) into the equivalent --prisonmp-*
// arguments, so the file and the command line share ParseStandaloneOptions.
bool ProxyIniArguments(std::string_view text, std::vector<std::string>& out, std::string& error);

// Internal binary control messages submitted through custom RPC 144. The
// magic keeps them distinguishable from legacy text events; decoders are
// strict and never treat payloads as C strings.
enum class ControlKind : uint8_t {
    BeginManagedJoin = 1,
    SessionAccepted = 2,
    SessionEnded = 3,
    SessionRejected = 4,
    SnapshotControl = 5,
    // Local-only confirmation submitted behind a queued stock speed change on
    // the same FIFO dispatch queue; never sent to the server.
    ConfirmSpeed = 6,
    // Local-only: the joiner applies the host's prior speed through the stock
    // GameSpeedCallback on the game thread. RPC96 GameSpeedChange only takes
    // effect on the authority, and the loaded save was serialized at speed 0.
    ApplyJoinerSpeed = 7,
    // Local-only: the network thread reports a dropped transport; the adapter
    // and any stock callback or ManagerReset it triggers run on the game thread.
    TransportDropped = 8,
};

constexpr int32_t kMaxStockGameSpeed = 16;

// Ordinary joiners reclaim their session after a transport loss: one attempt
// per entry, each waiting its delay from when the drop is first polled. With
// the per-attempt connect timeout the worst case stays near 23 s, inside the
// server's 30 s reclaim grace. Reaching Ready again restores the budget.
constexpr uint64_t kAutoReconnectDelaysMs[] = {0, 1000, 2000, 4000};
constexpr uint32_t kAutoReconnectMaxAttempts =
    static_cast<uint32_t>(sizeof(kAutoReconnectDelaysMs) / sizeof(kAutoReconnectDelaysMs[0]));
constexpr uint32_t kAutoReconnectConnectTimeoutMs = 4000;

// A transport no session owns (idle menu, or a first host/join request not
// yet sent) is reconnected 1 s after it is found missing, then with the delay
// doubling up to 15 s, so a lost or never-reached server comes back on its own.
constexpr uint64_t kIdleReconnectFirstDelayMs = 1000;
constexpr uint64_t kIdleReconnectMaxDelayMs = 15000;

// A first join whose connection drops before the server answered goes out
// again on the next connection, this many times.
constexpr uint32_t kFirstJoinRetries = 3;

// What the game tells its player about the connection while it is in a
// server's prison. Stopped waits for the player: nothing joins again until
// they ask.
enum class ConnectionState { Ok, Reconnecting, Stopped };

struct ConnectionStatus {
    ConnectionState state = ConnectionState::Ok;
    DisconnectReason reason = DisconnectReason::None;
    bool canRejoin = false;
};

// A game that was in the room and lost its session to something that clears
// on its own (the server restarted, the link dropped for longer than a
// reclaim lasts, the reclaim was refused, the room was full for a moment)
// joins again without the player, the way it does after a handover. Each
// attempt starts its delay after the transport is back; the game gives up
// kRejoinWindowMs after the first failure and only then stops and says why.
// While it tries, a lost transport is retried at most every
// kRejoinReconnectMaxDelayMs.
constexpr uint64_t kRejoinDelaysMs[] = {1000, 2000, 4000, 8000, 15000};
constexpr uint64_t kRejoinWindowMs = 15 * 60 * 1000;
constexpr uint64_t kRejoinReconnectMaxDelayMs = 4000;

// True for the session failures a game retries on its own. Anything that
// needs the player or the operator (password, ban, kick, a version, mod or
// resource mismatch, a world that will not load) fails at once.
bool SessionFailureRetries(DisconnectReason reason);

// A SessionEnded notice goes to every player for every session that ends.
// Only the one for this game's own session ends anything here.
bool EndsOwnSession(const AssignedIdentity& identity, uint64_t endedSessionId);

struct ControlMessage {
    ControlKind kind = ControlKind::BeginManagedJoin;
    uint64_t sessionId = 0;
    uint32_t requestNonce = 0;
    uint16_t actorId = 0;
    StockRole role = StockRole::Unknown;
    uint64_t reconnectToken = 0;
    DisconnectReason reason = DisconnectReason::None;
    // Valid for ControlKind::SnapshotControl; carries the validated server
    // control frame to the game-thread snapshot driver.
    SnapshotControl snapshot{};
    // Valid for ControlKind::ApplyJoinerSpeed, 0..kMaxStockGameSpeed.
    int32_t speed = 0;
    // Valid for ControlKind::TransportDropped: the number of the connection
    // that dropped (GameSessionAdapter::Transport).
    uint32_t transport = 0;
};

constexpr size_t kMaxControlPayloadBytes = 1024;

bool EncodeControlMessage(const ControlMessage& message, std::vector<uint8_t>& out);
bool DecodeControlMessage(const uint8_t* data, size_t size, ControlMessage& out);

// Validates a server SessionAccepted marshalled into a control notice against
// the locally pending role/request nonce. Session id, actor range, and a
// nonzero token are enforced here so a malformed accept can never produce a
// local success.
bool ValidateSessionAccept(StockRole pendingRole, uint32_t pendingNonce, const ControlMessage& accepted);

// Validates a server HelloAccepted for the standalone receive path. Rejects
// wrong protocol version, wrong build, and a zero client id without falsely
// accepting; a rejected hello never sets the accepted flag or adopts a client
// id.
bool ValidateStandaloneHelloAccepted(const HelloAccepted& accepted);

// Stock authority is "single-player, or local Photon actor == 1" and the
// local actor getter returns -1 unless the (suppressed) stock room join ran.
// Once standalone forwarding is bound, report the server-assigned actor so
// stock host/client decisions match the PrisonMP identity; otherwise keep
// the stock value. Actor 1 of a server's own world joins like a player and
// reports the first player number until the server elects it the simulator
// (authority); then it reports 1 and the stock authority check passes.
constexpr int32_t kSimulatorCandidatePlayerNumber = 2;
int32_t StandaloneLocalPlayerNumber(bool forwardingBound, uint16_t actorId, bool authority,
                                    int32_t stockValue);

// Stock x64 MSVC std::string in its small form: inline buffer, size, and
// capacity 15.
struct StockSmallString {
    char data[16];
    uint64_t size;
    uint64_t capacity;
};

// The three-string room view the Photon interface returns from
// [this+0x150]+0x28 (interface vtable+0x88, reached through manager
// vtable+0x58). Its only consumer is the stock RPC1 save-count codec, which
// mixes the host's content flags with the sizes at +0x30 and +0x50 and divides
// by their sum on the joiner. Standalone suppresses the room join, so the
// stock view is empty and the joiner would divide by zero; every PrisonMP
// client reports this same non-empty view instead.
struct StockRoomView {
    StockSmallString strings[3];
};

const StockRoomView& StandaloneRoomView();

// Stock manager Start (vtable slot 0, 0x3C3DB0) starts two queue threads: the
// RPC9 DirectoryData queue at manager+0x1C8 and the save compression queue at
// manager+0x540. Standalone joiners never run Start, since it would
// re-initialize the Photon worker without the loopback address, so host world
// updates and the joiner's decompression job would wait forever. Start each
// queue for a client whose queue is not running yet; the host's Start did.
bool ShouldStartJoinerQueue(StockRole role, bool queueStarted);

// Gate for queueing the BeginManagedJoin control payload: the ENet worker may
// only submit after the handshake is accepted, the manager is captured, the
// interface worker exists, and nothing has been submitted yet.
bool MaySubmitBeginManagedJoin(bool enetAccepted, bool managerCaptured, bool workerReady, bool alreadySubmitted);

// Wire-order gate for session traffic: a SessionRequest or SessionReady may
// only be sent when a peer exists and its HelloAccepted has been validated.
// DriveStandaloneSession checks this before consuming the adapter polls so a
// reconnect-with-token-pending never emits the request on a peer whose
// handshake has not completed.
bool MaySendSessionTraffic(bool peerPresent, bool enetAccepted);

// False for the server's Timeout: it dropped a connection that held no session
// for too long, such as that of a game that took minutes to start. The join
// was not refused and goes out again on the next connection.
bool RefusesJoin(DisconnectReason reason);

enum class SessionPhase : uint8_t {
    Idle,
    AwaitingAccepted,
    Joined,
};

// True when the server refused this game's Hello because it runs another
// version. Servers up to 0.1.2 cannot read a newer Hello and call it
// malformed. Asking again would get the same answer.
bool RefusesVersion(DisconnectReason reason, bool helloAccepted);
// True for a refusal the game shows once and then stops asking: another
// version, or an address banned before the hello was answered.
bool RefusesForGood(DisconnectReason reason, bool helloAccepted);

// How the game shows such a refusal in its own failure popup.
enum class RefusalStep : uint8_t {
    // Not possible yet: the game is still starting or still leaving the room.
    Wait,
    // A join is under way and only has to fail.
    Reject,
    // Nothing was asked yet, so a join starts and fails right away.
    BeginAndReject,
};
RefusalStep NextRefusalStep(SessionPhase phase, bool rejoining, bool joinReady);

// Where a stock Leave came from. The stock close-map routine (0x1844D0)
// calls Leave as housekeeping, including when the main menu rotates its
// background prison while a joiner waits for its snapshot.
enum class StockLeaveSource : uint8_t {
    Other,
    MapClose
};

// Chat needs a session on the server, which refuses a chat line from a
// transport without one. Lines typed while the game has none (while it
// rejoins, or before its first accept) wait in the outbox.
bool MaySendChat(bool peerPresent, bool enetAccepted, SessionPhase phase, uint64_t sessionId);

enum class ForwardingDecision : uint8_t {
    Forward,  // send the stock event to the server
    Drop      // not in a session yet (or any more): the event goes nowhere
};

// Stock-event forwarding readiness: the server-assigned identity (validated
// SessionAccepted: role, actor 1..8, nonzero session), an accepted ENet
// handshake, and the joined phase reached only after the stock room
// callback, never a fixed actor. Anything missing fails closed to Drop.
ForwardingDecision DecideStockForwarding(StockRole role, uint16_t actor, uint64_t sessionId, bool enetAccepted,
                                         SessionPhase phase);

// Stock events from the room reach the game only while it has a session
// (joining, joined or about to rejoin it). Once the player has left, for
// example by loading their own prison, they would land in that prison.
bool AdmitsRoomTraffic(SessionPhase phase);

// Exactly-one test-controlled reconnect: armed once after the accepted room
// callback; PollDue returns true a single time when the short delay elapses.
// Thread-safe (armed from the game thread, polled from the ENet worker).
class ReconnectTestSchedule {
public:
    bool Arm(uint64_t nowMs);
    bool PollDue(uint64_t nowMs);
    bool Armed() const;
    bool Fired() const;
    void SetDelayMs(uint64_t delayMs) { delayMs_ = delayMs; }

private:
    mutable std::mutex mutex_;
    uint64_t delayMs_ = 2000;
    bool armed_ = false;
    uint64_t dueMs_ = 0;
    bool fired_ = false;
};

// ENet worker only. PollDue arms on its first call and returns true once per
// due attempt, doubling the delay up to maxDelayMs; Reset (on connect)
// restores the first delay.
class IdleReconnectBackoff {
public:
    bool PollDue(uint64_t nowMs, uint64_t maxDelayMs = kIdleReconnectMaxDelayMs);
    void Reset();

private:
    bool armed_ = false;
    uint64_t dueMs_ = 0;
    uint64_t delayMs_ = kIdleReconnectFirstDelayMs;
};

// Standalone session state machine. Game-facing operations are injected so the
// policy stays testable without game pointers. Game-thread entries are driven
// by the custom RPC 144 control dispatch; transport-thread entries by the ENet
// worker. Identity storage lives in GameRuntime; the reconnect token is never
// logged by this class.
class GameSessionAdapter {
public:
    struct Dependencies {
        // Invokes the original manager join transition on the game thread
        // (validated local argument storage lives inside the implementation).
        std::function<void()> runManagedJoin;
        // Invokes the original stock start/join room callback with the given
        // status on the game thread.
        std::function<void(bool isHost, int32_t status, const std::string& message)> deliverRoomResult;
        // Binds the validated assigned identity into stock forwarding
        // readiness BEFORE the stock room callback runs: the callback itself
        // can emit stock RPCs (e.g. the joiner's AuthoriseConnection), and
        // those must be forwarded, not fall through to stock Photon. This is
        // readiness to forward, never a world-ready claim; the server still
        // gates SessionReady on the coordinated snapshot.
        std::function<void(const AssignedIdentity& identity, StockRole role)> bindStandaloneForwarding;
        // Verified stock reset path (manager reset slot) plus forwarding/save
        // cleanup, on the game thread.
        std::function<void()> resetSessionState;
        // Reconnect-test only: true while the single scheduled test disconnect
        // is armed and not yet fired. When set, OnUserLeave preserves the
        // pending test state/token across a stock Leave so the timer-driven
        // disconnect can still drive the token reconnect exactly once.
        std::function<bool()> reconnectTestPending;
        // The game keeps its world but its session is gone or its transport
        // dropped: a simulator stops being the authority at once. The server
        // has handed the world over or is away, and the next session may
        // give this game any actor.
        std::function<void()> releaseAuthority;
    };

    GameSessionAdapter(GameRuntime& runtime, Dependencies dependencies);

    // --- game thread (control dispatch) ---
    void OnBeginManagedJoin();
    void OnSessionAccepted(const ControlMessage& notice);
    void OnSessionEnded(const ControlMessage& notice);
    void OnSessionRejected(DisconnectReason reason);
    // The connection with this number dropped. A game thread that was busy
    // reads this late, when the game may already ask for its session on the
    // next connection; that request is not touched.
    void OnTransportDropped(uint32_t transport);
    // The same for the latest connection.
    void OnTransportDropped();
    void OnUserHostingAction();
    void OnUserJoinAction();
    // Returns false when the leave is not the player leaving: a map close
    // on a joiner whose snapshot world is not loaded yet only closes the
    // main menu's background prison.
    bool OnUserLeave(StockLeaveSource source = StockLeaveSource::Other);
    // True while a map close would only rotate the main menu behind a joiner
    // still waiting for its snapshot world (OnUserLeave(MapClose) keeps it).
    bool KeepsSessionOnMapClose() const;

    // --- transport thread (ENet worker) ---
    // The joiner's snapshot world is loaded and SessionReady was sent.
    void OnJoinerWorldLoaded();
    // Fills a SessionRequest when local pending state exists and it has not
    // been sent yet; returns false otherwise.
    bool PollSessionRequest(SessionRequest& out);
    // Host readiness: SessionReady{transferId=0} only, and only after the
    // stock callback ran. Players never claim readiness here.
    bool PollHostReady(SessionReady& out);
    // The player left the server's world (loaded or started another
    // prison): the SessionEnded that ends this game's session on the server
    // while the connection stays, once per leave.
    bool PollSessionLeave(SessionEnded& out);
    // Returns true when a reclaim connect is due: the single test-mode
    // reconnect, or an ordinary joiner's next backed-off attempt.
    bool PollReconnectTransport(uint64_t nowMs);
    // Counts this game's connections to the server, on the transport thread.
    void OnTransportConnected();
    uint32_t Transport() const;
    // Returns true once when the next join attempt of a rejoin is due. Call
    // it only while the transport is accepted: the delay runs from there.
    // The caller then submits BeginManagedJoin, as for the first join.
    bool PollRejoin(uint64_t nowMs);
    // True from the failure that started a rejoin until the world is loaded
    // again, the player leaves, or the game gives up.
    bool Rejoining() const;
    ConnectionStatus Status() const;
    // The player asked to join again from a stopped game. False when there is
    // nothing to rejoin.
    bool RequestRejoin();
    // True while no session or reclaim owns the transport: idle, or a first
    // host/join request (no token) still waiting to reach the server.
    bool WantsIdleTransport() const;
    // Arms the awaiting deadline on first observation; returns true exactly
    // once when the deadline expires while still awaiting acceptance, and
    // once when a waiting rejoin runs out of its window. The caller submits
    // a Timeout rejection for either.
    bool Tick(uint64_t nowMs);
    // Resource data for the awaited session arrived: the awaiting deadline
    // counts from now, so a slow delivery that keeps moving never times out.
    void OnResourceProgress(uint64_t nowMs);

    SessionPhase Phase() const;
    StockRole Role() const;

    void SetNonceGenerator(std::function<uint32_t()> generator) { nonceGen_ = std::move(generator); }
    void SetAwaitingTimeoutMs(uint64_t ms) { awaitingTimeoutMs_ = ms; }

private:
    struct Action {
        bool runManagedJoin = false;
        bool deliverFailure = false;
        DisconnectReason failureReason = DisconnectReason::None;
        bool reset = false;
        bool clearIdentity = false;
        bool keepToken = false;
        bool releaseAuthority = false;
    };

    Action EnterAwaitingLocked(StockRole role);
    Action FailLocked(DisconnectReason reason, bool keepToken);
    // Turns a failure into a waiting rejoin when the game was in the room
    // and the reason retries; false when it has to fail.
    bool BeginRejoinLocked(DisconnectReason reason, Action& action);
    void ClearRejoinLocked();
    void Apply(const Action& action, DisconnectReason reason);

    GameRuntime& runtime_;
    Dependencies deps_;
    mutable std::mutex mutex_;
    SessionPhase phase_ = SessionPhase::Idle;
    StockRole role_ = StockRole::Unknown;
    uint32_t nonce_ = 0;
    bool requestDue_ = false;
    uint32_t transport_ = 0;
    // The connection the last session request went out on.
    uint32_t requestTransport_ = 0;
    uint32_t firstJoinRetries_ = 0;
    bool hostReadyDue_ = false;
    bool leaveDue_ = false;
    SessionEnded leave_;
    bool awaitingDeadlineArmed_ = false;
    uint64_t awaitingSinceMs_ = 0;
    uint64_t awaitingTimeoutMs_ = 15000;
    bool timeoutFired_ = false;
    bool reconnectPending_ = false;
    bool reconnectUsed_ = false;
    uint32_t autoReconnectAttempts_ = 0;
    bool autoReconnectDueArmed_ = false;
    uint64_t autoReconnectDueMs_ = 0;
    bool joinerWorldLoaded_ = false;
    // The world of this server was loaded at least once and the player has
    // not left since.
    bool inRoom_ = false;
    bool stopped_ = false;
    DisconnectReason stoppedReason_ = DisconnectReason::None;
    bool rejoining_ = false;
    bool rejoinPending_ = false;
    bool rejoinDueArmed_ = false;
    uint64_t rejoinDueMs_ = 0;
    uint32_t rejoinAttempts_ = 0;
    bool rejoinClockArmed_ = false;
    uint64_t rejoinSinceMs_ = 0;
    bool rejoinExpired_ = false;
    DisconnectReason rejoinReason_ = DisconnectReason::None;
    // PollRejoin asked for a BeginManagedJoin that has not arrived on the
    // game thread yet. A leave in between drops it when it arrives.
    bool rejoinBeginInFlight_ = false;
    bool dropNextBegin_ = false;
    std::function<uint32_t()> nonceGen_;
};

// Stock ManagerReset clears the interface pointer (+0x118) that the stock
// interface service loop (0x125E20) iterates, and session failure/end
// callbacks run inside that loop. A reset requested inside the loop waits for
// the outermost service call on the same thread to return. Single-thread use.
class ServiceReentryGuard {
public:
    void Enter();
    // True when a reset deferred inside the loop is now due.
    bool Leave();
    // True when the reset may run now; otherwise it is deferred.
    bool RequestReset();

private:
    int depth_ = 0;
    bool pending_ = false;
};

// Forwarded stock events cross from the game's Photon queue thread to the
// network thread through this queue: ENet is not thread-safe, so only the
// thread that services the ENet host may create or send packets. Bounded by
// count and bytes; a refused push is counted so the overflow is visible.
class OutboundGameplayQueue {
public:
    OutboundGameplayQueue(size_t maxItems, size_t maxBytes);

    bool Push(std::vector<uint8_t> encoded);
    std::vector<std::vector<uint8_t>> Drain();
    void Clear();
    uint64_t Dropped() const;

private:
    const size_t maxItems_;
    const size_t maxBytes_;
    mutable std::mutex mutex_;
    std::vector<std::vector<uint8_t>> items_;
    size_t bytes_ = 0;
    uint64_t dropped_ = 0;
};

} // namespace prisonmp
