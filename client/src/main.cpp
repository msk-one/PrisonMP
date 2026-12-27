#include "prisonmp/protocol.h"
#include "prisonmp/access_control.h"

#include <enet/enet.h>

#include <charconv>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "game_resources.h"
#include "game_session.h"
#include "game_snapshot.h"
#include "prisonmp/crypto.h"
#include "prisonmp/fuzz_corpus.h"
#include "prisonmp/mod_sync.h"
#include "prisonmp/server_menu.h"
#include "prisonmp/simulator_eval.h"
#include "prisonmp/workshop.h"
#include "prisonmp/stock_save.h"
#include "prisonmp/world_directory.h"
#include "server_query_client.h"

namespace {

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

bool ParseHexDigest(const std::string& text, prisonmp::Sha256Digest& out) {
    if (text.size() != 64) {
        return false;
    }
    for (size_t i = 0; i < out.size(); ++i) {
        const int hi = HexNibble(text[i * 2]);
        const int lo = HexNibble(text[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

struct Options {
    std::string host = "127.0.0.1";
    uint16_t port = prisonmp::kDefaultPort;
    std::string name = "connector";
    std::string eventName = "PrisonMP.Test";
    std::string message;
    uint32_t seconds = 5;
    uint16_t protocolVersion = prisonmp::kProtocolVersion;
    uint32_t buildId = prisonmp::kBuildId;
    bool oversize = false;
    bool malformed = false;
    bool expectReject = false;
    // Standalone session options (explicit; nothing below is implied).
    bool standaloneHost = false;
    bool standalonePlayer = false;
    int expectActor = 0;
    bool handoverRejoin = false; // player: on SimulatorChanged, ask for a new session in place
    bool landPurchaseOnReady = false; // simulator: send LandPurchased (RPC 10) once another player is ready
    uint64_t reconnectToken = 0;
    std::string joinPassword;
    // --identity-key PATH (created when missing) and --steam-id N: the
    // identifiers the server sees, as a game sends them.
    std::string identityKeyPath;
    uint64_t steamId = 0;
    prisonmp::Sha256Digest resourceSetHash{};
    uint16_t resourceProtocol = 1;
    // Test-only: after acceptance as a standalone player, send a real
    // AuthoriseConnection (RPC 5) StockEvent to this target actor so the
    // server begins a coordinated snapshot transfer.
    int stockAuthTarget = 0;
    // Test-only snapshot simulation: the connector acts as a snapshot-
    // aware host (answers Pause, produces a synthetic save through the exact
    // stock save RPCs, answers Resume/Abort) or as a snapshot-aware joiner
    // (binds the transfer, validates SnapshotData envelopes, hashes the exact
    // stock bytes, reports Loaded, claims readiness only after Resume).
    bool snapshotSimHost = false;
    bool snapshotSimJoiner = false;
    // Test-only: a joiner that becomes the snapshot host once the server
    // elects it the simulator (RoleChanged to Host for its session).
    bool snapshotSimSimulator = false;
    bool snapshotRefuseCheckpoint = false; // host: answer actor 100 with IncorrectPassword
    uint32_t snapshotSaveChunks = 3;
    uint32_t snapshotSaveBytes = 900;
    int snapshotHostSpeed = 1;
    uint32_t snapshotStallAfter = 0;   // host: send only N chunks (0 = all)
    bool snapshotNeverPause = false;   // host: skip the first Paused report
    bool snapshotBadSeq = false;       // host: first Paused uses a bad sequence
    bool snapshotHostAbort = false;    // host: abort the first transfer after Paused
    int snapshotEchoOverride = -1;     // host: force a barrier echo value
    uint64_t snapshotEchoOverrideTransfer = 0;
    bool snapshotCorruptDigest = false; // joiner: Loaded digest is wrong
    uint32_t snapshotOrdinaryEvents = 0; // host: rpc-42 events during loading
    uint32_t snapshotOrdinaryPayload = 1; // host: rpc-42 payload bytes
    uint32_t snapshotOrdinaryIntervalMs = 0; // host: 0 sends them all at once
    uint32_t snapshotOrdinaryTarget = 0; // host: rpc-42 target actor, 0 broadcasts
    uint32_t snapshotPreSaveEvents = 0; // host: rpc-43 events before the save count
    uint32_t snapshotResumeEvents = 0; // host: rpc-44 events 100 ms after Resumed
    uint32_t snapshotPostReadyEvents = 0; // joiner: rpc-42 events once ready
    uint32_t snapshotHoldLoadedMs = 0;  // joiner: delay the Loaded report
    std::string snapshotSaveOut;        // joiner: write the received block here
    std::vector<uint8_t> snapshotSaveBlock; // host: stream this stock block as the save
    uint32_t snapshotSaveContentMask = 0;   // host: content mask in that save's count token
    std::vector<uint8_t> finalCheckpointBlock; // simulator: upload this block as it leaves
    // Routing proof: rpc-96 events with an explicit self target (host) and a
    // self+other target mix (joiner). Standalone suppresses stock Photon, so
    // self-targeted events must return through the server to reach the
    // sender's own stock simulation.
    uint32_t snapshotSelfSpeedEvents = 0;
    bool snapshotMixedSpeedEvent = false;
    // Stock RPC id of those self and mixed events (96 GameSpeedChange by
    // default; any int RPC proves routing).
    uint32_t selfEventRpc = 96;
    // Mod sync: the content cache, where to place the set (none: only
    // download), and test overrides for the reported status.
    std::string modCache;
    std::string modDir;
    prisonmp::ModsStatus modStatus = prisonmp::ModsStatus::Active;
    bool modWrongSet = false;
    std::string workshopMirror;
    // Stock save-control lifecycle model: the host emits RPC4
    // (ProcessingStarted, empty) immediately followed by RPC8
    // (SendingSaveGame, empty) before the RPC1 count, as a stock host does,
    // and paces each chunk after the first on the
    // joiner's returned RPC2 ack (empty, target=1). The joiner answers every
    // SnapshotData chunk with that ack and accepts RPC4/8 on Bulk.
    bool snapshotSaveControlModel = false;
    // Sync probe answers: the game speed and object count to report (negative
    // = not reported), a skew that reports one gameplay message fewer than
    // received, and one unsolicited stock error sent before the first answer.
    int64_t syncGameSpeed = -1;
    int64_t syncObjectCount = -1;
    bool syncStreamSkew = false;
    // Connectionless modes: query --host/--port once, or log master
    // heartbeats arriving on this UDP port for --seconds.
    bool query = false;
    bool queryFirstFormat = false;
    uint16_t listenHeartbeats = 0;
    // The listener checks a server this long after its heartbeat.
    uint32_t checkDelayMs = 0;
    // Sends queries for this many seconds, far more than a server answers.
    uint32_t queryFloodSeconds = 0;
    std::string syncStockError;
    // Chat: send TEXT N times once the session is accepted (back to back, so
    // the server's burst limit applies), or one malformed chat right after the
    // hello; fail unless at least N chat lines from other actors arrive.
    std::string chatText;
    uint32_t chatCount = 1;
    bool chatInvalid = false;
    uint32_t expectChat = 0;
    // Joiner: corrupt the FIRST ack ("nonempty" payload or "wrongtarget").
    std::string snapshotBadAck;
    // Any ready client: send one RPC2 (target 1) shortly after becoming
    // ready (must be rejected: outside the active transfer / non-joiner).
    bool snapshotPostReadyRpc2 = false;
    // Host: after readiness, send one empty RPC with this id (target 2) to
    // prove out-of-transfer control RPCs are rejected.
    uint16_t snapshotPostControlRpc = 0;
    // Joiner: after each save ack, broadcast one RPC89 like the stock world
    // load does (live: TriggerPositionedSoundEvent) while still Loading.
    uint32_t snapshotLoadingEvents = 0;
    // Test-only: ordinary stock events sent after SessionAccepted and before
    // the AuthoriseConnection, as a reclaimed game client still in its world.
    uint32_t preAuthEvents = 0;
    // Test-only: the sim joiner answers Resume late, sending N ordinary stock
    // events 300 ms after Resume and only then its SessionReady, like a game
    // client whose large world starts simulating before it reports ready.
    uint32_t lateReadyEvents = 0;
    // Test-only resource delivery faults, applied to inbound data before the
    // verifier sees it: flip a byte of the first chunk, feed the first chunk
    // twice ("duplicate"), grow its total size ("total-size"), or answer with
    // a wrong ResourceReady hash ("ready-hash"). abortAfterChunk drops the
    // transport after N chunks.
    bool corruptResourceChunk = false;
    std::string resourceFault;
    uint64_t abortAfterChunk = 0;
    // Test-only: send one message of this type, which no message has any more
    // or yet, instead of any session traffic.
    uint32_t unknownMessage = 0;
    // The launcher release the Hello names, as a game the launcher started.
    std::string launcherRelease;
    // Test-only: append this many bytes to Hello and SessionRequest, as a
    // later release with more fields would.
    uint32_t addedFieldBytes = 0;
    // The feature bits of the Hello; 0 sends the one a 0.2.0 game sends.
    uint32_t features = prisonmp::kFeatures;
    // The DLC the Hello and the SessionRequest report (dlc.h): a mask, -1 for
    // a game that could not ask Steam, -2 for a release that reports none (up
    // to 0.3.0). dlcLate: the Hello does not know yet, as a real game's.
    int32_t dlc = 0;
    bool dlcLate = false;
    // Test-only: answer the join challenge of another connection.
    bool staleJoinProof = false;
    // Writes each verified client entry to DIR/<resource>.client.lua.
    std::string resourceDumpDir;
    // Soak: once ready, send N sequence-numbered rpc-42 broadcasts, one per
    // interval; every client checks each sender's sequence for gaps and
    // stale (duplicate or reordered) deliveries and fails on either.
    uint32_t soakEvents = 0;
    uint32_t soakIntervalMs = 100;
    // After ready: send this many stock events at once (floodRpc), each with
    // floodPayloadBytes of payload, and expect a rejection with
    // floodExpectReason (RateLimited by default; 0 expects no rejection).
    uint32_t floodStock = 0;
    uint32_t floodPayloadBytes = 16;
    uint32_t floodRpc = 48;
    uint32_t floodExpectReason = 7;
    // After ready: send each of these stock RPCs once to its target (actor 1
    // by default) and expect to stay connected.
    struct StockRpcToSend {
        uint32_t rpc = 0;
        uint32_t bytes = 0;
        uint32_t target = 1;
    };
    std::vector<StockRpcToSend> stockRpcs;
    // Host: answer Resume with Resumed only after N ms, so a fast joiner's
    // SessionReady arrives first and is queued on the server.
    uint32_t snapshotResumedDelayMs = 0;
    // Malformed-input soak: once ready, send N mutated wire messages (one per
    // 50 ms, seeded) instead of ordinary traffic; the server must reject
    // them without harming other sessions.
    uint32_t fuzzAfterReady = 0;
    // Malformed-input soak before any session: N rounds of connect, Hello,
    // one mutated message, then a fresh connection.
    uint32_t fuzzRounds = 0;
    uint32_t fuzzSeed = 1;
    // Abusive clients. bindHost is the local address to connect from (on
    // loopback, 127.0.0.2 stands in for another PC). squat opens N
    // connections that say hello and then only send heartbeats; with halfOpen
    // it sends N connect requests and never answers the server. reconnect
    // connects, says hello and leaves N times. joinRounds joins, leaves and
    // reclaims its session N times on one connection.
    std::string bindHost;
    uint32_t squat = 0;
    bool halfOpen = false;
    uint32_t reconnectRounds = 0;
    uint32_t joinRounds = 0;
    // A game that starts slowly, driven by the session adapter the real game
    // uses: it reports its mods and asks to join after loadMs, and its game
    // thread does nothing before joinMs. 0 is off.
    uint32_t slowGameLoadMs = 0;
    uint32_t slowGameJoinMs = 0;
};

bool ParseOptions(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        try {
            if (arg == "--host" && i + 1 < argc) {
                options.host = argv[++i];
            } else if (arg == "--port" && i + 1 < argc) {
                options.port = static_cast<uint16_t>(std::stoul(argv[++i]));
            } else if (arg == "--name" && i + 1 < argc) {
                options.name = argv[++i];
            } else if (arg == "--identity-key" && i + 1 < argc) {
                options.identityKeyPath = argv[++i];
            } else if (arg == "--steam-id" && i + 1 < argc) {
                options.steamId = std::stoull(argv[++i]);
            } else if (arg == "--event-name" && i + 1 < argc) {
                options.eventName = argv[++i];
            } else if (arg == "--message" && i + 1 < argc) {
                options.message = argv[++i];
            } else if (arg == "--seconds" && i + 1 < argc) {
                options.seconds = std::stoul(argv[++i]);
            } else if (arg == "--protocol-version" && i + 1 < argc) {
                options.protocolVersion = static_cast<uint16_t>(std::stoul(argv[++i]));
            } else if (arg == "--build-id" && i + 1 < argc) {
                options.buildId = std::stoul(argv[++i]);
            } else if (arg == "--oversize") {
                options.oversize = true;
            } else if (arg == "--malformed") {
                options.malformed = true;
            } else if (arg == "--expect-reject") {
                options.expectReject = true;
            } else if (arg == "--join-password" && i + 1 < argc) {
                options.joinPassword = argv[++i];
            } else if (arg == "--standalone-host") {
                options.standaloneHost = true;
            } else if (arg == "--standalone-connect") {
                options.standalonePlayer = true;
            } else if (arg == "--expect-actor" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.expectActor) ||
                    options.expectActor < 1 || options.expectActor > 8) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--reconnect-token" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.reconnectToken)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--resource-set-hash" && i + 1 < argc) {
                if (!ParseHexDigest(argv[++i], options.resourceSetHash)) {
                    std::cerr << "invalid value for: " << arg
                              << " (expecting 64 hex characters)" << '\n';
                    return false;
                }
            } else if (arg == "--resource-protocol" && i + 1 < argc) {
                unsigned protocol = 0;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), protocol) ||
                    protocol > 0xFFFFu) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                options.resourceProtocol = static_cast<uint16_t>(protocol);
                ++i;
            } else if (arg == "--stock-auth-target" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.stockAuthTarget) ||
                    options.stockAuthTarget < 1 ||
                    options.stockAuthTarget > 8) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-sim-host") {
                options.snapshotSimHost = true;
            } else if (arg == "--snapshot-sim-joiner") {
                options.snapshotSimJoiner = true;
            } else if (arg == "--handover-rejoin") {
                options.handoverRejoin = true;
            } else if (arg == "--land-purchase-on-ready") {
                options.landPurchaseOnReady = true;
            } else if (arg == "--snapshot-refuse-checkpoint") {
                options.snapshotRefuseCheckpoint = true;
            } else if (arg == "--snapshot-sim-simulator") {
                options.snapshotSimJoiner = true;
                options.snapshotSimSimulator = true;
            } else if (arg == "--snapshot-save-chunks" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotSaveChunks) ||
                    options.snapshotSaveChunks == 0 ||
                    options.snapshotSaveChunks > prisonmp::kSnapshotMaxChunksEnvelope) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-save-bytes" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotSaveBytes) ||
                    options.snapshotSaveBytes < options.snapshotSaveChunks) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-host-speed" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotHostSpeed)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-stall-after" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotStallAfter)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-never-pause") {
                options.snapshotNeverPause = true;
            } else if (arg == "--snapshot-bad-seq") {
                options.snapshotBadSeq = true;
            } else if (arg == "--snapshot-host-abort") {
                options.snapshotHostAbort = true;
            } else if (arg == "--snapshot-echo-override" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotEchoOverride)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-echo-override-transfer" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotEchoOverrideTransfer)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-corrupt-digest") {
                options.snapshotCorruptDigest = true;
            } else if (arg == "--snapshot-save-out" && i + 1 < argc) {
                options.snapshotSaveOut = argv[++i];
            } else if (arg == "--snapshot-save-block" && i + 1 < argc) {
                std::ifstream block(argv[++i], std::ios::binary);
                options.snapshotSaveBlock.assign(std::istreambuf_iterator<char>(block),
                                                 std::istreambuf_iterator<char>());
                if (options.snapshotSaveBlock.empty()) {
                    std::cerr << "cannot read --snapshot-save-block" << '\n';
                    return false;
                }
                options.snapshotSaveChunks = static_cast<uint32_t>(
                    (options.snapshotSaveBlock.size() + prisonmp::kStockSaveChunkBytes - 1) /
                    prisonmp::kStockSaveChunkBytes);
                options.snapshotSaveBytes = static_cast<uint32_t>(options.snapshotSaveBlock.size());
            } else if (arg == "--mod-cache" && i + 1 < argc) {
                options.modCache = argv[++i];
            } else if (arg == "--mod-dir" && i + 1 < argc) {
                options.modDir = argv[++i];
            } else if (arg == "--mod-status" && i + 1 < argc) {
                const std::string value = argv[++i];
                if (value == "restart") {
                    options.modStatus = prisonmp::ModsStatus::RestartRequired;
                } else if (value == "failed") {
                    options.modStatus = prisonmp::ModsStatus::Failed;
                } else if (value != "active") {
                    std::cerr << "invalid value for: --mod-status" << '\n';
                    return false;
                }
            } else if (arg == "--mod-wrong-set") {
                options.modWrongSet = true;
            } else if (arg == "--workshop-mirror" && i + 1 < argc) {
                options.workshopMirror = argv[++i];
            } else if (arg == "--final-checkpoint-block" && i + 1 < argc) {
                std::ifstream block(argv[++i], std::ios::binary);
                options.finalCheckpointBlock.assign(std::istreambuf_iterator<char>(block),
                                                    std::istreambuf_iterator<char>());
                if (options.finalCheckpointBlock.empty() ||
                    options.finalCheckpointBlock.size() > prisonmp::kMaxCheckpointUploadBytes) {
                    std::cerr << "cannot read --final-checkpoint-block" << '\n';
                    return false;
                }
            } else if (arg == "--snapshot-save-content-mask" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]), options.snapshotSaveContentMask)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-ordinary-events" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotOrdinaryEvents)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-ordinary-payload" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotOrdinaryPayload) ||
                    options.snapshotOrdinaryPayload == 0 ||
                    options.snapshotOrdinaryPayload > prisonmp::kMaxStockPayloadBytes) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-ordinary-interval-ms" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotOrdinaryIntervalMs)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-ordinary-target" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotOrdinaryTarget) ||
                    options.snapshotOrdinaryTarget > prisonmp::kMaxActorId) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-resume-events" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotResumeEvents)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-pre-save-events" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotPreSaveEvents)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-post-ready-events" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotPostReadyEvents)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-hold-loaded" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotHoldLoadedMs)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-self-speed-events" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotSelfSpeedEvents)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-mixed-speed-event") {
                options.snapshotMixedSpeedEvent = true;
            } else if (arg == "--self-event-rpc" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]), options.selfEventRpc) ||
                    options.selfEventRpc == 0 || options.selfEventRpc > 255) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--snapshot-save-control-model") {
                options.snapshotSaveControlModel = true;
            } else if ((arg == "--sync-game-speed" || arg == "--sync-object-count") && i + 1 < argc) {
                uint32_t value = 0;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), value)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                (arg == "--sync-game-speed" ? options.syncGameSpeed : options.syncObjectCount) = value;
                ++i;
            } else if (arg == "--query") {
                options.query = true;
            } else if ((arg == "--query-flood" || arg == "--check-delay-ms") && i + 1 < argc) {
                uint32_t value = 0;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), value) || value == 0) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                (arg == "--query-flood" ? options.queryFloodSeconds : options.checkDelayMs) = value;
                ++i;
            } else if (arg == "--query-first-format") {
                options.query = true;
                options.queryFirstFormat = true;
            } else if (arg == "--chat" && i + 1 < argc) {
                options.chatText = argv[++i];
            } else if ((arg == "--chat-count" || arg == "--expect-chat") && i + 1 < argc) {
                uint32_t value = 0;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), value) || value == 0) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                (arg == "--chat-count" ? options.chatCount : options.expectChat) = value;
                ++i;
            } else if (arg == "--chat-invalid") {
                options.chatInvalid = true;
            } else if (arg == "--listen-heartbeats" && i + 1 < argc) {
                options.listenHeartbeats = static_cast<uint16_t>(std::stoul(argv[++i]));
            } else if (arg == "--sync-stream-skew") {
                options.syncStreamSkew = true;
            } else if (arg == "--sync-stock-error" && i + 1 < argc) {
                options.syncStockError = argv[++i];
            } else if (arg == "--snapshot-bad-ack" && i + 1 < argc) {
                options.snapshotBadAck = argv[++i];
                if (options.snapshotBadAck != "nonempty" && options.snapshotBadAck != "wrongtarget") {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
            } else if (arg == "--snapshot-post-ready-rpc2") {
                options.snapshotPostReadyRpc2 = true;
            } else if (arg == "--snapshot-post-control-rpc" && i + 1 < argc) {
                unsigned rpc = 0;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), rpc) || rpc > 255) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                options.snapshotPostControlRpc = static_cast<uint16_t>(rpc);
                ++i;
            } else if (arg == "--snapshot-loading-events" && i + 1 < argc) {
                unsigned count = 0;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), count) || count > 16) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                options.snapshotLoadingEvents = count;
                ++i;
            } else if (arg == "--pre-auth-events" && i + 1 < argc) {
                unsigned count = 0;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), count) || count > 16) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                options.preAuthEvents = count;
                ++i;
            } else if (arg == "--snapshot-late-ready" && i + 1 < argc) {
                unsigned count = 0;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), count) || count == 0 || count > 16) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                options.lateReadyEvents = count;
                ++i;
            } else if (arg == "--corrupt-resource-chunk") {
                options.corruptResourceChunk = true;
            } else if (arg == "--resource-fault" && i + 1 < argc) {
                options.resourceFault = argv[++i];
                if (options.resourceFault != "duplicate" && options.resourceFault != "total-size" &&
                    options.resourceFault != "ready-hash") {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
            } else if (arg == "--resource-dump-dir" && i + 1 < argc) {
                options.resourceDumpDir = argv[++i];
            } else if (arg == "--unknown-message" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]), options.unknownMessage) ||
                    options.unknownMessage == 0 || options.unknownMessage > 255) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--launcher-release" && i + 1 < argc) {
                options.launcherRelease = argv[++i];
            } else if (arg == "--added-field-bytes" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]), options.addedFieldBytes)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--dlc" && i + 1 < argc) {
                const std::string_view value(argv[i + 1]);
                uint32_t mask = 0;
                if (value == "unknown") {
                    options.dlc = -1;
                } else if (value == "unsent") {
                    options.dlc = -2;
                } else if (ParseUnsigned(value, mask) && mask <= 0x7fff) {
                    options.dlc = static_cast<int32_t>(mask);
                } else {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--dlc-late") {
                options.dlcLate = true;
            } else if (arg == "--features" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]), options.features)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--stale-join-proof") {
                options.staleJoinProof = true;
            } else if (arg == "--abort-after-chunk" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.abortAfterChunk)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if ((arg == "--flood-stock" || arg == "--flood-payload-bytes") && i + 1 < argc) {
                uint32_t& target =
                    arg == "--flood-stock" ? options.floodStock : options.floodPayloadBytes;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), target) ||
                    options.floodPayloadBytes > prisonmp::kMaxStockPayloadBytes) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if ((arg == "--flood-rpc" || arg == "--flood-expect-reason") && i + 1 < argc) {
                uint32_t& target = arg == "--flood-rpc" ? options.floodRpc : options.floodExpectReason;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), target) || target > 0xFFFFu) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--stock-rpcs" && i + 1 < argc) {
                std::string_view list = argv[++i];
                while (!list.empty()) {
                    const std::string_view item = list.substr(0, list.find(','));
                    list.remove_prefix(item.size());
                    if (!list.empty()) {
                        list.remove_prefix(1);
                    }
                    const size_t first = item.find(':');
                    const size_t second = first == std::string_view::npos ? first : item.find(':', first + 1);
                    Options::StockRpcToSend send;
                    if (first == std::string_view::npos || !ParseUnsigned(item.substr(0, first), send.rpc) ||
                        !ParseUnsigned(item.substr(first + 1, second == std::string_view::npos
                                                                  ? std::string_view::npos
                                                                  : second - first - 1),
                                       send.bytes) ||
                        (second != std::string_view::npos && !ParseUnsigned(item.substr(second + 1), send.target)) ||
                        send.rpc > 0xFFFFu || send.bytes > prisonmp::kMaxStockPayloadBytes || send.target > 0xFFFFu) {
                        std::cerr << "invalid value for: " << arg << '\n';
                        return false;
                    }
                    options.stockRpcs.push_back(send);
                }
            } else if (arg == "--snapshot-resumed-delay-ms" && i + 1 < argc) {
                if (!ParseUnsigned(std::string_view(argv[i + 1]),
                                   options.snapshotResumedDelayMs)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if (arg == "--bind" && i + 1 < argc) {
                options.bindHost = argv[++i];
            } else if (arg == "--half-open") {
                options.halfOpen = true;
            } else if ((arg == "--slow-game-load-ms" || arg == "--slow-game-join-ms") && i + 1 < argc) {
                uint32_t& target = arg == "--slow-game-load-ms" ? options.slowGameLoadMs : options.slowGameJoinMs;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), target) || target == 0) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if ((arg == "--squat" || arg == "--reconnect-rounds" || arg == "--join-rounds") && i + 1 < argc) {
                uint32_t& target = arg == "--squat"              ? options.squat
                                   : arg == "--reconnect-rounds" ? options.reconnectRounds
                                                                 : options.joinRounds;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), target) || target == 0 || target > 1000) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else if ((arg == "--soak-events" || arg == "--soak-interval-ms" ||
                        arg == "--fuzz-after-ready" || arg == "--fuzz-rounds" ||
                        arg == "--fuzz-seed") && i + 1 < argc) {
                uint32_t& target = arg == "--soak-events"       ? options.soakEvents
                                   : arg == "--soak-interval-ms" ? options.soakIntervalMs
                                   : arg == "--fuzz-after-ready" ? options.fuzzAfterReady
                                   : arg == "--fuzz-rounds"      ? options.fuzzRounds
                                                                 : options.fuzzSeed;
                if (!ParseUnsigned(std::string_view(argv[i + 1]), target)) {
                    std::cerr << "invalid value for: " << arg << '\n';
                    return false;
                }
                ++i;
            } else {
                std::cerr << "unknown or incomplete argument: " << arg << '\n';
                return false;
            }
        } catch (...) {
            std::cerr << "invalid value for: " << arg << '\n';
            return false;
        }
    }
    if (options.standaloneHost && options.standalonePlayer) {
        std::cerr << "--standalone-host and --standalone-connect are mutually exclusive"
                  << '\n';
        return false;
    }
    if (options.snapshotSimHost && !options.standaloneHost) {
        std::cerr << "--snapshot-sim-host requires --standalone-host" << '\n';
        return false;
    }
    if (options.snapshotSimJoiner && !options.standalonePlayer) {
        std::cerr << "--snapshot-sim-joiner requires --standalone-connect" << '\n';
        return false;
    }
    if (options.snapshotStallAfter >= options.snapshotSaveChunks) {
        std::cerr << "--snapshot-stall-after must be smaller than --snapshot-save-chunks"
                  << '\n';
        return false;
    }
    return options.port != 0 && options.seconds > 0 && !options.name.empty();
}

