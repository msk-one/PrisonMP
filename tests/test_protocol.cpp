#include "prisonmp/mod_sync.h"
#include "prisonmp/protocol.h"
#include "prisonmp/script_value.h"
#include "prisonmp/stock_rpc_policy.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::DisconnectReason;
using prisonmp::MessageType;
using prisonmp::ResourceChunk;
using prisonmp::ResourceEntry;
using prisonmp::ResourceEvent;
using prisonmp::ResourceEventKind;
using prisonmp::ResourceManifest;
using prisonmp::ResourceReady;
using prisonmp::ScriptValue;
using prisonmp::ScriptValueType;
using prisonmp::SessionAccepted;
using prisonmp::SessionEnded;
using prisonmp::SessionReady;
using prisonmp::SessionRequest;
using prisonmp::Sha256Digest;
using prisonmp::SnapshotControl;
using prisonmp::SnapshotData;
using prisonmp::SnapshotPhase;
using prisonmp::StockEvent;
using prisonmp::StockRole;
using prisonmp::Writer;
using prisonmp::kMaxStockPayloadBytes;

const Sha256Digest kZeroDigest{};
const std::string kName63(63, 'n');
const std::string kName64(64, 'n');

template <typename Message, typename Decode>
void ExpectReject(const std::vector<uint8_t>& bytes, Decode decode) {
    Message output;
    Check(!decode(bytes.data(), bytes.size(), output));
}

template <typename Message, typename Decode>
void ExpectMalformedFraming(const std::vector<uint8_t>& bytes, Decode decode, bool grows = false) {
    ExpectReject<Message>(std::vector<uint8_t>(), decode);
    ExpectReject<Message>(std::vector<uint8_t>(bytes.begin(), bytes.begin() + 1), decode);
    ExpectReject<Message>(std::vector<uint8_t>(bytes.begin(), bytes.end() - 1), decode);
    std::vector<uint8_t> trailing = bytes;
    trailing.resize(bytes.size() + (grows ? prisonmp::kMaxAddedFieldBytes + 1 : 1), 0);
    ExpectReject<Message>(trailing, decode);
    std::vector<uint8_t> wrongType = bytes;
    wrongType[0] = static_cast<uint8_t>(MessageType::Hello);
    ExpectReject<Message>(wrongType, decode);
}

std::vector<uint8_t> BuildSessionRequestBytes(uint8_t role) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SessionRequest));
    writer.U8(role);
    writer.U32(77);
    writer.U16(1);
    writer.Bytes(kZeroDigest.data(), kZeroDigest.size());
    writer.U64(99);
    writer.Bytes(kZeroDigest.data(), kZeroDigest.size());
    writer.Bytes(kZeroDigest.data(), kZeroDigest.size());
    writer.U64(0);
    return writer.Finish();
}

std::vector<uint8_t> BuildSessionAcceptedBytes(uint16_t actorId) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SessionAccepted));
    writer.U64(41);
    writer.U32(77);
    writer.U16(actorId);
    writer.U8(static_cast<uint8_t>(StockRole::Client));
    writer.U64(99);
    writer.Bytes(kZeroDigest.data(), kZeroDigest.size());
    return writer.Finish();
}

std::vector<uint8_t> BuildSessionEndedBytes(uint16_t actorId, uint16_t reason) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SessionEnded));
    writer.U64(41);
    writer.U16(actorId);
    writer.U16(reason);
    return writer.Finish();
}

std::vector<uint8_t> BuildSessionReadyBytes(uint16_t actorId) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SessionReady));
    writer.U64(41);
    writer.U16(actorId);
    writer.U64(7);
    return writer.Finish();
}

std::vector<uint8_t> BuildSnapshotControlBytes(uint16_t actorId, uint8_t phase, uint16_t reason) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::SnapshotControl));
    writer.U64(7);
    writer.U16(actorId);
    writer.U8(phase);
    writer.U64(3);
    writer.U32(static_cast<uint32_t>(-2));
    writer.U64(11);
    writer.Bytes(kZeroDigest.data(), kZeroDigest.size());
    writer.U16(reason);
    writer.U64(13); // gameplay barrier sequence
    return writer.Finish();
}

std::vector<uint8_t> BuildResourceManifestBytes(uint16_t count, uint32_t clientSize) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ResourceManifest));
    writer.Bytes(kZeroDigest.data(), kZeroDigest.size());
    writer.U16(count);
    for (uint16_t i = 0; i < count; ++i) {
        writer.String("r");
        writer.U32(1);
        writer.U32(clientSize);
        writer.Bytes(kZeroDigest.data(), kZeroDigest.size());
        writer.Bytes(kZeroDigest.data(), kZeroDigest.size());
    }
    return writer.Finish();
}

std::vector<uint8_t> BuildResourceChunkBytes(const std::string& name, uint32_t offset,
                                             uint32_t totalSize, uint32_t dataSize) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ResourceChunk));
    writer.Bytes(kZeroDigest.data(), kZeroDigest.size());
    writer.String(name);
    writer.U32(offset);
    writer.U32(totalSize);
    writer.U32(dataSize);
    writer.Bytes(std::vector<uint8_t>(dataSize, 0xab));
    return writer.Finish();
}

std::vector<uint8_t> BuildScriptValueBlob(uint8_t type) {
    Writer writer;
    writer.U8(type);
    writer.U8(1);
    return writer.Finish();
}

std::vector<uint8_t> BuildResourceEventBytes(const std::string& resource, uint8_t kind,
                                             const std::string& name,
                                             const std::vector<uint8_t>& blob) {
    Writer writer;
    writer.U8(static_cast<uint8_t>(MessageType::ResourceEvent));
    writer.String(resource);
    writer.U8(kind);
    writer.String(name);
    writer.U32(static_cast<uint32_t>(blob.size()));
    writer.Bytes(blob);
    return writer.Finish();
}

} // namespace

PRISONMP_TEST(protocol_role_changed_round_trip) {
    prisonmp::RoleChanged role;
    role.sessionId = 7;
    role.actorId = 1;
    role.role = prisonmp::StockRole::Host;
    const std::vector<uint8_t> encoded = prisonmp::EncodeRoleChanged(role);
    Check(encoded.size() == 12 && encoded[0] == 23);
    prisonmp::RoleChanged decoded;
    Check(prisonmp::DecodeRoleChanged(encoded.data(), encoded.size(), decoded));
    Check(decoded.sessionId == 7 && decoded.actorId == 1 && decoded.role == prisonmp::StockRole::Host);
    Check(!prisonmp::DecodeRoleChanged(encoded.data(), encoded.size() - 1, decoded));
    std::vector<uint8_t> bad = encoded;
    bad[11] = 0;
    Check(!prisonmp::DecodeRoleChanged(bad.data(), bad.size(), decoded));
    bad = encoded;
    bad[9] = 9;
    Check(!prisonmp::DecodeRoleChanged(bad.data(), bad.size(), decoded));
    role.role = prisonmp::StockRole::Unknown;
    Check(prisonmp::EncodeRoleChanged(role).empty());
}

