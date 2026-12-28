#pragma once

#include "prisonmp/crypto.h"
#include "prisonmp/script_value.h"
#include "prisonmp/version.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

constexpr uint16_t kProtocolVersion = 14;
constexpr uint32_t kBuildId = 10630057;
constexpr uint32_t kMagic = 0x504D5031;
constexpr size_t kMaxPacketBytes = 64 * 1024;
constexpr size_t kMaxCustomEventBytes = 16 * 1024;
constexpr size_t kMaxStockPayloadBytes = 60 * 1024;
constexpr size_t kMaxEventNameBytes = 63;
constexpr size_t kMaxClientNameBytes = 63;
constexpr size_t kMaxJoinSecretBytes = 64;
constexpr size_t kMaxServerNameBytes = 63;
// A PrisonMP release such as 0.2.0 (IsReleaseText).
constexpr size_t kMaxReleaseBytes = 23;
// The handshake messages may end in fields a newer release added, which this
// one skips (docs/protocol.md, Growing without a bump). At most this many
// bytes of them.
constexpr size_t kMaxAddedFieldBytes = 1024;
constexpr size_t kMaxDisconnectMessageBytes = 255;
// Optional parts of the protocol, as bits at the end of Hello and
// HelloAccepted. A side uses one only when the other side has its bit; a
// release from before the bits, like 0.2.0, has none.
constexpr uint32_t kFeatureSpeedStatus = 1u << 0;
// Set in a HelloAccepted only, when server.conf lifts the game's daily budget
// limit on hiring (staff_budget_limit=0).
constexpr uint32_t kFeatureNoStaffBudgetLimit = 1u << 1;
constexpr uint32_t kFeatures = kFeatureSpeedStatus;
// The room's game speed: how many times faster than normal, 0 for paused.
// kFastestSpeed is the third button; every name and check follows from it.
// Games without kFeatureSpeedStatus refuse everything but 1 and 2.
constexpr int32_t kFastestSpeed = 3;
constexpr int32_t kRoomSpeeds[] = {0, 1, 2, kFastestSpeed};
constexpr bool OlderGamesKnowSpeed(int64_t speed) { return speed == 1 || speed == 2; }
constexpr bool IsRoomSpeed(int64_t speed) {
    return speed == 0 || speed == kFastestSpeed || OlderGamesKnowSpeed(speed);
}
// "speed needs ..." for a person: "0 (paused), 1, 2 or 3".
std::string RoomSpeedChoices();
constexpr uint16_t kMaxActorId = 8;
// The stock actor the server uses when it pulls a checkpoint from the
// simulator: it asks for the save like a joiner, outside the player range.
constexpr uint16_t kCheckpointActorId = 100;
// Mod sync: game mod folders the server requires, pulled by file hash.
constexpr size_t kMaxMods = 64;
constexpr size_t kMaxModNameBytes = 64;
constexpr size_t kMaxModGameNameBytes = 128;
constexpr size_t kMaxWorkshopUrlBytes = 256;
constexpr size_t kMaxModPathBytes = 240;
constexpr size_t kMaxModFiles = 8192;
constexpr uint64_t kMaxModFileBytes = 512ull * 1024 * 1024;
constexpr uint64_t kMaxModSetBytes = 4ull * 1024 * 1024 * 1024;
constexpr uint32_t kMaxModManifestBytes = 2 * 1024 * 1024;
constexpr size_t kMaxModChunkBytes = 60 * 1024;
constexpr size_t kMaxModFileRequestHashes = 256;
constexpr size_t kMaxModStatusDetailBytes = 200;
constexpr size_t kMaxResourcesPerManifest = 16;
constexpr size_t kMaxResourceNameBytes = 63;
constexpr uint64_t kMaxResourceTotalClientBytes = 1024 * 1024;
constexpr size_t kMaxResourceEntryBytes = 64 * 1024;
constexpr size_t kMaxResourceChunkBytes = 16 * 1024;
constexpr uint32_t kMaxResourceChunkTotalBytes = 64 * 1024;
// A resource's UI bundle (ui_page and files): one per resource, sent in
// chunks like the client entry.
constexpr uint32_t kMaxResourceUiBytes = 8 * 1024 * 1024;
constexpr uint64_t kMaxResourceTotalUiBytes = 32 * 1024 * 1024;
// Save-data envelope chunk bound; must stay equal to
// prisonmp::kSnapshotMaxChunks (statically asserted in the coordinator).
constexpr uint32_t kSnapshotMaxChunksEnvelope = 2048;
constexpr uint16_t kDefaultPort = 27150;
constexpr const char* kExpectedGameSha256 = "CC460FC435F2AF4B1165F32CADDE62B7943890EC8C9B2994E9F120830B2DE1D9";