// Three of four mutated messages go on the channel the server expects for
// their type byte, so they reach the decoders instead of the channel gate.
prisonmp::Channel FuzzChannel(const std::vector<uint8_t>& bytes, std::mt19937& rng) {
    if (rng() % 4 == 0) {
        return static_cast<prisonmp::Channel>(rng() % 3);
    }
    const auto type = static_cast<prisonmp::MessageType>(bytes[0]);
    if (type == prisonmp::MessageType::CustomEvent || type == prisonmp::MessageType::StockEvent) {
        return prisonmp::Channel::Gameplay;
    }
    if (type == prisonmp::MessageType::SessionReady && rng() % 2 == 0) {
        return prisonmp::Channel::Gameplay;
    }
    return prisonmp::Channel::Control;
}

// The Hello of a game or, below protocol 14, what 0.1.x sends.
std::vector<uint8_t> HelloBytes(const Options& options, uint32_t nonce) {
    prisonmp::Hello hello;
    hello.protocolVersion = options.protocolVersion;
    hello.buildId = options.buildId;
    hello.clientName = options.name;
    hello.nonce = nonce;
    if (options.protocolVersion < 14) {
        prisonmp::Writer writer;
        writer.U8(static_cast<uint8_t>(prisonmp::MessageType::Hello));
        writer.U32(prisonmp::kMagic);
        writer.U16(hello.protocolVersion);
        writer.U32(hello.buildId);
        writer.String(hello.gameSha256);
        writer.String(hello.clientName);
        writer.U32(hello.nonce);
        return writer.Finish();
    }
    if (!options.launcherRelease.empty()) {
        hello.launcherRelease = options.launcherRelease;
        hello.package = prisonmp::PackageKind::Installer;
        hello.platform = prisonmp::ClientPlatform::Windows;
    }
    hello.features = options.features;
    // Without feature bits it is the Hello of 0.2.0, which ends before them.
    hello.dlcSent = options.features != 0 && options.dlc != -2;
    hello.dlcKnown = hello.dlcSent && options.dlc >= 0 && !options.dlcLate;
    hello.dlc = hello.dlcKnown ? static_cast<uint16_t>(options.dlc) : uint16_t{0};
    std::vector<uint8_t> bytes = prisonmp::EncodeHello(hello);
    bytes.resize(bytes.size() + options.addedFieldBytes, 0x5A);
    return bytes;
}

// A client-side ENet host, bound to --bind when given.
ENetHost* CreateClientHost(const Options& options, size_t peers) {
    if (options.bindHost.empty()) {
        return enet_host_create(nullptr, peers, 3, 0, 0);
    }
    ENetAddress local{};
    if (enet_address_set_host(&local, options.bindHost.c_str()) != 0) {
        return nullptr;
    }
    local.port = ENET_PORT_ANY;
    return enet_host_create(&local, peers, 3, 0, 0);
}

class Client {
public:
    explicit Client(Options options) : options_(std::move(options)) {
    }

    int Run() {
        if (enet_initialize() != 0) {
            Logf("error=enet-initialize");
            return 1;
        }
        host_ = CreateClientHost(options_, 1);
        if (!host_) {
            Logf("error=client-host-create");
            enet_deinitialize();
            return 1;
        }
        ENetAddress address;
        if (enet_address_set_host(&address, options_.host.c_str()) != 0) {
            Logf("error=resolve-host host=%s", options_.host.c_str());
            enet_host_destroy(host_);
            enet_deinitialize();
            return 1;
        }
        address.port = options_.port;
        server_ = enet_host_connect(host_, &address, 3, 0);
        if (!server_) {
            Logf("error=connect-request");
            enet_host_destroy(host_);
            enet_deinitialize();
            return 1;
        }
        requestNonce_ = static_cast<uint32_t>(prisonmp::CurrentTimeMs()) ^
            (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(this)) & 0xFFFFu);
        startedMs_ = prisonmp::CurrentTimeMs();
        fuzzRng_.seed(options_.fuzzSeed);
        const uint64_t started = startedMs_;
        const uint64_t deadline = started + options_.seconds * 1000ull;
        nextHeartbeat_ = started + 1000;
        while (!stop_ && prisonmp::CurrentTimeMs() < deadline) {
            ENetEvent event;
            const int result = enet_host_service(host_, &event, 5);
            if (result < 0) {
                Logf("error=enet-service");
                break;
            }
            if (result > 0) {
                HandleEvent(event);
            }
            const uint64_t now = prisonmp::CurrentTimeMs();
            if (accepted_ && now >= nextHeartbeat_) {
                prisonmp::Heartbeat heartbeat;
                heartbeat.clientId = clientId_;
                heartbeat.sequence = ++heartbeatSequence_;
                heartbeat.sentAtMs = now;
                Send(prisonmp::Channel::Control, prisonmp::EncodeHeartbeat(heartbeat), false);
                nextHeartbeat_ = now + 1000;
            }
            DriveSnapshotTimers(now);
            DriveSoak(now);
            DriveFuzz(now);
            DriveFlood();
            DriveStockRpcs();
        }
        Finish();
        enet_host_destroy(host_);
        enet_deinitialize();

        if (options_.fuzzAfterReady != 0) {
            Logf("event=fuzz-result sent=%u rejected=%d reason=%u", fuzzSent_, rejected_ ? 1 : 0,
                 static_cast<uint16_t>(disconnectReason_));
            return sessionAccepted_ && fuzzSent_ != 0 ? 0 : 1;
        }
        if (options_.floodStock != 0) {
            Logf("event=flood-result sent=%u rejected=%d reason=%u", floodSent_, rejected_ ? 1 : 0,
                 static_cast<uint16_t>(disconnectReason_));
            const bool expected = options_.floodExpectReason == 0
                                      ? !rejected_
                                      : rejected_ && static_cast<uint32_t>(disconnectReason_) ==
                                                         options_.floodExpectReason;
            return floodSent_ == options_.floodStock && expected ? 0 : 1;
        }
        if (!options_.stockRpcs.empty()) {
            Logf("event=stock-rpcs-result sent=%zu rejected=%d reason=%u", stockRpcsSent_, rejected_ ? 1 : 0,
                 static_cast<uint16_t>(disconnectReason_));
            return stockRpcsSent_ == options_.stockRpcs.size() && !rejected_ ? 0 : 1;
        }
        const bool soakOk = ReportSoak();

        if (options_.expectReject) {
            const bool serverRejected = rejected_ &&
                disconnectReason_ != prisonmp::DisconnectReason::None && !serverShutdown_;
            const bool ok = (serverRejected || resourceRejected_) && !sessionAccepted_;
            Logf("event=verification-result rejected=%d reason=%u resource-rejected=%d",
                 rejected_ ? 1 : 0, static_cast<uint16_t>(disconnectReason_),
                 resourceRejected_ ? 1 : 0);
            return ok ? 0 : 1;
        }
        if (options_.abortAfterChunk != 0 && options_.snapshotSimJoiner) {
            Logf("event=verification-result snapshot-interrupted=%d loaded=%d ready=%d",
                 snapshotInterrupted_ ? 1 : 0, loadedSent_ ? 1 : 0, readySent_ ? 1 : 0);
            return snapshotInterrupted_ && !loadedSent_ && !readySent_ ? 0 : 1;
        }
        if (options_.abortAfterChunk != 0) {
            Logf("event=verification-result resource-aborted=%d session=%d",
                 resourceAborted_ ? 1 : 0, sessionAccepted_ ? 1 : 0);
            return resourceAborted_ && !sessionAccepted_ ? 0 : 1;
        }
        // Clean means we ran our own bounded window to completion, or the
        // server shut us down explicitly; a bare transport drop is not clean.
        const bool cleanEnd = !stop_ || serverShutdown_ || joinAgainDeclined_;
        bool ok;
        if (options_.standaloneHost) {
            ok = accepted_ && sessionAccepted_ && sessionReadySent_ && rttSeen_ &&
                !actorMismatch_ && cleanEnd && !protocolError_ && soakOk;
        } else if (options_.standalonePlayer) {
            ok = accepted_ && sessionAccepted_ && rttSeen_ && !actorMismatch_ && cleanEnd &&
                !protocolError_ && soakOk;
            if (ok && options_.snapshotSimJoiner) {
                // A simulated joiner must complete the load handshake (or be
                // explicitly aborted) before its window ends.
                ok = aborted_ || (loadedSent_ && readySent_);
            }
        } else {
            ok = accepted_ && eventReceived_ && rttSeen_;
        }
        if (options_.expectChat != 0) {
            Logf("event=chat-result received=%u expected=%u", chatReceived_, options_.expectChat);
            ok = ok && chatReceived_ >= options_.expectChat;
        }
        if (options_.standaloneHost || options_.standalonePlayer) {
            Logf("event=verification-result accepted=%d session=%d rtt=%d shutdown=%d",
                 accepted_ ? 1 : 0, sessionAccepted_ ? 1 : 0, rttSeen_ ? 1 : 0,
                 serverShutdown_ ? 1 : 0);
        } else {
            Logf("event=verification-result accepted=%d event=%d rtt=%d", accepted_ ? 1 : 0,
                 eventReceived_ ? 1 : 0, rttSeen_ ? 1 : 0);
        }
        return ok ? 0 : 1;
    }