PRISONMP_TEST(protocol_checkpoint_upload_round_trip) {
    prisonmp::CheckpointUpload piece;
    piece.uploadId = 3;
    piece.contentMask = 0x0004;
    piece.totalSize = 70000;
    piece.offset = 61440;
    piece.data.assign(70000 - 61440, 0x5A);
    const std::vector<uint8_t> encoded = prisonmp::EncodeCheckpointUpload(piece);
    Check(encoded.size() == 21 + piece.data.size() && encoded[0] == 24);
    Check(encoded.size() <= prisonmp::kMaxPacketBytes);
    prisonmp::CheckpointUpload decoded;
    Check(prisonmp::DecodeCheckpointUpload(encoded.data(), encoded.size(), decoded));
    Check(decoded.uploadId == 3 && decoded.contentMask == 4 && decoded.totalSize == 70000 &&
          decoded.offset == 61440 && decoded.data == piece.data);
    Check(!prisonmp::DecodeCheckpointUpload(encoded.data(), encoded.size() - 1, decoded));

    prisonmp::CheckpointUpload bad = piece;
    bad.data.push_back(1); // runs past totalSize
    Check(prisonmp::EncodeCheckpointUpload(bad).empty());
    bad = piece;
    bad.offset = 0;
    bad.data.assign(prisonmp::kMaxCheckpointUploadPieceBytes + 1, 0);
    Check(prisonmp::EncodeCheckpointUpload(bad).empty());
    bad = piece;
    bad.contentMask = 0x8000;
    Check(prisonmp::EncodeCheckpointUpload(bad).empty());
    bad = piece;
    bad.totalSize = prisonmp::kMaxCheckpointUploadBytes + 1;
    bad.offset = bad.totalSize - 10;
    bad.data.assign(10, 0);
    Check(prisonmp::EncodeCheckpointUpload(bad).empty());
    bad = piece;
    bad.uploadId = 0;
    Check(prisonmp::EncodeCheckpointUpload(bad).empty());

    prisonmp::CheckpointUploadAck ack;
    ack.uploadId = 3;
    ack.saved = true;
    const std::vector<uint8_t> ackBytes = prisonmp::EncodeCheckpointUploadAck(ack);
    Check(ackBytes.size() == 6 && ackBytes[0] == 25);
    prisonmp::CheckpointUploadAck ackDecoded;
    Check(prisonmp::DecodeCheckpointUploadAck(ackBytes.data(), ackBytes.size(), ackDecoded));
    Check(ackDecoded.uploadId == 3 && ackDecoded.saved);
    std::vector<uint8_t> badAck = ackBytes;
    badAck[5] = 2;
    Check(!prisonmp::DecodeCheckpointUploadAck(badAck.data(), badAck.size(), ackDecoded));
}

PRISONMP_TEST(protocol_version7_message_ids) {
    Check(prisonmp::kProtocolVersion == 14);
    Check(static_cast<uint8_t>(MessageType::ScriptEvent) == 26);
    Check(static_cast<uint8_t>(MessageType::StateBagChange) == 27);
    Check(static_cast<uint8_t>(MessageType::RoleChanged) == 23);
    Check(static_cast<uint8_t>(MessageType::CheckpointUpload) == 24);
    Check(static_cast<uint8_t>(MessageType::CheckpointUploadAck) == 25);
    Check(static_cast<uint8_t>(MessageType::SyncProbe) == 19);
    Check(static_cast<uint8_t>(MessageType::SyncReport) == 20);
    Check(static_cast<uint8_t>(MessageType::Presence) == 21);
    Check(static_cast<uint8_t>(MessageType::Chat) == 22);
    Check(static_cast<uint8_t>(MessageType::Hello) == 1);
    Check(static_cast<uint8_t>(MessageType::SessionRequest) == 9);
    Check(static_cast<uint8_t>(MessageType::SessionAccepted) == 10);
    Check(static_cast<uint8_t>(MessageType::SessionEnded) == 11);
    Check(static_cast<uint8_t>(MessageType::SessionReady) == 12);
    Check(static_cast<uint8_t>(MessageType::SnapshotControl) == 13);
    Check(static_cast<uint8_t>(MessageType::ResourceManifest) == 14);
    Check(static_cast<uint8_t>(MessageType::ResourceChunk) == 15);
    Check(static_cast<uint8_t>(MessageType::ResourceReady) == 16);
    Check(static_cast<uint8_t>(MessageType::ResourceEvent) == 17);
    Check(static_cast<uint16_t>(DisconnectReason::None) == 0);
    Check(static_cast<uint16_t>(DisconnectReason::RateLimited) == 7);
    Check(static_cast<uint16_t>(DisconnectReason::InvalidSession) == 8);
    Check(static_cast<uint16_t>(DisconnectReason::ServerFull) == 9);
    Check(static_cast<uint16_t>(DisconnectReason::HostConflict) == 10);
    Check(static_cast<uint16_t>(DisconnectReason::HostUnavailable) == 11);
    Check(static_cast<uint16_t>(DisconnectReason::SnapshotMismatch) == 12);
    Check(static_cast<uint16_t>(DisconnectReason::ResourceMismatch) == 13);
    Check(static_cast<uint16_t>(DisconnectReason::PermissionDenied) == 14);
    Check(static_cast<uint16_t>(DisconnectReason::Aborted) == 15);
    Check(static_cast<uint16_t>(DisconnectReason::AuthFailed) == 16);
    Check(static_cast<uint16_t>(DisconnectReason::SimulatorChanged) == 17);
    Check(static_cast<uint16_t>(DisconnectReason::Kicked) == 19);
    Check(static_cast<uint16_t>(DisconnectReason::Banned) == 20);
    Check(static_cast<uint16_t>(DisconnectReason::MissingDlc) == 21);
}

PRISONMP_TEST(protocol_hello_roundtrip) {
    prisonmp::Hello input;
    input.release = "0.2.1-rc2";
    input.launcherRelease = "0.2.0";
    input.package = prisonmp::PackageKind::Installer;
    input.platform = prisonmp::ClientPlatform::Wine;
    input.clientName = "Warden";
    input.nonce = 5;
    const auto bytes = prisonmp::EncodeHello(input);
    prisonmp::Hello output;
    Check(prisonmp::DecodeHello(bytes.data(), bytes.size(), output));
    Check(output.protocolVersion == prisonmp::kProtocolVersion && output.buildId == prisonmp::kBuildId);
    Check(output.release == "0.2.1-rc2" && output.launcherRelease == "0.2.0");
    Check(output.package == prisonmp::PackageKind::Installer && output.platform == prisonmp::ClientPlatform::Wine);
    Check(output.clientName == "Warden" && output.nonce == 5 && output.gameSha256 == prisonmp::kExpectedGameSha256);
    ExpectReject<prisonmp::Hello>(std::vector<uint8_t>(bytes.begin(), bytes.end() - 1), &prisonmp::DecodeHello);
    Check(output.features == prisonmp::kFeatures);

    // A game started from Steam has no launcher.
    input.launcherRelease.clear();
    const auto direct = prisonmp::EncodeHello(input);
    Check(prisonmp::DecodeHello(direct.data(), direct.size(), output) && output.launcherRelease.empty());

    // A release goes into log lines, so it holds nothing that could split one.
    for (const char* bad : {"", "0.2.0 name=x", "0.2.0\n", "012345678901234567890123"}) {
        Check(!prisonmp::IsReleaseText(bad));
        input.release = bad;
        Check(prisonmp::EncodeHello(input).empty());
    }
    std::vector<uint8_t> forged = bytes;
    forged[13] = ' ';
    ExpectReject<prisonmp::Hello>(forged, &prisonmp::DecodeHello);
    // A package or platform from a later release reads as unknown.
    Check(std::string(prisonmp::PackageKindName(static_cast<prisonmp::PackageKind>(9))) == "unknown");
    Check(std::string(prisonmp::ClientPlatformName(static_cast<prisonmp::ClientPlatform>(9))) == "unknown");
}

