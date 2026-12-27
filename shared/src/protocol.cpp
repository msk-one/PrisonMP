#include "prisonmp/protocol.h"

#include "prisonmp/chat.h"
#include "prisonmp/dlc.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

namespace prisonmp {

void Writer::U8(uint8_t value) {
    bytes_.push_back(value);
}

void Writer::U16(uint16_t value) {
    bytes_.push_back(static_cast<uint8_t>(value));
    bytes_.push_back(static_cast<uint8_t>(value >> 8));
}

void Writer::U32(uint32_t value) {
    for (uint32_t shift = 0; shift < 32; shift += 8) {
        bytes_.push_back(static_cast<uint8_t>(value >> shift));
    }
}

void Writer::U64(uint64_t value) {
    for (uint32_t shift = 0; shift < 64; shift += 8) {
        bytes_.push_back(static_cast<uint8_t>(value >> shift));
    }
}

void Writer::Bytes(const uint8_t* data, size_t size) {
    bytes_.insert(bytes_.end(), data, data + size);
}

void Writer::Bytes(const std::vector<uint8_t>& data) {
    Bytes(data.data(), data.size());
}

void Writer::String(const std::string& value) {
    U16(static_cast<uint16_t>(value.size()));
    Bytes(reinterpret_cast<const uint8_t*>(value.data()), value.size());
}

std::vector<uint8_t> Writer::Finish() const {
    return bytes_;
}

Reader::Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {
}

bool Reader::U8(uint8_t& value) {
    if (offset_ + 1 > size_) {
        return false;
    }
    value = data_[offset_++];
    return true;
}

bool Reader::U16(uint16_t& value) {
    uint8_t low = 0;
    uint8_t high = 0;
    if (!U8(low) || !U8(high)) {
        return false;
    }
    value = static_cast<uint16_t>(low | (static_cast<uint16_t>(high) << 8));
    return true;
}

bool Reader::U32(uint32_t& value) {
    value = 0;
    for (uint32_t shift = 0; shift < 32; shift += 8) {
        uint8_t byte = 0;
        if (!U8(byte)) {
            return false;
        }
        value |= static_cast<uint32_t>(byte) << shift;
    }
    return true;
}

bool Reader::U64(uint64_t& value) {
    value = 0;
    for (uint32_t shift = 0; shift < 64; shift += 8) {
        uint8_t byte = 0;
        if (!U8(byte)) {
            return false;
        }
        value |= static_cast<uint64_t>(byte) << shift;
    }
    return true;
}

bool Reader::Bytes(std::vector<uint8_t>& value, size_t size) {
    if (offset_ + size < offset_ || offset_ + size > size_) {
        return false;
    }
    value.assign(data_ + offset_, data_ + offset_ + size);
    offset_ += size;
    return true;
}

bool Reader::String(std::string& value, size_t maxSize) {
    uint16_t size = 0;
    if (!U16(size) || size > maxSize || offset_ + size < offset_ || offset_ + size > size_) {
        return false;
    }
    value.assign(reinterpret_cast<const char*>(data_ + offset_), size);
    offset_ += size;
    return true;
}

bool Reader::Finish() const {
    return offset_ == size_;
}

bool Reader::FinishSkippingAdded() const {
    return size_ - offset_ <= kMaxAddedFieldBytes;
}

bool Reader::Features(uint32_t& value) {
    value = 0;
    return Finish() || U32(value);
}

uint64_t CurrentTimeMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint64_t HashBytes(const uint8_t* data, size_t size) {
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < size; ++i) {
        hash ^= data[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

bool IsReleaseText(std::string_view text) {
    return !text.empty() && text.size() <= kMaxReleaseBytes && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-' ||
               c == '+';
    });
}

const char* PackageKindName(PackageKind kind) {
    switch (kind) {
    case PackageKind::Installer:
        return "installer";
    case PackageKind::Zip:
        return "zip";
    default:
        return "unknown";
    }
}

const char* ClientPlatformName(ClientPlatform platform) {
    switch (platform) {
    case ClientPlatform::Windows:
        return "windows";
    case ClientPlatform::Wine:
        return "wine";
    default:
        return "unknown";
    }
}

namespace {

// The DLC a game has, at the end of a Hello and a SessionRequest (dlc.h).
// Up to 0.3.0 both end before it. Without the bit that says the game knows,
// every other bit is 0.
void WriteDlc(Writer& writer, bool known, uint16_t dlc) {
    writer.U16(known ? static_cast<uint16_t>((dlc & ~kDlcKnownBit) | kDlcKnownBit) : uint16_t{0});
}

bool ReadDlc(Reader& reader, bool& sent, bool& known, uint16_t& dlc) {
    uint16_t value = 0;
    sent = !reader.Finish();
    if (sent && (!reader.U16(value) || ((value & kDlcKnownBit) == 0 && value != 0))) {
        return false;
    }
    known = (value & kDlcKnownBit) != 0;
    dlc = static_cast<uint16_t>(value & ~kDlcKnownBit);
    return true;
}

// The first protocol whose Hello names the release.
constexpr uint16_t kReleaseInHelloProtocol = 14;

bool ReadHelloVersion(Reader& reader, HelloVersion& version) {
    uint8_t type = 0;
    uint32_t magic = 0;
    HelloVersion decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::Hello) || !reader.U32(magic) || magic != kMagic ||
        !reader.U16(decoded.protocolVersion) || !reader.U32(decoded.buildId)) {
        return false;
    }
    if (decoded.protocolVersion >= kReleaseInHelloProtocol &&
        (!reader.String(decoded.release, kMaxReleaseBytes) || !IsReleaseText(decoded.release))) {
        return false;
    }
    version = std::move(decoded);
    return true;
}

}

bool DecodeHelloVersion(const uint8_t* data, size_t size, HelloVersion& version) {
    Reader reader(data, size);
    return ReadHelloVersion(reader, version);
}

std::vector<uint8_t> EncodeHello(const Hello& message) {
    if (!IsReleaseText(message.release) ||
        (!message.launcherRelease.empty() && !IsReleaseText(message.launcherRelease)) ||
        message.gameSha256.size() > 64 || message.clientName.size() > kMaxClientNameBytes) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::Hello));
    writer.U32(kMagic);
    writer.U16(message.protocolVersion);
    writer.U32(message.buildId);
    writer.String(message.release);
    writer.String(message.launcherRelease);
    writer.U8(static_cast<uint8_t>(message.package));
    writer.U8(static_cast<uint8_t>(message.platform));
    writer.String(message.gameSha256);
    writer.String(message.clientName);
    writer.U32(message.nonce);
    if (message.features != 0 || message.dlcSent) {
        writer.U32(message.features);
    }
    if (message.dlcSent) {
        WriteDlc(writer, message.dlcKnown, message.dlc);
    }
    return writer.Finish();
}