private:
    void Logf(const char* format, ...) {
        char buffer[4096];
        va_list args;
        va_start(args, format);
        vsnprintf(buffer, sizeof(buffer), format, args);
        va_end(args);
        std::cout << buffer << '\n';
        std::cout.flush();
    }

    void HandleEvent(ENetEvent& event) {
        switch (event.type) {
        case ENET_EVENT_TYPE_CONNECT: {
            Logf("event=transport-connect");
            Send(prisonmp::Channel::Control, HelloBytes(options_, requestNonce_), true);
            break;
        }
        case ENET_EVENT_TYPE_RECEIVE:
            OnReceive(event.packet, event.channelID);
            enet_packet_destroy(event.packet);
            break;
        case ENET_EVENT_TYPE_DISCONNECT:
            Logf("event=transport-disconnect");
            stop_ = true;
            break;
        default:
            break;
        }
    }

    void OnReceive(const ENetPacket* packet, uint8_t channel) {
        if (!packet->data || packet->dataLength == 0 ||
            packet->dataLength > prisonmp::kMaxPacketBytes) {
            Logf("error=invalid-packet-size");
            stop_ = true;
            return;
        }
        const auto type = static_cast<prisonmp::MessageType>(packet->data[0]);
        switch (type) {
        case prisonmp::MessageType::HelloAccepted:
            OnAccepted(packet);
            break;
        case prisonmp::MessageType::HeartbeatAck: {
            prisonmp::HeartbeatAck ack;
            if (!prisonmp::DecodeHeartbeatAck(packet->data, packet->dataLength, ack) ||
                ack.clientId != clientId_) {
                Logf("error=invalid-heartbeat-ack");
                stop_ = true;
                return;
            }
            lastRtt_ = prisonmp::CurrentTimeMs() - ack.sentAtMs;
            rttSeen_ = true;
            if (joinAgainDeclined_) {
                stop_ = true;
            }
            Logf("event=heartbeat-ack sequence=%u rtt-ms=%llu", ack.sequence,
                 static_cast<unsigned long long>(lastRtt_));
            break;
        }
        case prisonmp::MessageType::CustomEvent: {
            prisonmp::CustomEvent custom;
            if (!prisonmp::DecodeCustomEvent(packet->data, packet->dataLength, custom)) {
                Logf("error=invalid-custom-event");
                stop_ = true;
                return;
            }
            const std::string payload(custom.payload.begin(), custom.payload.end());
            Logf("event=custom-event-received event-id=%u source=%u name=%s payload-size=%llu payload=%s",
                 custom.eventId, custom.sourceClientId, custom.name.c_str(),
                 static_cast<unsigned long long>(custom.payload.size()), payload.c_str());
            eventReceived_ = true;
            ++gameplayReceived_;
            stream_.Add(packet->data, packet->dataLength);
            break;
        }
        case prisonmp::MessageType::SessionAccepted:
            OnSessionAccepted(packet);
            break;
        case prisonmp::MessageType::SessionEnded:
            OnSessionEndedMessage(packet);
            break;
        case prisonmp::MessageType::StockEvent: {
            prisonmp::StockEvent stock;
            if (!prisonmp::DecodeStockEvent(packet->data, packet->dataLength, stock)) {
                Logf("error=invalid-stock-event");
                stop_ = true;
                return;
            }
            if (channel == static_cast<uint8_t>(prisonmp::Channel::Gameplay)) {
                stream_.Add(packet->data, packet->dataLength);
            }
            OnStockEventMessage(stock, channel);
            break;
        }
        case prisonmp::MessageType::SyncProbe:
            OnSyncProbe(packet);
            break;
        case prisonmp::MessageType::SnapshotControl:
            OnSnapshotControlMessage(packet);
            break;
        case prisonmp::MessageType::SnapshotData:
            OnSnapshotDataMessage(packet);
            break;
        case prisonmp::MessageType::ResourceManifest:
            OnResourceManifest(packet);
            break;
        case prisonmp::MessageType::ModManifestChunk:
            OnModManifestChunk(packet);
            break;
        case prisonmp::MessageType::ModFileChunk:
            OnModFileChunk(packet);
            break;
        case prisonmp::MessageType::ResourceChunk:
            OnResourceChunk(packet);
            break;
        case prisonmp::MessageType::ScriptEvent: {
            prisonmp::ScriptEvent scriptEvent;
            if (!prisonmp::DecodeScriptEvent(packet->data, packet->dataLength, scriptEvent) ||
                scriptEvent.actorId != 0) {
                Logf("error=invalid-script-event");
                protocolError_ = true;
                stop_ = true;
                return;
            }
            Logf("event=script-event-received name=%s args=%zu", scriptEvent.name.c_str(), scriptEvent.args.size());
            if (scriptEvent.name == prisonmp::kSimulatorEvalName) {
                AnswerSimulatorEval(scriptEvent);
                break;
            }
            resourceHost_.OnScriptEvent(scriptEvent);
            break;
        }
        case prisonmp::MessageType::StateBagChange: {
            prisonmp::StateBagChange change;
            if (!prisonmp::DecodeStateBagChange(packet->data, packet->dataLength, change)) {
                Logf("error=invalid-state-change");
                protocolError_ = true;
                stop_ = true;
                return;
            }
            Logf("event=state-change bag=%u key=%s present=%d", change.bag, change.key.c_str(), change.present ? 1 : 0);
            if (prisonmp::IsServerStateKey(change.key)) {
                Logf("event=server-menu bag=%u key=%s value=%s", change.bag, change.key.c_str(),
                     !change.present                                                    ? "none"
                     : change.value.type == prisonmp::ScriptValueType::String ? change.value.stringValue.c_str()
                     : change.value.type == prisonmp::ScriptValueType::Bool   ? "yes"
                                                                              : "number");
                break;
            }
            resourceHost_.OnStateChange(change);
            break;
        }
        case prisonmp::MessageType::ResourceEvent: {
            prisonmp::ResourceEvent resourceEvent;
            std::string error = "malformed resource event";
            if (!prisonmp::DecodeResourceEvent(packet->data, packet->dataLength, resourceEvent) ||
                !resourceHost_.OnEvent(resourceEvent, error)) {
                Logf("error=resource-event-rejected reason=%s", error.c_str());
                protocolError_ = true;
                stop_ = true;
                return;
            }
            break;
        }
        case prisonmp::MessageType::Disconnect: {
            prisonmp::Disconnect disconnect;
            if (!prisonmp::DecodeDisconnect(packet->data, packet->dataLength, disconnect)) {
                Logf("error=invalid-disconnect");
                stop_ = true;
                return;
            }
            if (disconnect.reason == prisonmp::DisconnectReason::ServerShutdown) {
                serverShutdown_ = true;
                Logf("event=server-shutdown reason=%u",
                     static_cast<uint16_t>(disconnect.reason));
                stop_ = true;
                return;
            }
            rejected_ = true;
            disconnectReason_ = disconnect.reason;
            Logf("event=server-reject client=%u reason=%u message=%s", disconnect.clientId,
                 static_cast<uint16_t>(disconnect.reason), disconnect.message.c_str());
            stop_ = true;
            break;
        }
        case prisonmp::MessageType::Presence: {
            prisonmp::Presence presence;
            if (!prisonmp::DecodePresence(packet->data, packet->dataLength, presence)) {
                Logf("error=invalid-presence");
                protocolError_ = true;
                stop_ = true;
                return;
            }
            static constexpr const char* kChanges[] = {"roster", "joined", "ready", "left"};
            std::string names;
            for (const auto& player : presence.players) {
                names += (names.empty() ? "" : ",") + std::to_string(player.actorId) + ":" + player.name +
                         (player.ready ? ":ready" : "");
            }
            Logf("event=presence change=%s actor=%u reason=%u players=%zu names=%s",
                 kChanges[static_cast<size_t>(presence.change)], presence.actorId,
                 static_cast<uint16_t>(presence.reason), presence.players.size(), names.c_str());
            if (options_.landPurchaseOnReady && !landPurchaseSent_ && presence.change == prisonmp::PresenceChange::Ready &&
                presence.actorId != actorId_) {
                // What the simulating game sends after it bought land and loaded the bigger prison.
                prisonmp::StockEvent purchased;
                purchased.rpcId = 10;
                purchased.sourceActor = actorId_;
                Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(purchased), true);
                landPurchaseSent_ = true;
                Logf("event=land-purchased-sent actor=%u", actorId_);
            }
            break;
        }
        case prisonmp::MessageType::Chat: {
            prisonmp::Chat chat;
            if (!prisonmp::DecodeChat(packet->data, packet->dataLength, chat)) {
                Logf("error=invalid-chat");
                protocolError_ = true;
                stop_ = true;
                return;
            }
            if (chat.actorId != actorId_) {
                ++chatReceived_;
            }
            Logf("event=chat-received actor=%u text=%s", chat.actorId, chat.text.c_str());
            break;
        }
        case prisonmp::MessageType::SpeedStatus: {
            prisonmp::SpeedStatus status;
            if ((options_.features & prisonmp::kFeatureSpeedStatus) == 0 ||
                !prisonmp::DecodeSpeedStatus(packet->data, packet->dataLength, status)) {
                Logf("error=invalid-speed-status");
                protocolError_ = true;
                stop_ = true;
                return;
            }
            Logf("event=speed-status speed=%d may-change=%d", status.speed, status.mayChange ? 1 : 0);
            break;
        }
        case prisonmp::MessageType::RoleChanged: {
            prisonmp::RoleChanged changed;
            if (!prisonmp::DecodeRoleChanged(packet->data, packet->dataLength, changed) ||
                changed.sessionId != sessionId_ || changed.actorId != actorId_) {
                Logf("error=invalid-role-change");
                protocolError_ = true;
                stop_ = true;
                return;
            }
            Logf("event=role-changed session=%llu actor=%u role=%u",
                 static_cast<unsigned long long>(changed.sessionId), changed.actorId,
                 static_cast<unsigned>(changed.role));
            simulator_ = changed.role == prisonmp::StockRole::Host;
            if (options_.snapshotSimSimulator && changed.role == prisonmp::StockRole::Host) {
                options_.snapshotSimHost = true;
            }
            break;
        }
        case prisonmp::MessageType::CheckpointUploadAck: {
            prisonmp::CheckpointUploadAck ack;
            if (!prisonmp::DecodeCheckpointUploadAck(packet->data, packet->dataLength, ack) || ack.uploadId != 1) {
                Logf("error=invalid-checkpoint-upload-ack");
                protocolError_ = true;
                stop_ = true;
                return;
            }
            finalCheckpointAcked_ = true;
            Logf("event=final-checkpoint-acked upload=%u saved=%d", ack.uploadId, ack.saved ? 1 : 0);
            break;
        }
        default:
            Logf("error=unknown-message-type type=%u", static_cast<uint8_t>(type));
            stop_ = true;
            break;
        }
    }

    // Answers a sync probe with the stream state before it, then counts the
    // probe as gameplay like the server does.
    void OnSyncProbe(const ENetPacket* packet) {
        prisonmp::SyncProbe probe;
        if (!prisonmp::DecodeSyncProbe(packet->data, packet->dataLength, probe)) {
            Logf("error=invalid-sync-probe");
            stop_ = true;
            return;
        }
        if (!options_.syncStockError.empty() && !stockErrorSent_) {
            stockErrorSent_ = true;
            prisonmp::SyncReport error;
            error.gameplayCount = stream_.count;
            error.gameplayDigest = stream_.digest;
            error.stockError = options_.syncStockError;
            Send(prisonmp::Channel::Control, prisonmp::EncodeSyncReport(error), true);
            Logf("event=sync-stock-error-sent");
        }
        prisonmp::SyncReport report;
        report.probeId = probe.probeId;
        report.gameplayCount = stream_.count - (options_.syncStreamSkew && stream_.count != 0 ? 1 : 0);
        report.gameplayDigest = stream_.digest;
        if (options_.syncGameSpeed >= 0) {
            report.values.push_back({static_cast<uint16_t>(prisonmp::SyncValueKey::GameSpeed), options_.syncGameSpeed});
        }
        if (options_.syncObjectCount >= 0) {
            report.values.push_back({static_cast<uint16_t>(prisonmp::SyncValueKey::ObjectCount), options_.syncObjectCount});
        }
        const bool matches = stream_.count == probe.gameplayCount && stream_.digest == probe.gameplayDigest;
        Send(prisonmp::Channel::Control, prisonmp::EncodeSyncReport(report), true);
        stream_.Add(packet->data, packet->dataLength);
        ++gameplayReceived_;
        Logf("event=sync-probe-answered probe=%u stream=%s count=%llu", probe.probeId,
             matches ? "match" : "mismatch", static_cast<unsigned long long>(probe.gameplayCount));
    }

    // Stock events on the Gameplay channel are ordinary gameplay; during a
    // transfer the save count relay and the authorization replay arrive on
    // the Bulk channel. RPC 1/3 on the Gameplay channel would mean save data
    // leaked as ordinary traffic.
    void OnStockEventMessage(const prisonmp::StockEvent& stock, uint8_t channel) {
        if (stock.rpcId == 10) {
            Logf("event=land-purchased-received source=%u", stock.sourceActor);
        }
        if (stock.rpcId == 47 && stock.payload.size() == 8 &&
            std::memcmp(stock.payload.data(), "SOAK", 4) == 0) {
            const uint32_t sequence = static_cast<uint32_t>(stock.payload[4]) |
                                      (static_cast<uint32_t>(stock.payload[5]) << 8) |
                                      (static_cast<uint32_t>(stock.payload[6]) << 16) |
                                      (static_cast<uint32_t>(stock.payload[7]) << 24);
            SoakTrack& track = soak_[stock.sourceActor];
            if (!track.seen) {
                track.seen = true;
                track.first = sequence;
                track.last = sequence;
                track.received = 1;
            } else if (sequence > track.last) {
                track.gaps += sequence - track.last - 1;
                track.last = sequence;
                ++track.received;
            } else {
                ++track.stale;
            }
            ++gameplayReceived_;
            return;
        }
        if (options_.snapshotSimHost && stock.rpcId == 5 && replaysToSkip_ > 0) {
            // This host aborted the previous transfer after the server had
            // already queued its authorization replay: Bulk is ordered, so
            // the stale replay always precedes the current transfer's one.
            // Skip exactly the stale replay; never produce a save for a dead
            // transfer, never eat the next transfer's replay.
            --replaysToSkip_;
            Logf("event=auth-replay-ignored reason=transfer-aborted");
            return;
        }
        if (options_.snapshotSimHost && stock.rpcId == 5 && options_.snapshotRefuseCheckpoint &&
            stock.sourceActor == prisonmp::kCheckpointActorId) {
            // The stock refusal of a wrong password: RPC 7 to the requester.
            prisonmp::StockEvent refusal;
            refusal.rpcId = 7;
            refusal.sourceActor = actorId_;
            refusal.targetCount = 1;
            refusal.targetActors = {static_cast<int32_t>(stock.sourceActor), 0, 0, 0, 0, 0, 0, 0};
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(refusal), true);
            Logf("event=checkpoint-refused rpc=7 target=%u", stock.sourceActor);
            return;
        }
        if (options_.snapshotSimHost && stock.rpcId == 5 &&
            (!saveProduced_ || stock.sourceActor == prisonmp::kCheckpointActorId)) {
            replayJoinerActor_ = stock.sourceActor;
            Logf("event=auth-replay-received rpc=%u actor=%u", stock.rpcId, stock.sourceActor);
            ProduceSyntheticSave();
            return;
        }
        if (options_.snapshotSimHost &&
            channel == static_cast<uint8_t>(prisonmp::Channel::Bulk) && stock.rpcId == 2) {
            // Save chunk ack returned by the server on Bulk (source preserved,
            // never ordinary gameplay). Ack-paced models gate the next chunk
            // on this count.
            ++saveAcksReceived_;
            Logf("event=save-ack-received index=%llu total=%llu",
                 static_cast<unsigned long long>(saveAcksReceived_ - 1),
                 static_cast<unsigned long long>(saveAcksReceived_));
            return;
        }
        if (options_.snapshotSimHost && options_.snapshotSaveControlModel &&
            channel != static_cast<uint8_t>(prisonmp::Channel::Bulk) &&
            (stock.rpcId == 2 || stock.rpcId == 4 || stock.rpcId == 8)) {
            // Save-control traffic leaked onto the gameplay channel.
            Logf("error=save-control-as-gameplay rpc=%u", stock.rpcId);
            protocolError_ = true;
            stop_ = true;
            return;
        }
        if (options_.snapshotSimJoiner &&
            channel == static_cast<uint8_t>(prisonmp::Channel::Bulk) &&
            (stock.rpcId == 4 || stock.rpcId == 8)) {
            Logf("event=save-control-received rpc=%u", stock.rpcId);
            return;
        }
        if (options_.snapshotSimJoiner && options_.snapshotSaveControlModel &&
            channel != static_cast<uint8_t>(prisonmp::Channel::Bulk) &&
            (stock.rpcId == 2 || stock.rpcId == 4 || stock.rpcId == 8)) {
            Logf("error=save-control-as-gameplay rpc=%u", stock.rpcId);
            protocolError_ = true;
            stop_ = true;
            return;
        }
        if (channel == static_cast<uint8_t>(prisonmp::Channel::Bulk)) {
            if (options_.snapshotSimJoiner && stock.rpcId == 1) {
                uint32_t chunks = 0;
                uint32_t second = 0;
                if (!prisonmp::DecodeStockChunkCount(stock.payload, chunks, second)) {
                    Logf("error=save-count-framing");
                    protocolError_ = true;
                    stop_ = true;
                    return;
                }
                Logf("event=save-count-received chunks=%u second=%u", chunks, second);
                acceptor_.Abort();
                if (!acceptor_.Begin(joinerTransfer_, chunks)) {
                    Logf("error=save-count-bind transfer=%llu",
                         static_cast<unsigned long long>(joinerTransfer_));
                    protocolError_ = true;
                    stop_ = true;
                    return;
                }
                saveBytes_.clear();
                return;
            }
            Logf("error=unexpected-bulk-stock rpc=%u", stock.rpcId);
            protocolError_ = true;
            stop_ = true;
            return;
        }
        if (options_.snapshotSimJoiner && (stock.rpcId == 1 || stock.rpcId == 3)) {
            Logf("error=save-rpc-as-gameplay rpc=%u", stock.rpcId);
            protocolError_ = true;
            stop_ = true;
            return;
        }
        ++gameplayReceived_;
        Logf("event=gameplay-received rpc=%u count=%llu", stock.rpcId,
             static_cast<unsigned long long>(gameplayReceived_));
    }

    void OnSnapshotControlMessage(const ENetPacket* packet) {
        prisonmp::SnapshotControl control;
        if (!prisonmp::DecodeSnapshotControl(packet->data, packet->dataLength, control)) {
            Logf("error=invalid-snapshot-control");
            stop_ = true;
            return;
        }
        if (!options_.snapshotSimHost && !options_.snapshotSimJoiner) {
            // Plain connectors tolerate snapshot traffic without acting.
            Logf("event=snapshot-control-received phase=%u transfer=%llu",
                 static_cast<unsigned>(control.phase),
                 static_cast<unsigned long long>(control.transferId));
            return;
        }
        switch (control.phase) {
        case prisonmp::SnapshotPhase::Pause:
            if (options_.snapshotSimHost) {
                hostTransfer_ = control.transferId;
                hostPaused_ = true;
                hostPrevSpeed_ = simSpeedSet_ ? simSpeed_ : options_.snapshotHostSpeed;
                hostGameplayTarget_ = control.gameplaySequence;
                saveProduced_ = false;
                ++hostTransferCount_;
                Logf("event=snapshot-pause transfer=%llu gameplay-seq=%llu actor=%u",
                     static_cast<unsigned long long>(control.transferId),
                     static_cast<unsigned long long>(control.gameplaySequence), control.actorId);
                if (options_.snapshotNeverPause && !neverPauseUsed_) {
                    neverPauseUsed_ = true;
                    Logf("event=snapshot-never-pause-applied transfer=%llu",
                         static_cast<unsigned long long>(control.transferId));
                    return;
                }
                TrySendPausedReport();
            } else if (!readySent_) {
                joinerTransfer_ = control.transferId;
                joinerPaused_ = true;
                loadedSent_ = false;
                Logf("event=snapshot-pause transfer=%llu actor=%u",
                     static_cast<unsigned long long>(control.transferId), control.actorId);
            } else {
                Logf("event=snapshot-pause-ignored transfer=%llu",
                     static_cast<unsigned long long>(control.transferId));
            }
            break;
        case prisonmp::SnapshotPhase::Resume:
            if (options_.snapshotSimHost && control.transferId == hostTransfer_) {
                Logf("event=snapshot-resume transfer=%llu prev-speed=%d",
                     static_cast<unsigned long long>(control.transferId),
                     control.previousSpeed);
                if (options_.snapshotResumedDelayMs != 0) {
                    delayedResumedTransfer_ = control.transferId;
                    delayedResumedSpeed_ = control.previousSpeed;
                    delayedResumedAtMs_ =
                        prisonmp::CurrentTimeMs() + options_.snapshotResumedDelayMs;
                } else {
                    SendResumed(control.transferId, control.previousSpeed);
                }
            } else if (options_.snapshotSimJoiner && control.transferId == joinerTransfer_ &&
                       joinerPaused_) {
                Logf("event=snapshot-resume transfer=%llu prev-speed=%d",
                     static_cast<unsigned long long>(control.transferId),
                     control.previousSpeed);
                if (loadedSent_ && !readySent_ && options_.lateReadyEvents != 0) {
                    lateReadyDueAtMs_ = prisonmp::CurrentTimeMs() + 300;
                } else if (loadedSent_ && !readySent_) {
                    SendJoinerReady();
                }
            } else {
                Logf("event=snapshot-resume-ignored transfer=%llu",
                     static_cast<unsigned long long>(control.transferId));
            }
            break;
        case prisonmp::SnapshotPhase::Abort: {
            if (options_.snapshotSimHost) {
                Logf("event=snapshot-abort reason=%u prev-speed=%d",
                     static_cast<unsigned>(control.reason), control.previousSpeed);
                hostPaused_ = false;
                saveProduced_ = false;
            } else {
                Logf("event=snapshot-abort reason=%u", static_cast<unsigned>(control.reason));
                joinerPaused_ = false;
                aborted_ = true;
            }
            break;
        }
        default:
            Logf("event=snapshot-control-ignored phase=%u transfer=%llu",
                 static_cast<unsigned>(control.phase),
                 static_cast<unsigned long long>(control.transferId));
            break;
        }
    }

    void OnSnapshotDataMessage(const ENetPacket* packet) {
        prisonmp::SnapshotData data;
        if (!prisonmp::DecodeSnapshotData(packet->data, packet->dataLength, data)) {
            Logf("error=invalid-snapshot-data");
            stop_ = true;
            return;
        }
        if (!options_.snapshotSimJoiner) {
            Logf("event=snapshot-data-ignored transfer=%llu index=%u",
                 static_cast<unsigned long long>(data.transferId), data.chunkIndex);
            return;
        }
        if (data.transferId != joinerTransfer_ || !acceptor_.Active() ||
            data.chunkCount != acceptor_.ChunkCount()) {
            Logf("error=snapshot-envelope transfer=%llu index=%u expected=%u",
                 static_cast<unsigned long long>(data.transferId), data.chunkIndex,
                 acceptor_.ExpectedIndex());
            protocolError_ = true;
            stop_ = true;
            return;
        }
        // Hash the actual stock bytes: the extracted block content, exactly
        // what the server's coordinator reassembles.
        prisonmp::StockSaveChunkView view{0, nullptr, 0};
        if (!prisonmp::DecodeStockChunk(data.payload, view) ||
            !acceptor_.Accept(data.transferId, data.chunkIndex, view.size)) {
            Logf("error=snapshot-envelope transfer=%llu index=%u expected=%u",
                 static_cast<unsigned long long>(data.transferId), data.chunkIndex,
                 acceptor_.ExpectedIndex());
            protocolError_ = true;
            stop_ = true;
            return;
        }
        saveBytes_.insert(saveBytes_.end(), view.data, view.data + view.size);
        if (options_.abortAfterChunk != 0 && ++snapshotChunks_ == options_.abortAfterChunk) {
            Logf("event=snapshot-transfer-interrupted transfer=%llu chunks=%llu",
                 static_cast<unsigned long long>(data.transferId),
                 static_cast<unsigned long long>(snapshotChunks_));
            snapshotInterrupted_ = true;
            enet_peer_disconnect_now(server_, 0);
            server_ = nullptr;
            stop_ = true;
            return;
        }
        if (options_.snapshotSaveControlModel) {
            // Stock answers each SaveDataChunk with an empty RPC2 ack to the
            // host; the first ack may be corrupted for the rejection matrix.
            prisonmp::StockEvent ack;
            ack.rpcId = 2;
            ack.sourceActor = actorId_;
            const bool corruptFirst = acksSent_ == 0 && !options_.snapshotBadAck.empty();
            ack.targetCount = 1;
            const int32_t target =
                corruptFirst && options_.snapshotBadAck == "wrongtarget" ? 3 : 1;
            ack.targetActors = {target, 0, 0, 0, 0, 0, 0, 0};
            if (!(corruptFirst && options_.snapshotBadAck == "nonempty")) {
                ack.payload.clear();
            } else {
                ack.payload = {9};
            }
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(ack), true);
            Logf("event=save-ack-sent index=%u bad=%d target=%d", acksSent_,
                 corruptFirst ? 1 : 0, target);
            ++acksSent_;
        }
        if (loadingEventsSent_ < options_.snapshotLoadingEvents) {
            prisonmp::StockEvent sound;
            sound.rpcId = 89;
            sound.sourceActor = actorId_;
            sound.payload = {1, 2, 3, 4};
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(sound), true);
            ++loadingEventsSent_;
            Logf("event=loading-event-sent rpc=89 count=%u", loadingEventsSent_);
        }
        Logf("event=save-chunk-received transfer=%llu index=%u size=%llu total=%llu",
             static_cast<unsigned long long>(data.transferId), data.chunkIndex,
             static_cast<unsigned long long>(data.payload.size()),
             static_cast<unsigned long long>(saveBytes_.size()));
        if (!acceptor_.Complete()) {
            return;
        }
        prisonmp::Sha256Digest digest{};
        if (!prisonmp::Sha256(saveBytes_.data(), saveBytes_.size(), digest)) {
            Logf("error=save-hash-failed");
            protocolError_ = true;
            stop_ = true;
            return;
        }
        Logf("event=save-complete bytes=%llu sha256=%s",
             static_cast<unsigned long long>(saveBytes_.size()),
             prisonmp::Sha256Hex(saveBytes_.data(), saveBytes_.size()).c_str());
        if (!options_.snapshotSaveOut.empty()) {
            std::ofstream saveOut(options_.snapshotSaveOut, std::ios::binary | std::ios::trunc);
            saveOut.write(reinterpret_cast<const char*>(saveBytes_.data()),
                          static_cast<std::streamsize>(saveBytes_.size()));
            Logf("event=save-written ok=%d", saveOut.good() ? 1 : 0);
        }
        Logf("event=transfer-elapsed-ms value=%llu",
             static_cast<unsigned long long>(prisonmp::CurrentTimeMs() - startedMs_));
        if (options_.snapshotCorruptDigest) {
            digest[0] = static_cast<uint8_t>(digest[0] ^ 0xFF);
        }
        loadedDueAtMs_ = options_.snapshotHoldLoadedMs != 0
            ? prisonmp::CurrentTimeMs() + options_.snapshotHoldLoadedMs
            : 0;
        pendingLoaded_ = true;
        pendingLoadedDigest_ = digest;
    }

    // Sends the host Paused report once the gameplay barrier echo has caught
    // up; defers through pausedPending_ otherwise. With --snapshot-bad-seq the
    // first report carries a wrong sequence and a correct one follows after a
    // short timer, proving the server rejects stale sequences without
    // disconnecting the host.
    void TrySendPausedReport() {
        if (!hostPaused_) {
            return;
        }
        if (gameplayReceived_ < hostGameplayTarget_) {
            pausedPending_ = true;
            return;
        }
        pausedPending_ = false;
        if (options_.snapshotBadSeq && !badSeqSent_) {
            badSeqSent_ = true;
            SendPausedReport(99);
            badSeqRetryAtMs_ = prisonmp::CurrentTimeMs() + 250;
            return;
        }
        SendPausedReport(1);
        if (options_.snapshotHostAbort && !hostAbortUsed_) {
            // Review-hardening path: the client aborts its own transfer
            // after a valid Paused report; the server must run the validated
            // cleanup (restore every paused client, clear the transfer). The
            // stale replay for this transfer is still in flight on the
            // ordered Bulk channel and must be skipped exactly once.
            hostAbortUsed_ = true;
            ++replaysToSkip_;
            prisonmp::SnapshotControl abort;
            abort.transferId = hostTransfer_;
            abort.actorId = actorId_;
            abort.phase = prisonmp::SnapshotPhase::Abort;
            abort.reason = prisonmp::DisconnectReason::Aborted;
            Send(prisonmp::Channel::Control, prisonmp::EncodeSnapshotControl(abort), true);
            Logf("event=snapshot-abort-sent transfer=%llu reason=%u",
                 static_cast<unsigned long long>(hostTransfer_),
                 static_cast<unsigned>(prisonmp::DisconnectReason::Aborted));
        }
    }

    void SendPausedReport(uint64_t forcedSequence) {
        uint64_t echo = gameplayReceived_;
        if (options_.snapshotEchoOverride >= 0 &&
            options_.snapshotEchoOverrideTransfer == hostTransfer_) {
            echo = static_cast<uint64_t>(options_.snapshotEchoOverride);
        }
        prisonmp::SnapshotControl paused{};
        paused.transferId = hostTransfer_;
        paused.actorId = actorId_;
        paused.phase = prisonmp::SnapshotPhase::Paused;
        paused.sequence = forcedSequence;
        paused.previousSpeed = hostPrevSpeed_;
        paused.gameplaySequence = echo;
        Send(prisonmp::Channel::Control, prisonmp::EncodeSnapshotControl(paused), true);
        Logf("event=snapshot-paused-sent transfer=%llu prev-speed=%d gameplay=%llu",
             static_cast<unsigned long long>(hostTransfer_), hostPrevSpeed_,
             static_cast<unsigned long long>(echo));
    }

    void ProduceSyntheticSave() {
        saveProduced_ = true;
        // What this save already contains from each soaking sender.
        for (const auto& [source, track] : soak_) {
            Logf("event=save-cut-soak transfer=%llu source=%u last=%u",
                 static_cast<unsigned long long>(hostTransfer_), source, track.last);
        }
        // Synthetic save: deterministic bytes, exact stock framing, split
        // into the requested chunk count.
        std::vector<uint8_t> bytes(options_.snapshotSaveBytes);
        uint8_t value = 0x5A;
        for (auto& byte : bytes) {
            byte = value;
            value = static_cast<uint8_t>(value * 31u + 17u);
        }
        if (!options_.snapshotSaveBlock.empty()) {
            bytes = options_.snapshotSaveBlock;
        }
        Logf("event=save-sent chunks=%u bytes=%llu sha256=%s", options_.snapshotSaveChunks,
             static_cast<unsigned long long>(bytes.size()),
             prisonmp::Sha256Hex(bytes.data(), bytes.size()).c_str());
        for (uint32_t i = 0; i < options_.snapshotPreSaveEvents; ++i) {
            prisonmp::StockEvent early;
            early.rpcId = 48;
            early.sourceActor = actorId_;
            early.payload = {6};
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(early), true);
            Logf("event=gameplay-sent rpc=43 index=%u", i);
        }
        prisonmp::StockEvent count;
        count.rpcId = 1;
        count.sourceActor = actorId_;
        // A real stock block carries the content token the stock game sends.
        count.payload = prisonmp::EncodeStockChunkCount(
            static_cast<int32_t>(options_.snapshotSaveChunks),
            options_.snapshotSaveBlock.empty()
                ? static_cast<int32_t>(bytes.size())
                : prisonmp::EncodeSaveContentToken(static_cast<int32_t>(options_.snapshotSaveChunks),
                                                   options_.snapshotSaveContentMask));
        if (options_.snapshotSaveControlModel) {
            // Stock lifecycle: RPC4 (ProcessingStarted) and RPC8
            // (SendingSaveGame), both empty, precede the count; chunks are
            // paced on the joiner's RPC2 acks.
            saveJoinerActor_ = replayJoinerActor_;
            prisonmp::StockEvent processing;
            processing.rpcId = 4;
            processing.sourceActor = actorId_;
            processing.targetCount = 1;
            processing.targetActors = {static_cast<int32_t>(saveJoinerActor_), 0, 0, 0, 0, 0, 0, 0};
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(processing), true);
            Logf("event=save-control-sent rpc=4 target=%u", processing.targetActors[0]);
            prisonmp::StockEvent sending;
            sending.rpcId = 8;
            sending.sourceActor = actorId_;
            sending.targetCount = 1;
            sending.targetActors = {static_cast<int32_t>(saveJoinerActor_), 0, 0, 0, 0, 0, 0, 0};
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(sending), true);
            Logf("event=save-control-sent rpc=8 target=%u", sending.targetActors[0]);
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(count), true);
            hostSaveBytes_ = std::move(bytes);
            saveChunkSize_ =
                (hostSaveBytes_.size() + options_.snapshotSaveChunks - 1) / options_.snapshotSaveChunks;
            saveNextChunk_ = 0;
            return;
        }
        Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(count), true);
        const size_t chunkSize =
            (bytes.size() + options_.snapshotSaveChunks - 1) / options_.snapshotSaveChunks;
        uint32_t sent = 0;
        // Stall modifiers are first-transfer diagnostics so a later fresh
        // retry on the same simulated host can complete.
        const bool stallThisTransfer =
            options_.snapshotStallAfter != 0 && hostTransferCount_ == 1;
        for (uint32_t i = 0; i < options_.snapshotSaveChunks; ++i) {
            if (stallThisTransfer && i >= options_.snapshotStallAfter) {
                Logf("event=save-stalled sent=%u", sent);
                return;
            }
            const size_t begin = i * chunkSize;
            if (begin >= bytes.size()) {
                break;
            }
            const size_t end = std::min(bytes.size(), begin + chunkSize);
            std::vector<uint8_t> block(bytes.begin() + static_cast<ptrdiff_t>(begin),
                                       bytes.begin() + static_cast<ptrdiff_t>(end));
            prisonmp::StockEvent chunk;
            chunk.rpcId = 3;
            chunk.sourceActor = actorId_;
            chunk.payload = prisonmp::EncodeStockChunk(block);
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(chunk), true);
            ++sent;
        }
        ordinarySent_ = 0;
        nextOrdinaryAtMs_ = prisonmp::CurrentTimeMs();
        if (options_.snapshotOrdinaryIntervalMs == 0) {
            while (ordinarySent_ < options_.snapshotOrdinaryEvents) {
                SendOrdinary();
            }
        }
    }

    void SendOrdinary() {
        prisonmp::StockEvent ordinary;
        ordinary.rpcId = 47;
        ordinary.sourceActor = actorId_;
        ordinary.payload.assign(options_.snapshotOrdinaryPayload, 7);
        if (options_.snapshotOrdinaryTarget != 0) {
            ordinary.targetCount = 1;
            ordinary.targetActors = {static_cast<int32_t>(options_.snapshotOrdinaryTarget), 0, 0, 0, 0, 0, 0, 0};
        }
        Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(ordinary), true);
        Logf("event=gameplay-sent rpc=42 index=%u", ordinarySent_);
        ++ordinarySent_;
        nextOrdinaryAtMs_ += options_.snapshotOrdinaryIntervalMs;
    }

    void SendResumed(uint64_t transferId, int32_t previousSpeed) {
        prisonmp::SnapshotControl resumed{};
        resumed.transferId = transferId;
        resumed.actorId = actorId_;
        resumed.phase = prisonmp::SnapshotPhase::Resumed;
        resumed.sequence = 2;
        Send(prisonmp::Channel::Control, prisonmp::EncodeSnapshotControl(resumed), true);
        hostPaused_ = false;
        simSpeed_ = previousSpeed;
        simSpeedSet_ = true;
        if (options_.snapshotResumeEvents != 0) {
            resumeEventsDueAtMs_ = prisonmp::CurrentTimeMs() + 100;
        }
        Logf("event=snapshot-resumed-sent transfer=%llu", static_cast<unsigned long long>(transferId));
    }

    bool SoakReady() const {
        return options_.snapshotSimJoiner ? readySent_ : sessionReadySent_;
    }

    void DriveSoak(uint64_t now) {
        if (soakSent_ >= options_.soakEvents || !SoakReady() || now < nextSoakAtMs_ || stop_) {
            return;
        }
        prisonmp::StockEvent event;
        event.rpcId = 47;
        event.sourceActor = actorId_;
        event.payload = {'S', 'O', 'A', 'K', static_cast<uint8_t>(soakSent_),
                         static_cast<uint8_t>(soakSent_ >> 8), static_cast<uint8_t>(soakSent_ >> 16),
                         static_cast<uint8_t>(soakSent_ >> 24)};
        Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(event), true);
        ++soakSent_;
        nextSoakAtMs_ = now + options_.soakIntervalMs;
    }

    // Logs one summary per sender and fails on any gap or stale delivery, or
    // when this client could not send its whole soak in its window.
    bool ReportSoak() {
        bool ok = true;
        for (const auto& [source, track] : soak_) {
            Logf("event=soak-summary source=%u first=%u last=%u received=%u gaps=%u stale=%u",
                 source, track.first, track.last, track.received, track.gaps, track.stale);
            ok = ok && track.gaps == 0 && track.stale == 0;
        }
        if (options_.soakEvents != 0) {
            Logf("event=soak-sent count=%u of=%u", soakSent_, options_.soakEvents);
            ok = ok && soakSent_ == options_.soakEvents;
        }
        if (!ok) {
            Logf("error=soak-failed");
        }
        return ok;
    }

    void DriveFlood() {
        if (floodSent_ != 0 || options_.floodStock == 0 || !readySent_ || stop_ || rejected_) {
            return;
        }
        prisonmp::StockEvent event;
        event.rpcId = static_cast<uint16_t>(options_.floodRpc);
        event.sourceActor = actorId_;
        event.payload.assign(options_.floodPayloadBytes, 0x46);
        const std::vector<uint8_t> encoded = prisonmp::EncodeStockEvent(event);
        for (floodSent_ = 0; floodSent_ < options_.floodStock; ++floodSent_) {
            Send(prisonmp::Channel::Gameplay, encoded, true);
        }
        Logf("event=flood-sent count=%u payload-bytes=%u", floodSent_, options_.floodPayloadBytes);
    }

    void DriveStockRpcs() {
        if (stockRpcsSent_ != 0 || !readySent_ || stop_ || rejected_) {
            return;
        }
        for (const auto& send : options_.stockRpcs) {
            prisonmp::StockEvent event;
            event.rpcId = static_cast<uint16_t>(send.rpc);
            event.sourceActor = actorId_;
            event.targetCount = 1;
            event.targetActors[0] = static_cast<int32_t>(send.target);
            event.payload.assign(send.bytes, 0x46);
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(event), true);
            ++stockRpcsSent_;
        }
    }

    void DriveFuzz(uint64_t now) {
        if (fuzzSent_ >= options_.fuzzAfterReady || !readySent_ || now < nextFuzzAtMs_ || stop_ ||
            rejected_) {
            return;
        }
        static const std::vector<std::vector<uint8_t>> seeds = prisonmp::WireFuzzSeeds();
        const std::vector<uint8_t>& seed = seeds[fuzzRng_() % seeds.size()];
        const std::vector<uint8_t> bytes = prisonmp::MutateBytes(seed, fuzzRng_);
        if (bytes.empty()) {
            return;
        }
        const prisonmp::Channel channel = FuzzChannel(bytes, fuzzRng_);
        Send(channel, bytes, true);
        Logf("event=fuzz-sent index=%u type=%u size=%zu channel=%u", fuzzSent_, bytes[0],
             bytes.size(), static_cast<unsigned>(channel));
        ++fuzzSent_;
        nextFuzzAtMs_ = now + 50;
    }

    void SendJoinerReady() {
        prisonmp::SessionReady ready{};
        ready.sessionId = sessionId_;
        ready.actorId = actorId_;
        ready.transferId = joinerTransfer_;
        readySent_ = true;
        Send(prisonmp::Channel::Gameplay, prisonmp::EncodeSessionReady(ready), true);
        Logf("event=session-ready-sent transfer-id=%llu simulated=1",
             static_cast<unsigned long long>(joinerTransfer_));
        if (options_.snapshotPostReadyEvents != 0) {
            postReadyRemaining_ = options_.snapshotPostReadyEvents;
            nextPostReadyAtMs_ = prisonmp::CurrentTimeMs() + 200;
        }
        if (options_.snapshotMixedSpeedEvent) {
            mixedSpeedDueAtMs_ = prisonmp::CurrentTimeMs() + 200;
        }
        if (options_.snapshotPostReadyRpc2) {
            postReadyRpc2DueAtMs_ = prisonmp::CurrentTimeMs() + 300;
        }
    }

    // Scheduled snapshot work: the delayed Loaded report, the bad-sequence
    // retry Paused, a deferred barrier-gated Paused, and post-ready gameplay.
    // Timers only, never sleeps.
    void DriveSnapshotTimers(uint64_t now) {
        if (options_.snapshotOrdinaryIntervalMs != 0 && saveProduced_ &&
            ordinarySent_ < options_.snapshotOrdinaryEvents && now >= nextOrdinaryAtMs_) {
            SendOrdinary();
        }
        if (delayedResumedTransfer_ != 0 && now >= delayedResumedAtMs_) {
            SendResumed(delayedResumedTransfer_, delayedResumedSpeed_);
            delayedResumedTransfer_ = 0;
        }
        if (options_.snapshotSimHost && pausedPending_) {
            TrySendPausedReport();
        }
        if (options_.snapshotSimJoiner && pendingLoaded_ &&
            (loadedDueAtMs_ == 0 || now >= loadedDueAtMs_)) {
            pendingLoaded_ = false;
            loadedDueAtMs_ = 0;
            prisonmp::SnapshotControl loaded{};
            loaded.transferId = joinerTransfer_;
            loaded.actorId = actorId_;
            loaded.phase = prisonmp::SnapshotPhase::Loaded;
            loaded.sequence = 2;
            loaded.compressedSize = acceptor_.TotalBytes();
            loaded.digest = pendingLoadedDigest_;
            Send(prisonmp::Channel::Control, prisonmp::EncodeSnapshotControl(loaded), true);
            loadedSent_ = true;
            Logf("event=snapshot-loaded-sent transfer=%llu bytes=%llu",
                 static_cast<unsigned long long>(joinerTransfer_),
                 static_cast<unsigned long long>(loaded.compressedSize));
        }
        if (options_.snapshotSimHost && badSeqSent_ && badSeqRetryAtMs_ != 0 &&
            now >= badSeqRetryAtMs_) {
            badSeqRetryAtMs_ = 0;
            SendPausedReport(1);
        }
        if (resumeEventsDueAtMs_ != 0 && now >= resumeEventsDueAtMs_) {
            resumeEventsDueAtMs_ = 0;
            for (uint32_t i = 0; i < options_.snapshotResumeEvents; ++i) {
                prisonmp::StockEvent after;
                after.rpcId = 61;
                after.sourceActor = actorId_;
                after.payload = {static_cast<uint8_t>(i)};
                Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(after), true);
                Logf("event=gameplay-sent rpc=44 index=%u", i);
            }
        }
        if (lateReadyDueAtMs_ != 0 && !readySent_ && now >= lateReadyDueAtMs_) {
            lateReadyDueAtMs_ = 0;
            for (uint32_t sent = 1; sent <= options_.lateReadyEvents; ++sent) {
                prisonmp::StockEvent sound;
                sound.rpcId = 95;
                sound.sourceActor = actorId_;
                sound.payload = {1, 2, 3, 4, 5, 6};
                Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(sound), true);
                Logf("event=late-ready-event-sent rpc=95 count=%u", sent);
            }
            SendJoinerReady();
        }
        while (postReadyRemaining_ != 0 && readySent_ && now >= nextPostReadyAtMs_) {
            prisonmp::StockEvent ordinary;
            ordinary.rpcId = 47;
            ordinary.sourceActor = actorId_;
            ordinary.payload = {7};
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(ordinary), true);
            --postReadyRemaining_;
            nextPostReadyAtMs_ = now + 150;
            Logf("event=gameplay-sent rpc=42 remaining=%u", postReadyRemaining_);
        }
        while (selfSpeedRemaining_ != 0 && sessionReadySent_ && now >= nextSelfSpeedAtMs_) {
            prisonmp::StockEvent speed;
            speed.rpcId = static_cast<uint16_t>(options_.selfEventRpc);
            speed.sourceActor = actorId_;
            speed.targetCount = 1;
            speed.targetActors = {static_cast<int32_t>(actorId_), 0, 0, 0, 0, 0, 0, 0};
            const auto tagged = prisonmp::EncodeStockIntPayload(1);
            speed.payload = tagged;
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(speed), true);
            --selfSpeedRemaining_;
            nextSelfSpeedAtMs_ = now + 150;
            Logf("event=self-speed-event-sent remaining=%u", selfSpeedRemaining_);
        }
        if (mixedSpeedDueAtMs_ != 0 && readySent_ && now >= mixedSpeedDueAtMs_) {
            mixedSpeedDueAtMs_ = 0;
            prisonmp::StockEvent speed;
            speed.rpcId = static_cast<uint16_t>(options_.selfEventRpc);
            speed.sourceActor = actorId_;
            speed.targetCount = 2;
            speed.targetActors = {static_cast<int32_t>(actorId_), 1, 0, 0, 0, 0, 0, 0};
            const auto tagged = prisonmp::EncodeStockIntPayload(1);
            speed.payload = tagged;
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(speed), true);
            Logf("event=mixed-speed-event-sent actor=%u", actorId_);
        }
        // Stock save lifecycle: emit the next chunk only after its RPC2 ack
        // returned from the server.
        if (options_.snapshotSimHost && options_.snapshotSaveControlModel && saveProduced_ &&
            saveNextChunk_ < options_.snapshotSaveChunks &&
            saveAcksReceived_ >= saveNextChunk_) {
            const size_t begin = saveNextChunk_ * saveChunkSize_;
            const size_t end = std::min(hostSaveBytes_.size(), begin + saveChunkSize_);
            std::vector<uint8_t> block(hostSaveBytes_.begin() + static_cast<ptrdiff_t>(begin),
                                       hostSaveBytes_.begin() + static_cast<ptrdiff_t>(end));
            prisonmp::StockEvent chunk;
            chunk.rpcId = 3;
            chunk.sourceActor = actorId_;
            chunk.payload = prisonmp::EncodeStockChunk(block);
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(chunk), true);
            Logf("event=save-chunk-paced index=%u", saveNextChunk_);
            ++saveNextChunk_;
            if (saveNextChunk_ == options_.snapshotSaveChunks) {
                Logf("event=save-acked-complete chunks=%u", saveNextChunk_);
            }
        }
        if (postReadyRpc2DueAtMs_ != 0 && now >= postReadyRpc2DueAtMs_ &&
            (readySent_ || sessionReadySent_)) {
            postReadyRpc2DueAtMs_ = 0;
            prisonmp::StockEvent ack;
            ack.rpcId = 2;
            ack.sourceActor = actorId_;
            ack.targetCount = 1;
            ack.targetActors = {1, 0, 0, 0, 0, 0, 0, 0};
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(ack), true);
            Logf("event=post-ready-rpc2-sent actor=%u", actorId_);
        }
        if (postControlDueAtMs_ != 0 && now >= postControlDueAtMs_ && sessionReadySent_) {
            postControlDueAtMs_ = 0;
            prisonmp::StockEvent control;
            control.rpcId = options_.snapshotPostControlRpc;
            control.sourceActor = actorId_;
            control.targetCount = 1;
            control.targetActors = {2, 0, 0, 0, 0, 0, 0, 0};
            Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(control), true);
            Logf("event=post-control-sent rpc=%u", control.rpcId);
        }
    }

    void OnAccepted(const ENetPacket* packet) {
        prisonmp::HelloAccepted accepted;
        if (!prisonmp::DecodeHelloAccepted(packet->data, packet->dataLength, accepted) ||
            accepted.protocolVersion != prisonmp::kProtocolVersion ||
            accepted.buildId != prisonmp::kBuildId) {
            Logf("error=invalid-hello-accepted");
            stop_ = true;
            return;
        }
        accepted_ = true;
        serverId_ = accepted.serverId;
        joinChallenge_ = accepted.joinChallenge;
        if (options_.staleJoinProof) {
            joinChallenge_[0] ^= 1;
        }
        clientId_ = accepted.clientId;
        Logf("event=hello-accepted client=%u server=%s server-time=%llu release=%s", clientId_,
             accepted.serverName.c_str(),
             static_cast<unsigned long long>(accepted.serverTimeMs), accepted.release.c_str());
        if (options_.chatInvalid) {
            SendInvalidChat();
        } else if (options_.unknownMessage != 0) {
            Send(prisonmp::Channel::Control, {static_cast<uint8_t>(options_.unknownMessage), 1, 0, 2}, true);
            Logf("event=unknown-message-sent type=%u", options_.unknownMessage);
        } else if (options_.standaloneHost || options_.standalonePlayer) {
            SendSessionRequest();
        } else {
            SendCustomEvent();
        }
    }

    void SendSessionRequest() {
        prisonmp::SessionRequest request;
        request.role = options_.standaloneHost ? prisonmp::StockRole::Host
                                               : prisonmp::StockRole::Client;
        request.requestNonce = requestNonce_;
        request.resourceProtocol = options_.resourceProtocol;
        request.expectedResourceSet = options_.resourceSetHash;
        request.reconnectToken = options_.reconnectToken;
        request.joinProof = prisonmp::JoinProof(options_.joinPassword, serverId_, joinChallenge_);
        request.steamId = options_.steamId;
        request.dlcSent = options_.features != 0 && options_.dlc != -2;
        request.dlcKnown = request.dlcSent && options_.dlc >= 0;
        request.dlc = request.dlcKnown ? static_cast<uint16_t>(options_.dlc) : uint16_t{0};
        if (!options_.identityKeyPath.empty()) {
            prisonmp::IdentityKey key{};
            std::string error;
            if (prisonmp::LoadOrCreateSecret(options_.identityKeyPath, key, error)) {
                request.identityProof = prisonmp::IdentityProof(key, serverId_);
            } else {
                Logf("error=identity-key detail=%s", error.c_str());
            }
        }
        sessionRequested_ = true;
        std::vector<uint8_t> encoded = prisonmp::EncodeSessionRequest(request);
        encoded.resize(encoded.size() + options_.addedFieldBytes, 0x5A);
        Send(prisonmp::Channel::Control, encoded, true);
        // The reconnect token is secret and is never logged.
        Logf("event=session-request-sent role=%s resource-protocol=%u reconnect=%u",
             request.role == prisonmp::StockRole::Host ? "host" : "client",
             request.resourceProtocol, request.reconnectToken != 0 ? 1u : 0u);
    }

    void OnSessionAccepted(const ENetPacket* packet) {
        prisonmp::SessionAccepted accepted;
        if (!prisonmp::DecodeSessionAccepted(packet->data, packet->dataLength, accepted) ||
            !sessionRequested_ || accepted.requestNonce != requestNonce_) {
            Logf("error=unexpected-session-accepted");
            stop_ = true;
            return;
        }
        if (!resources_.Complete() || !resourceReadySent_ ||
            accepted.resourceSet != resources_.SetHash()) {
            Logf("error=session-accepted-before-verified-resources");
            protocolError_ = true;
            stop_ = true;
            return;
        }
        sessionAccepted_ = true;
        sessionId_ = accepted.sessionId;
        actorId_ = accepted.actorId;
        Logf("event=session-accepted session=%llu actor=%u role=%s simulated=1",
             static_cast<unsigned long long>(accepted.sessionId), accepted.actorId,
             accepted.role == prisonmp::StockRole::Host ? "host" : "client");
        if (options_.expectActor != 0 &&
            accepted.actorId != static_cast<uint16_t>(options_.expectActor)) {
            Logf("error=actor-mismatch expected=%d actual=%u", options_.expectActor,
                 accepted.actorId);
            actorMismatch_ = true;
            stop_ = true;
            return;
        }
        if (options_.joinRounds > 1) {
            --options_.joinRounds;
            options_.reconnectToken = accepted.reconnectToken;
            prisonmp::SessionEnded leave;
            leave.sessionId = sessionId_;
            leave.actorId = actorId_;
            leave.reason = prisonmp::DisconnectReason::Aborted;
            Send(prisonmp::Channel::Control, prisonmp::EncodeSessionEnded(leave), true);
            ResetForHandover();
            SendSessionRequest();
            return;
        }
        SendChatLines();
        simulator_ = accepted.role == prisonmp::StockRole::Host;
        if (options_.standaloneHost && accepted.role == prisonmp::StockRole::Host) {
            // Simulated host connector: claim readiness only for the host's
            // own transfer-id-0 local callback path. No real game readiness.
            prisonmp::SessionReady ready;
            ready.sessionId = accepted.sessionId;
            ready.actorId = accepted.actorId;
            ready.transferId = 0;
            sessionReadySent_ = true;
            Send(prisonmp::Channel::Control, prisonmp::EncodeSessionReady(ready), true);
            Logf("event=session-ready-sent transfer-id=0 simulated=1");
            if (options_.snapshotSelfSpeedEvents != 0) {
                selfSpeedRemaining_ = options_.snapshotSelfSpeedEvents;
                nextSelfSpeedAtMs_ = prisonmp::CurrentTimeMs() + 150;
            }
            if (options_.snapshotPostControlRpc != 0) {
                postControlDueAtMs_ = prisonmp::CurrentTimeMs() + 400;
            }
        } else {
            // Simulated player connector: hold non-ready until snapshot work
            // assigns a real transfer ID; never claim game readiness here.
            Logf("event=session-holding simulated=1");
            for (uint32_t sent = 1; sent <= options_.preAuthEvents; ++sent) {
                prisonmp::StockEvent sound;
                sound.rpcId = 95;
                sound.sourceActor = actorId_;
                sound.payload = {1, 2, 3, 4, 5, 6};
                Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(sound), true);
                Logf("event=pre-auth-event-sent rpc=95 count=%u", sent);
            }
            if (options_.stockAuthTarget != 0) {
                SendStockAuthorization();
            }
        }
    }

    // Test-only: real AuthoriseConnection (RPC 5) stock event from the
    // assigned actor to the given target. Used to prove the server defers
    // pending authorizations instead of rejecting or starting an
    // uncoordinated save. The 1-byte payload {0} is the one real joiners
    // send (FNV-1a af63bd4c8601b7df).
    void SendStockAuthorization() {
        prisonmp::StockEvent stock;
        stock.rpcId = 5;
        stock.sourceActor = actorId_;
        stock.targetCount = 1;
        stock.targetActors = {static_cast<int32_t>(options_.stockAuthTarget), 0, 0, 0, 0, 0, 0, 0};
        stock.payload = {0};
        Send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(stock), true);
        Logf("event=stock-auth-sent rpc=%u actor=%u target=%d payload-size=%llu", stock.rpcId,
             stock.sourceActor, options_.stockAuthTarget,
             static_cast<unsigned long long>(stock.payload.size()));
    }

    void OnSessionEndedMessage(const ENetPacket* packet) {
        prisonmp::SessionEnded ended;
        if (!prisonmp::DecodeSessionEnded(packet->data, packet->dataLength, ended)) {
            Logf("error=invalid-session-ended");
            stop_ = true;
            return;
        }
        if (sessionAccepted_ && ended.sessionId == sessionId_ && options_.handoverRejoin &&
            ended.reason == prisonmp::DisconnectReason::SimulatorChanged) {
            Logf("event=handover-rejoin session=%llu actor=%u",
                 static_cast<unsigned long long>(ended.sessionId), ended.actorId);
            ResetForHandover();
            SendSessionRequest();
            return;
        }
        if (sessionAccepted_ && ended.sessionId == sessionId_ &&
            ended.reason == prisonmp::DisconnectReason::SimulatorChanged) {
            // The server asks this player to join again. A connector that
            // was not told to rejoin stays out, cleanly.
            Logf("event=join-again-declined session=%llu actor=%u",
                 static_cast<unsigned long long>(ended.sessionId), ended.actorId);
            joinAgainDeclined_ = true;
            // Leaves once a heartbeat has been answered, which the verdict needs.
            stop_ = rttSeen_;
            return;
        }
        if (sessionAccepted_ && ended.sessionId == sessionId_) {
            if (ended.reason == prisonmp::DisconnectReason::ServerShutdown) {
                serverShutdown_ = true;
                Logf("event=server-shutdown reason=%u",
                     static_cast<uint16_t>(ended.reason));
            }
            Logf("event=own-session-ended session=%llu actor=%u reason=%u",
                 static_cast<unsigned long long>(ended.sessionId), ended.actorId,
                 static_cast<uint16_t>(ended.reason));
            stop_ = true;
            return;
        }
        Logf("event=session-ended-notification session=%llu actor=%u reason=%u",
             static_cast<unsigned long long>(ended.sessionId), ended.actorId,
             static_cast<uint16_t>(ended.reason));
    }

    // The game stays in its world and joins again on the same transport: a
    // new session (any actor), resources, AuthoriseConnection and a load.
    void ResetForHandover() {
        ++requestNonce_;
        sessionRequested_ = false;
        sessionAccepted_ = false;
        sessionReadySent_ = false;
        sessionId_ = 0;
        actorId_ = 0;
        options_.expectActor = 0;
        options_.snapshotSimHost = false;
        resources_ = prisonmp::ResourceReceiver{};
        resourceReadySent_ = false;
        resourceChunks_ = 0;
        hostTransfer_ = 0;
        hostPaused_ = false;
        pausedPending_ = false;
        saveProduced_ = false;
        joinerTransfer_ = 0;
        joinerPaused_ = false;
        loadedSent_ = false;
        readySent_ = false;
        pendingLoaded_ = false;
        loadedDueAtMs_ = 0;
        lateReadyDueAtMs_ = 0;
        acceptor_.Abort();
        saveBytes_.clear();
    }

    void SendCustomEvent() {
        if (eventSent_) {
            return;
        }
        eventSent_ = true;
        if (options_.malformed) {
            Send(prisonmp::Channel::Gameplay,
                 std::vector<uint8_t>{static_cast<uint8_t>(prisonmp::MessageType::CustomEvent),
                                      1, 0},
                 true);
            Logf("event=malformed-sent");
            return;
        }
        prisonmp::CustomEvent custom;
        custom.eventId = 1000;
        custom.name = options_.eventName;
        const std::string text = options_.message.empty() ?
            "{\"message\":\"hello\",\"from\":\"" + options_.name + "\"}" :
            options_.message;
        custom.payload.assign(text.begin(), text.end());
        if (options_.oversize) {
            custom.payload.resize(prisonmp::kMaxCustomEventBytes + 1);
            prisonmp::Writer writer;
            writer.U8(static_cast<uint8_t>(prisonmp::MessageType::CustomEvent));
            writer.U16(custom.eventId);
            writer.U16(0);
            writer.String(custom.name);
            writer.U32(static_cast<uint32_t>(custom.payload.size()));
            writer.Bytes(custom.payload);
            Send(prisonmp::Channel::Gameplay, writer.Finish(), true);
            Logf("event=oversize-sent bytes=%llu",
                 static_cast<unsigned long long>(custom.payload.size()));
            return;
        }
        Send(prisonmp::Channel::Gameplay, prisonmp::EncodeCustomEvent(custom), true);
        Logf("event=custom-event-sent name=%s payload-size=%llu", custom.name.c_str(),
             static_cast<unsigned long long>(custom.payload.size()));
    }

    // A chat whose text holds a control character, sent right after the
    // hello; the server must reject the client before any session exists.
    void SendInvalidChat() {
        prisonmp::Writer writer;
        writer.U8(static_cast<uint8_t>(prisonmp::MessageType::Chat));
        writer.U16(0);
        writer.String("bell\x07");
        Send(prisonmp::Channel::Control, writer.Finish(), true);
        Logf("event=chat-sent invalid=1");
    }

    void SendChatLines() {
        if (options_.chatText.empty()) {
            return;
        }
        prisonmp::Chat chat;
        chat.text = options_.chatText;
        const auto encoded = prisonmp::EncodeChat(chat);
        for (uint32_t i = 0; i < options_.chatCount; ++i) {
            Send(prisonmp::Channel::Control, encoded, true);
        }
        Logf("event=chat-sent count=%u bytes=%zu", options_.chatCount, encoded.size());
    }

    // The connector has no game Lua: as the simulator it answers a server
    // resource's chunk with (true, "connector", source bytes), otherwise with
    // the refusal a real game sends.
    void AnswerSimulatorEval(const prisonmp::ScriptEvent& event) {
        uint32_t id = 0;
        std::string source;
        if (!prisonmp::ParseSimulatorEval(event, id, source)) {
            Logf("error=invalid-simulator-eval");
            return;
        }
        prisonmp::ScriptValue ok;
        ok.type = prisonmp::ScriptValueType::Bool;
        ok.boolValue = simulator_;
        std::vector<prisonmp::ScriptValue> values{ok};
        if (simulator_) {
            values.push_back(prisonmp::ScriptString("connector"));
            values.push_back(prisonmp::ScriptInteger(static_cast<int64_t>(source.size())));
        } else {
            values.push_back(prisonmp::ScriptString("not the simulator"));
        }
        Logf("event=simulator-eval-answered id=%u bytes=%zu simulator=%d", id, source.size(), simulator_ ? 1 : 0);
        Send(prisonmp::Channel::Control,
             prisonmp::EncodeScriptEvent(prisonmp::MakeSimulatorResult(id, values)), true);
    }

    void Send(prisonmp::Channel channel, const std::vector<uint8_t>& payload, bool reliable) {
        if (!server_ || payload.empty() || payload.size() > prisonmp::kMaxPacketBytes) {
            return;
        }
        ENetPacket* packet =
            enet_packet_create(payload.data(), payload.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
        if (packet) {
            enet_peer_send(server_, static_cast<enet_uint8>(channel), packet);
        }
    }

    // Mod sync: the manifest arrives after the hello, missing files are
    // pulled into the cache, the set is placed under --mod-dir when given,
    // and the status is reported (the server holds the session until then).
    prisonmp::ModReceiver& Mods() {
        if (!modReceiver_) {
            const std::filesystem::path cache = options_.modCache.empty()
                                                    ? std::filesystem::temp_directory_path() / "prisonmp-connector-mods"
                                                    : std::filesystem::path(options_.modCache);
            modReceiver_ = std::make_unique<prisonmp::ModReceiver>(cache);
        }
        return *modReceiver_;
    }

    void OnModManifestChunk(const ENetPacket* packet) {
        prisonmp::ModManifestChunk chunk;
        std::string error;
        if (!prisonmp::DecodeModManifestChunk(packet->data, packet->dataLength, chunk) ||
            !Mods().OnManifestChunk(chunk, error)) {
            Logf("error=mod-manifest reason=%s", error.empty() ? "invalid" : error.c_str());
            stop_ = true;
            return;
        }
        if (!Mods().HaveManifest()) {
            return;
        }
        const prisonmp::ModManifest& manifest = Mods().Manifest();
        prisonmp::WorkshopFetch workshop;
        prisonmp::FetchWorkshopFiles(manifest, Mods().CacheDir(),
                                     options_.workshopMirror.empty()
                                         ? prisonmp::SteamWorkshopSource()
                                         : prisonmp::MirrorWorkshopSource(options_.workshopMirror),
                                     workshop);
        for (const std::string& line : workshop.log) {
            Logf("%s", line.c_str());
        }
        const std::vector<prisonmp::ModFileRequest> requests = Mods().StartRequests();
        Logf("event=mod-manifest-received set=%s mods=%zu bytes=%llu missing=%zu missing-bytes=%llu "
             "workshop-files=%zu list=\"%s\"",
             prisonmp::DigestHex(Mods().SetHash()).c_str(), manifest.mods.size(),
             static_cast<unsigned long long>(prisonmp::ModSetBytes(manifest)), Mods().MissingFiles(),
             static_cast<unsigned long long>(Mods().MissingBytes()), workshop.imported.files,
             prisonmp::ModEnabledList(manifest).c_str());
        for (const prisonmp::ModFileRequest& request : requests) {
            Send(prisonmp::Channel::Control, prisonmp::EncodeModFileRequest(request), true);
        }
        if (Mods().Complete()) {
            FinishMods();
        }
    }

    void OnModFileChunk(const ENetPacket* packet) {
        prisonmp::ModFileChunk chunk;
        std::string error;
        if (!prisonmp::DecodeModFileChunk(packet->data, packet->dataLength, chunk) ||
            !Mods().OnFileChunk(chunk, error)) {
            Logf("error=mod-download reason=%s", error.empty() ? "invalid" : error.c_str());
            stop_ = true;
            return;
        }
        if (Mods().Complete()) {
            FinishMods();
        }
    }

    void FinishMods() {
        if (modsReported_) {
            return;
        }
        modsReported_ = true;
        Logf("event=mods-downloaded files=%zu bytes=%llu", Mods().ReceivedFiles(),
             static_cast<unsigned long long>(Mods().ReceivedBytes()));
        prisonmp::ModsInstalled installed;
        installed.setHash = Mods().SetHash();
        installed.status = options_.modStatus;
        if (!options_.modDir.empty()) {
            std::string error;
            if (prisonmp::InstallModSet(Mods().Manifest(), Mods().CacheDir(), options_.modDir, error)) {
                Logf("event=mods-installed dir=%s list=\"%s\"", options_.modDir.c_str(),
                     prisonmp::ModEnabledList(Mods().Manifest()).c_str());
            } else {
                Logf("error=mods-install reason=%s", error.c_str());
                installed.status = prisonmp::ModsStatus::Failed;
                installed.detail = "install failed";
            }
        }
        if (options_.modWrongSet) {
            installed.setHash[0] ^= 0xFF;
        }
        Send(prisonmp::Channel::Control, prisonmp::EncodeModsInstalled(installed), true);
        static constexpr const char* kStatus[] = {"active", "restart", "failed"};
        Logf("event=mods-reported status=%s", kStatus[static_cast<size_t>(installed.status)]);
    }

    // Resource delivery: one manifest, then in-order chunks; the verified set
    // is acknowledged with ResourceReady, and only then may SessionAccepted
    // arrive. Nothing received here is ever executed by the connector.
    void OnResourceManifest(const ENetPacket* packet) {
        if (resourceRejected_) {
            return;
        }
        prisonmp::ResourceManifest manifest;
        if (!prisonmp::DecodeResourceManifest(packet->data, packet->dataLength, manifest) ||
            !sessionRequested_) {
            RejectResources("invalid or unexpected resource manifest");
            return;
        }
        Logf("event=resource-manifest-received set=%s resources=%zu",
             HexDigest(manifest.setHash).c_str(), manifest.resources.size());
        std::string error;
        if (!resources_.OnManifest(manifest, options_.resourceSetHash, error)) {
            RejectResources(error);
            return;
        }
        MaybeSendResourceReady();
    }

    void OnResourceChunk(const ENetPacket* packet) {
        if (resourceRejected_ || resourceAborted_) {
            return;
        }
        prisonmp::ResourceChunk chunk;
        if (!prisonmp::DecodeResourceChunk(packet->data, packet->dataLength, chunk)) {
            RejectResources("invalid resource chunk");
            return;
        }
        ++resourceChunks_;
        const bool first = resourceChunks_ == 1;
        if (first && options_.corruptResourceChunk && !chunk.data.empty()) {
            chunk.data[0] ^= 0xFF;
        }
        if (first && options_.resourceFault == "total-size") {
            chunk.totalSize += 1;
        }
        Logf("event=resource-chunk-received name=%s offset=%u size=%zu total=%u", chunk.name.c_str(),
             chunk.offset, chunk.data.size(), chunk.totalSize);
        std::string error;
        bool ok = resources_.OnChunk(chunk, error);
        if (ok && first && options_.resourceFault == "duplicate") {
            ok = resources_.OnChunk(chunk, error);
        }
        if (!ok) {
            RejectResources(error);
            return;
        }
        if (options_.abortAfterChunk != 0 && resourceChunks_ == options_.abortAfterChunk) {
            Logf("event=resource-transfer-aborted chunks=%llu",
                 static_cast<unsigned long long>(resourceChunks_));
            resourceAborted_ = true;
            enet_peer_disconnect_now(server_, 0);
            server_ = nullptr;
            stop_ = true;
            return;
        }
        MaybeSendResourceReady();
    }

    void MaybeSendResourceReady() {
        if (resourceReadySent_ || !resources_.Complete()) {
            return;
        }
        for (const prisonmp::VerifiedResource& resource : resources_.Resources()) {
            const auto& bytes = resource.clientSource;
            Logf("event=resource-entry-verified name=%s version=%u bytes=%zu sha256=%s",
                 resource.name.c_str(), resource.version, bytes.size(),
                 prisonmp::Sha256Hex(bytes.data(), bytes.size()).c_str());
            if (!options_.resourceDumpDir.empty() && !bytes.empty()) {
                std::filesystem::create_directories(options_.resourceDumpDir);
                std::ofstream out(std::filesystem::path(options_.resourceDumpDir) /
                                      (resource.name + ".client.lua"),
                                  std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(bytes.data()),
                          static_cast<std::streamsize>(bytes.size()));
            }
        }
        Logf("event=resource-set-verified set=%s resources=%zu",
             HexDigest(resources_.SetHash()).c_str(), resources_.Resources().size());
        prisonmp::ResourceReady ready;
        ready.setHash = resources_.SetHash();
        if (options_.resourceFault == "ready-hash") {
            ready.setHash[0] ^= 0x01;
        }
        Send(prisonmp::Channel::Control, prisonmp::EncodeResourceReady(ready), true);
        resourceReadySent_ = true;
        resourceHost_.SetResources(resources_.Resources());
        Logf("event=resource-ready-sent");
    }

    void RejectResources(const std::string& reason) {
        Logf("error=resource-rejected reason=%s", reason.c_str());
        resourceRejected_ = true;
        prisonmp::Disconnect disconnect;
        disconnect.clientId = clientId_;
        disconnect.reason = prisonmp::DisconnectReason::ResourceMismatch;
        disconnect.message = "resource verification failed";
        Send(prisonmp::Channel::Control, prisonmp::EncodeDisconnect(disconnect), true);
        stop_ = true;
    }

    static std::string HexDigest(const prisonmp::Sha256Digest& digest) {
        static const char* kDigits = "0123456789abcdef";
        std::string out;
        for (const uint8_t byte : digest) {
            out.push_back(kDigits[byte >> 4]);
            out.push_back(kDigits[byte & 0x0F]);
        }
        return out;
    }

    // As the game proxy does in CloseMap: the simulator uploads its world and
    // waits for the server's ack before it leaves.
    void UploadFinalCheckpoint() {
        const std::vector<uint8_t>& block = options_.finalCheckpointBlock;
        for (size_t offset = 0; offset < block.size(); offset += prisonmp::kMaxCheckpointUploadPieceBytes) {
            prisonmp::CheckpointUpload piece;
            piece.uploadId = 1;
            piece.contentMask = options_.snapshotSaveContentMask;
            piece.totalSize = static_cast<uint32_t>(block.size());
            piece.offset = static_cast<uint32_t>(offset);
            const size_t size = (std::min)(prisonmp::kMaxCheckpointUploadPieceBytes, block.size() - offset);
            piece.data.assign(block.begin() + static_cast<std::ptrdiff_t>(offset),
                              block.begin() + static_cast<std::ptrdiff_t>(offset + size));
            Send(prisonmp::Channel::Bulk, prisonmp::EncodeCheckpointUpload(piece), true);
        }
        Logf("event=final-checkpoint-upload upload=1 bytes=%zu", block.size());
        const uint64_t deadline = prisonmp::CurrentTimeMs() + 10000;
        while (!finalCheckpointAcked_ && !stop_ && prisonmp::CurrentTimeMs() < deadline) {
            ENetEvent event;
            if (enet_host_service(host_, &event, 5) > 0) {
                HandleEvent(event);
            }
        }
        if (!finalCheckpointAcked_) {
            Logf("error=final-checkpoint-timeout");
        }
    }

    void Finish() {
        if (!server_ || rejected_ || serverShutdown_) {
            return;
        }
        if (!options_.finalCheckpointBlock.empty() && options_.snapshotSimHost && sessionAccepted_) {
            UploadFinalCheckpoint();
        }
        if (!resourceRejected_) {
            prisonmp::Disconnect disconnect;
            disconnect.clientId = clientId_;
            disconnect.reason = prisonmp::DisconnectReason::None;
            disconnect.message = "client complete";
            Send(prisonmp::Channel::Control, prisonmp::EncodeDisconnect(disconnect), true);
        }
        enet_peer_disconnect(server_, 0);
        const uint64_t deadline = prisonmp::CurrentTimeMs() + 250;
        ENetEvent event;
        while (prisonmp::CurrentTimeMs() < deadline && enet_host_service(host_, &event, 5) > 0) {
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                OnReceive(event.packet, event.channelID);
                enet_packet_destroy(event.packet);
            }
        }
    }

    Options options_;
    bool finalCheckpointAcked_ = false;
    ENetHost* host_ = nullptr;
    ENetPeer* server_ = nullptr;
    uint16_t clientId_ = 0;
    uint32_t requestNonce_ = 0;
    uint32_t heartbeatSequence_ = 0;
    uint64_t nextHeartbeat_ = 0;
    uint64_t lastRtt_ = 0;
    uint64_t sessionId_ = 0;
    uint16_t actorId_ = 0;
    bool accepted_ = false;
    prisonmp::Sha256Digest serverId_{};
    prisonmp::Sha256Digest joinChallenge_{};
    bool sessionRequested_ = false;
    bool sessionAccepted_ = false;
    uint32_t chatReceived_ = 0;
    bool sessionReadySent_ = false;
    bool simulator_ = false;
    bool eventSent_ = false;
    bool eventReceived_ = false;
    bool rttSeen_ = false;
    bool stop_ = false;
    bool rejected_ = false;
    bool serverShutdown_ = false;
    bool joinAgainDeclined_ = false;
    bool actorMismatch_ = false;
    prisonmp::DisconnectReason disconnectReason_ = prisonmp::DisconnectReason::None;
    prisonmp::ResourceReceiver resources_;
    std::unique_ptr<prisonmp::ModReceiver> modReceiver_;
    bool modsReported_ = false;
    // Client entry points run here once the set is verified; speed controls
    // are only logged because this connector has no game.
    prisonmp::ClientResourceHost resourceHost_{prisonmp::ClientResourceActions{
        [this](const std::string& line) { Logf("%s", line.c_str()); },
        [this](int32_t speed) {
            // A simulated host keeps the applied speed so its next Paused
            // report carries it, as the real game's speed global would.
            simSpeed_ = speed;
            simSpeedSet_ = true;
            Logf("event=speed-applied speed=%d simulated=1", speed);
        },
        [this](const prisonmp::ScriptEvent& event) {
            const std::vector<uint8_t> encoded = prisonmp::EncodeScriptEvent(event);
            if (encoded.empty() || !server_) {
                return false;
            }
            Send(prisonmp::Channel::Control, encoded, true);
            Logf("event=script-event-sent name=%s args=%zu", event.name.c_str(), event.args.size());
            return true;
        },
        [this]() { return actorId_; },
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr}};
    int32_t simSpeed_ = 0;
    bool simSpeedSet_ = false;
    uint64_t snapshotChunks_ = 0;
    bool snapshotInterrupted_ = false;
    uint64_t resourceChunks_ = 0;
    bool resourceReadySent_ = false;
    bool resourceRejected_ = false;
    bool resourceAborted_ = false;
    // Snapshot simulation state.
    uint64_t startedMs_ = 0;
    uint64_t gameplayReceived_ = 0;
    prisonmp::StreamDigest stream_;
    bool stockErrorSent_ = false;
    bool protocolError_ = false;
    bool aborted_ = false;
    // Simulated host.
    uint64_t hostTransfer_ = 0;
    uint32_t hostTransferCount_ = 0;
    bool hostPaused_ = false;
    bool pausedPending_ = false;
    int hostPrevSpeed_ = 1;
    uint64_t hostGameplayTarget_ = 0;
    bool saveProduced_ = false;
    int replayJoinerActor_ = 0;
    int saveJoinerActor_ = 0;
    uint32_t saveNextChunk_ = 0;
    uint64_t saveAcksReceived_ = 0;
    size_t saveChunkSize_ = 0;
    uint64_t postReadyRpc2DueAtMs_ = 0;
    uint32_t acksSent_ = 0;
    uint32_t loadingEventsSent_ = 0;
    uint64_t postControlDueAtMs_ = 0;
    bool neverPauseUsed_ = false;
    bool badSeqSent_ = false;
    bool hostAbortUsed_ = false;
    uint32_t replaysToSkip_ = 0;
    uint64_t badSeqRetryAtMs_ = 0;
    // Simulated joiner.
    uint64_t joinerTransfer_ = 0;
    bool joinerPaused_ = false;
    bool loadedSent_ = false;
    bool readySent_ = false;
    bool pendingLoaded_ = false;
    uint64_t loadedDueAtMs_ = 0;
    prisonmp::Sha256Digest pendingLoadedDigest_{};
    prisonmp::SnapshotChunkAcceptor acceptor_;
    std::vector<uint8_t> saveBytes_;
    std::vector<uint8_t> hostSaveBytes_;
    uint32_t postReadyRemaining_ = 0;
    uint64_t nextPostReadyAtMs_ = 0;
    uint64_t lateReadyDueAtMs_ = 0;
    uint64_t resumeEventsDueAtMs_ = 0;
    uint32_t selfSpeedRemaining_ = 0;
    uint64_t nextSelfSpeedAtMs_ = 0;
    uint64_t mixedSpeedDueAtMs_ = 0;
    uint32_t ordinarySent_ = 0;
    uint64_t nextOrdinaryAtMs_ = 0;
    uint64_t delayedResumedTransfer_ = 0;
    int32_t delayedResumedSpeed_ = 0;
    uint64_t delayedResumedAtMs_ = 0;
    // Soak and malformed-input modes.
    struct SoakTrack {
        bool seen = false;
        uint32_t first = 0;
        uint32_t last = 0;
        uint32_t received = 0;
        uint32_t gaps = 0;
        uint32_t stale = 0;
    };
    std::map<uint16_t, SoakTrack> soak_;
    uint32_t soakSent_ = 0;
    bool landPurchaseSent_ = false;
    uint64_t nextSoakAtMs_ = 0;
    std::mt19937 fuzzRng_{1};
    uint32_t fuzzSent_ = 0;
    uint64_t nextFuzzAtMs_ = 0;
    uint32_t floodSent_ = 0;
    size_t stockRpcsSent_ = 0;
};