// A game says which DLC it has after everything a 0.3.0 Hello holds, so a
// server of any release reads both.
PRISONMP_TEST(protocol_hello_reports_dlc_at_its_end) {
    prisonmp::Hello input;
    input.clientName = "Warden";
    input.dlcKnown = true;
    input.dlc = (1u << 5) | (1u << 10);
    const auto bytes = prisonmp::EncodeHello(input);
    Check(bytes[bytes.size() - 2] == 0x20 && bytes[bytes.size() - 1] == 0x84);
    prisonmp::Hello output;
    Check(prisonmp::DecodeHello(bytes.data(), bytes.size(), output));
    Check(output.dlcSent && output.dlcKnown && output.dlc == input.dlc && output.features == prisonmp::kFeatures);

    // A game that could not ask Steam says so, and that is not "no DLC".
    input.dlcKnown = false;
    const auto unknown = prisonmp::EncodeHello(input);
    Check(unknown.size() == bytes.size());
    Check(prisonmp::DecodeHello(unknown.data(), unknown.size(), output));
    Check(output.dlcSent && !output.dlcKnown && output.dlc == 0);
    input.dlcKnown = true;
    input.dlc = 0;
    const auto none = prisonmp::EncodeHello(input);
    Check(prisonmp::DecodeHello(none.data(), none.size(), output) && output.dlcSent && output.dlcKnown &&
          output.dlc == 0);

    // Half of it, or bits without the one that says the game knows, is no Hello.
    ExpectReject<prisonmp::Hello>(std::vector<uint8_t>(bytes.begin(), bytes.end() - 1), &prisonmp::DecodeHello);
    std::vector<uint8_t> unsure = bytes;
    unsure.back() = 0x04;
    ExpectReject<prisonmp::Hello>(unsure, &prisonmp::DecodeHello);

    // What 0.3.0 and older send ends before it.
    input.dlcSent = false;
    const auto older = prisonmp::EncodeHello(input);
    Check(older.size() + 2 == bytes.size());
    Check(std::equal(older.begin(), older.end(), bytes.begin()));
    Check(prisonmp::DecodeHello(older.data(), older.size(), output));
    Check(!output.dlcSent && !output.dlcKnown && output.dlc == 0 && output.features == prisonmp::kFeatures);
    // The Hello of 0.2.0 has no feature bits either; one that reports DLC
    // writes them even when they are 0.
    input.features = 0;
    const auto oldest = prisonmp::EncodeHello(input);
    Check(oldest.size() + 6 == bytes.size());
    Check(prisonmp::DecodeHello(oldest.data(), oldest.size(), output) && !output.dlcSent && output.features == 0);
    input.dlcSent = true;
    const auto noFeatures = prisonmp::EncodeHello(input);
    Check(noFeatures.size() == bytes.size());
    Check(prisonmp::DecodeHello(noFeatures.data(), noFeatures.size(), output) && output.dlcSent && output.dlcKnown &&
          output.features == 0);
}

// Bytes a 0.1.2 game really sends, and what a game of a later protocol may
// send: the versions are readable in both.
PRISONMP_TEST(protocol_hello_version_is_readable_in_every_protocol) {
    Writer old;
    old.U8(1);
    old.U32(0x504D5031);
    old.U16(13);
    old.U32(10630057);
    old.String(prisonmp::kExpectedGameSha256);
    old.String("Alonso");
    old.U32(1);
    const auto oldBytes = old.Finish();
    prisonmp::HelloVersion version;
    Check(prisonmp::DecodeHelloVersion(oldBytes.data(), oldBytes.size(), version));
    Check(version.protocolVersion == 13 && version.buildId == 10630057 && version.release.empty());

    Writer later;
    later.U8(1);
    later.U32(0x504D5031);
    later.U16(99);
    later.U32(20000000);
    later.String("1.0.0");
    later.U8(0xEE);
    const auto laterBytes = later.Finish();
    Check(prisonmp::DecodeHelloVersion(laterBytes.data(), laterBytes.size(), version));
    Check(version.protocolVersion == 99 && version.buildId == 20000000 && version.release == "1.0.0");
    ExpectReject<prisonmp::HelloVersion>({1, 0x31, 0x50, 0x4D}, &prisonmp::DecodeHelloVersion);
    ExpectReject<prisonmp::HelloVersion>({}, &prisonmp::DecodeHelloVersion);
}

// The refusal and the chat line a 0.1.x game can read. These bytes must not
// change while such games are around, and Disconnect never may.
PRISONMP_TEST(protocol_messages_older_games_read_keep_their_layout) {
    prisonmp::Disconnect disconnect;
    disconnect.clientId = 0x0203;
    disconnect.reason = DisconnectReason::ProtocolMismatch;
    disconnect.message = "hi";
    Check(prisonmp::EncodeDisconnect(disconnect) == std::vector<uint8_t>({6, 3, 2, 1, 0, 2, 0, 'h', 'i'}));
    Check(prisonmp::EncodePresence(prisonmp::Presence{}) == std::vector<uint8_t>({21, 0, 0, 0, 0, 0, 0}));
    Check(prisonmp::EncodeChat(prisonmp::Chat{0, "hi"}) == std::vector<uint8_t>({22, 0, 0, 2, 0, 'h', 'i'}));
    // The mod list that ends a 0.1.x game's wait: it decodes, and is refused
    // because nothing has an all-zero hash.
    const auto list = prisonmp::EncodeModManifestChunk(prisonmp::ModManifestChunk{});
    std::vector<uint8_t> expected(1 + 32 + 4 + 4 + 4, 0);
    expected[0] = 28;
    Check(list == expected);
    prisonmp::ModManifestChunk decoded;
    Check(prisonmp::DecodeModManifestChunk(list.data(), list.size(), decoded));
    prisonmp::ModReceiver receiver("");
    std::string error;
    Check(!receiver.OnManifestChunk(decoded, error) && error == "mod manifest does not match its hash");
}

PRISONMP_TEST(protocol_hello_accepted_roundtrip) {
    prisonmp::HelloAccepted input;
    input.release = "0.3.0";
    input.clientId = 4;
    input.serverTimeMs = 77;
    input.serverName = "Cell Block";
    input.serverId.fill(0x11);
    input.joinChallenge.fill(0x22);
    const auto bytes = prisonmp::EncodeHelloAccepted(input);
    prisonmp::HelloAccepted output;
    Check(prisonmp::DecodeHelloAccepted(bytes.data(), bytes.size(), output));
    Check(output.release == "0.3.0" && output.clientId == 4 && output.serverTimeMs == 77);
    Check(output.serverName == "Cell Block" && output.serverId == input.serverId);
    Check(output.joinChallenge == input.joinChallenge);
    ExpectMalformedFraming<prisonmp::HelloAccepted>(bytes, &prisonmp::DecodeHelloAccepted, true);
}

// 0.2.0 has no feature bits in its handshake: both sides then know nothing
// optional of each other, and a bit from a later release changes nothing here.
PRISONMP_TEST(protocol_feature_bits_are_optional) {
    prisonmp::Hello hello;
    hello.clientName = "older";
    hello.features = 0;
    hello.dlcSent = false;
    const auto olderHello = prisonmp::EncodeHello(hello);
    hello.features = prisonmp::kFeatureSpeedStatus | 0x80000000u;
    const auto newerHello = prisonmp::EncodeHello(hello);
    Check(newerHello.size() == olderHello.size() + 4);
    prisonmp::Hello helloOut;
    Check(prisonmp::DecodeHello(olderHello.data(), olderHello.size(), helloOut) && helloOut.features == 0);
    Check(prisonmp::DecodeHello(newerHello.data(), newerHello.size(), helloOut));
    Check(helloOut.features == (prisonmp::kFeatureSpeedStatus | 0x80000000u));

    prisonmp::HelloAccepted accepted;
    accepted.clientId = 3;
    accepted.features = 0;
    const auto olderAccepted = prisonmp::EncodeHelloAccepted(accepted);
    accepted.features = prisonmp::kFeatures;
    const auto newerAccepted = prisonmp::EncodeHelloAccepted(accepted);
    Check(newerAccepted.size() == olderAccepted.size() + 4);
    prisonmp::HelloAccepted acceptedOut;
    Check(prisonmp::DecodeHelloAccepted(olderAccepted.data(), olderAccepted.size(), acceptedOut) &&
          acceptedOut.features == 0);
    Check(prisonmp::DecodeHelloAccepted(newerAccepted.data(), newerAccepted.size(), acceptedOut) &&
          acceptedOut.features == prisonmp::kFeatures);
}

