#pragma once

#include "prisonmp/address_limits.h"
#include "prisonmp/config.h"
#include "prisonmp/mod_sync.h"
#include "prisonmp/protocol.h"
#include "prisonmp/server_query.h"
#include "prisonmp/session_registry.h"
#include "prisonmp/simulator_eval.h"
#include "prisonmp/snapshot_coordinator.h"
#include "prisonmp/sync_check.h"
#include "prisonmp/token_bucket.h"
#include "admin_web.h"
#include "operator_console.h"
#include "resource_manager.h"
#include "world_store.h"

#include <enet/enet.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace prisonmp {

// Fully-resolved server command line: a ServerConfig plus operational flags.
// Explicit test overrides live here so tests never need hand-edited config
// files for behavior that is not part of the shipped grammar.
struct ServerCommandLine {
    ServerConfig config;
    std::string writeContractPath;
    uint32_t durationSeconds = 0;   // 0 = run until signalled
    uint32_t snapshotChunkDelayMs = 0; // test-only coordinated snapshot diagnostic
    uint64_t testTokensBase = 0;    // 0 = OS RNG tokens; nonzero = deterministic test tokens
    uint64_t testReconnectGraceMs = 0; // 0 = kReconnectGraceMs; tests shorten it
};

// Parses argv, loading --config when present and applying explicit overrides
// on top of it (or on top of defaults when absent). Returns false and sets
// `error` on any unknown, incomplete, or invalid argument.
bool ParseServerCommandLine(int argc, char** argv, ServerCommandLine& out, std::string& error);

// Startup validation that runs before enet_initialize and before the listener
// opens: loads every selected resource (any invalid one fails startup) and
// probes the log path, loads the configured world and hashes the mod set.
// Workshop mods are brought up to date first; notes gets their log lines.
bool ValidateServerBootstrap(const ServerCommandLine& command, std::vector<ResourcePackage>& packages,
                             ServerWorld& world, ModManifest& mods, std::vector<std::string>& notes,
                             std::string& error);

// Writes the server's public contract (protocol/build/resource surface) as
// deterministic JSON. Returns false and sets `error` on I/O failure.
bool WriteServerContract(const ServerCommandLine& command, const ResourceManager& resources,
                         const std::filesystem::path& path, std::string& error);

// Configuration-driven standalone server. Owns the ENet listener, the
// heartbeat/rate-limit loop, and focused handlers for session/resource/
// snapshot messages. Sessions are server-owned through SessionRegistry;
// transport IDs start at 2 because 0 is the registry's "no transport"
// sentinel and 1 is reserved to keep raw peer indexing unambiguous.
class Server {
public:
    // `stopRequested` is polled once per service iteration; it must stay valid
    // for the lifetime of the run.
    Server(ServerCommandLine command, std::vector<ResourcePackage> packages, ServerWorld world, ModManifest mods,
           const std::atomic<bool>& stopRequested);
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Startup lines gathered before the log opened.
    void LogNotes(const std::vector<std::string>& notes);