// Malformed input before any session: each round opens a fresh connection,
// completes Hello, sends one mutated wire message (FuzzChannel) and
// records whether the server rejected it, disconnected, or ignored it. The
// server must survive every round; the caller checks other sessions.
int RunPreSessionFuzz(const Options& options) {
    if (enet_initialize() != 0) {
        std::printf("error=enet-initialize\n");
        return 1;
    }
    ENetAddress address;
    if (enet_address_set_host(&address, options.host.c_str()) != 0) {
        enet_deinitialize();
        return 1;
    }
    address.port = options.port;
    std::mt19937 rng(options.fuzzSeed);
    const std::vector<std::vector<uint8_t>> seeds = prisonmp::WireFuzzSeeds();
    uint32_t handshakes = 0;
    uint32_t rejected = 0;
    uint32_t disconnected = 0;
    uint32_t ignored = 0;
    for (uint32_t round = 0; round < options.fuzzRounds; ++round) {
        ENetHost* host = enet_host_create(nullptr, 1, 3, 0, 0);
        ENetPeer* peer = host ? enet_host_connect(host, &address, 3, 0) : nullptr;
        if (!peer) {
            std::printf("error=fuzz-connect round=%u\n", round);
            if (host) {
                enet_host_destroy(host);
            }
            enet_deinitialize();
            return 1;
        }
        bool connected = false;
        bool helloAccepted = false;
        bool gotReject = false;
        bool gone = false;
        bool sent = false;
        uint64_t sentAt = 0;
        const uint64_t deadline = prisonmp::CurrentTimeMs() + 5000;
        while (prisonmp::CurrentTimeMs() < deadline && !gone) {
            ENetEvent event;
            const int result = enet_host_service(host, &event, 5);
            if (result > 0 && event.type == ENET_EVENT_TYPE_CONNECT) {
                connected = true;
                prisonmp::Hello hello;
                hello.clientName = "fuzz-pre-session";
                hello.nonce = rng();
                const auto encoded = prisonmp::EncodeHello(hello);
                enet_peer_send(peer, static_cast<enet_uint8>(prisonmp::Channel::Control),
                               enet_packet_create(encoded.data(), encoded.size(),
                                                  ENET_PACKET_FLAG_RELIABLE));
            } else if (result > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
                const uint8_t type = event.packet->dataLength > 0 ? event.packet->data[0] : 0;
                if (type == static_cast<uint8_t>(prisonmp::MessageType::HelloAccepted)) {
                    helloAccepted = true;
                } else if (type == static_cast<uint8_t>(prisonmp::MessageType::Disconnect)) {
                    gotReject = true;
                }
                enet_packet_destroy(event.packet);
            } else if (result > 0 && event.type == ENET_EVENT_TYPE_DISCONNECT) {
                gone = true;
            }
            if (helloAccepted && !sent) {
                const std::vector<uint8_t> bytes =
                    prisonmp::MutateBytes(seeds[rng() % seeds.size()], rng);
                if (!bytes.empty()) {
                    const auto channel = static_cast<enet_uint8>(FuzzChannel(bytes, rng));
                    enet_peer_send(peer, channel,
                                   enet_packet_create(bytes.data(), bytes.size(),
                                                      ENET_PACKET_FLAG_RELIABLE));
                }
                sent = true;
                sentAt = prisonmp::CurrentTimeMs();
            }
            if (sent && prisonmp::CurrentTimeMs() - sentAt > 400) {
                break;
            }
        }
        if (!connected || !helloAccepted) {
            std::printf("error=fuzz-handshake round=%u connected=%d\n", round, connected ? 1 : 0);
            enet_peer_reset(peer);
            enet_host_destroy(host);
            enet_deinitialize();
            return 1;
        }
        ++handshakes;
        if (gotReject) {
            ++rejected;
        } else if (gone) {
            ++disconnected;
        } else {
            ++ignored;
        }
        if (!gone) {
            enet_peer_disconnect_now(peer, 0);
        }
        enet_host_flush(host);
        enet_host_destroy(host);
    }
    std::printf("event=fuzz-summary rounds=%u handshakes=%u rejected=%u disconnected=%u ignored=%u\n",
                options.fuzzRounds, handshakes, rejected, disconnected, ignored);
    enet_deinitialize();
    return handshakes == options.fuzzRounds ? 0 : 1;
}