PRISONMP_TEST(protocol_speed_status_roundtrip) {
    for (const int32_t speed : prisonmp::kRoomSpeeds) {
        Check(prisonmp::IsRoomSpeed(speed));
        for (const bool mayChange : {false, true}) {
            const auto bytes = prisonmp::EncodeSpeedStatus({speed, mayChange});
            Check(bytes.size() == 3);
            prisonmp::SpeedStatus output;
            Check(prisonmp::DecodeSpeedStatus(bytes.data(), bytes.size(), output));
            Check(output.speed == speed && output.mayChange == mayChange);
            ExpectMalformedFraming<prisonmp::SpeedStatus>(bytes, &prisonmp::DecodeSpeedStatus);
        }
    }
    Check(prisonmp::EncodeSpeedStatus({-1, false}).empty() && prisonmp::EncodeSpeedStatus({10, true}).empty());
    const uint8_t type = static_cast<uint8_t>(MessageType::SpeedStatus);
    ExpectReject<prisonmp::SpeedStatus>({type, 10, 0}, &prisonmp::DecodeSpeedStatus);
    ExpectReject<prisonmp::SpeedStatus>({type, 255, 0}, &prisonmp::DecodeSpeedStatus);
    ExpectReject<prisonmp::SpeedStatus>({type, 1, 2}, &prisonmp::DecodeSpeedStatus);
}

// Fields a later release of the same protocol adds at the end are skipped.
PRISONMP_TEST(protocol_handshake_messages_skip_added_fields) {
    const auto grown = [](std::vector<uint8_t> bytes, size_t added) {
        bytes.resize(bytes.size() + added, 0xC3);
        return bytes;
    };
    for (const size_t added : {size_t{1}, size_t{40}, prisonmp::kMaxAddedFieldBytes}) {
        prisonmp::Hello hello;
        hello.clientName = "later";
        auto bytes = grown(prisonmp::EncodeHello(hello), added);
        prisonmp::Hello helloOut;
        Check(prisonmp::DecodeHello(bytes.data(), bytes.size(), helloOut) && helloOut.clientName == "later");
        prisonmp::HelloAccepted accepted;
        accepted.clientId = 3;
        bytes = grown(prisonmp::EncodeHelloAccepted(accepted), added);
        prisonmp::HelloAccepted acceptedOut;
        Check(prisonmp::DecodeHelloAccepted(bytes.data(), bytes.size(), acceptedOut) && acceptedOut.clientId == 3);
        SessionRequest request;
        request.steamId = 9;
        bytes = grown(prisonmp::EncodeSessionRequest(request), added);
        SessionRequest requestOut;
        Check(prisonmp::DecodeSessionRequest(bytes.data(), bytes.size(), requestOut) && requestOut.steamId == 9);
    }
}

PRISONMP_TEST(protocol_session_request_roundtrip) {
    for (uint8_t roleValue = static_cast<uint8_t>(StockRole::Host);
         roleValue <= static_cast<uint8_t>(StockRole::Client); ++roleValue) {
        SessionRequest input;
        input.role = static_cast<StockRole>(roleValue);
        input.requestNonce = 0xdeadbeef;
        input.resourceProtocol = 1;
        input.expectedResourceSet.fill(0xa5);
        input.reconnectToken = 0xffffffffffffffffull;
        input.joinProof.fill(0x7e);
        input.identityProof.fill(0x3c);
        input.steamId = 76561197960287930ull;
        input.dlcKnown = true;
        input.dlc = (1u << 5) | (1u << 10);
        const auto bytes = prisonmp::EncodeSessionRequest(input);
        Check(bytes.size() == 48 + 32 + 32 + 8 + 2);
        SessionRequest output;
        Check(prisonmp::DecodeSessionRequest(bytes.data(), bytes.size(), output));
        Check(output.dlcSent && output.dlcKnown && output.dlc == input.dlc);
        // Up to 0.3.0 it ends before the DLC.
        SessionRequest older;
        Check(prisonmp::DecodeSessionRequest(bytes.data(), bytes.size() - 2, older));
        Check(!older.dlcSent && !older.dlcKnown && older.dlc == 0 && older.steamId == input.steamId);
        input.dlcSent = false;
        Check(prisonmp::EncodeSessionRequest(input) == std::vector<uint8_t>(bytes.begin(), bytes.end() - 2));
        input.dlcSent = true;
        // A game that could not ask Steam.
        input.dlcKnown = false;
        const auto unknown = prisonmp::EncodeSessionRequest(input);
        Check(unknown.size() == bytes.size() && unknown[unknown.size() - 1] == 0 && unknown[unknown.size() - 2] == 0);
        Check(prisonmp::DecodeSessionRequest(unknown.data(), unknown.size(), older) && older.dlcSent &&
              !older.dlcKnown);
        Check(output.role == input.role);
        Check(output.requestNonce == input.requestNonce);
        Check(output.resourceProtocol == 1);
        Check(output.expectedResourceSet == input.expectedResourceSet);
        Check(output.reconnectToken == input.reconnectToken);
        Check(output.joinProof == input.joinProof);
        Check(output.identityProof == input.identityProof);
        Check(output.steamId == input.steamId);
    }
}

PRISONMP_TEST(protocol_session_request_rejects_malformed) {
    SessionRequest input;
    input.role = StockRole::Host;
    const auto bytes = prisonmp::EncodeSessionRequest(input);
    ExpectMalformedFraming<SessionRequest>(bytes, &prisonmp::DecodeSessionRequest, true);
    ExpectReject<SessionRequest>(BuildSessionRequestBytes(3), &prisonmp::DecodeSessionRequest);
    input.role = static_cast<StockRole>(200);
    Check(prisonmp::EncodeSessionRequest(input).empty());
}

PRISONMP_TEST(protocol_session_accepted_roundtrip) {
    SessionAccepted input;
    input.sessionId = 41;
    input.requestNonce = 77;
    input.actorId = 3;
    input.role = prisonmp::StockRole::Client;
    input.reconnectToken = 99;
    input.resourceSet.fill(0x5a);
    const auto bytes = prisonmp::EncodeSessionAccepted(input);
    prisonmp::SessionAccepted output;
    Check(prisonmp::DecodeSessionAccepted(bytes.data(), bytes.size(), output));
    Check(output.sessionId == 41 && output.actorId == 3);
    Check(output.requestNonce == 77 && output.reconnectToken == 99);
    Check(output.resourceSet == input.resourceSet);

    input.role = StockRole::Host;
    input.actorId = 8;
    const auto hostBytes = prisonmp::EncodeSessionAccepted(input);
    Check(prisonmp::DecodeSessionAccepted(hostBytes.data(), hostBytes.size(), output));
    Check(output.role == StockRole::Host && output.actorId == 8);
}

PRISONMP_TEST(protocol_session_accepted_rejects_malformed) {
    SessionAccepted input;
    input.role = StockRole::Client;
    input.actorId = 3;
    const auto bytes = prisonmp::EncodeSessionAccepted(input);
    ExpectMalformedFraming<SessionAccepted>(bytes, &prisonmp::DecodeSessionAccepted);
    ExpectReject<SessionAccepted>(BuildSessionAcceptedBytes(0), &prisonmp::DecodeSessionAccepted);
    ExpectReject<SessionAccepted>(BuildSessionAcceptedBytes(9), &prisonmp::DecodeSessionAccepted);

    std::vector<uint8_t> badRole = bytes;
    badRole[15] = 3;
    ExpectReject<SessionAccepted>(badRole, &prisonmp::DecodeSessionAccepted);

    input.actorId = 0;
    Check(prisonmp::EncodeSessionAccepted(input).empty());
    input.actorId = 9;
    Check(prisonmp::EncodeSessionAccepted(input).empty());
}

PRISONMP_TEST(protocol_session_ended_roundtrip) {
    for (uint16_t reasonValue : {static_cast<uint16_t>(DisconnectReason::None),
                                 static_cast<uint16_t>(DisconnectReason::Aborted)}) {
        SessionEnded input;
        input.sessionId = 41;
        input.actorId = 5;
        input.reason = static_cast<DisconnectReason>(reasonValue);
        const auto bytes = prisonmp::EncodeSessionEnded(input);
        Check(bytes.size() == 13);
        SessionEnded output;
        Check(prisonmp::DecodeSessionEnded(bytes.data(), bytes.size(), output));
        Check(output.sessionId == 41 && output.actorId == 5);
        Check(output.reason == input.reason);
    }
}