    int Run();

private:
    struct ClientState {
        ENetPeer* peer = nullptr;
        bool ready = false;
        std::string name;
        uint64_t lastSeen = 0;
        uint64_t rateWindowStart = 0;
        uint32_t eventsInWindow = 0;
        TokenBucket stockEvents;
        TokenBucket stockBytes;
        std::set<uint32_t> rpcPolicyLogged;
        uint64_t sessionId = 0;
        // Count and rolling digest of reliable gameplay-channel messages
        // forwarded to this client; snapshot Pause carries the count as the
        // barrier sequence and sync probes carry both.
        StreamDigest gameplaySent;
        bool stockErrorLogged = false;
        // Rejects notify the client first and tear the transport down a few
        // hundred milliseconds later, so the disconnect command can never
        // overtake the notification datagram on the wire.
        uint64_t disconnectAtMs = 0;
        uint16_t disconnectData = 0;
        // Set by Reject and never cleared: everything the client sends after
        // its rejection is dropped until the transport is gone.
        bool rejected = false;
        // A validated SessionRequest waiting for this client's ResourceReady;
        // the session is assigned only once the full set is verified.
        bool resourcesPending = false;
        // The resource set was queued and the player has not confirmed all of it.
        bool resourcesUndelivered = false;
        SessionRequest pendingRequest;
        // A token reclaim from a client still inside its world: until its
        // AuthoriseConnection binds a fresh transfer, its ordinary stock
        // events are dropped instead of rejecting the reclaimed session.
        bool awaitingFreshSnapshot = false;
        // The payload of this client's own AuthoriseConnection: the password
        // its game holds and checks a checkpoint request against.
        std::vector<uint8_t> authorizationPayload;
        // The simulator left and this client was told to rejoin in place:
        // its stock events are dropped until its new AuthoriseConnection.
        bool handoverPending = false;
        uint32_t handoverEventsDropped = 0;
        // World loads that failed on this connection since it was last ready.
        uint32_t loadFailures = 0;
        // The Hello name as sent (may be empty), and the name shown to other
        // players: cleaned and made unique when the session is assigned.
        std::string requestedName;
        std::string displayName;
        TokenBucket chat;
        uint32_t chatDropped = 0;
        // The optional protocol parts the game's Hello says it knows.
        uint32_t features = 0;
        // The PrisonMP release the game's Hello named.
        std::string release;
        // Told that this is their own server (host_admin).
        bool toldHost = false;
        // The DLC the game says it has (dlc.h), once it knew.
        bool dlcKnown = false;
        uint16_t dlc = 0;
        // The last SpeedStatus of this session.
        std::optional<SpeedStatus> speedStatus;
        TokenBucket scriptEvents;
        TokenBucket scriptBytes;
        TokenBucket simulatorEvents;
        uint32_t scriptDropped = 0;
        // The simulator's final save while it arrives (CheckpointUpload).
        uint32_t uploadId = 0;
        uint32_t uploadMask = 0;
        uint32_t uploadTotal = 0;
        std::vector<uint8_t> upload;
        // The game reported the server's mod set as the one it scanned. A
        // SessionRequest that arrives first is held until then.
        bool modsActive = false;
        bool sessionHeldForMods = false;
        SessionRequest heldRequest;
        // What this connection's SessionRequest has to answer (JoinProof).
        Sha256Digest joinChallenge{};
        // license: and steam: identifiers from the SessionRequest, then ip:.
        std::vector<std::string> identifiers;
        // The peer's address, kept in memory only: shown live by the
        // players command and the admin panel, never written to the log.
        std::string address;
        std::string ipIdentifier;
        // Refused by an address limit as it connected. Its lines are summed
        // up in event=address-limited, so a flood cannot fill the log.
        bool quiet = false;
        // Counted against the address's join budget, or free because the
        // server itself asked for the rejoin. Covers this connection's mod
        // files and its next session.
        bool joinAdmitted = false;
        // When this connection last held a session or got closer to one.
        uint64_t sessionlessSinceMs = 0;
    };

    // Mod files a client asked for, streamed on Bulk a few chunks at a time
    // so the transport queue stays short.
    struct ModUpload {
        std::deque<Sha256Digest> queue;
        std::ifstream file;
        Sha256Digest current{};
        uint64_t offset = 0;
        uint64_t size = 0;
        bool active = false;
        uint64_t bytesSent = 0;
        uint32_t filesSent = 0;
        bool done = false;
        // Chunks were queued and the player has not confirmed all of them.
        bool undelivered = false;
    };

    // One coordinated snapshot: the joiner bound to a transfer, the preserved
    // authorization payload (encoded bytes only - never a native pointer),
    // and the host gameplay sequence at pause time (the barrier).
    struct ActiveTransfer {
        uint64_t transferId = 0;
        uint16_t joinerTransport = 0;
        uint64_t joinerSession = 0;
        uint16_t joinerActor = 0;
        uint16_t hostTransport = 0;
        StockEvent authorization;
        uint64_t hostGameplaySnapshot = 0;
        uint32_t chunksRelayed = 0;
        // The host's save count arrived: its events from here on are not in
        // the snapshot and are held for the joiner.
        bool hostSaveCut = false;
        bool hostResumed = false;
        bool joinerLoaded = false;
        // The server streams its own world as stock actor 1: no host game,
        // one ack back per chunk.
        bool served = false;
        uint32_t chunksAcked = 0;
        bool servedLoaded = false;
        // The server is the joiner (checkpoint actor): nobody is paused, the
        // simulator's save is decoded into the server's world, nobody loads.
        bool checkpoint = false;
        int32_t checkpointToken = 0;
        // What asked for the checkpoint (timer, console, shutdown, script).
        std::string checkpointTrigger;
    };