std::string RefusalSummary(const std::map<uint16_t, uint32_t>& refused) {
    std::string text;
    for (const auto& [reason, count] : refused) {
        text += " reason-" + std::to_string(reason) + "=" + std::to_string(count);
    }
    return text;
}

void SendHello(ENetPeer* peer, const Options& options, uint32_t nonce) {
    const auto encoded = HelloBytes(options, nonce);
    enet_peer_send(peer, static_cast<enet_uint8>(prisonmp::Channel::Control),
                   enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE));
}

// Holds --squat connections from one address without ever asking for a
// session, as long as the server lets it.
int RunSquat(const Options& options, const ENetAddress& address) {
    ENetHost* host = CreateClientHost(options, options.squat);
    if (!host) {
        std::printf("error=client-host-create\n");
        return 1;
    }
    for (uint32_t i = 0; i < options.squat; ++i) {
        enet_host_connect(host, &address, 3, 0);
    }
    const uint64_t deadline = prisonmp::CurrentTimeMs() + options.seconds * 1000ull;
    if (options.halfOpen) {
        enet_host_flush(host);
        std::printf("event=half-open-sent count=%u\n", options.squat);
        std::fflush(stdout);
        while (prisonmp::CurrentTimeMs() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        enet_host_destroy(host);
        return 0;
    }
    std::map<ENetPeer*, uint16_t> open;
    std::map<uint16_t, uint32_t> refused;
    uint32_t accepted = 0;
    uint32_t sequence = 0;
    uint64_t nextHeartbeat = 0;
    while (prisonmp::CurrentTimeMs() < deadline) {
        ENetEvent event;
        if (enet_host_service(host, &event, 5) > 0) {
            if (event.type == ENET_EVENT_TYPE_CONNECT) {
                SendHello(event.peer, options, sequence);
            } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                open.erase(event.peer);
            } else if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                prisonmp::HelloAccepted hello;
                prisonmp::Disconnect disconnect;
                if (prisonmp::DecodeHelloAccepted(event.packet->data, event.packet->dataLength, hello)) {
                    ++accepted;
                    open[event.peer] = hello.clientId;
                } else if (prisonmp::DecodeDisconnect(event.packet->data, event.packet->dataLength, disconnect)) {
                    ++refused[static_cast<uint16_t>(disconnect.reason)];
                    open.erase(event.peer);
                }
                enet_packet_destroy(event.packet);
            }
        }
        const uint64_t now = prisonmp::CurrentTimeMs();
        if (now >= nextHeartbeat) {
            nextHeartbeat = now + 1000;
            ++sequence;
            for (const auto& [peer, clientId] : open) {
                prisonmp::Heartbeat heartbeat;
                heartbeat.clientId = clientId;
                heartbeat.sequence = sequence;
                heartbeat.sentAtMs = now;
                const auto encoded = prisonmp::EncodeHeartbeat(heartbeat);
                enet_peer_send(peer, static_cast<enet_uint8>(prisonmp::Channel::Control),
                               enet_packet_create(encoded.data(), encoded.size(), 0));
            }
        }
    }
    std::printf("event=squat-summary connections=%u accepted=%u open=%zu%s\n", options.squat, accepted, open.size(),
                RefusalSummary(refused).c_str());
    for (const auto& entry : open) {
        enet_peer_disconnect_now(entry.first, 0);
    }
    enet_host_flush(host);
    enet_host_destroy(host);
    return 0;
}