enum class Channel : uint8_t {
    Control = 0,
    Gameplay = 1,
    Bulk = 2,
};

enum class MessageType : uint8_t {
    Hello = 1,
    HelloAccepted = 2,
    Heartbeat = 3,
    HeartbeatAck = 4,
    CustomEvent = 5,
    Disconnect = 6,
    StockEvent = 7,
    // 8 was StockHello until protocol 13. Do not use it again.
    SessionRequest = 9,
    SessionAccepted = 10,
    SessionEnded = 11,
    SessionReady = 12,
    SnapshotControl = 13,
    ResourceManifest = 14,
    ResourceChunk = 15,
    ResourceReady = 16,
    ResourceEvent = 17,
    SnapshotData = 18,
    SyncProbe = 19,
    SyncReport = 20,
    Presence = 21,
    Chat = 22,
    RoleChanged = 23,
    CheckpointUpload = 24,
    CheckpointUploadAck = 25,
    ScriptEvent = 26,
    StateBagChange = 27,
    ModManifestChunk = 28,
    ModFileRequest = 29,
    ModFileChunk = 30,
    ModsInstalled = 31,
    SpeedStatus = 32,
};

enum class DisconnectReason : uint16_t {
    None = 0,
    ProtocolMismatch = 1,
    BuildMismatch = 2,
    Malformed = 3,
    TooLarge = 4,
    Timeout = 5,
    ServerShutdown = 6,
    RateLimited = 7,
    InvalidSession = 8,
    ServerFull = 9,
    HostConflict = 10,
    HostUnavailable = 11,
    SnapshotMismatch = 12,
    ResourceMismatch = 13,
    PermissionDenied = 14,
    Aborted = 15,
    AuthFailed = 16,
    // The simulator left: the session ends and the game asks for a new one
    // on the same transport, loading the server's latest world.
    SimulatorChanged = 17,
    // The player's game does not run the server's mod set.
    ModMismatch = 18,
    // An operator or a resource removed the player; the message says why.
    Kicked = 19,
    // One of the player's identifiers is on the server's ban list.
    Banned = 20,
    // The server needs DLC the game does not have; the message names them.
    // Only a game that reports its DLC gets this.
    MissingDlc = 21,
};

enum class StockRole : uint8_t {
    Unknown = 0,
    Host = 1,
    Client = 2,
};

// How PrisonMP got onto the player's PC. Values a newer release adds read as
// unknown.
enum class PackageKind : uint8_t {
    Unknown = 0,
    Installer = 1,
    Zip = 2,
};

enum class ClientPlatform : uint8_t {
    Unknown = 0,
    Windows = 1,
    Wine = 2,
};

// The start of every Hello, whatever its protocol version. It never changes,
// so a server can always tell a game of another version what is wrong.
struct HelloVersion {
    uint16_t protocolVersion = 0;
    uint32_t buildId = 0;
    // Empty below protocol 14, which did not send it.
    std::string release;
};

struct Hello {
    uint16_t protocolVersion = kProtocolVersion;
    uint32_t buildId = kBuildId;
    // The game proxy's release, and that of the launcher that started the
    // game; the latter is empty when the game started from Steam.
    std::string release = kVersion;
    std::string launcherRelease;
    PackageKind package = PackageKind::Unknown;
    ClientPlatform platform = ClientPlatform::Unknown;
    std::string gameSha256 = kExpectedGameSha256;
    std::string clientName;
    uint32_t nonce = 0;
    uint32_t features = kFeatures;
    // The DLC the game has, as it says itself (dlc.h); releases up to 0.3.0
    // end before it. dlcKnown is false when the game could not ask Steam,
    // which is the rule this early in its start: the SessionRequest says it
    // again.
    bool dlcSent = true;
    bool dlcKnown = false;
    uint16_t dlc = 0;
};