bool DecodeHello(const uint8_t* data, size_t size, Hello& message) {
    Reader reader(data, size);
    HelloVersion version;
    uint8_t package = 0;
    uint8_t platform = 0;
    Hello decoded;
    if (!ReadHelloVersion(reader, version) || version.release.empty() ||
        !reader.String(decoded.launcherRelease, kMaxReleaseBytes) ||
        (!decoded.launcherRelease.empty() && !IsReleaseText(decoded.launcherRelease)) || !reader.U8(package) ||
        !reader.U8(platform) || !reader.String(decoded.gameSha256, 64) ||
        !reader.String(decoded.clientName, kMaxClientNameBytes) || !reader.U32(decoded.nonce) ||
        !reader.Features(decoded.features)) {
        return false;
    }
    if (!ReadDlc(reader, decoded.dlcSent, decoded.dlcKnown, decoded.dlc) || !reader.FinishSkippingAdded()) {
        return false;
    }
    decoded.protocolVersion = version.protocolVersion;
    decoded.buildId = version.buildId;
    decoded.release = std::move(version.release);
    decoded.package = static_cast<PackageKind>(package);
    decoded.platform = static_cast<ClientPlatform>(platform);
    message = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeHelloAccepted(const HelloAccepted& message) {
    if (!IsReleaseText(message.release) || message.serverName.size() > kMaxServerNameBytes) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::HelloAccepted));
    writer.U16(message.protocolVersion);
    writer.U32(message.buildId);
    writer.String(message.release);
    writer.U16(message.clientId);
    writer.U64(message.serverTimeMs);
    writer.String(message.serverName);
    writer.Bytes(message.serverId.data(), message.serverId.size());
    writer.Bytes(message.joinChallenge.data(), message.joinChallenge.size());
    if (message.features != 0) {
        writer.U32(message.features);
    }
    return writer.Finish();
}

bool DecodeHelloAccepted(const uint8_t* data, size_t size, HelloAccepted& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    std::vector<uint8_t> serverId;
    std::vector<uint8_t> joinChallenge;
    HelloAccepted decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::HelloAccepted) ||
        !reader.U16(decoded.protocolVersion) || !reader.U32(decoded.buildId) ||
        !reader.String(decoded.release, kMaxReleaseBytes) || !IsReleaseText(decoded.release) ||
        !reader.U16(decoded.clientId) || !reader.U64(decoded.serverTimeMs) ||
        !reader.String(decoded.serverName, kMaxServerNameBytes) ||
        !reader.Bytes(serverId, decoded.serverId.size()) ||
        !reader.Bytes(joinChallenge, decoded.joinChallenge.size()) || !reader.Features(decoded.features) ||
        !reader.FinishSkippingAdded()) {
        return false;
    }
    std::copy(serverId.begin(), serverId.end(), decoded.serverId.begin());
    std::copy(joinChallenge.begin(), joinChallenge.end(), decoded.joinChallenge.begin());
    message = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeHeartbeat(const Heartbeat& message) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::Heartbeat));
    writer.U16(message.clientId);
    writer.U32(message.sequence);
    writer.U64(message.sentAtMs);
    return writer.Finish();
}

bool DecodeHeartbeat(const uint8_t* data, size_t size, Heartbeat& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    return reader.U8(type) && type == static_cast<uint8_t>(MessageType::Heartbeat) &&
        reader.U16(message.clientId) && reader.U32(message.sequence) && reader.U64(message.sentAtMs) && reader.Finish();
}

std::vector<uint8_t> EncodeHeartbeatAck(const HeartbeatAck& message) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::HeartbeatAck));
    writer.U16(message.clientId);
    writer.U32(message.sequence);
    writer.U64(message.sentAtMs);
    writer.U64(message.serverTimeMs);
    return writer.Finish();
}

bool DecodeHeartbeatAck(const uint8_t* data, size_t size, HeartbeatAck& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    return reader.U8(type) && type == static_cast<uint8_t>(MessageType::HeartbeatAck) &&
        reader.U16(message.clientId) && reader.U32(message.sequence) && reader.U64(message.sentAtMs) &&
        reader.U64(message.serverTimeMs) && reader.Finish();
}

std::vector<uint8_t> EncodeCustomEvent(const CustomEvent& message) {
    if (message.name.size() > kMaxEventNameBytes || message.payload.size() > kMaxCustomEventBytes) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::CustomEvent));
    writer.U16(message.eventId);
    writer.U16(message.sourceClientId);
    writer.String(message.name);
    writer.U32(static_cast<uint32_t>(message.payload.size()));
    writer.Bytes(message.payload);
    return writer.Finish();
}

bool DecodeCustomEvent(const uint8_t* data, size_t size, CustomEvent& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint32_t payloadSize = 0;
    return reader.U8(type) && type == static_cast<uint8_t>(MessageType::CustomEvent) &&
        reader.U16(message.eventId) && reader.U16(message.sourceClientId) &&
        reader.String(message.name, kMaxEventNameBytes) && reader.U32(payloadSize) &&
        payloadSize <= kMaxCustomEventBytes && reader.Bytes(message.payload, payloadSize) && reader.Finish();
}

std::vector<uint8_t> EncodeDisconnect(const Disconnect& message) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::Disconnect));
    writer.U16(message.clientId);
    writer.U16(static_cast<uint16_t>(message.reason));
    writer.String(message.message);
    return writer.Finish();
}

bool DecodeDisconnect(const uint8_t* data, size_t size, Disconnect& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint16_t reason = 0;
    return reader.U8(type) && type == static_cast<uint8_t>(MessageType::Disconnect) &&
        reader.U16(message.clientId) && reader.U16(reason) && reader.String(message.message, kMaxDisconnectMessageBytes) &&
        reader.Finish() && (message.reason = static_cast<DisconnectReason>(reason), true);
}

}

namespace prisonmp {

std::vector<uint8_t> EncodeStockEvent(const StockEvent& message) {
    if (message.rpcId > 143 || message.targetCount > message.targetActors.size() ||
        message.payload.size() > kMaxStockPayloadBytes) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::StockEvent));
    writer.U16(message.rpcId);
    writer.U16(message.sourceActor);
    writer.U32(static_cast<uint32_t>(message.overrideValue));
    writer.U16(message.targetCount);
    for (uint16_t i = 0; i < message.targetCount; ++i) {
        writer.U32(static_cast<uint32_t>(message.targetActors[i]));
    }
    writer.U64(HashBytes(message.payload.data(), message.payload.size()));
    writer.U32(static_cast<uint32_t>(message.payload.size()));
    writer.Bytes(message.payload);
    return writer.Finish();
}

bool DecodeStockEvent(const uint8_t* data, size_t size, StockEvent& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint32_t overrideValue = 0;
    uint32_t payloadSize = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::StockEvent) ||
        !reader.U16(message.rpcId) || !reader.U16(message.sourceActor) || !reader.U32(overrideValue) ||
        !reader.U16(message.targetCount) || message.rpcId > 143 || message.targetCount > message.targetActors.size()) {
        return false;
    }
    message.overrideValue = static_cast<int32_t>(overrideValue);
    for (uint16_t i = 0; i < message.targetCount; ++i) {
        uint32_t actor = 0;
        if (!reader.U32(actor)) {
            return false;
        }
        message.targetActors[i] = static_cast<int32_t>(actor);
    }
    if (!reader.U64(message.payloadHash) || !reader.U32(payloadSize) ||
        payloadSize > kMaxStockPayloadBytes || !reader.Bytes(message.payload, payloadSize) || !reader.Finish()) {
        return false;
    }
    return HashBytes(message.payload.data(), message.payload.size()) == message.payloadHash;
}

}