// Connects, says hello and leaves, --reconnect-rounds times without a pause.
int RunReconnects(const Options& options, const ENetAddress& address) {
    ENetHost* host = CreateClientHost(options, 1);
    if (!host) {
        std::printf("error=client-host-create\n");
        return 1;
    }
    std::map<uint16_t, uint32_t> refused;
    uint32_t accepted = 0;
    uint32_t unanswered = 0;
    const uint64_t started = prisonmp::CurrentTimeMs();
    for (uint32_t round = 0; round < options.reconnectRounds; ++round) {
        ENetPeer* peer = enet_host_connect(host, &address, 3, 0);
        const uint64_t deadline = prisonmp::CurrentTimeMs() + 2000;
        bool answered = false;
        while (peer && !answered && prisonmp::CurrentTimeMs() < deadline) {
            ENetEvent event;
            if (enet_host_service(host, &event, 5) <= 0) {
                continue;
            }
            if (event.type == ENET_EVENT_TYPE_CONNECT) {
                SendHello(peer, options, round);
            } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                break;
            } else if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                prisonmp::HelloAccepted hello;
                prisonmp::Disconnect disconnect;
                if (prisonmp::DecodeHelloAccepted(event.packet->data, event.packet->dataLength, hello)) {
                    ++accepted;
                    answered = true;
                } else if (prisonmp::DecodeDisconnect(event.packet->data, event.packet->dataLength, disconnect)) {
                    ++refused[static_cast<uint16_t>(disconnect.reason)];
                    answered = true;
                }
                enet_packet_destroy(event.packet);
            }
        }
        if (!answered) {
            ++unanswered;
        }
        if (peer) {
            enet_peer_disconnect_now(peer, 0);
        }
    }
    std::printf("event=reconnect-summary rounds=%u accepted=%u unanswered=%u ms=%llu%s\n", options.reconnectRounds,
                accepted, unanswered, static_cast<unsigned long long>(prisonmp::CurrentTimeMs() - started),
                RefusalSummary(refused).c_str());
    enet_host_destroy(host);
    return 0;
}