struct HelloAccepted {
    uint16_t protocolVersion = kProtocolVersion;
    uint32_t buildId = kBuildId;
    std::string release = kVersion;
    uint16_t clientId = 0;
    uint64_t serverTimeMs = 0;
    std::string serverName;
    // The server's stable random id; games prove their identity per server
    // with it (access_control.h).
    Sha256Digest serverId{};
    // Random for every connection. A game answers it with JoinProof instead
    // of sending the join password (access_control.h).
    Sha256Digest joinChallenge{};
    uint32_t features = kFeatures;
};

struct Heartbeat {
    uint16_t clientId = 0;
    uint32_t sequence = 0;
    uint64_t sentAtMs = 0;
};

struct HeartbeatAck {
    uint16_t clientId = 0;
    uint32_t sequence = 0;
    uint64_t sentAtMs = 0;
    uint64_t serverTimeMs = 0;
};

struct CustomEvent {
    uint16_t eventId = 0;
    uint16_t sourceClientId = 0;
    std::string name;
    std::vector<uint8_t> payload;
};

struct StockEvent {
    uint16_t rpcId = 0;
    uint16_t sourceActor = 0;
    int32_t overrideValue = -1;
    std::array<int32_t, 8> targetActors{};
    uint16_t targetCount = 0;
    uint64_t payloadHash = 0;
    std::vector<uint8_t> payload;
};

struct Disconnect {
    uint16_t clientId = 0;
    DisconnectReason reason = DisconnectReason::None;
    std::string message;
};

struct SessionRequest {
    StockRole role = StockRole::Unknown;
    uint32_t requestNonce = 0;
    uint16_t resourceProtocol = 1;
    Sha256Digest expectedResourceSet{};
    uint64_t reconnectToken = 0;
    // JoinProof of the join password and this connection's challenge; all zero
    // when the player gave no password.
    Sha256Digest joinProof{};
    // IdentityProof of the game's key and the server's id; all zero without
    // one. steamId is the claimed SteamID64, 0 when unknown.
    Sha256Digest identityProof{};
    uint64_t steamId = 0;
    // The DLC the game has, as in Hello, asked again now that Steam answers.
    bool dlcSent = true;
    bool dlcKnown = false;
    uint16_t dlc = 0;
};

struct SessionAccepted {
    uint64_t sessionId = 0;
    uint32_t requestNonce = 0;
    uint16_t actorId = 0;
    StockRole role = StockRole::Unknown;
    uint64_t reconnectToken = 0;
    Sha256Digest resourceSet{};
};

struct SessionEnded {
    uint64_t sessionId = 0;
    uint16_t actorId = 0;
    DisconnectReason reason = DisconnectReason::None;
};

// Server to client: the session's stock role changed. A server that serves
// its own world elects the first player (actor 1) as the simulator once its
// world is loaded and tells it here to take the stock authority.
struct RoleChanged {
    uint64_t sessionId = 0;
    uint16_t actorId = 0;
    StockRole role = StockRole::Unknown;
};

// Client to server on Bulk: the simulator's own compressed stock save, sent
// as it closes its world so a clean quit loses no play. The block arrives in
// order, offset 0 first; the server answers with one CheckpointUploadAck.
constexpr size_t kMaxCheckpointUploadPieceBytes = 60 * 1024;
constexpr uint32_t kMaxCheckpointUploadBytes = 2048u * 0x7fffu;
struct CheckpointUpload {
    uint32_t uploadId = 0;
    uint32_t contentMask = 0;
    uint32_t totalSize = 0;
    uint32_t offset = 0;
    std::vector<uint8_t> data;
};
struct CheckpointUploadAck {
    uint32_t uploadId = 0;
    bool saved = false;
};
// A resource's network event on Control, both ways. A client sends actorId
// 0 and the server stamps the sender; from the server, actorId 0. The name is
// "<resource>:<event>" of a resource the sender runs.
struct ScriptEvent {
    uint16_t actorId = 0;
    std::string name;
    std::vector<ScriptValue> args;
};
// Server to client on Control: one key of a state bag changed. Bag 0 is the
// global bag, 1..kMaxActorId a player's. present false removes the key; an
// empty key with present false clears the whole bag.
constexpr size_t kMaxStateKeyBytes = 63;
constexpr size_t kMaxStateKeysPerBag = 256;
struct StateBagChange {
    uint16_t bag = 0;
    std::string key;
    bool present = false;
    ScriptValue value;
};