namespace prisonmp {
namespace {

bool IsValidActorId(uint16_t actorId) {
    return actorId >= 1 && actorId <= kMaxActorId;
}

bool IsValidDisconnectReason(uint16_t reason) {
    return reason <= static_cast<uint16_t>(DisconnectReason::Banned);
}

bool IsValidSnapshotPhase(uint8_t phase) {
    return phase >= static_cast<uint8_t>(SnapshotPhase::Pause) &&
        phase <= static_cast<uint8_t>(SnapshotPhase::Abort);
}

bool IsValidResourceEventKind(uint8_t kind) {
    return kind >= static_cast<uint8_t>(ResourceEventKind::Start) &&
        kind <= static_cast<uint8_t>(ResourceEventKind::Error);
}

void WriteDigest(Writer& writer, const Sha256Digest& digest) {
    writer.Bytes(digest.data(), digest.size());
}

bool ReadDigest(Reader& reader, Sha256Digest& digest) {
    std::vector<uint8_t> bytes;
    if (!reader.Bytes(bytes, digest.size())) {
        return false;
    }
    std::memcpy(digest.data(), bytes.data(), digest.size());
    return true;
}

} // namespace

std::vector<uint8_t> EncodeSessionRequest(const SessionRequest& message) {
    const uint8_t role = static_cast<uint8_t>(message.role);
    if (role > static_cast<uint8_t>(StockRole::Client)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SessionRequest));
    writer.U8(role);
    writer.U32(message.requestNonce);
    writer.U16(message.resourceProtocol);
    WriteDigest(writer, message.expectedResourceSet);
    writer.U64(message.reconnectToken);
    WriteDigest(writer, message.joinProof);
    WriteDigest(writer, message.identityProof);
    writer.U64(message.steamId);
    if (message.dlcSent) {
        WriteDlc(writer, message.dlcKnown, message.dlc);
    }
    return writer.Finish();
}

bool DecodeSessionRequest(const uint8_t* data, size_t size, SessionRequest& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint8_t role = 0;
    uint32_t requestNonce = 0;
    uint16_t resourceProtocol = 0;
    Sha256Digest expectedResourceSet{};
    uint64_t reconnectToken = 0;
    Sha256Digest joinProof{};
    Sha256Digest identityProof{};
    uint64_t steamId = 0;
    bool dlcSent = false;
    bool dlcKnown = false;
    uint16_t dlc = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::SessionRequest) ||
        !reader.U8(role) || role > static_cast<uint8_t>(StockRole::Client) ||
        !reader.U32(requestNonce) || !reader.U16(resourceProtocol) ||
        !ReadDigest(reader, expectedResourceSet) || !reader.U64(reconnectToken) ||
        !ReadDigest(reader, joinProof) || !ReadDigest(reader, identityProof) || !reader.U64(steamId) ||
        !ReadDlc(reader, dlcSent, dlcKnown, dlc) || !reader.FinishSkippingAdded()) {
        return false;
    }
    message.role = static_cast<StockRole>(role);
    message.requestNonce = requestNonce;
    message.resourceProtocol = resourceProtocol;
    message.expectedResourceSet = expectedResourceSet;
    message.reconnectToken = reconnectToken;
    message.joinProof = joinProof;
    message.identityProof = identityProof;
    message.steamId = steamId;
    message.dlcSent = dlcSent;
    message.dlcKnown = dlcKnown;
    message.dlc = dlc;
    return true;
}

std::vector<uint8_t> EncodeSessionAccepted(const SessionAccepted& message) {
    const uint8_t role = static_cast<uint8_t>(message.role);
    if (!IsValidActorId(message.actorId) || role > static_cast<uint8_t>(StockRole::Client)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SessionAccepted));
    writer.U64(message.sessionId);
    writer.U32(message.requestNonce);
    writer.U16(message.actorId);
    writer.U8(role);
    writer.U64(message.reconnectToken);
    WriteDigest(writer, message.resourceSet);
    return writer.Finish();
}

bool DecodeSessionAccepted(const uint8_t* data, size_t size, SessionAccepted& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint64_t sessionId = 0;
    uint32_t requestNonce = 0;
    uint16_t actorId = 0;
    uint8_t role = 0;
    uint64_t reconnectToken = 0;
    Sha256Digest resourceSet{};
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::SessionAccepted) ||
        !reader.U64(sessionId) || !reader.U32(requestNonce) || !reader.U16(actorId) ||
        !reader.U8(role) || role > static_cast<uint8_t>(StockRole::Client) ||
        !reader.U64(reconnectToken) || !ReadDigest(reader, resourceSet) || !reader.Finish() ||
        !IsValidActorId(actorId)) {
        return false;
    }
    message.sessionId = sessionId;
    message.requestNonce = requestNonce;
    message.actorId = actorId;
    message.role = static_cast<StockRole>(role);
    message.reconnectToken = reconnectToken;
    message.resourceSet = resourceSet;
    return true;
}

std::vector<uint8_t> EncodeSessionEnded(const SessionEnded& message) {
    if (!IsValidActorId(message.actorId) || !IsValidDisconnectReason(static_cast<uint16_t>(message.reason))) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SessionEnded));
    writer.U64(message.sessionId);
    writer.U16(message.actorId);
    writer.U16(static_cast<uint16_t>(message.reason));
    return writer.Finish();
}

bool DecodeSessionEnded(const uint8_t* data, size_t size, SessionEnded& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint64_t sessionId = 0;
    uint16_t actorId = 0;
    uint16_t reason = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::SessionEnded) ||
        !reader.U64(sessionId) || !reader.U16(actorId) || !reader.U16(reason) || !reader.Finish() ||
        !IsValidActorId(actorId) || !IsValidDisconnectReason(reason)) {
        return false;
    }
    message.sessionId = sessionId;
    message.actorId = actorId;
    message.reason = static_cast<DisconnectReason>(reason);
    return true;
}

std::vector<uint8_t> EncodeRoleChanged(const RoleChanged& message) {
    if (!IsValidActorId(message.actorId) ||
        (message.role != StockRole::Host && message.role != StockRole::Client)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::RoleChanged));
    writer.U64(message.sessionId);
    writer.U16(message.actorId);
    writer.U8(static_cast<uint8_t>(message.role));
    return writer.Finish();
}

bool DecodeRoleChanged(const uint8_t* data, size_t size, RoleChanged& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint64_t sessionId = 0;
    uint16_t actorId = 0;
    uint8_t role = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::RoleChanged) ||
        !reader.U64(sessionId) || !reader.U16(actorId) || !reader.U8(role) || !reader.Finish() ||
        sessionId == 0 || !IsValidActorId(actorId) ||
        (role != static_cast<uint8_t>(StockRole::Host) && role != static_cast<uint8_t>(StockRole::Client))) {
        return false;
    }
    message.sessionId = sessionId;
    message.actorId = actorId;
    message.role = static_cast<StockRole>(role);
    return true;
}