// The network loop of the game proxy around the same session adapter, with a
// game thread that is busy until slowGameJoinMs. Ends with 0 when the server
// starts to send its world.
int RunSlowGame(const Options& options, const ENetAddress& address) {
    ENetHost* host = CreateClientHost(options, 1);
    if (!host) {
        std::printf("error=client-host-create\n");
        return 1;
    }
    std::vector<prisonmp::ControlMessage> gameThread;
    prisonmp::GameRuntime runtime;
    runtime.Configure(prisonmp::StandaloneMode::Connect, false, {});
    prisonmp::GameSessionAdapter::Dependencies deps;
    deps.deliverRoomResult = [](bool, int32_t status, const std::string& message) {
        std::printf("event=room-callback status=%d message=%s\n", status, message.c_str());
    };
    prisonmp::GameSessionAdapter adapter(runtime, std::move(deps));
    prisonmp::IdleReconnectBackoff reconnect;
    prisonmp::Sha256Digest modSet{};
    prisonmp::Sha256Digest serverId{};
    prisonmp::Sha256Digest joinChallenge{};
    ENetPeer* server = enet_host_connect(host, &address, 3, 0);
    bool accepted = false;
    bool modsReported = false;
    bool beginSubmitted = false;
    bool authorized = false;
    bool world = false;
    uint16_t clientId = 0;
    uint32_t sequence = 0;
    const uint64_t started = prisonmp::CurrentTimeMs();
    uint64_t nextHeartbeat = started;
    const auto send = [&](prisonmp::Channel channel, const std::vector<uint8_t>& encoded) {
        enet_peer_send(server, static_cast<enet_uint8>(channel),
                       enet_packet_create(encoded.data(), encoded.size(), ENET_PACKET_FLAG_RELIABLE));
    };
    while (!world && prisonmp::CurrentTimeMs() < started + options.seconds * 1000ull) {
        const uint64_t now = prisonmp::CurrentTimeMs();
        const bool loaded = now >= started + options.slowGameLoadMs;
        if (loaded && accepted && !beginSubmitted) {
            beginSubmitted = true;
            gameThread.emplace_back();
            std::printf("event=begin-managed-join-submitted ms=%llu\n", static_cast<unsigned long long>(now - started));
        }
        if (loaded && accepted && !modsReported) {
            modsReported = true;
            prisonmp::ModsInstalled installed;
            installed.setHash = modSet;
            send(prisonmp::Channel::Control, prisonmp::EncodeModsInstalled(installed));
        }
        if (now >= started + options.slowGameJoinMs) {
            for (const prisonmp::ControlMessage& message : gameThread) {
                if (message.kind == prisonmp::ControlKind::BeginManagedJoin) {
                    adapter.OnBeginManagedJoin();
                } else if (message.kind == prisonmp::ControlKind::TransportDropped) {
                    adapter.OnTransportDropped(message.transport);
                } else if (message.kind == prisonmp::ControlKind::SessionAccepted) {
                    adapter.OnSessionAccepted(message);
                } else if (message.kind == prisonmp::ControlKind::SessionRejected) {
                    adapter.OnSessionRejected(message.reason);
                }
            }
            gameThread.clear();
        }
        prisonmp::SessionRequest request;
        if (accepted && adapter.PollSessionRequest(request)) {
            request.joinProof = prisonmp::JoinProof(options.joinPassword, serverId, joinChallenge);
            send(prisonmp::Channel::Control, prisonmp::EncodeSessionRequest(request));
            std::printf("event=session-request-sent transport=%u\n", adapter.Transport());
        }
        if (accepted && !authorized && adapter.Phase() == prisonmp::SessionPhase::Joined) {
            authorized = true;
            prisonmp::StockEvent authorization;
            authorization.rpcId = 5;
            authorization.sourceActor = runtime.Identity().actorId;
            authorization.targetCount = 1;
            authorization.targetActors = {1, 0, 0, 0, 0, 0, 0, 0};
            authorization.payload = {0};
            send(prisonmp::Channel::Gameplay, prisonmp::EncodeStockEvent(authorization));
        }
        if (accepted && now >= nextHeartbeat) {
            nextHeartbeat = now + 1000;
            prisonmp::Heartbeat heartbeat;
            heartbeat.clientId = clientId;
            heartbeat.sequence = ++sequence;
            heartbeat.sentAtMs = now;
            send(prisonmp::Channel::Control, prisonmp::EncodeHeartbeat(heartbeat));
        }
        if (!server && adapter.WantsIdleTransport() && reconnect.PollDue(now)) {
            server = enet_host_connect(host, &address, 3, 0);
        }
        ENetEvent event;
        if (enet_host_service(host, &event, 5) <= 0) {
            continue;
        }
        if (event.type == ENET_EVENT_TYPE_CONNECT) {
            adapter.OnTransportConnected();
            SendHello(event.peer, options, sequence);
        } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
            std::printf("event=transport-disconnect transport=%u\n", adapter.Transport());
            server = nullptr;
            accepted = false;
            modsReported = false;
            prisonmp::ControlMessage dropped;
            dropped.kind = prisonmp::ControlKind::TransportDropped;
            dropped.transport = adapter.Transport();
            gameThread.push_back(dropped);
        } else if (event.type == ENET_EVENT_TYPE_RECEIVE) {
            const uint8_t* data = event.packet->data;
            const size_t size = event.packet->dataLength;
            prisonmp::HelloAccepted hello;
            prisonmp::ModManifestChunk mods;
            prisonmp::ResourceManifest resources;
            prisonmp::SessionAccepted session;
            prisonmp::SnapshotControl snapshot;
            prisonmp::Disconnect disconnect;
            if (prisonmp::DecodeHelloAccepted(data, size, hello)) {
                clientId = hello.clientId;
                serverId = hello.serverId;
                joinChallenge = hello.joinChallenge;
            } else if (prisonmp::DecodeModManifestChunk(data, size, mods)) {
                modSet = mods.setHash;
                accepted = true;
                reconnect.Reset();
            } else if (prisonmp::DecodeResourceManifest(data, size, resources)) {
                prisonmp::ResourceReady ready;
                ready.setHash = resources.setHash;
                send(prisonmp::Channel::Control, prisonmp::EncodeResourceReady(ready));
            } else if (prisonmp::DecodeSessionAccepted(data, size, session)) {
                prisonmp::ControlMessage control;
                control.kind = prisonmp::ControlKind::SessionAccepted;
                control.sessionId = session.sessionId;
                control.requestNonce = session.requestNonce;
                control.actorId = session.actorId;
                control.role = session.role;
                control.reconnectToken = session.reconnectToken;
                gameThread.push_back(control);
                std::printf("event=session-accepted session=%llu\n", static_cast<unsigned long long>(session.sessionId));
            } else if (prisonmp::DecodeSnapshotControl(data, size, snapshot)) {
                world = true;
            } else if (prisonmp::DecodeDisconnect(data, size, disconnect)) {
                std::printf("event=server-disconnect reason=%u message=%s\n", static_cast<unsigned>(disconnect.reason),
                            disconnect.message.c_str());
                accepted = false;
                if (adapter.Phase() == prisonmp::SessionPhase::AwaitingAccepted &&
                    prisonmp::RefusesJoin(disconnect.reason)) {
                    prisonmp::ControlMessage control;
                    control.kind = prisonmp::ControlKind::SessionRejected;
                    control.reason = disconnect.reason;
                    gameThread.push_back(control);
                }
            }
            enet_packet_destroy(event.packet);
        }
    }
    std::printf("event=slow-game-summary world=%d transports=%u ms=%llu\n", world ? 1 : 0, adapter.Transport(),
                static_cast<unsigned long long>(prisonmp::CurrentTimeMs() - started));
    if (server) {
        enet_peer_disconnect_now(server, 0);
    }
    enet_host_flush(host);
    enet_host_destroy(host);
    return world ? 0 : 1;
}