PRISONMP_TEST(protocol_session_ended_rejects_malformed) {
    SessionEnded input;
    input.actorId = 5;
    const auto bytes = prisonmp::EncodeSessionEnded(input);
    ExpectMalformedFraming<SessionEnded>(bytes, &prisonmp::DecodeSessionEnded);
    ExpectReject<SessionEnded>(BuildSessionEndedBytes(0, 0), &prisonmp::DecodeSessionEnded);
    ExpectReject<SessionEnded>(BuildSessionEndedBytes(9, 0), &prisonmp::DecodeSessionEnded);
    ExpectReject<SessionEnded>(BuildSessionEndedBytes(5, 21), &prisonmp::DecodeSessionEnded);
}

PRISONMP_TEST(protocol_session_ready_roundtrip) {
    SessionReady input;
    input.sessionId = 41;
    input.actorId = 2;
    input.transferId = 0xffffffffffffffffull;
    const auto bytes = prisonmp::EncodeSessionReady(input);
    Check(bytes.size() == 19);
    SessionReady output;
    Check(prisonmp::DecodeSessionReady(bytes.data(), bytes.size(), output));
    Check(output.sessionId == 41 && output.actorId == 2 && output.transferId == input.transferId);
}

PRISONMP_TEST(protocol_session_ready_rejects_malformed) {
    SessionReady input;
    input.actorId = 2;
    const auto bytes = prisonmp::EncodeSessionReady(input);
    ExpectMalformedFraming<SessionReady>(bytes, &prisonmp::DecodeSessionReady);
    ExpectReject<SessionReady>(BuildSessionReadyBytes(0), &prisonmp::DecodeSessionReady);
    ExpectReject<SessionReady>(BuildSessionReadyBytes(9), &prisonmp::DecodeSessionReady);
}

PRISONMP_TEST(protocol_snapshot_control_roundtrip_all_phases) {
    for (uint8_t phaseValue = static_cast<uint8_t>(SnapshotPhase::Pause);
         phaseValue <= static_cast<uint8_t>(SnapshotPhase::Abort); ++phaseValue) {
        SnapshotControl input;
        input.transferId = 0x1122334455667788ull;
        input.actorId = 4;
        input.phase = static_cast<SnapshotPhase>(phaseValue);
        input.sequence = 0xffffffffffffffffull;
        input.previousSpeed = -3;
        input.compressedSize = 64 * 1024;
        input.digest.fill(static_cast<uint8_t>(phaseValue));
        input.reason = phaseValue == static_cast<uint8_t>(SnapshotPhase::Abort)
            ? DisconnectReason::Aborted
            : DisconnectReason::None;
        input.gameplaySequence = 0x0123456789abcdefull;
        const auto bytes = prisonmp::EncodeSnapshotControl(input);
        Check(bytes.size() == 74);
        SnapshotControl output;
        Check(prisonmp::DecodeSnapshotControl(bytes.data(), bytes.size(), output));
        Check(output.transferId == input.transferId && output.actorId == 4);
        Check(output.phase == input.phase && output.sequence == input.sequence);
        Check(output.previousSpeed == -3);
        Check(output.compressedSize == input.compressedSize);
        Check(output.digest == input.digest);
        Check(output.reason == input.reason);
        Check(output.gameplaySequence == input.gameplaySequence);
    }
}

PRISONMP_TEST(protocol_snapshot_control_rejects_malformed) {
    SnapshotControl input;
    input.actorId = 4;
    const auto bytes = prisonmp::EncodeSnapshotControl(input);
    ExpectMalformedFraming<SnapshotControl>(bytes, &prisonmp::DecodeSnapshotControl);
    ExpectReject<SnapshotControl>(BuildSnapshotControlBytes(0, 1, 0), &prisonmp::DecodeSnapshotControl);
    ExpectReject<SnapshotControl>(BuildSnapshotControlBytes(9, 1, 0), &prisonmp::DecodeSnapshotControl);
    ExpectReject<SnapshotControl>(BuildSnapshotControlBytes(4, 0, 0), &prisonmp::DecodeSnapshotControl);
    ExpectReject<SnapshotControl>(BuildSnapshotControlBytes(4, 8, 0), &prisonmp::DecodeSnapshotControl);
    ExpectReject<SnapshotControl>(BuildSnapshotControlBytes(4, 1, 21), &prisonmp::DecodeSnapshotControl);

    input.reason = static_cast<DisconnectReason>(21);
    Check(prisonmp::EncodeSnapshotControl(input).empty());
    input.reason = DisconnectReason::None;
    input.phase = static_cast<SnapshotPhase>(0);
    Check(prisonmp::EncodeSnapshotControl(input).empty());
}

PRISONMP_TEST(protocol_snapshot_data_roundtrip) {
    SnapshotData input;
    input.transferId = 0x1122334455667788ull;
    input.chunkIndex = 3;
    input.chunkCount = 2048;
    input.payload = {1, 2, 3, 250, 251};
    const auto bytes = prisonmp::EncodeSnapshotData(input);
    SnapshotData output;
    Check(prisonmp::DecodeSnapshotData(bytes.data(), bytes.size(), output));
    Check(output.transferId == input.transferId);
    Check(output.chunkIndex == 3 && output.chunkCount == 2048);
    Check(output.payload == input.payload);
}

PRISONMP_TEST(protocol_snapshot_data_rejects_malformed) {
    SnapshotData input;
    input.transferId = 9;
    input.chunkIndex = 0;
    input.chunkCount = 1;
    input.payload = {7};
    const auto good = prisonmp::EncodeSnapshotData(input);
    Check(!good.empty());
    // Every truncation of a valid frame must fail cleanly.
    for (size_t size = 0; size < good.size(); ++size) {
        SnapshotData output;
        Check(!prisonmp::DecodeSnapshotData(good.data(), size, output));
    }
    // Oversize payloads and overflowing indexes are rejected.
    input.payload.assign(kMaxStockPayloadBytes + 1, 0);
    Check(prisonmp::EncodeSnapshotData(input).empty());
    input.payload = {7};
    input.chunkIndex = 2048;
    Check(prisonmp::EncodeSnapshotData(input).empty());
    input.chunkIndex = 0;
    input.chunkCount = 2049;
    Check(prisonmp::EncodeSnapshotData(input).empty());
    input.chunkCount = 0;
    Check(prisonmp::EncodeSnapshotData(input).empty());
    input.chunkCount = 1;
    input.transferId = 0;
    Check(prisonmp::EncodeSnapshotData(input).empty());
}

PRISONMP_TEST(protocol_message_type_snapshot_data_is_distinct) {
    Check(static_cast<uint8_t>(MessageType::SnapshotData) == 18);
}

PRISONMP_TEST(protocol_resource_manifest_roundtrip_empty) {
    ResourceManifest input;
    input.setHash.fill(0x11);
    const auto bytes = prisonmp::EncodeResourceManifest(input);
    Check(bytes.size() == 35);
    ResourceManifest output;
    Check(prisonmp::DecodeResourceManifest(bytes.data(), bytes.size(), output));
    Check(output.setHash == input.setHash);
    Check(output.resources.empty());
}

PRISONMP_TEST(protocol_resource_manifest_roundtrip_populated) {
    ResourceManifest input;
    input.setHash.fill(0x22);
    for (uint32_t i = 0; i < 3; ++i) {
        ResourceEntry entry;
        entry.name = "res" + std::to_string(i);
        entry.version = i + 1;
        entry.clientSize = 100 + i;
        entry.clientHash.fill(static_cast<uint8_t>(0x30 + i));
        entry.configHash.fill(static_cast<uint8_t>(0x50 + i));
        input.resources.push_back(entry);
    }
    const auto bytes = prisonmp::EncodeResourceManifest(input);
    ResourceManifest output;
    Check(prisonmp::DecodeResourceManifest(bytes.data(), bytes.size(), output));
    Check(output.setHash == input.setHash);
    Check(output.resources.size() == 3);
    for (size_t i = 0; i < 3; ++i) {
        Check(output.resources[i].name == input.resources[i].name);
        Check(output.resources[i].version == input.resources[i].version);
        Check(output.resources[i].clientSize == input.resources[i].clientSize);
        Check(output.resources[i].clientHash == input.resources[i].clientHash);
        Check(output.resources[i].configHash == input.resources[i].configHash);
    }
}