// One game mod folder: its name under <profile>/mods/ and every file in it,
// paths relative with '/' separators.
struct ModFile {
    std::string path;
    uint64_t size = 0;
    Sha256Digest hash{};
};

struct ModEntry {
    std::string name;
    std::vector<ModFile> files;
    // The Name line of the mod's manifest.txt. The game's enabled list
    // (preferences Mods) holds these, not folder names.
    std::string gameName;
    // A Steam Workshop item's file on Steam's CDN (IsValidWorkshopUrl), or
    // empty. Clients may take matching files from it before asking the
    // server; the hashes above stay the authority.
    std::string workshopUrl;
};

// The server's mod set in enable order. Its encoding (EncodeModManifestBody)
// is sent in ModManifestChunk pieces, and the SHA-256 of those bytes is the
// set hash every other mod message names.
struct ModManifest {
    std::vector<ModEntry> mods;
};

struct ModManifestChunk {
    Sha256Digest setHash{};
    uint32_t offset = 0;
    uint32_t totalSize = 0;
    std::vector<uint8_t> data;
};

// Files the client lacks, by content hash.
struct ModFileRequest {
    Sha256Digest setHash{};
    std::vector<Sha256Digest> files;
};

struct ModFileChunk {
    Sha256Digest file{};
    uint64_t offset = 0;
    uint64_t totalSize = 0;
    std::vector<uint8_t> data;
};

enum class ModsStatus : uint8_t {
    // The game scanned its mods with exactly this set enabled.
    Active = 0,
    // The files are in place but the game scanned its mods before they
    // were; it must be restarted.
    RestartRequired = 1,
    Failed = 2,
};

struct ModsInstalled {
    Sha256Digest setHash{};
    ModsStatus status = ModsStatus::Active;
    std::string detail;
};
struct SessionReady {
    uint64_t sessionId = 0;
    uint16_t actorId = 0;
    uint64_t transferId = 0;
};

enum class SnapshotPhase : uint8_t {
    Pause = 1,
    Paused = 2,
    Serialize = 3,
    Loaded = 4,
    Resume = 5,
    Resumed = 6,
    Abort = 7,
};

struct SnapshotControl {
    uint64_t transferId = 0;
    uint16_t actorId = 0;
    SnapshotPhase phase = SnapshotPhase::Pause;
    uint64_t sequence = 0;
    int32_t previousSpeed = 0;
    uint64_t compressedSize = 0;
    Sha256Digest digest{};
    DisconnectReason reason = DisconnectReason::None;
    // Gameplay barrier sequence: for Pause this is the server's per-client
    // count of reliable gameplay messages already sent to the recipient; a
    // Paused reply echoes the count the client has actually received. It is
    // deliberately separate from `sequence`, the control-phase sequence.
    uint64_t gameplaySequence = 0;
};

// Server -> joiner save-data envelope on the reliable ordered Bulk channel.
// The stock RPC 3 wire payload carries no chunk index, so the transfer adds an
// explicit one; the payload stays the exact stock-framed bytes the stock
// receiver must see.
struct SnapshotData {
    uint64_t transferId = 0;
    uint32_t chunkIndex = 0;
    uint32_t chunkCount = 0;
    std::vector<uint8_t> payload;
};

struct ResourceEntry {
    std::string name;
    uint32_t version = 0;
    uint32_t clientSize = 0;
    Sha256Digest clientHash{};
    Sha256Digest configHash{};
    uint32_t uiSize = 0;
    Sha256Digest uiHash{};
};