namespace {
bool ValidCheckpointUpload(const CheckpointUpload& message) {
    return message.uploadId != 0 && message.totalSize != 0 && message.totalSize <= kMaxCheckpointUploadBytes &&
           !message.data.empty() && message.data.size() <= kMaxCheckpointUploadPieceBytes &&
           message.offset < message.totalSize && message.data.size() <= message.totalSize - message.offset &&
           (message.contentMask & ~0x7fffu) == 0;
}
} // namespace

std::vector<uint8_t> EncodeCheckpointUpload(const CheckpointUpload& message) {
    if (!ValidCheckpointUpload(message)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::CheckpointUpload));
    writer.U32(message.uploadId);
    writer.U32(message.contentMask);
    writer.U32(message.totalSize);
    writer.U32(message.offset);
    writer.U32(static_cast<uint32_t>(message.data.size()));
    writer.Bytes(message.data);
    return writer.Finish();
}

bool DecodeCheckpointUpload(const uint8_t* data, size_t size, CheckpointUpload& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint32_t length = 0;
    CheckpointUpload decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::CheckpointUpload) ||
        !reader.U32(decoded.uploadId) || !reader.U32(decoded.contentMask) || !reader.U32(decoded.totalSize) ||
        !reader.U32(decoded.offset) || !reader.U32(length) || length > kMaxCheckpointUploadPieceBytes ||
        !reader.Bytes(decoded.data, length) || !reader.Finish() || !ValidCheckpointUpload(decoded)) {
        return false;
    }
    message = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeCheckpointUploadAck(const CheckpointUploadAck& message) {
    if (message.uploadId == 0) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::CheckpointUploadAck));
    writer.U32(message.uploadId);
    writer.U8(message.saved ? 1 : 0);
    return writer.Finish();
}

bool DecodeCheckpointUploadAck(const uint8_t* data, size_t size, CheckpointUploadAck& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint32_t uploadId = 0;
    uint8_t saved = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::CheckpointUploadAck) ||
        !reader.U32(uploadId) || !reader.U8(saved) || !reader.Finish() || uploadId == 0 || saved > 1) {
        return false;
    }
    message.uploadId = uploadId;
    message.saved = saved == 1;
    return true;
}

bool IsScriptEventName(const std::string& name) {
    const size_t colon = name.find(':');
    if (name.size() > kMaxEventNameBytes || colon == std::string::npos || colon == 0 || colon + 1 == name.size()) {
        return false;
    }
    for (size_t i = 0; i < name.size(); ++i) {
        const char ch = name[i];
        const bool word = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
        const bool resourcePunct = i < colon && (ch == '-' || ch == '.');
        if (i != colon && !word && !resourcePunct) {
            return false;
        }
    }
    return true;
}

std::vector<uint8_t> EncodeScriptEvent(const ScriptEvent& message) {
    if (message.actorId > kMaxActorId || !IsScriptEventName(message.name)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ScriptEvent));
    writer.U16(message.actorId);
    writer.String(message.name);
    std::vector<uint8_t> bytes = writer.Finish();
    if (!AppendScriptArgs(message.args, bytes)) {
        return {};
    }
    return bytes;
}

bool DecodeScriptEvent(const uint8_t* data, size_t size, ScriptEvent& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    ScriptEvent decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::ScriptEvent) || !reader.U16(decoded.actorId) ||
        decoded.actorId > kMaxActorId || !reader.String(decoded.name, kMaxEventNameBytes) ||
        !IsScriptEventName(decoded.name)) {
        return false;
    }
    size_t offset = 1 + 2 + 2 + decoded.name.size();
    if (!ReadScriptArgs(data, size, offset, decoded.args) || offset != size) {
        return false;
    }
    message = std::move(decoded);
    return true;
}

namespace {
bool ValidStateBagChange(const StateBagChange& message) {
    if (message.bag > kMaxActorId || message.key.size() > kMaxStateKeyBytes) {
        return false;
    }
    if (message.key.empty()) {
        return !message.present;
    }
    for (const char ch : message.key) {
        if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) {
            return false;
        }
    }
    return true;
}
} // namespace

std::vector<uint8_t> EncodeStateBagChange(const StateBagChange& message) {
    if (!ValidStateBagChange(message)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::StateBagChange));
    writer.U16(message.bag);
    writer.String(message.key);
    writer.U8(message.present ? 1 : 0);
    std::vector<uint8_t> bytes = writer.Finish();
    if (message.present && !AppendScriptArgs({message.value}, bytes)) {
        return {};
    }
    return bytes;
}

bool DecodeStateBagChange(const uint8_t* data, size_t size, StateBagChange& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint8_t present = 0;
    StateBagChange decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::StateBagChange) || !reader.U16(decoded.bag) ||
        !reader.String(decoded.key, kMaxStateKeyBytes) || !reader.U8(present) || present > 1) {
        return false;
    }
    decoded.present = present == 1;
    size_t offset = 1 + 2 + 2 + decoded.key.size() + 1;
    if (decoded.present) {
        std::vector<ScriptValue> values;
        if (!ReadScriptArgs(data, size, offset, values) || values.size() != 1 ||
            values[0].type == ScriptValueType::Nil) {
            return false;
        }
        decoded.value = std::move(values[0]);
    }
    if (offset != size || !ValidStateBagChange(decoded)) {
        return false;
    }
    message = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeSessionReady(const SessionReady& message) {
    if (!IsValidActorId(message.actorId)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SessionReady));
    writer.U64(message.sessionId);
    writer.U16(message.actorId);
    writer.U64(message.transferId);
    return writer.Finish();
}

bool DecodeSessionReady(const uint8_t* data, size_t size, SessionReady& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint64_t sessionId = 0;
    uint16_t actorId = 0;
    uint64_t transferId = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::SessionReady) ||
        !reader.U64(sessionId) || !reader.U16(actorId) || !reader.U64(transferId) || !reader.Finish() ||
        !IsValidActorId(actorId)) {
        return false;
    }
    message.sessionId = sessionId;
    message.actorId = actorId;
    message.transferId = transferId;
    return true;
}

std::vector<uint8_t> EncodeSnapshotControl(const SnapshotControl& message) {
    if (!IsValidActorId(message.actorId) || !IsValidSnapshotPhase(static_cast<uint8_t>(message.phase)) ||
        !IsValidDisconnectReason(static_cast<uint16_t>(message.reason))) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SnapshotControl));
    writer.U64(message.transferId);
    writer.U16(message.actorId);
    writer.U8(static_cast<uint8_t>(message.phase));
    writer.U64(message.sequence);
    writer.U32(static_cast<uint32_t>(message.previousSpeed));
    writer.U64(message.compressedSize);
    WriteDigest(writer, message.digest);
    writer.U16(static_cast<uint16_t>(message.reason));
    writer.U64(message.gameplaySequence);
    return writer.Finish();
}