PRISONMP_TEST(protocol_resource_manifest_boundary_maximum) {
    ResourceManifest input;
    for (uint32_t i = 0; i < 16; ++i) {
        ResourceEntry entry;
        entry.name = kName63;
        entry.version = i;
        entry.clientSize = 64 * 1024;
        input.resources.push_back(entry);
    }
    const auto bytes = prisonmp::EncodeResourceManifest(input);
    ResourceManifest output;
    Check(prisonmp::DecodeResourceManifest(bytes.data(), bytes.size(), output));
    Check(output.resources.size() == 16);
    uint64_t total = 0;
    for (const auto& entry : output.resources) {
        total += entry.clientSize;
    }
    Check(total == 1024 * 1024);
}

PRISONMP_TEST(protocol_resource_manifest_rejects_malformed) {
    ResourceManifest input;
    ResourceEntry entry;
    entry.name = "r";
    input.resources.push_back(entry);
    const auto bytes = prisonmp::EncodeResourceManifest(input);
    ExpectMalformedFraming<ResourceManifest>(bytes, &prisonmp::DecodeResourceManifest);
    ExpectReject<ResourceManifest>(BuildResourceManifestBytes(17, 1), &prisonmp::DecodeResourceManifest);
    ExpectReject<ResourceManifest>(BuildResourceManifestBytes(1, 64 * 1024 + 1),
                                   &prisonmp::DecodeResourceManifest);
    ExpectReject<ResourceManifest>(BuildResourceManifestBytes(11, 100 * 1024),
                                   &prisonmp::DecodeResourceManifest);

    Writer longName;
    longName.U8(static_cast<uint8_t>(MessageType::ResourceManifest));
    longName.Bytes(kZeroDigest.data(), kZeroDigest.size());
    longName.U16(1);
    longName.String(kName64);
    longName.U32(1);
    longName.U32(1);
    longName.Bytes(kZeroDigest.data(), kZeroDigest.size());
    longName.Bytes(kZeroDigest.data(), kZeroDigest.size());
    ExpectReject<ResourceManifest>(longName.Finish(), &prisonmp::DecodeResourceManifest);

    input.resources.resize(17);
    Check(prisonmp::EncodeResourceManifest(input).empty());
    input.resources.resize(1);
    input.resources[0].clientSize = 64 * 1024 + 1;
    Check(prisonmp::EncodeResourceManifest(input).empty());
    input.resources[0].clientSize = 100 * 1024;
    input.resources.push_back(input.resources[0]);
    Check(prisonmp::EncodeResourceManifest(input).empty());
    input.resources.resize(1);
    input.resources[0].clientSize = 1;
    input.resources[0].name = kName64;
    Check(prisonmp::EncodeResourceManifest(input).empty());
}

PRISONMP_TEST(protocol_resource_chunk_roundtrip) {
    ResourceChunk input;
    input.setHash.fill(0x33);
    input.name = "world_rules";
    input.offset = 0;
    input.totalSize = 64 * 1024;
    input.data.resize(16 * 1024);
    for (size_t i = 0; i < input.data.size(); ++i) {
        input.data[i] = static_cast<uint8_t>(i & 0x7f);
    }
    const auto bytes = prisonmp::EncodeResourceChunk(input);
    ResourceChunk output;
    Check(prisonmp::DecodeResourceChunk(bytes.data(), bytes.size(), output));
    Check(output.setHash == input.setHash);
    Check(output.name == "world_rules");
    Check(output.offset == 0 && output.totalSize == 64 * 1024);
    Check(output.data == input.data);
}

PRISONMP_TEST(protocol_resource_chunk_boundary) {
    ResourceChunk input;
    input.name = kName63;
    input.offset = 64 * 1024;
    input.totalSize = 64 * 1024;
    const auto bytes = prisonmp::EncodeResourceChunk(input);
    Check(!bytes.empty());
    ResourceChunk output;
    Check(prisonmp::DecodeResourceChunk(bytes.data(), bytes.size(), output));
    Check(output.offset == input.offset && output.totalSize == input.totalSize);
    Check(output.data.empty());
}

PRISONMP_TEST(protocol_resource_chunk_rejects_malformed) {
    ResourceChunk input;
    input.name = "world_rules";
    const auto bytes = prisonmp::EncodeResourceChunk(input);
    ExpectMalformedFraming<ResourceChunk>(bytes, &prisonmp::DecodeResourceChunk);
    ExpectReject<ResourceChunk>(BuildResourceChunkBytes("a", 0, 64 * 1024 + 1, 0),
                                &prisonmp::DecodeResourceChunk);
    ExpectReject<ResourceChunk>(BuildResourceChunkBytes("a", 5, 4, 0), &prisonmp::DecodeResourceChunk);
    ExpectReject<ResourceChunk>(BuildResourceChunkBytes("a", 0, 16, 16 * 1024 + 1),
                                &prisonmp::DecodeResourceChunk);
    ExpectReject<ResourceChunk>(BuildResourceChunkBytes(kName64, 0, 16, 0),
                                &prisonmp::DecodeResourceChunk);

    input.data.resize(16 * 1024 + 1);
    Check(prisonmp::EncodeResourceChunk(input).empty());
    input.data.clear();
    input.totalSize = 64 * 1024 + 1;
    Check(prisonmp::EncodeResourceChunk(input).empty());
    input.totalSize = 4;
    input.offset = 5;
    Check(prisonmp::EncodeResourceChunk(input).empty());
    input.offset = 0;
    input.name = kName64;
    Check(prisonmp::EncodeResourceChunk(input).empty());
}

PRISONMP_TEST(protocol_resource_ready_roundtrip) {
    ResourceReady input;
    input.setHash.fill(0x44);
    const auto bytes = prisonmp::EncodeResourceReady(input);
    Check(bytes.size() == 33);
    ResourceReady output;
    Check(prisonmp::DecodeResourceReady(bytes.data(), bytes.size(), output));
    Check(output.setHash == input.setHash);
}

PRISONMP_TEST(protocol_resource_ready_rejects_malformed) {
    ResourceReady input;
    const auto bytes = prisonmp::EncodeResourceReady(input);
    ExpectMalformedFraming<ResourceReady>(bytes, &prisonmp::DecodeResourceReady);
}

PRISONMP_TEST(protocol_resource_event_roundtrip) {
    for (uint8_t kindValue = static_cast<uint8_t>(ResourceEventKind::Start);
         kindValue <= static_cast<uint8_t>(ResourceEventKind::Error); ++kindValue) {
        ResourceEvent input;
        input.resource = "world_rules";
        input.kind = static_cast<ResourceEventKind>(kindValue);
        input.name = "speed";
        input.value.type = ScriptValueType::Integer;
        input.value.integerValue = -42;
        const auto bytes = prisonmp::EncodeResourceEvent(input);
        ResourceEvent output;
        Check(prisonmp::DecodeResourceEvent(bytes.data(), bytes.size(), output));
        Check(output.resource == input.resource);
        Check(output.kind == input.kind);
        Check(output.name == input.name);
        Check(output.value.type == ScriptValueType::Integer);
        Check(output.value.integerValue == -42);
    }

    ResourceEvent boolEvent;
    boolEvent.resource = "world_rules";
    boolEvent.value.type = ScriptValueType::Bool;
    boolEvent.value.boolValue = true;
    const auto boolBytes = prisonmp::EncodeResourceEvent(boolEvent);
    ResourceEvent boolOutput;
    Check(prisonmp::DecodeResourceEvent(boolBytes.data(), boolBytes.size(), boolOutput));
    Check(boolOutput.value.type == ScriptValueType::Bool && boolOutput.value.boolValue);

    ResourceEvent stringEvent;
    stringEvent.resource = kName63;
    stringEvent.name = kName63;
    stringEvent.value.type = ScriptValueType::String;
    stringEvent.value.stringValue = std::string(255, 'v');
    const auto stringBytes = prisonmp::EncodeResourceEvent(stringEvent);
    ResourceEvent stringOutput;
    Check(prisonmp::DecodeResourceEvent(stringBytes.data(), stringBytes.size(), stringOutput));
    Check(stringOutput.resource == kName63 && stringOutput.name == kName63);
    Check(stringOutput.value.stringValue == stringEvent.value.stringValue);
}