    // Gameplay held for one loading joiner until its SessionReady applies:
    // inbound (others' events for it) or outbound (its own events that
    // followed a queued ready).
    struct HeldGameplay {
        std::vector<std::vector<uint8_t>> messages;
        size_t bytes = 0;
    };

    // A non-host Ready client's stock event received between the host's pause
    // and its save cut, replayed through OnStockEvent once the cut arrives.
    struct DeferredEvent {
        uint16_t transportId = 0;
        std::vector<uint8_t> bytes;
    };

    struct PendingJoiner {
        uint16_t transportId = 0;
        uint64_t sessionId = 0;
        uint16_t actorId = 0;
        StockEvent authorization;
    };

    struct ScheduledSend {
        uint64_t dueMs = 0;
        uint16_t transportId = 0;
        Channel channel = Channel::Bulk;
        std::vector<uint8_t> payload;
        uint64_t transferId = 0; // 0 = untagged (legacy diagnostics)
    };

    void Logf(const char* format, ...);
    void HandleEvent(ENetEvent& event);
    // Refuses a new transport whose address is over a limit or banned.
    void AdmitTransport(ClientState& client);
    // Takes one join from the address's budget; rejects the client and
    // returns false when it is used up.
    bool AdmitJoin(ClientState& client);
    // Drops connections that hold no session for sessionDeadlineSeconds.
    void CheckSessionDeadlines(uint64_t now);
    // Frees the slots of peers that never finish ENet's handshake. ENet
    // reports no event for them and would keep each for half a minute.
    void CheckHandshakes(uint64_t now);
    void LogRefusals(uint64_t now);
    void OnReceive(ENetPeer* peer, uint8_t channel, const ENetPacket* packet);
    void OnHello(ClientState& client, const ENetPacket* packet);
    // Tells a game of another version what to do, and logs what it runs.
    bool AdmitsDlc(ClientState& client, const Hello& hello);
    bool AdmitsDlc(ClientState& client, const SessionRequest& request);
    bool HasRequiredDlc(ClientState& client);
    void RefuseVersion(ClientState& client, const HelloVersion& version);
    void OnHeartbeat(ClientState& client, const ENetPacket* packet);
    void OnCustomEvent(ClientState& client, const ENetPacket* packet);
    void OnStockEvent(ClientState& client, const ENetPacket* packet);
    // Coordinated snapshot: validates a joining client's
    // AuthoriseConnection (RPC 5) targeting the ready host and either begins
    // a transfer (pause barrier, preserved authorization payload) or queues
    // the joiner within available actor slots. Returns false when the message
    // does not strictly match the join-authorization shape (caller rejects).
    bool HandleJoinAuthorization(ClientState& client, const SessionRecord& record,
                                 const ENetPacket* packet);
    void OnSnapshotControl(ClientState& client, const ENetPacket* packet);
    // Host-originated stock save RPCs (1 = count, 3 = chunk) inside the active
    // transfer. Anything else is an explicit protocol violation.
    void HandleHostSaveRpc(ClientState& client, const StockEvent& stock);
    // Joiner-originated save chunk ack (RPC2) returned to the host on Bulk.
    void HandleSaveAck(ClientState& client, const SessionRecord& record,
                       const StockEvent& stock);
    // Host-originated save lifecycle control (RPC4/RPC8) to the joiner.
    void HandleSaveControlRpc(ClientState& client, const SessionRecord& record,
                              const StockEvent& stock);
    void BeginTransfer(ClientState& client, const SessionRecord& record,
                       const StockEvent& authorization);
    void BeginServedTransfer(ClientState& client, const SessionRecord& record);
    bool SendServedChunk(ClientState& joiner);
    void HandleServedSaveAck(ClientState& client, const StockEvent& stock);
    void FinishServedTransfer();
    // Checkpoints: the simulator streams its live world to the server through
    // the stock save path, as to a joiner (actor kCheckpointActor).
    void RequestCheckpoint(const char* reason);
    void BeginCheckpoint(const char* reason);
    void HandleCheckpointSaveRpc(ClientState& host, const StockEvent& stock);
    void FinishCheckpoint();
    // The simulator's own save, uploaded as it closes its world.
    void OnCheckpointUpload(ClientState& client, const ENetPacket* packet);
    void KeepOwnMods(ServerWorld& world, const char* from);
    void FinishCheckpointUpload(ClientState& client);
    // Runs the loop until no transfer is active or the deadline passes.
    void DrainForShutdownCheckpoint();
    void ElectSimulator(ClientState& client);
    void SendServerSpeed(ClientState& authority);
    bool HasReadyHost() const;
    void SendPause(const ClientState& client, uint16_t actorId, uint64_t gameplaySnapshot,
                   Channel channel = Channel::Control);
    void ReplayAuthorization();
    void SendResume(uint16_t transportId);
    void ResumeRoom();
    void FinishJoinTransfer();
    void CompleteTransfer();
    void StartNextQueued();
    void AbortTransfer(DisconnectReason reason, uint16_t skipTransportId = 0);
    // A player whose world load failed, or the first player back who never
    // asked for the world: its session ends with SimulatorChanged so its game
    // joins again, as after a handover. When it held actor 1 of a world with
    // no simulator the whole room is handed over again, so the next player
    // back can take over. kMaxLoadAttempts failures in a row refuse it.
    void RetryFailedJoin(ClientState& client, DisconnectReason reason);
    // Bounds the wait for the player who holds actor 1 before it simulates.
    void CheckSimulatorCandidate(uint64_t now);
    void ProcessScheduledSends(uint64_t now);
    bool HoldGameplayFor(uint16_t transportId, const std::vector<uint8_t>& encoded);
    void ReleaseHeldGameplay(uint16_t transportId);
    void FailHeldOverflow();
    // Runs a stored stock event through OnStockEvent for a still Ready,
    // unrejected client; false when the client can no longer send.
    bool ReplayStockEvent(uint16_t transportId, std::vector<uint8_t>& bytes);
    void ReleaseDeferredNonHost();
    void ApplyPendingReadies();
    // True when at least one stashed SessionReady was applied.
    bool ApplyPendingReadiesInternal();
    void QueueOrReject(ClientState& client, const SessionRecord& record,
                       const StockEvent& authorization);
    void OnSessionRequest(ClientState& client, const ENetPacket* packet);
    void OnResourceReady(ClientState& client, const ENetPacket* packet);
    void ContinueSessionRequest(ClientState& client, const SessionRequest& request);
    void OnModFileRequest(ClientState& client, const ENetPacket* packet);
    void OnModsInstalled(ClientState& client, const ENetPacket* packet);
    void PumpModUploads();
    // Capacity check, registry assignment and SessionAccepted for a request
    // whose resource set the client has verified.
    void AcceptSession(ClientState& client, const SessionRequest& request);
    bool HasPlayerSlot(const SessionRequest& request) const;
    void OnSessionReady(ClientState& client, const ENetPacket* packet, uint8_t channel);
    void OnSessionEndedMessage(ClientState& client, const ENetPacket* packet);
    void OnDisconnectMessage(ClientState& client, const ENetPacket* packet);
    // Desync detection: one probe round to every ready client, and the
    // client's answer (or its unsolicited stock SynchronisationError).
    void RunSyncRound();
    void OnSyncReport(ClientState& client, const ENetPacket* packet);
    // Presence and chat: Control-channel messages to every active session,
    // outside the gameplay stream and its snapshot barrier.
    void OnChat(ClientState& client, const ENetPacket* packet);
    void SendChat(uint16_t actorId, const std::string& text);
    // A server line (actor 0) to one player only.
    void SendChatTo(uint16_t recipient, const std::string& text);
    // Resource scripting: client events in, events and state bags out, and
    // the host facts scripts may read.
    void OnScriptEvent(ClientState& client, const ENetPacket* packet);
    bool SendScriptEvent(int32_t target, const ScriptEvent& event);
    void SendStateChange(const StateBagChange& change);
    bool ScriptQuery(const std::string& kind, const ScriptValue& argument, ScriptValue& out) const;
    std::vector<PresencePlayer> Roster() const;
    void BroadcastPresence(PresenceChange change, uint16_t actorId, DisconnectReason reason);
    // Tells the ready games that know SpeedStatus the speed and what their
    // player may do with it, where either changed.
    void SendSpeedStatus();
    // The room's speed from now on, also after a restart.
    void StoreRoomSpeed(int32_t speed, const std::string& by);
    // "paused since TIME by WHO", or empty while the game runs.
    std::string PausedText() const;
    // Why the room cannot run at this speed now, or empty: a game from before
    // kFeatureSpeedStatus follows only 1 and 2.
    std::string SpeedRefusal(int32_t speed) const;
    // Turns such a game away from a room it cannot follow.
    bool RefuseOlderGame(ClientState& client);
    bool MayChangeSpeed(const ClientState& client) const;
    // After an admin left a paused room: tells the others when nobody still
    // here can resume it.
    void TellWhoCanResume();
    void LogPlayers();
    // The identifiers of a player with a live session, or null.
    const std::vector<std::string>* IdentifiersOf(uint16_t actor) const;
    std::string AddressOf(uint16_t actor) const;
    // Kicks (or bans every identifier of, then kicks) a player; by is
    // "console" or a resource name. False when no such player.
    bool RemovePlayer(uint16_t actor, const std::string& reason, bool ban, const std::string& by,
                      std::string& error);
    // Adds the identifiers to the ban list and saves it.
    bool AddBans(const std::vector<std::string>& identifiers, const std::string& reason, const std::string& by,
                 std::string& error);
    // Bans one identifier and drops every connection that has it.
    bool BanIdentifier(const std::string& identifier, const std::string& reason, const std::string& by,
                       std::string& error);
    bool LoadAccess();
    void LogSyncFindings(const std::vector<SyncFinding>& findings);
    // Connectionless server query (launcher, master) and master heartbeat,
    // both on the listen socket outside ENet.
    static int InterceptDatagram(ENetHost* host, ENetEvent* event);
    void AnswerServerQuery(const ENetAddress& from, const uint8_t* data, size_t size);
    void SendMasterHeartbeat(uint64_t now, bool bye);