bool DecodeSnapshotControl(const uint8_t* data, size_t size, SnapshotControl& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint64_t transferId = 0;
    uint16_t actorId = 0;
    uint8_t phase = 0;
    uint64_t sequence = 0;
    uint32_t previousSpeed = 0;
    uint64_t compressedSize = 0;
    Sha256Digest digest{};
    uint16_t reason = 0;
    uint64_t gameplaySequence = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::SnapshotControl) ||
        !reader.U64(transferId) || !reader.U16(actorId) || !reader.U8(phase) ||
        !IsValidSnapshotPhase(phase) || !reader.U64(sequence) || !reader.U32(previousSpeed) ||
        !reader.U64(compressedSize) || !ReadDigest(reader, digest) || !reader.U16(reason) ||
        !reader.U64(gameplaySequence) ||
        !reader.Finish() || !IsValidActorId(actorId) || !IsValidDisconnectReason(reason)) {
        return false;
    }
    message.transferId = transferId;
    message.actorId = actorId;
    message.phase = static_cast<SnapshotPhase>(phase);
    message.sequence = sequence;
    message.previousSpeed = static_cast<int32_t>(previousSpeed);
    message.compressedSize = compressedSize;
    message.digest = digest;
    message.reason = static_cast<DisconnectReason>(reason);
    message.gameplaySequence = gameplaySequence;
    return true;
}

std::vector<uint8_t> EncodeSnapshotData(const SnapshotData& message) {
    if (message.transferId == 0 || message.chunkCount == 0 ||
        message.chunkCount > kSnapshotMaxChunksEnvelope || message.chunkIndex >= message.chunkCount ||
        message.payload.empty() || message.payload.size() > kMaxStockPayloadBytes) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SnapshotData));
    writer.U64(message.transferId);
    writer.U32(message.chunkIndex);
    writer.U32(message.chunkCount);
    writer.U32(static_cast<uint32_t>(message.payload.size()));
    writer.Bytes(message.payload);
    return writer.Finish();
}

bool DecodeSnapshotData(const uint8_t* data, size_t size, SnapshotData& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint64_t transferId = 0;
    uint32_t chunkIndex = 0;
    uint32_t chunkCount = 0;
    uint32_t payloadSize = 0;
    std::vector<uint8_t> payload;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::SnapshotData) ||
        !reader.U64(transferId) || transferId == 0 || !reader.U32(chunkIndex) ||
        !reader.U32(chunkCount) || chunkCount == 0 || chunkCount > kSnapshotMaxChunksEnvelope ||
        chunkIndex >= chunkCount || !reader.U32(payloadSize) ||
        payloadSize > kMaxStockPayloadBytes || !reader.Bytes(payload, payloadSize) ||
        !reader.Finish() || payload.empty()) {
        return false;
    }
    message.transferId = transferId;
    message.chunkIndex = chunkIndex;
    message.chunkCount = chunkCount;
    message.payload = std::move(payload);
    return true;
}

std::vector<uint8_t> EncodeResourceManifest(const ResourceManifest& message) {
    if (message.resources.size() > kMaxResourcesPerManifest) {
        return {};
    }
    uint64_t totalClientBytes = 0;
    uint64_t totalUiBytes = 0;
    for (const ResourceEntry& entry : message.resources) {
        if (entry.name.size() > kMaxResourceNameBytes || entry.clientSize > kMaxResourceEntryBytes ||
            entry.clientSize > kMaxResourceTotalClientBytes - totalClientBytes ||
            entry.uiSize > kMaxResourceUiBytes || entry.uiSize > kMaxResourceTotalUiBytes - totalUiBytes) {
            return {};
        }
        totalClientBytes += entry.clientSize;
        totalUiBytes += entry.uiSize;
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ResourceManifest));
    WriteDigest(writer, message.setHash);
    writer.U16(static_cast<uint16_t>(message.resources.size()));
    for (const ResourceEntry& entry : message.resources) {
        writer.String(entry.name);
        writer.U32(entry.version);
        writer.U32(entry.clientSize);
        WriteDigest(writer, entry.clientHash);
        WriteDigest(writer, entry.configHash);
        writer.U32(entry.uiSize);
        WriteDigest(writer, entry.uiHash);
    }
    return writer.Finish();
}

bool DecodeResourceManifest(const uint8_t* data, size_t size, ResourceManifest& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    Sha256Digest setHash{};
    uint16_t count = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::ResourceManifest) ||
        !ReadDigest(reader, setHash) || !reader.U16(count) || count > kMaxResourcesPerManifest) {
        return false;
    }
    std::vector<ResourceEntry> resources;
    resources.reserve(count);
    uint64_t totalClientBytes = 0;
    uint64_t totalUiBytes = 0;
    for (uint16_t i = 0; i < count; ++i) {
        ResourceEntry entry;
        if (!reader.String(entry.name, kMaxResourceNameBytes) || !reader.U32(entry.version) ||
            !reader.U32(entry.clientSize)) {
            return false;
        }
        if (entry.clientSize > kMaxResourceTotalClientBytes - totalClientBytes ||
            entry.clientSize > kMaxResourceEntryBytes) {
            return false;
        }
        totalClientBytes += entry.clientSize;
        if (!ReadDigest(reader, entry.clientHash) || !ReadDigest(reader, entry.configHash) ||
            !reader.U32(entry.uiSize) || entry.uiSize > kMaxResourceUiBytes ||
            entry.uiSize > kMaxResourceTotalUiBytes - totalUiBytes || !ReadDigest(reader, entry.uiHash)) {
            return false;
        }
        totalUiBytes += entry.uiSize;
        resources.push_back(std::move(entry));
    }
    if (!reader.Finish()) {
        return false;
    }
    message.setHash = setHash;
    message.resources = std::move(resources);
    return true;
}

uint32_t ResourcePartLimit(ResourcePart part) {
    return part == ResourcePart::Ui ? kMaxResourceUiBytes : kMaxResourceChunkTotalBytes;
}

std::vector<uint8_t> EncodeResourceChunk(const ResourceChunk& message) {
    if (message.name.size() > kMaxResourceNameBytes || message.data.size() > kMaxResourceChunkBytes ||
        message.totalSize > ResourcePartLimit(message.part) || message.offset > message.totalSize) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ResourceChunk));
    WriteDigest(writer, message.setHash);
    writer.String(message.name);
    writer.U8(static_cast<uint8_t>(message.part));
    writer.U32(message.offset);
    writer.U32(message.totalSize);
    writer.U32(static_cast<uint32_t>(message.data.size()));
    writer.Bytes(message.data);
    return writer.Finish();
}

bool DecodeResourceChunk(const uint8_t* data, size_t size, ResourceChunk& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    Sha256Digest setHash{};
    std::string name;
    uint32_t offset = 0;
    uint32_t totalSize = 0;
    uint32_t dataSize = 0;
    uint8_t part = 0;
    std::vector<uint8_t> chunkData;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::ResourceChunk) ||
        !ReadDigest(reader, setHash) || !reader.String(name, kMaxResourceNameBytes) || !reader.U8(part) ||
        part > static_cast<uint8_t>(ResourcePart::Ui) || !reader.U32(offset) || !reader.U32(totalSize) ||
        totalSize > ResourcePartLimit(static_cast<ResourcePart>(part)) ||
        offset > totalSize || !reader.U32(dataSize) || dataSize > kMaxResourceChunkBytes ||
        !reader.Bytes(chunkData, dataSize) || !reader.Finish()) {
        return false;
    }
    message.setHash = setHash;
    message.name = std::move(name);
    message.part = static_cast<ResourcePart>(part);
    message.offset = offset;
    message.totalSize = totalSize;
    message.data = std::move(chunkData);
    return true;
}