PRISONMP_TEST(protocol_resource_event_rejects_malformed) {
    ResourceEvent input;
    input.resource = "world_rules";
    input.name = "speed";
    const auto bytes = prisonmp::EncodeResourceEvent(input);
    ExpectMalformedFraming<ResourceEvent>(bytes, &prisonmp::DecodeResourceEvent);
    ExpectReject<ResourceEvent>(BuildResourceEventBytes("world_rules", 0, "speed", BuildScriptValueBlob(2)),
                                &prisonmp::DecodeResourceEvent);
    ExpectReject<ResourceEvent>(BuildResourceEventBytes("world_rules", 5, "speed", BuildScriptValueBlob(2)),
                                &prisonmp::DecodeResourceEvent);
    ExpectReject<ResourceEvent>(BuildResourceEventBytes("world_rules", 3, "speed", BuildScriptValueBlob(0)),
                                &prisonmp::DecodeResourceEvent);
    ExpectReject<ResourceEvent>(BuildResourceEventBytes("world_rules", 3, "speed", BuildScriptValueBlob(4)),
                                &prisonmp::DecodeResourceEvent);
    ExpectReject<ResourceEvent>(BuildResourceEventBytes(kName64, 3, "speed", BuildScriptValueBlob(2)),
                                &prisonmp::DecodeResourceEvent);
    ExpectReject<ResourceEvent>(BuildResourceEventBytes("world_rules", 3, kName64, BuildScriptValueBlob(2)),
                                &prisonmp::DecodeResourceEvent);
    ExpectReject<ResourceEvent>(
        BuildResourceEventBytes("world_rules", 3, "speed", std::vector<uint8_t>(259, 0)),
        &prisonmp::DecodeResourceEvent);

    input.value.type = ScriptValueType::String;
    input.value.stringValue = std::string(256, 'v');
    Check(prisonmp::EncodeResourceEvent(input).empty());
    input.value.stringValue.clear();
    input.resource = kName64;
    Check(prisonmp::EncodeResourceEvent(input).empty());
    input.resource = "world_rules";
    input.name = kName64;
    Check(prisonmp::EncodeResourceEvent(input).empty());
}

PRISONMP_TEST(protocol_script_value_scalar_roundtrips) {
    ScriptValue boolValue;
    boolValue.type = ScriptValueType::Bool;
    boolValue.boolValue = true;
    std::vector<uint8_t> bytes;
    Check(prisonmp::EncodeScriptValue(boolValue, bytes));
    Check(bytes.size() == 2);
    ScriptValue output;
    Check(prisonmp::DecodeScriptValue(bytes.data(), bytes.size(), output));
    Check(output.type == ScriptValueType::Bool && output.boolValue);

    for (int64_t integerValue : {0ll, -1ll, -9223372036854775807ll - 1, 9223372036854775807ll}) {
        ScriptValue integer;
        integer.type = ScriptValueType::Integer;
        integer.integerValue = integerValue;
        bytes.clear();
        Check(prisonmp::EncodeScriptValue(integer, bytes));
        Check(bytes.size() == 9);
        output = ScriptValue();
        Check(prisonmp::DecodeScriptValue(bytes.data(), bytes.size(), output));
        Check(output.type == ScriptValueType::Integer);
        Check(output.integerValue == integerValue);
    }

    ScriptValue string;
    string.type = ScriptValueType::String;
    string.stringValue = std::string(255, 's');
    bytes.clear();
    Check(prisonmp::EncodeScriptValue(string, bytes));
    output = ScriptValue();
    Check(prisonmp::DecodeScriptValue(bytes.data(), bytes.size(), output));
    Check(output.type == ScriptValueType::String && output.stringValue == string.stringValue);
}

PRISONMP_TEST(protocol_script_value_rejects_malformed) {
    ScriptValue output;
    std::vector<uint8_t> typeOnly = BuildScriptValueBlob(2);
    typeOnly.resize(1);
    Check(!prisonmp::DecodeScriptValue(typeOnly.data(), typeOnly.size(), output));

    std::vector<uint8_t> trailing = BuildScriptValueBlob(1);
    trailing.push_back(0);
    Check(!prisonmp::DecodeScriptValue(trailing.data(), trailing.size(), output));

    Check(!prisonmp::DecodeScriptValue(BuildScriptValueBlob(0).data(), 2, output));
    Check(!prisonmp::DecodeScriptValue(BuildScriptValueBlob(4).data(), 2, output));
    Check(!prisonmp::DecodeScriptValue(BuildScriptValueBlob(2).data(), 2, output));

    Writer badBool;
    badBool.U8(static_cast<uint8_t>(ScriptValueType::Bool));
    badBool.U8(2);
    Check(!prisonmp::DecodeScriptValue(badBool.Finish().data(), 2, output));

    Writer longString;
    longString.U8(static_cast<uint8_t>(ScriptValueType::String));
    longString.U16(256);
    longString.Bytes(std::vector<uint8_t>(256, 0x61));
    const auto longBytes = longString.Finish();
    Check(!prisonmp::DecodeScriptValue(longBytes.data(), longBytes.size(), output));

    ScriptValue invalid;
    invalid.type = static_cast<ScriptValueType>(9);
    std::vector<uint8_t> bytes;
    Check(!prisonmp::EncodeScriptValue(invalid, bytes) && bytes.empty());
    invalid = ScriptValue();
    invalid.type = ScriptValueType::String;
    invalid.stringValue = std::string(256, 's');
    Check(!prisonmp::EncodeScriptValue(invalid, bytes) && bytes.empty());
}

PRISONMP_TEST(protocol_decode_failure_preserves_output) {
    const auto acceptedBytes = BuildSessionAcceptedBytes(9);
    SessionAccepted accepted;
    accepted.sessionId = 111;
    accepted.requestNonce = 222;
    accepted.actorId = 5;
    accepted.role = StockRole::Host;
    accepted.reconnectToken = 333;
    accepted.resourceSet.fill(0x11);
    Check(!prisonmp::DecodeSessionAccepted(acceptedBytes.data(), acceptedBytes.size(), accepted));
    Check(accepted.sessionId == 111 && accepted.requestNonce == 222 && accepted.actorId == 5);
    Check(accepted.role == StockRole::Host && accepted.reconnectToken == 333);
    Check(accepted.resourceSet[0] == 0x11);

    const auto snapshotBytes = BuildSnapshotControlBytes(4, 8, 0);
    SnapshotControl snapshot;
    snapshot.transferId = 111;
    snapshot.actorId = 5;
    snapshot.phase = SnapshotPhase::Pause;
    snapshot.sequence = 222;
    Check(!prisonmp::DecodeSnapshotControl(snapshotBytes.data(), snapshotBytes.size(), snapshot));
    Check(snapshot.transferId == 111 && snapshot.actorId == 5);
    Check(snapshot.phase == SnapshotPhase::Pause && snapshot.sequence == 222);

    const auto manifestBytes = BuildResourceManifestBytes(17, 1);
    ResourceManifest manifest;
    manifest.setHash.fill(0x22);
    ResourceEntry sentinel;
    sentinel.name = "sentinel";
    sentinel.version = 9;
    manifest.resources.push_back(sentinel);
    Check(!prisonmp::DecodeResourceManifest(manifestBytes.data(), manifestBytes.size(), manifest));
    Check(manifest.setHash[0] == 0x22);
    Check(manifest.resources.size() == 1 && manifest.resources[0].name == "sentinel");

    const auto chunkBytes = BuildResourceChunkBytes("a", 5, 4, 0);
    ResourceChunk chunk;
    chunk.name = "sentinel";
    chunk.offset = 7;
    chunk.totalSize = 9;
    Check(!prisonmp::DecodeResourceChunk(chunkBytes.data(), chunkBytes.size(), chunk));
    Check(chunk.name == "sentinel" && chunk.offset == 7 && chunk.totalSize == 9);

    const auto eventBytes = BuildResourceEventBytes("world_rules", 5, "speed", BuildScriptValueBlob(2));
    ResourceEvent event;
    event.resource = "sentinel";
    event.name = "sentinel";
    event.value.integerValue = 77;
    Check(!prisonmp::DecodeResourceEvent(eventBytes.data(), eventBytes.size(), event));
    Check(event.resource == "sentinel" && event.name == "sentinel");
    Check(event.value.integerValue == 77);
}