int RunSpecial(const Options& options) {
    if (enet_initialize() != 0) {
        std::printf("error=enet-initialize\n");
        return 1;
    }
    ENetAddress address{};
    int result = 1;
    if (enet_address_set_host(&address, options.host.c_str()) == 0) {
        address.port = options.port;
        result = options.slowGameLoadMs != 0 ? RunSlowGame(options, address)
                 : options.squat != 0        ? RunSquat(options, address)
                                             : RunReconnects(options, address);
    }
    enet_deinitialize();
    return result;
}

} // namespace

int RunServerQuery(const Options& options) {
    if (enet_initialize() != 0) {
        return 1;
    }
    prisonmp::ServerInfo info;
    uint32_t rtt = 0;
    std::string error;
    const bool ok = prisonmp::QueryServerInfo(options.host, options.port, 3000, info, rtt, error,
                                              options.queryFirstFormat ? prisonmp::ServerQueryFormat::FirstOnly
                                                                       : prisonmp::ServerQueryFormat::Any);
    if (ok) {
        std::printf("event=server-info name=%s players=%u max=%u password=%u server-speed=%u protocol=%u build=%u release=%s rtt-ms=%u\n",
                    info.name.c_str(), info.players, info.maxPlayers,
                    (info.flags & prisonmp::kServerInfoPassword) ? 1u : 0u,
                    (info.flags & prisonmp::kServerInfoServerSpeed) ? 1u : 0u, info.protocolVersion, info.buildId,
                    info.release.empty() ? "unknown" : info.release.c_str(), rtt);
    } else {
        std::printf("event=server-query-failed reason=%s\n", error.c_str());
    }
    std::fflush(stdout);
    enet_deinitialize();
    return ok ? 0 : 1;
}

int RunQueryFlood(const Options& options) {
    if (enet_initialize() != 0) {
        return 1;
    }
    const ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    ENetAddress address{};
    if (socket == ENET_SOCKET_NULL || enet_address_set_host(&address, options.host.c_str()) != 0) {
        std::printf("error=query-flood-socket\n");
        enet_deinitialize();
        return 1;
    }
    address.port = options.port;
    enet_socket_set_option(socket, ENET_SOCKOPT_NONBLOCK, 1);
    const auto query = prisonmp::EncodeServerStatusQuery(1, 0);
    uint32_t sent = 0;
    uint32_t answered = 0;
    const uint64_t deadline = prisonmp::CurrentTimeMs() + options.queryFloodSeconds * 1000ull;
    while (prisonmp::CurrentTimeMs() < deadline) {
        for (int i = 0; i < 20; ++i) {
            ENetBuffer out;
            out.data = const_cast<uint8_t*>(query.data());
            out.dataLength = query.size();
            sent += enet_socket_send(socket, &address, &out, 1) > 0 ? 1u : 0u;
        }
        uint8_t data[512];
        ENetBuffer in;
        in.data = data;
        in.dataLength = sizeof(data);
        ENetAddress from{};
        while (enet_socket_receive(socket, &from, &in, 1) > 0) {
            ++answered;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::printf("event=query-flood-summary sent=%u answered=%u\n", sent, answered);
    std::fflush(stdout);
    enet_socket_destroy(socket);
    enet_deinitialize();
    return 0;
}

int RunHeartbeatListener(const Options& options) {
    if (enet_initialize() != 0) {
        return 1;
    }
    const ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    ENetAddress bind{};
    bind.host = ENET_HOST_ANY;
    bind.port = options.listenHeartbeats;
    if (socket == ENET_SOCKET_NULL || enet_socket_bind(socket, &bind) != 0) {
        std::printf("error=heartbeat-bind port=%u\n", options.listenHeartbeats);
        enet_deinitialize();
        return 1;
    }
    std::printf("event=heartbeat-listening port=%u\n", options.listenHeartbeats);
    std::fflush(stdout);
    const uint64_t deadline = prisonmp::CurrentTimeMs() + options.seconds * 1000ull;
    while (prisonmp::CurrentTimeMs() < deadline) {
        enet_uint32 condition = ENET_SOCKET_WAIT_RECEIVE;
        if (enet_socket_wait(socket, &condition, 100) != 0 || !(condition & ENET_SOCKET_WAIT_RECEIVE)) {
            continue;
        }
        uint8_t data[512];
        ENetBuffer in;
        in.data = data;
        in.dataLength = sizeof(data);
        ENetAddress from{};
        const int received = enet_socket_receive(socket, &from, &in, 1);
        uint16_t protocol = 0;
        uint32_t build = 0;
        uint64_t token = 0;
        if (received > 0 && prisonmp::DecodeServerHeartbeat(data, static_cast<size_t>(received), protocol, build, token)) {
            std::printf("event=heartbeat from-port=%u protocol=%u build=%u token-set=%u\n", from.port, protocol, build,
                        token != 0 ? 1u : 0u);
            std::fflush(stdout);
            std::this_thread::sleep_for(std::chrono::milliseconds(options.checkDelayMs));
            // As the master checks it: with the heartbeat's token, and once
            // with another one, which has to stay unanswered.
            for (const uint64_t asked : {token ^ 1, token}) {
                const auto query = prisonmp::EncodeServerStatusQuery(asked == token ? 7 : 8, asked);
                ENetBuffer out;
                out.data = const_cast<uint8_t*>(query.data());
                out.dataLength = query.size();
                enet_socket_send(socket, &from, &out, 1);
            }
        } else if (prisonmp::ServerInfo status;
                   received > 0 && prisonmp::DecodeServerStatus(data, static_cast<size_t>(received), status)) {
            std::printf("event=server-status from-port=%u challenge=%llu token-set=%u protocol=%u release=%s\n",
                        from.port, static_cast<unsigned long long>(status.challenge), status.token != 0 ? 1u : 0u,
                        status.protocolVersion, status.release.c_str());
        } else if (received > 0 && prisonmp::DecodeServerBye(data, static_cast<size_t>(received), token)) {
            std::printf("event=bye from-port=%u token-set=%u\n", from.port, token != 0 ? 1u : 0u);
        } else if (received > 0) {
            std::printf("event=heartbeat-invalid size=%d\n", received);
        }
        std::fflush(stdout);
    }
    enet_socket_destroy(socket);
    enet_deinitialize();
    return 0;
}

int main(int argc, char** argv) {
    Options options;
    if (!ParseOptions(argc, argv, options)) {
        std::cerr << "usage: prisonmp_connector [--host 127.0.0.1] [--port 27150] "
                     "[--name NAME] [--seconds 5] [--protocol-version N] [--build-id N] "
                     "[--oversize] [--malformed] [--expect-reject] [--standalone-host | "
                     "--standalone-connect] [--expect-actor N] [--reconnect-token N] "
                     "[--stock-auth-target N] "
                     "[--snapshot-sim-host] [--snapshot-sim-joiner] "
                     "[--snapshot-save-chunks N] [--snapshot-save-bytes N] "
                     "[--snapshot-host-speed N] [--snapshot-stall-after N] "
                     "[--snapshot-never-pause] [--snapshot-bad-seq] [--snapshot-host-abort] "
                     "[--snapshot-echo-override N] [--snapshot-echo-override-transfer N] "
                     "[--snapshot-corrupt-digest] [--snapshot-ordinary-events N] "
                     "[--snapshot-ordinary-payload N] [--snapshot-ordinary-target N] "
                     "[--snapshot-pre-save-events N] [--snapshot-resume-events N] "
                     "[--snapshot-post-ready-events N] [--snapshot-hold-loaded N] "
                     "[--snapshot-self-speed-events N] [--snapshot-mixed-speed-event] "
                     "[--snapshot-save-control-model] [--snapshot-bad-ack nonempty|wrongtarget] "
                     "[--snapshot-post-ready-rpc2] [--snapshot-post-control-rpc N] "
                     "[--snapshot-loading-events N] [--pre-auth-events N] [--snapshot-late-ready N] "
                     "[--resource-set-hash HEX] [--resource-protocol N] "
                     "[--corrupt-resource-chunk] [--resource-fault duplicate|total-size|ready-hash] "
                     "[--abort-after-chunk N] [--resource-dump-dir DIR] "
                     "[--stock-rpcs ID:BYTES[:ACTOR],...] "
                     "[--soak-events N] [--soak-interval-ms N] [--fuzz-after-ready N] "
                     "[--fuzz-rounds N] [--fuzz-seed N] [--chat TEXT] [--chat-count N] [--chat-invalid] "
                     "[--expect-chat N] [--bind IP] [--squat N [--half-open]] [--reconnect-rounds N] "
                     "[--join-rounds N] [--slow-game-load-ms N --slow-game-join-ms N] "
                     "[--query | --query-first-format | --query-flood SECONDS] "
                     "[--listen-heartbeats PORT [--check-delay-ms N]] [--unknown-message TYPE] "
                     "[--launcher-release R] [--added-field-bytes N] [--features BITS] [--dlc MASK|unknown|unsent] [--dlc-late] [--stale-join-proof]\n";
        return 1;
    }
    if (options.fuzzRounds != 0) {
        return RunPreSessionFuzz(options);
    }
    if (options.squat != 0 || options.reconnectRounds != 0 || options.slowGameLoadMs != 0) {
        return RunSpecial(options);
    }
    if (options.query) {
        return RunServerQuery(options);
    }
    if (options.queryFloodSeconds != 0) {
        return RunQueryFlood(options);
    }
    if (options.listenHeartbeats != 0) {
        return RunHeartbeatListener(options);
    }
    Client client(std::move(options));
    return client.Run();
}