std::vector<uint8_t> EncodeResourceReady(const ResourceReady& message) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ResourceReady));
    WriteDigest(writer, message.setHash);
    return writer.Finish();
}

bool DecodeResourceReady(const uint8_t* data, size_t size, ResourceReady& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    Sha256Digest setHash{};
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::ResourceReady) ||
        !ReadDigest(reader, setHash) || !reader.Finish()) {
        return false;
    }
    message.setHash = setHash;
    return true;
}

std::vector<uint8_t> EncodeResourceEvent(const ResourceEvent& message) {
    if (message.resource.size() > kMaxResourceNameBytes || message.name.size() > kMaxEventNameBytes ||
        !IsValidResourceEventKind(static_cast<uint8_t>(message.kind))) {
        return {};
    }
    std::vector<uint8_t> valueBytes;
    if (!EncodeScriptValue(message.value, valueBytes)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ResourceEvent));
    writer.String(message.resource);
    writer.U8(static_cast<uint8_t>(message.kind));
    writer.String(message.name);
    writer.U32(static_cast<uint32_t>(valueBytes.size()));
    writer.Bytes(valueBytes);
    return writer.Finish();
}

bool DecodeResourceEvent(const uint8_t* data, size_t size, ResourceEvent& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    std::string resource;
    uint8_t kind = 0;
    std::string name;
    uint32_t valueSize = 0;
    std::vector<uint8_t> valueBytes;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::ResourceEvent) ||
        !reader.String(resource, kMaxResourceNameBytes) || !reader.U8(kind) ||
        !IsValidResourceEventKind(kind) || !reader.String(name, kMaxEventNameBytes) ||
        !reader.U32(valueSize) || valueSize > kMaxScriptValueBytes ||
        !reader.Bytes(valueBytes, valueSize) || !reader.Finish()) {
        return false;
    }
    ScriptValue value;
    if (!DecodeScriptValue(valueBytes.data(), valueBytes.size(), value)) {
        return false;
    }
    message.resource = std::move(resource);
    message.kind = static_cast<ResourceEventKind>(kind);
    message.name = std::move(name);
    message.value = std::move(value);
    return true;
}

void StreamDigest::Add(const uint8_t* data, size_t size) {
    const uint64_t message = HashBytes(data, size);
    for (uint32_t shift = 0; shift < 64; shift += 8) {
        digest ^= static_cast<uint8_t>(message >> shift);
        digest *= 1099511628211ull;
    }
    ++count;
}

std::vector<uint8_t> EncodeSyncProbe(const SyncProbe& message) {
    if (message.probeId == 0) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SyncProbe));
    writer.U32(message.probeId);
    writer.U64(message.gameplayCount);
    writer.U64(message.gameplayDigest);
    return writer.Finish();
}

bool DecodeSyncProbe(const uint8_t* data, size_t size, SyncProbe& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    SyncProbe decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::SyncProbe) ||
        !reader.U32(decoded.probeId) || decoded.probeId == 0 || !reader.U64(decoded.gameplayCount) ||
        !reader.U64(decoded.gameplayDigest) || !reader.Finish()) {
        return false;
    }
    message = decoded;
    return true;
}

// Values are strictly ascending by nonzero key, so every report has exactly
// one encoding.
static bool ValidSyncValues(const std::vector<SyncValue>& values) {
    if (values.size() > kMaxSyncValues) {
        return false;
    }
    uint16_t previous = 0;
    for (const auto& value : values) {
        if (value.key <= previous) {
            return false;
        }
        previous = value.key;
    }
    return true;
}

std::vector<uint8_t> EncodeSyncReport(const SyncReport& message) {
    if (!ValidSyncValues(message.values) || message.stockError.size() > kMaxSyncErrorBytes) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SyncReport));
    writer.U32(message.probeId);
    writer.U64(message.gameplayCount);
    writer.U64(message.gameplayDigest);
    writer.U8(static_cast<uint8_t>(message.values.size()));
    for (const auto& value : message.values) {
        writer.U16(value.key);
        writer.U64(static_cast<uint64_t>(value.value));
    }
    writer.String(message.stockError);
    return writer.Finish();
}

bool DecodeSyncReport(const uint8_t* data, size_t size, SyncReport& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint8_t valueCount = 0;
    SyncReport decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::SyncReport) ||
        !reader.U32(decoded.probeId) || !reader.U64(decoded.gameplayCount) ||
        !reader.U64(decoded.gameplayDigest) || !reader.U8(valueCount) || valueCount > kMaxSyncValues) {
        return false;
    }
    for (uint8_t i = 0; i < valueCount; ++i) {
        SyncValue value;
        uint64_t raw = 0;
        if (!reader.U16(value.key) || !reader.U64(raw)) {
            return false;
        }
        value.value = static_cast<int64_t>(raw);
        decoded.values.push_back(value);
    }
    if (!reader.String(decoded.stockError, kMaxSyncErrorBytes) || !reader.Finish() ||
        !ValidSyncValues(decoded.values)) {
        return false;
    }
    message = std::move(decoded);
    return true;
}


static bool ValidPresence(const Presence& message) {
    if (message.change > PresenceChange::Left || message.players.size() > kMaxActorId) {
        return false;
    }
    if ((message.change == PresenceChange::Roster) != (message.actorId == 0)) {
        return false;
    }
    if (message.change != PresenceChange::Roster && !IsValidActorId(message.actorId)) {
        return false;
    }
    if (!IsValidDisconnectReason(static_cast<uint16_t>(message.reason)) ||
        (message.change != PresenceChange::Left && message.reason != DisconnectReason::None)) {
        return false;
    }
    uint16_t previous = 0;
    bool subjectListed = false;
    for (const PresencePlayer& player : message.players) {
        if (!IsValidActorId(player.actorId) || player.actorId <= previous ||
            (player.role != StockRole::Host && player.role != StockRole::Client) || player.name.empty() ||
            player.name.size() > kMaxPlayerNameBytes || CleanPlayerName(player.name) != player.name) {
            return false;
        }
        previous = player.actorId;
        subjectListed = subjectListed || player.actorId == message.actorId;
    }
    switch (message.change) {
    case PresenceChange::Joined:
    case PresenceChange::Ready:
        return subjectListed;
    case PresenceChange::Left:
        return !subjectListed;
    default:
        return true;
    }
}