struct ResourceManifest {
    Sha256Digest setHash{};
    std::vector<ResourceEntry> resources;
};

enum class ResourcePart : uint8_t {
    Client = 0,
    Ui = 1,
};

// The largest totalSize a chunk of this part may name.
uint32_t ResourcePartLimit(ResourcePart part);

struct ResourceChunk {
    Sha256Digest setHash{};
    std::string name;
    ResourcePart part = ResourcePart::Client;
    uint32_t offset = 0;
    uint32_t totalSize = 0;
    std::vector<uint8_t> data;
};

struct ResourceReady {
    Sha256Digest setHash{};
};

enum class ResourceEventKind : uint8_t {
    Start = 1,
    Stop = 2,
    Custom = 3,
    Error = 4,
};

// Server-only internal ResourceEvent name: a Custom event with this name
// carries an authorized integer game speed (IsRoomSpeed) for the recipient to
// apply through its stock speed operation. The "prisonmp." prefix is reserved,
// so no client or resource can emit it.
constexpr const char* kResourceSpeedControlName = "prisonmp.speed";

struct ResourceEvent {
    std::string resource;
    ResourceEventKind kind = ResourceEventKind::Custom;
    std::string name;
    ScriptValue value;
};

// Rolling digest of one reliable ordered stream: each message's bytes are
// folded in order, so equal counts and digests mean the same messages arrived
// in the same order.
struct StreamDigest {
    uint64_t count = 0;
    uint64_t digest = 14695981039346656037ull;
    void Add(const uint8_t* data, size_t size);
};

constexpr size_t kMaxSyncValues = 16;
constexpr size_t kMaxSyncErrorBytes = 255;

enum class SyncValueKey : uint16_t {
    GameSpeed = 1,
    ObjectCount = 2,
};

struct SyncValue {
    uint16_t key = 0;
    int64_t value = 0;
};

// Server -> client on the Gameplay channel, so it is ordered after every
// gameplay message the server sent before it. Carries the server's count and
// digest of those messages; the probe itself counts as gameplay afterwards.
struct SyncProbe {
    uint32_t probeId = 0;
    uint64_t gameplayCount = 0;
    uint64_t gameplayDigest = 0;
};

// Client -> server on Control. Answers a probe with the client's own stream
// state at the probe and its sampled game values. probeId 0 is unsolicited
// and carries a stock SynchronisationError cause.
struct SyncReport {
    uint32_t probeId = 0;
    uint64_t gameplayCount = 0;
    uint64_t gameplayDigest = 0;
    std::vector<SyncValue> values;
    std::string stockError;
};

// Server-originated roster on the Control channel, outside the gameplay
// stream. Every message carries the whole roster of active sessions (actor
// ascending, at most kMaxActorId) plus what changed and for whom.
enum class PresenceChange : uint8_t {
    Roster = 0,
    Joined = 1,
    Ready = 2,
    Left = 3,
};

struct PresencePlayer {
    uint16_t actorId = 0;
    StockRole role = StockRole::Unknown;
    bool ready = false;
    std::string name;
};

struct Presence {
    PresenceChange change = PresenceChange::Roster;
    uint16_t actorId = 0; // 0 only for Roster
    DisconnectReason reason = DisconnectReason::None; // Left only
    std::vector<PresencePlayer> players;
};

// Chat on the Control channel. A client sends actorId 0; the server stamps
// the sender's actor before relaying. actorId 0 from the server is the
// server itself (operator console or a resource).
struct Chat {
    uint16_t actorId = 0;
    std::string text;
};

// Server to client on Control, only to games with kFeatureSpeedStatus: the
// room's speed (IsRoomSpeed) and whether this player may change it with /speed.
// Sent when the player is ready and again when either changes.
struct SpeedStatus {
    int32_t speed = 1;
    bool mayChange = false;
    bool operator==(const SpeedStatus& other) const {
        return speed == other.speed && mayChange == other.mayChange;
    }
};