    // Ends the client's session (reserving the actor in the registry) and
    // notifies the remaining active sessions. Safe when there is no session.
    void EndClientSession(ClientState& client, DisconnectReason reason);
    void EndWorldForHostLoss(uint16_t hostTransportId);
    void HandOverWorld(uint16_t hostTransportId);
    void ReloadOtherPlayers(uint16_t hostTransportId, const char* why);
    // An actor 1 session exists that is not the ready simulator yet.
    bool SimulatorJoining() const;
    // Cleans up a transport that is gone (drop, timeout, post-disconnect
    // event) without sending anything to the lost peer.
    void OnTransportGone(uint16_t transportId, DisconnectReason reason);
    void BroadcastSessionEnded(const SessionRecord& record, DisconnectReason reason,
                               uint16_t exceptTransportId);
    void CheckTimeouts(uint64_t now);
    void Shutdown();

    // Resources and operator console. Resource callbacks run on the
    // server loop only; console input is polled there without blocking.
    void AttachResources();
    void PollOperatorConsole();
    // One operator line, from the console or the admin web panel.
    void RunConsoleLine(const std::string& rawLine);
    // A player's "/VERB ..." for the built-in commands an ACE can grant
    // (command.VERB): speed, say, kick, ban, unban, checkpoint, start, stop
    // and restart, and /help for everyone. False when VERB is none of them
    // (resources get it).
    bool RunPlayerCommand(uint16_t actor, const std::string& line);
    // IsRoomSpeed. Applied now when a game simulates, else when one does.
    // Announced in chat; name (empty for the console) says who set it.
    bool SetServerSpeed(int32_t speed, const std::string& by, const std::string& name, std::string& error);
    bool Unban(const std::string& identifier);
    // Makes a player an admin, or takes that back. target: a player number, an
    // exact name or a license. Players pick their names, so granting by name
    // only answers who that is and which number to use. byActor is 0 for the
    // console. Fills done for whoever typed it and tells the player.
    bool SetOp(const std::string& target, bool grant, uint16_t byActor, const std::string& byName, std::string& done,
               std::string& error);
    // What the server menu shows, as state bag keys (server_menu.h).
    std::map<std::pair<uint16_t, std::string>, ScriptValue> MenuState() const;
    // Sends what changed since the last call to every ready game. Called
    // after anything the menu shows changed.
    void RefreshMenu();
    void SendMenuTo(ClientState& client);
    // A resource's name or message for the menu, nil to give it back.
    bool SetMenuText(const std::string& resource, bool message, const ScriptValue& text);
    void StartAdminWeb();
    HttpResponse AdminRequest(const HttpRequest& request);
    std::string AdminStateJson() const;
    void LogStatus();
    void LogWorld();
    void SaveWorld(const std::string& path);
    // "world reset": said in the chat first, done a few seconds later.
    // prison: another prison of the worlds folder to change to, or empty to
    // start the server's own over. mapOnly ("world map"): what was built in
    // that prison, as a new prison.
    bool AnnounceWorldReset(const std::string& by, const std::string& name, const std::string& prison, bool mapOnly,
                            std::string& error);
    // The .prison files next to the server's world, by name without the ending.
    std::vector<std::string> PrisonNames() const;
    bool FindPrison(const std::string& name, std::filesystem::path& out) const;
    bool ResetWorld(const std::string& by, std::string& error);
    // A join, a save or a simulator's final upload that a reset waits for.
    bool WorldResetBusy() const;
    // Starts running client entries on a session that just became Ready,
    // then dispatches player_ready to every running server resource.
    void OnSessionBecameReady(uint16_t transportId, uint16_t actorId);
    void SendToReadyClients(const ResourceEvent& event);
    std::vector<uint16_t> ReadyActors() const;
    // Authorized speed from a resource: only with a Ready host and no active
    // transfer; the control goes to the host first, then to every other
    // ready session, on the reliable Control channel.
    bool ApplyResourceSpeed(const std::string& resource, int32_t speed, const std::string& by);
    // prisonmp.simulatorEval: sends the chunk to the ready simulator and
    // waits for its answer (OnSimulatorResult) or a failure (ExpireSimulatorEvals).
    bool RequestSimulatorEval(const std::string& resource, const std::string& source, const std::string& resultEvent);
    void SendSimulatorEval(const std::string& resource, const std::string& source, const std::string& resultEvent);
    void SendWaitingSimulatorEvals(uint64_t now);
    void OnSimulatorResult(ClientState& client, const ScriptEvent& event);
    void OnSimulatorGameEvent(ClientState& client, const ScriptEvent& event);
    void ExpireSimulatorEvals(uint64_t now);