std::vector<uint8_t> EncodePresence(const Presence& message) {
    if (!ValidPresence(message)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::Presence));
    writer.U8(static_cast<uint8_t>(message.change));
    writer.U16(message.actorId);
    writer.U16(static_cast<uint16_t>(message.reason));
    writer.U8(static_cast<uint8_t>(message.players.size()));
    for (const PresencePlayer& player : message.players) {
        writer.U16(player.actorId);
        writer.U8(static_cast<uint8_t>(player.role));
        writer.U8(player.ready ? 1 : 0);
        writer.String(player.name);
    }
    return writer.Finish();
}

bool DecodePresence(const uint8_t* data, size_t size, Presence& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint8_t change = 0;
    uint16_t reason = 0;
    uint8_t count = 0;
    Presence decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::Presence) || !reader.U8(change) ||
        change > static_cast<uint8_t>(PresenceChange::Left) || !reader.U16(decoded.actorId) || !reader.U16(reason) ||
        !IsValidDisconnectReason(reason) || !reader.U8(count) || count > kMaxActorId) {
        return false;
    }
    decoded.change = static_cast<PresenceChange>(change);
    decoded.reason = static_cast<DisconnectReason>(reason);
    for (uint8_t i = 0; i < count; ++i) {
        PresencePlayer player;
        uint8_t role = 0;
        uint8_t ready = 0;
        if (!reader.U16(player.actorId) || !reader.U8(role) || role > static_cast<uint8_t>(StockRole::Client) ||
            !reader.U8(ready) || ready > 1 || !reader.String(player.name, kMaxPlayerNameBytes)) {
            return false;
        }
        player.role = static_cast<StockRole>(role);
        player.ready = ready == 1;
        decoded.players.push_back(std::move(player));
    }
    if (!reader.Finish() || !ValidPresence(decoded)) {
        return false;
    }
    message = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeChat(const Chat& message) {
    if (message.actorId > kMaxActorId || !ValidChatText(message.text)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::Chat));
    writer.U16(message.actorId);
    writer.String(message.text);
    return writer.Finish();
}

std::string RoomSpeedChoices() {
    return "0 (paused), 1, 2 or " + std::to_string(kFastestSpeed);
}

std::vector<uint8_t> EncodeSpeedStatus(const SpeedStatus& message) {
    if (!IsRoomSpeed(message.speed)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SpeedStatus));
    writer.U8(static_cast<uint8_t>(message.speed));
    writer.U8(message.mayChange ? 1 : 0);
    return writer.Finish();
}

bool DecodeSpeedStatus(const uint8_t* data, size_t size, SpeedStatus& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint8_t speed = 0;
    uint8_t mayChange = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::SpeedStatus) || !reader.U8(speed) ||
        !IsRoomSpeed(speed) || !reader.U8(mayChange) || mayChange > 1 || !reader.Finish()) {
        return false;
    }
    message.speed = speed;
    message.mayChange = mayChange == 1;
    return true;
}

bool DecodeChat(const uint8_t* data, size_t size, Chat& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    Chat decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::Chat) || !reader.U16(decoded.actorId) ||
        decoded.actorId > kMaxActorId || !reader.String(decoded.text, kMaxChatBytes) || !reader.Finish() ||
        !ValidChatText(decoded.text)) {
        return false;
    }
    message = std::move(decoded);
    return true;
}

namespace {

char AsciiLower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string LowerAscii(std::string_view text) {
    std::string lower(text);
    for (char& c : lower) {
        c = AsciiLower(c);
    }
    return lower;
}

bool IsReservedDeviceName(std::string_view component) {
    const std::string stem = LowerAscii(component.substr(0, component.find('.')));
    static constexpr const char* kReserved[] = {"con",  "prn",  "aux",  "nul",  "com1", "com2", "com3", "com4",
                                                "com5", "com6", "com7", "com8", "com9", "lpt1", "lpt2", "lpt3",
                                                "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
    for (const char* reserved : kReserved) {
        if (stem == reserved) {
            return true;
        }
    }
    return false;
}

bool IsValidModComponent(std::string_view component, bool allowComma) {
    if (component.empty() || component.size() > kMaxModNameBytes || component == "." || component == "..") {
        return false;
    }
    for (const char c : component) {
        if (c < 0x20 || c > 0x7E || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|' || (c == ',' && !allowComma)) {
            return false;
        }
    }
    if (component.front() == ' ' || component.back() == ' ' || component.back() == '.') {
        return false;
    }
    return !IsReservedDeviceName(component);
}

bool IsPrintableDetail(std::string_view text) {
    for (const char c : text) {
        if (c < 0x20 || c > 0x7E) {
            return false;
        }
    }
    return true;
}

bool IsValidModManifest(const ModManifest& manifest) {
    if (manifest.mods.size() > kMaxMods) {
        return false;
    }
    std::vector<std::string> names;
    std::vector<std::string> gameNames;
    size_t files = 0;
    uint64_t bytes = 0;
    for (const ModEntry& mod : manifest.mods) {
        if (!IsValidModName(mod.name) || !IsValidModGameName(mod.gameName) ||
            (!mod.workshopUrl.empty() && !IsValidWorkshopUrl(mod.workshopUrl))) {
            return false;
        }
        const std::string lower = LowerAscii(mod.name);
        const std::string lowerGame = LowerAscii(mod.gameName);
        if (std::find(names.begin(), names.end(), lower) != names.end() ||
            std::find(gameNames.begin(), gameNames.end(), lowerGame) != gameNames.end()) {
            return false;
        }
        names.push_back(lower);
        gameNames.push_back(lowerGame);
        if (mod.files.size() > kMaxModFiles - files) {
            return false;
        }
        files += mod.files.size();
        std::vector<std::string> paths;
        paths.reserve(mod.files.size());
        for (const ModFile& file : mod.files) {
            if (!IsValidModPath(file.path) || file.size > kMaxModFileBytes || file.size > kMaxModSetBytes - bytes) {
                return false;
            }
            bytes += file.size;
            paths.push_back(LowerAscii(file.path));
        }
        std::sort(paths.begin(), paths.end());
        if (std::adjacent_find(paths.begin(), paths.end()) != paths.end()) {
            return false;
        }
    }
    return true;
}

} // namespace

bool IsValidModName(std::string_view name) {
    return IsValidModComponent(name, false);
}

bool IsValidModGameName(std::string_view name) {
    if (name.empty() || name.size() > kMaxModGameNameBytes || name.front() == ' ' || name.back() == ' ') {
        return false;
    }
    for (const char c : name) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F || c == ',' || c == '"') {
            return false;
        }
    }
    return true;
}

bool IsValidWorkshopUrl(std::string_view url) {
    constexpr std::string_view kPrefix = "https://cdn.steamusercontent.com/ugc/";
    if (url.size() <= kPrefix.size() || url.size() > kMaxWorkshopUrlBytes || url.substr(0, kPrefix.size()) != kPrefix) {
        return false;
    }
    for (const char c : url.substr(kPrefix.size())) {
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '/')) {
            return false;
        }
    }
    return true;
}

bool IsValidModPath(std::string_view path) {
    if (path.empty() || path.size() > kMaxModPathBytes) {
        return false;
    }
    size_t start = 0;
    while (true) {
        const size_t slash = path.find('/', start);
        const std::string_view component =
            path.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (!IsValidModComponent(component, true)) {
            return false;
        }
        if (slash == std::string_view::npos) {
            return true;
        }
        start = slash + 1;
    }
}