PRISONMP_TEST(protocol_stock_event_roundtrip_unchanged) {
    StockEvent input;
    input.rpcId = 7;
    input.sourceActor = 1;
    input.overrideValue = -9;
    input.targetActors[0] = 2;
    input.targetActors[1] = 3;
    input.targetCount = 2;
    input.payload.resize(1000);
    for (size_t i = 0; i < input.payload.size(); ++i) {
        input.payload[i] = static_cast<uint8_t>(i & 0xff);
    }
    const auto bytes = prisonmp::EncodeStockEvent(input);
    Check(!bytes.empty());
    StockEvent output;
    Check(prisonmp::DecodeStockEvent(bytes.data(), bytes.size(), output));
    Check(output.rpcId == 7 && output.sourceActor == 1 && output.overrideValue == -9);
    Check(output.targetCount == 2 && output.targetActors[0] == 2 && output.targetActors[1] == 3);
    Check(output.payload == input.payload);
}

PRISONMP_TEST(protocol_stock_event_rejects_hash_mismatch) {
    StockEvent input;
    input.rpcId = 7;
    input.targetCount = 1;
    input.payload.resize(100);
    const auto bytes = prisonmp::EncodeStockEvent(input);
    std::vector<uint8_t> corrupted = bytes;
    corrupted[corrupted.size() - 1] ^= 0xff;
    StockEvent output;
    Check(!prisonmp::DecodeStockEvent(corrupted.data(), corrupted.size(), output));
}

PRISONMP_TEST(stock_rpc_policy_matches_catalog_and_live_traffic) {
    using prisonmp::CheckStockRpc;
    using prisonmp::StockRpcVerdict;
    for (const int unregistered : {0, 12, 143, 144, 400}) {
        Check(CheckStockRpc(static_cast<uint16_t>(unregistered), 0, true) == StockRpcVerdict::Unregistered);
    }
    Check(prisonmp::StockRpcLimitsFor(2).maxPayloadBytes == 0);
    Check(CheckStockRpc(2, 1, false) == StockRpcVerdict::Oversize);
    Check(prisonmp::StockRpcLimitsFor(9).maxPayloadBytes == prisonmp::kMaxStockPayloadBytes);
    Check(prisonmp::StockRpcLimitsFor(96).maxPayloadBytes == 8);
    // Largest payload seen in real play per RPC, with the role
    // that sent it; every one must be allowed.
    struct Seen {
        uint16_t rpc;
        size_t bytes;
        bool host;
    };
    const Seen seen[] = {
        {1, 6, true},     {2, 0, false},  {3, 32770, true}, {4, 0, true},   {5, 17, false},
        {8, 0, true},     {9, 19081, true}, {9, 319, false}, {11, 3, false}, {13, 10, true},
        {14, 7, true},    {15, 9, true},  {17, 5, true},    {18, 6, true},  {21, 19, true},
        {22, 9, true},    {23, 6, true},  {35, 9, true},    {76, 7, true},  {76, 7, false},
        {89, 47, false},  {90, 19, false}, {93, 7, false},  {95, 6, false}, {96, 2, true},
        {96, 2, false},   {97, 10, true}, {113, 6, true},   {118, 34, true}, {119, 34, true},
    };
    for (const Seen& s : seen) {
        Check(CheckStockRpc(s.rpc, s.bytes, s.host) == StockRpcVerdict::Allowed);
    }
    Check(CheckStockRpc(36, 100, false) == StockRpcVerdict::Oversize);
    Check(CheckStockRpc(13, 8, false) == StockRpcVerdict::UnexpectedRole);
    Check(CheckStockRpc(13, 8, true) == StockRpcVerdict::Allowed);
}

// The game sends these to the simulating game from the controls of a player
// who does not simulate. The Utilities view alone sends WireDataRequested (94).
PRISONMP_TEST(stock_rpc_policy_lets_joiners_use_every_control) {
    using prisonmp::StockRpcVerdict;
    const std::set<uint16_t> controls = {25, 27, 28, 30, 49, 50, 64, 65,  66,  67,  68,  70,
                                         73, 80, 81, 84, 88, 91, 94, 120, 121, 125, 137, 139};
    for (const uint16_t rpc : controls) {
        const prisonmp::StockRpcLimits limits = prisonmp::StockRpcLimitsFor(rpc);
        Check(prisonmp::CheckStockRpc(rpc, limits.maxPayloadBytes, false) == StockRpcVerdict::Allowed);
        Check(prisonmp::CheckStockRpc(rpc, limits.maxPayloadBytes + 1, false) == StockRpcVerdict::Oversize);
    }
    Check(prisonmp::StockRpcLimitsFor(94).maxPayloadBytes == 0);
    Check(std::string(prisonmp::StockRpcLimitsFor(94).name) == "WireDataRequested");
    Check(std::string(prisonmp::StockRpcLimitsFor(400).name) == "unknown");
}

PRISONMP_TEST(stock_rpc_policy_drops_world_updates_and_disconnects_forgeries) {
    using prisonmp::StockRpcAction;
    using prisonmp::StockRpcVerdict;
    const std::set<uint16_t> worldUpdates = {10, 13, 14, 15,  16,  17,  18,  19,  20,  21,  22,
                                             23, 97, 113, 114, 115, 117, 118, 119, 123, 124, 138};
    const std::set<uint16_t> joinTraffic = {1, 3, 4, 6, 7, 8};
    size_t allowed = 0;
    for (uint16_t rpc = 1; rpc < 143; ++rpc) {
        if (!prisonmp::StockRpcLimitsFor(rpc).registered) {
            continue;
        }
        Check(prisonmp::CheckStockRpc(rpc, 0, true) == StockRpcVerdict::Allowed);
        const StockRpcVerdict joiner = prisonmp::CheckStockRpc(rpc, 0, false);
        const StockRpcVerdict expected = worldUpdates.count(rpc)  ? StockRpcVerdict::UnexpectedRole
                                         : joinTraffic.count(rpc) ? StockRpcVerdict::Forbidden
                                                                  : StockRpcVerdict::Allowed;
        Check(joiner == expected);
        if (joiner == StockRpcVerdict::Allowed) {
            ++allowed;
        }
    }
    Check(allowed == 113);
    Check(prisonmp::StockRpcActionFor(StockRpcVerdict::Allowed) == StockRpcAction::Forward);
    Check(prisonmp::StockRpcActionFor(StockRpcVerdict::UnexpectedRole) == StockRpcAction::Drop);
    Check(prisonmp::StockRpcActionFor(StockRpcVerdict::Unregistered) == StockRpcAction::Disconnect);
    Check(prisonmp::StockRpcActionFor(StockRpcVerdict::Oversize) == StockRpcAction::Disconnect);
    Check(prisonmp::StockRpcActionFor(StockRpcVerdict::Forbidden) == StockRpcAction::Disconnect);
}