class Writer {
public:
    void U8(uint8_t value);
    void U16(uint16_t value);
    void U32(uint32_t value);
    void U64(uint64_t value);
    void Bytes(const uint8_t* data, size_t size);
    void Bytes(const std::vector<uint8_t>& data);
    void String(const std::string& value);
    std::vector<uint8_t> Finish() const;

private:
    std::vector<uint8_t> bytes_;
};

class Reader {
public:
    Reader(const uint8_t* data, size_t size);
    bool U8(uint8_t& value);
    bool U16(uint16_t& value);
    bool U32(uint32_t& value);
    bool U64(uint64_t& value);
    bool Bytes(std::vector<uint8_t>& value, size_t size);
    bool String(std::string& value, size_t maxSize);
    bool Finish() const;
    // Finish for a message that may end in fields a newer release added.
    bool FinishSkippingAdded() const;
    // The feature bits, or 0 from a release that ends before them.
    bool Features(uint32_t& value);

private:
    const uint8_t* data_;
    size_t size_;
    size_t offset_ = 0;
};

uint64_t CurrentTimeMs();
uint64_t HashBytes(const uint8_t* data, size_t size);
// 1 to kMaxReleaseBytes letters, digits, dots, dashes or plus signs, so a
// release can go into a log line or a page as it is.
bool IsReleaseText(std::string_view text);
const char* PackageKindName(PackageKind kind);
const char* ClientPlatformName(ClientPlatform platform);
// Reads the fixed start of a Hello of any protocol version.
bool DecodeHelloVersion(const uint8_t* data, size_t size, HelloVersion& version);
std::vector<uint8_t> EncodeHello(const Hello& message);
bool DecodeHello(const uint8_t* data, size_t size, Hello& message);
std::vector<uint8_t> EncodeHelloAccepted(const HelloAccepted& message);
bool DecodeHelloAccepted(const uint8_t* data, size_t size, HelloAccepted& message);
std::vector<uint8_t> EncodeHeartbeat(const Heartbeat& message);
bool DecodeHeartbeat(const uint8_t* data, size_t size, Heartbeat& message);
std::vector<uint8_t> EncodeHeartbeatAck(const HeartbeatAck& message);
bool DecodeHeartbeatAck(const uint8_t* data, size_t size, HeartbeatAck& message);
std::vector<uint8_t> EncodeCustomEvent(const CustomEvent& message);
bool DecodeCustomEvent(const uint8_t* data, size_t size, CustomEvent& message);
std::vector<uint8_t> EncodeDisconnect(const Disconnect& message);
bool DecodeDisconnect(const uint8_t* data, size_t size, Disconnect& message);
std::vector<uint8_t> EncodeStockEvent(const StockEvent& message);
bool DecodeStockEvent(const uint8_t* data, size_t size, StockEvent& message);
std::vector<uint8_t> EncodeSessionRequest(const SessionRequest& message);
bool DecodeSessionRequest(const uint8_t* data, size_t size, SessionRequest& message);
std::vector<uint8_t> EncodeSessionAccepted(const SessionAccepted& message);
bool DecodeSessionAccepted(const uint8_t* data, size_t size, SessionAccepted& message);
std::vector<uint8_t> EncodeSessionEnded(const SessionEnded& message);
bool DecodeSessionEnded(const uint8_t* data, size_t size, SessionEnded& message);
std::vector<uint8_t> EncodeRoleChanged(const RoleChanged& message);
bool DecodeRoleChanged(const uint8_t* data, size_t size, RoleChanged& message);
std::vector<uint8_t> EncodeCheckpointUpload(const CheckpointUpload& message);
bool DecodeCheckpointUpload(const uint8_t* data, size_t size, CheckpointUpload& message);
std::vector<uint8_t> EncodeCheckpointUploadAck(const CheckpointUploadAck& message);
bool DecodeCheckpointUploadAck(const uint8_t* data, size_t size, CheckpointUploadAck& message);
// "<resource>:<event>" with a resource name and an event of letters, digits
// and underscores, at most kMaxEventNameBytes in all.
bool IsScriptEventName(const std::string& name);
std::vector<uint8_t> EncodeScriptEvent(const ScriptEvent& message);
bool DecodeScriptEvent(const uint8_t* data, size_t size, ScriptEvent& message);
std::vector<uint8_t> EncodeStateBagChange(const StateBagChange& message);
bool DecodeStateBagChange(const uint8_t* data, size_t size, StateBagChange& message);
// A mod folder name: 1..kMaxModNameBytes of printable ASCII without
// , / \ : * ? " < > |, no leading or trailing space or dot, and not a
// reserved Windows device name.
bool IsValidModName(std::string_view name);
// A mod's manifest Name as the game's comma-separated enabled list can
// hold it: 1..kMaxModGameNameBytes without control characters, commas or
// double quotes, and no leading or trailing space. UTF-8 bytes pass as is.
bool IsValidModGameName(std::string_view name);
// https://cdn.steamusercontent.com/ugc/ followed by letters, digits and
// '/', at most kMaxWorkshopUrlBytes.
bool IsValidWorkshopUrl(std::string_view url);
// A relative file path inside a mod: components as for names (commas
// allowed), joined by '/', at most kMaxModPathBytes.
bool IsValidModPath(std::string_view path);
// Empty when the set breaks a limit or names a folder, game name or path
// twice (case-insensitively).
std::vector<uint8_t> EncodeModManifestBody(const ModManifest& manifest);
bool DecodeModManifestBody(const uint8_t* data, size_t size, ModManifest& manifest);
std::vector<uint8_t> EncodeModManifestChunk(const ModManifestChunk& message);
bool DecodeModManifestChunk(const uint8_t* data, size_t size, ModManifestChunk& message);
std::vector<uint8_t> EncodeModFileRequest(const ModFileRequest& message);
bool DecodeModFileRequest(const uint8_t* data, size_t size, ModFileRequest& message);
std::vector<uint8_t> EncodeModFileChunk(const ModFileChunk& message);
bool DecodeModFileChunk(const uint8_t* data, size_t size, ModFileChunk& message);
std::vector<uint8_t> EncodeModsInstalled(const ModsInstalled& message);
bool DecodeModsInstalled(const uint8_t* data, size_t size, ModsInstalled& message);
std::vector<uint8_t> EncodeSessionReady(const SessionReady& message);
bool DecodeSessionReady(const uint8_t* data, size_t size, SessionReady& message);
std::vector<uint8_t> EncodeSnapshotControl(const SnapshotControl& message);
bool DecodeSnapshotControl(const uint8_t* data, size_t size, SnapshotControl& message);
std::vector<uint8_t> EncodeSnapshotData(const SnapshotData& message);
bool DecodeSnapshotData(const uint8_t* data, size_t size, SnapshotData& message);
std::vector<uint8_t> EncodeResourceManifest(const ResourceManifest& message);
bool DecodeResourceManifest(const uint8_t* data, size_t size, ResourceManifest& message);
std::vector<uint8_t> EncodeResourceChunk(const ResourceChunk& message);
bool DecodeResourceChunk(const uint8_t* data, size_t size, ResourceChunk& message);
std::vector<uint8_t> EncodeResourceReady(const ResourceReady& message);
bool DecodeResourceReady(const uint8_t* data, size_t size, ResourceReady& message);
std::vector<uint8_t> EncodeResourceEvent(const ResourceEvent& message);
bool DecodeResourceEvent(const uint8_t* data, size_t size, ResourceEvent& message);
std::vector<uint8_t> EncodeSyncProbe(const SyncProbe& message);
bool DecodeSyncProbe(const uint8_t* data, size_t size, SyncProbe& message);
std::vector<uint8_t> EncodeSyncReport(const SyncReport& message);
bool DecodeSyncReport(const uint8_t* data, size_t size, SyncReport& message);
std::vector<uint8_t> EncodePresence(const Presence& message);
bool DecodePresence(const uint8_t* data, size_t size, Presence& message);
std::vector<uint8_t> EncodeChat(const Chat& message);
bool DecodeChat(const uint8_t* data, size_t size, Chat& message);
std::vector<uint8_t> EncodeSpeedStatus(const SpeedStatus& message);
bool DecodeSpeedStatus(const uint8_t* data, size_t size, SpeedStatus& message);

}