std::vector<uint8_t> EncodeModManifestBody(const ModManifest& manifest) {
    if (!IsValidModManifest(manifest)) {
        return {};
    }
    Writer writer;
    writer.U16(static_cast<uint16_t>(manifest.mods.size()));
    for (const ModEntry& mod : manifest.mods) {
        writer.String(mod.name);
        writer.String(mod.gameName);
        writer.String(mod.workshopUrl);
        writer.U16(static_cast<uint16_t>(mod.files.size()));
        for (const ModFile& file : mod.files) {
            writer.String(file.path);
            writer.U64(file.size);
            WriteDigest(writer, file.hash);
        }
    }
    std::vector<uint8_t> body = writer.Finish();
    if (body.size() > kMaxModManifestBytes) {
        return {};
    }
    return body;
}

bool DecodeModManifestBody(const uint8_t* data, size_t size, ModManifest& manifest) {
    if (size > kMaxModManifestBytes) {
        return false;
    }
    Reader reader(data, size);
    uint16_t modCount = 0;
    if (!reader.U16(modCount) || modCount > kMaxMods) {
        return false;
    }
    ModManifest decoded;
    decoded.mods.reserve(modCount);
    for (uint16_t m = 0; m < modCount; ++m) {
        ModEntry mod;
        uint16_t fileCount = 0;
        if (!reader.String(mod.name, kMaxModNameBytes) || !reader.String(mod.gameName, kMaxModGameNameBytes) ||
            !reader.String(mod.workshopUrl, kMaxWorkshopUrlBytes) || !reader.U16(fileCount) ||
            fileCount > kMaxModFiles) {
            return false;
        }
        mod.files.reserve(fileCount);
        for (uint16_t f = 0; f < fileCount; ++f) {
            ModFile file;
            if (!reader.String(file.path, kMaxModPathBytes) || !reader.U64(file.size) ||
                !ReadDigest(reader, file.hash)) {
                return false;
            }
            mod.files.push_back(std::move(file));
        }
        decoded.mods.push_back(std::move(mod));
    }
    if (!reader.Finish() || !IsValidModManifest(decoded)) {
        return false;
    }
    manifest = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeModManifestChunk(const ModManifestChunk& message) {
    if (message.totalSize > kMaxModManifestBytes || message.data.size() > kMaxModChunkBytes ||
        message.offset > message.totalSize || message.data.size() > message.totalSize - message.offset ||
        (message.data.empty() && message.totalSize != 0)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ModManifestChunk));
    WriteDigest(writer, message.setHash);
    writer.U32(message.offset);
    writer.U32(message.totalSize);
    writer.U32(static_cast<uint32_t>(message.data.size()));
    writer.Bytes(message.data);
    return writer.Finish();
}

bool DecodeModManifestChunk(const uint8_t* data, size_t size, ModManifestChunk& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    ModManifestChunk decoded;
    uint32_t dataSize = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::ModManifestChunk) ||
        !ReadDigest(reader, decoded.setHash) || !reader.U32(decoded.offset) || !reader.U32(decoded.totalSize) ||
        decoded.totalSize > kMaxModManifestBytes || decoded.offset > decoded.totalSize || !reader.U32(dataSize) ||
        dataSize > kMaxModChunkBytes || dataSize > decoded.totalSize - decoded.offset ||
        (dataSize == 0 && decoded.totalSize != 0) || !reader.Bytes(decoded.data, dataSize) || !reader.Finish()) {
        return false;
    }
    message = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeModFileRequest(const ModFileRequest& message) {
    if (message.files.empty() || message.files.size() > kMaxModFileRequestHashes) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ModFileRequest));
    WriteDigest(writer, message.setHash);
    writer.U16(static_cast<uint16_t>(message.files.size()));
    for (const Sha256Digest& file : message.files) {
        WriteDigest(writer, file);
    }
    return writer.Finish();
}

bool DecodeModFileRequest(const uint8_t* data, size_t size, ModFileRequest& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    ModFileRequest decoded;
    uint16_t count = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::ModFileRequest) ||
        !ReadDigest(reader, decoded.setHash) || !reader.U16(count) || count == 0 ||
        count > kMaxModFileRequestHashes) {
        return false;
    }
    decoded.files.resize(count);
    for (Sha256Digest& file : decoded.files) {
        if (!ReadDigest(reader, file)) {
            return false;
        }
    }
    if (!reader.Finish()) {
        return false;
    }
    message = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeModFileChunk(const ModFileChunk& message) {
    if (message.totalSize > kMaxModFileBytes || message.data.size() > kMaxModChunkBytes ||
        message.offset > message.totalSize || message.data.size() > message.totalSize - message.offset ||
        (message.data.empty() && message.totalSize != 0)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ModFileChunk));
    WriteDigest(writer, message.file);
    writer.U64(message.offset);
    writer.U64(message.totalSize);
    writer.U32(static_cast<uint32_t>(message.data.size()));
    writer.Bytes(message.data);
    return writer.Finish();
}

bool DecodeModFileChunk(const uint8_t* data, size_t size, ModFileChunk& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    ModFileChunk decoded;
    uint32_t dataSize = 0;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::ModFileChunk) ||
        !ReadDigest(reader, decoded.file) || !reader.U64(decoded.offset) || !reader.U64(decoded.totalSize) ||
        decoded.totalSize > kMaxModFileBytes || decoded.offset > decoded.totalSize || !reader.U32(dataSize) ||
        dataSize > kMaxModChunkBytes || dataSize > decoded.totalSize - decoded.offset ||
        (dataSize == 0 && decoded.totalSize != 0) || !reader.Bytes(decoded.data, dataSize) || !reader.Finish()) {
        return false;
    }
    message = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeModsInstalled(const ModsInstalled& message) {
    if (static_cast<uint8_t>(message.status) > static_cast<uint8_t>(ModsStatus::Failed) ||
        message.detail.size() > kMaxModStatusDetailBytes || !IsPrintableDetail(message.detail)) {
        return {};
    }
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ModsInstalled));
    WriteDigest(writer, message.setHash);
    writer.U8(static_cast<uint8_t>(message.status));
    writer.String(message.detail);
    return writer.Finish();
}

bool DecodeModsInstalled(const uint8_t* data, size_t size, ModsInstalled& message) {
    Reader reader(data, size);
    uint8_t type = 0;
    uint8_t status = 0;
    ModsInstalled decoded;
    if (!reader.U8(type) || type != static_cast<uint8_t>(MessageType::ModsInstalled) ||
        !ReadDigest(reader, decoded.setHash) || !reader.U8(status) ||
        status > static_cast<uint8_t>(ModsStatus::Failed) ||
        !reader.String(decoded.detail, kMaxModStatusDetailBytes) || !reader.Finish() ||
        !IsPrintableDetail(decoded.detail)) {
        return false;
    }
    decoded.status = static_cast<ModsStatus>(status);
    message = std::move(decoded);
    return true;
}

}