    uint16_t IdFor(const ClientState& client) const;
    const SessionRecord* SessionFor(const ClientState& client) const;
    void Send(const ClientState& client, Channel channel, const std::vector<uint8_t>& payload,
              bool reliable);
    void Reject(ClientState& client, DisconnectReason reason, const std::string& message);
    void LogStockRefusal(const ClientState& client, const StockEvent& stock, const char* verdict,
                         const char* action);
    // Logs the refused message, tells the player in the chat area and rejects.
    void RejectStockEvent(ClientState& client, const StockEvent& stock, const char* verdict,
                          DisconnectReason reason, const std::string& message, const std::string& playerText);

    ServerCommandLine command_;
    const std::atomic<bool>& stopRequested_;
    ENetHost* host_ = nullptr;
    std::map<uint16_t, ClientState> clients_;
    std::map<ENetPeer*, uint16_t> peerToId_;
    uint16_t nextClientId_ = 2;
    AddressLimiter addressLimiter_;
    // By ENet peer slot: the handshake in progress there and since when.
    struct Handshake {
        uint32_t connectId = 0;
        uint64_t sinceMs = 0;
    };
    std::vector<Handshake> handshakes_;
    // Handshakes dropped since the last log line, by ip: identifier.
    std::map<std::string, uint32_t> expiredHandshakes_;
    uint64_t handshakesLoggedMs_ = 0;
    SessionRegistry registry_;
    ResourceManager resources_;
    AccessControl access_;
    // When a player was last told that a play.* rule stopped them, by the
    // transport and the object, so a held button does not fill the chat.
    std::map<std::pair<uint16_t, std::string>, uint64_t> playDenialsTold_;
    BanList bans_;
    OpList ops_;
    Sha256Digest serverId_{};
    // host_admin: the license of the player on this server's own PC.
    std::string hostLicense_;
    std::array<uint8_t, 32> ipKey_{};
    std::ofstream logFile_;
    ServerWorld world_;
    ModManifest mods_;
    Sha256Digest modSetHash_{};
    std::vector<std::vector<uint8_t>> modManifestChunks_;
    std::map<Sha256Digest, ModFileSource> modIndex_;
    std::map<uint16_t, ModUpload> modUploads_;
    // Game speed is fixed at 1x until a server resource with game.speed
    // changes it; joins resume at it and a new authority is set to it.
    RoomSpeed roomSpeed_;
    struct PendingSimulatorEval {
        uint32_t id = 0;
        std::string resource;
        std::string resultEvent;
        uint16_t transport = 0;
        uint64_t deadlineMs = 0;
    };
    std::vector<PendingSimulatorEval> simulatorEvals_;
    struct WaitingSimulatorEval {
        std::string resource;
        std::string source;
        std::string resultEvent;
        uint64_t deadlineMs = 0;
    };
    std::deque<WaitingSimulatorEval> waitingSimulatorEvals_;
    uint32_t nextSimulatorEvalId_ = 1;
    SnapshotCoordinator coordinator_;
    ActiveTransfer transfer_;
    bool hasTransfer_ = false;
    SyncMonitor sync_;
    std::deque<PendingJoiner> pendingJoiners_;
    std::map<uint16_t, HeldGameplay> heldGameplay_;
    std::map<uint16_t, HeldGameplay> heldJoinerEvents_;
    std::vector<DeferredEvent> deferredNonHost_;
    size_t deferredNonHostBytes_ = 0;
    // A joiner whose held gameplay overflowed; failed after the delivery loop.
    uint16_t heldOverflowTransport_ = 0;
    std::vector<ScheduledSend> scheduledSends_;
    std::vector<SessionReady> pendingReadies_;
    // Set when a transfer completed but the completing joiner's SessionReady
    // has not been applied yet: the next queued transfer must not start
    // before that ready (or the joiner's transport end) resolves it.
    uint64_t awaitingReadyTransfer_ = 0;
    // The session holding actor 1 before it simulates, and since when it
    // has had no transfer of its own.
    uint64_t candidateSession_ = 0;
    uint64_t candidateIdleSinceMs_ = 0;
    OperatorConsole console_;
    bool quitRequested_ = false;
    bool restartRequested_ = false;
    // The admin web panel and the recent log lines it shows.
    AdminWeb adminWeb_;
    std::deque<std::pair<uint64_t, std::string>> logRing_;
    uint64_t logSeq_ = 0;
    uint64_t startedMs_ = 0;
    TokenBucket queryReplies_;
    uint64_t queryRepliesSent_ = 0;
    uint64_t listingToken_ = 0;
    // The master's first check of this run was answered.
    bool masterChecked_ = false;
    // Heartbeats sent while no check of the master has arrived.
    int heartbeatsUnchecked_ = 0;
    ENetAddress masterAddress_{};
    bool masterResolved_ = false;
    uint64_t masterResolvedAtMs_ = 0;
    uint64_t nextHeartbeatMs_ = 0;
    std::filesystem::path checkpointPath_;
    // Where the files that go with the checkpoint lie, from the settings.
    SaveLayout saveLayout_ = SaveLayout::Folder;
    uint64_t nextCheckpointMs_ = 0;
    // A checkpoint asked for while another transfer ran; retried when idle.
    bool checkpointWanted_ = false;
    // An announced world reset: when it is due, who asked, and how often it
    // found a join or a save in its way.
    uint64_t worldResetAtMs_ = 0;
    std::string worldResetBy_;
    int worldResetTries_ = 0;
    // The file the announced reset loads instead of the server's own world.
    std::filesystem::path worldResetFile_;
    // Of that file only the map, in a new prison.
    bool worldResetMapOnly_ = false;
    // The reset asked a simulator to save first: it runs only once more
    // checkpoints are written than this.
    bool worldResetNeedsSave_ = false;
    uint64_t worldResetSavesBefore_ = 0;
    uint64_t checkpointsSaved_ = 0;
    // When the prison was last saved, on CurrentTimeMs' clock; a checkpoint
    // from before this start can lie before its zero.
    std::optional<int64_t> savedAtMs_;
    struct MenuText {
        std::string resource;
        std::string text;
    };
    // What resources set, in place of server.conf's.
    MenuText menuName_;
    MenuText menuMessage_;
    std::map<std::pair<uint16_t, std::string>, ScriptValue> menuSent_;
};

} // namespace prisonmp
