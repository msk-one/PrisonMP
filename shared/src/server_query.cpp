#include "prisonmp/server_query.h"

#include "prisonmp/dlc.h"
#include "prisonmp/protocol.h"

#include <cstring>

namespace prisonmp {

namespace {

constexpr uint8_t kQueryMagic[3] = {'P', 'M', 'Q'};

void WriteHeader(Writer& writer, ServerQueryKind kind) {
    writer.Bytes(kQueryMagic, sizeof(kQueryMagic));
    writer.U8(kServerQueryVersion);
    writer.U8(static_cast<uint8_t>(kind));
}

bool ReadHeader(Reader& reader, ServerQueryKind kind) {
    std::vector<uint8_t> magic;
    uint8_t version = 0;
    uint8_t found = 0;
    return reader.Bytes(magic, sizeof(kQueryMagic)) && std::memcmp(magic.data(), kQueryMagic, sizeof(kQueryMagic)) == 0 &&
           reader.U8(version) && version == kServerQueryVersion && reader.U8(found) &&
           found == static_cast<uint8_t>(kind);
}

std::vector<uint8_t> Padded(const Writer& writer) {
    std::vector<uint8_t> bytes = writer.Finish();
    bytes.resize(kServerQueryDatagramBytes, 0);
    return bytes;
}

// Padded requests: the rest of the datagram must be zeros.
bool PaddingIsZero(const uint8_t* data, size_t size, size_t used) {
    if (size != kServerQueryDatagramBytes || used > size) {
        return false;
    }
    for (size_t i = used; i < size; ++i) {
        if (data[i] != 0) {
            return false;
        }
    }
    return true;
}

}

bool IsServerQueryDatagram(const uint8_t* data, size_t size) {
    return data && size >= 5 && std::memcmp(data, kQueryMagic, sizeof(kQueryMagic)) == 0 && data[3] == kServerQueryVersion;
}

ServerQueryKind ServerQueryKindOf(const uint8_t* data, size_t size) {
    return IsServerQueryDatagram(data, size) ? static_cast<ServerQueryKind>(data[4]) : ServerQueryKind{};
}

std::vector<uint8_t> EncodeServerQuery(uint32_t challenge) {
    Writer writer;
    WriteHeader(writer, ServerQueryKind::Query);
    writer.U32(challenge);
    return Padded(writer);
}

bool DecodeServerQuery(const uint8_t* data, size_t size, uint32_t& challenge) {
    Reader reader(data, size);
    uint32_t value = 0;
    if (size != kServerQueryDatagramBytes || !ReadHeader(reader, ServerQueryKind::Query) || !reader.U32(value) ||
        !PaddingIsZero(data, size, 9)) {
        return false;
    }
    challenge = value;
    return true;
}

std::vector<uint8_t> EncodeServerInfo(const ServerInfo& info) {
    if (info.name.size() > kMaxServerNameBytes || info.players > info.maxPlayers || info.challenge > UINT32_MAX) {
        return {};
    }
    Writer writer;
    WriteHeader(writer, ServerQueryKind::Reply);
    writer.U32(static_cast<uint32_t>(info.challenge));
    writer.U16(info.protocolVersion);
    writer.U32(info.buildId);
    writer.U8(info.players);
    writer.U8(info.maxPlayers);
    writer.U8(info.flags);
    writer.String(info.name);
    return writer.Finish();
}

bool DecodeServerInfo(const uint8_t* data, size_t size, ServerInfo& info) {
    Reader reader(data, size);
    ServerInfo decoded;
    uint32_t challenge = 0;
    if (!ReadHeader(reader, ServerQueryKind::Reply) || !reader.U32(challenge) ||
        !reader.U16(decoded.protocolVersion) || !reader.U32(decoded.buildId) || !reader.U8(decoded.players) ||
        !reader.U8(decoded.maxPlayers) || !reader.U8(decoded.flags) ||
        !reader.String(decoded.name, kMaxServerNameBytes) || !reader.Finish() ||
        decoded.players > decoded.maxPlayers) {
        return false;
    }
    decoded.challenge = challenge;
    info = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeServerStatusQuery(uint64_t challenge, uint64_t token) {
    Writer writer;
    WriteHeader(writer, ServerQueryKind::StatusQuery);
    writer.U64(challenge);
    writer.U64(token);
    return Padded(writer);
}

bool DecodeServerStatusQuery(const uint8_t* data, size_t size, uint64_t& challenge, uint64_t& token) {
    Reader reader(data, size);
    uint64_t challengeValue = 0;
    uint64_t tokenValue = 0;
    if (size != kServerQueryDatagramBytes || !ReadHeader(reader, ServerQueryKind::StatusQuery) ||
        !reader.U64(challengeValue) || !reader.U64(tokenValue) || !PaddingIsZero(data, size, 21)) {
        return false;
    }
    challenge = challengeValue;
    token = tokenValue;
    return true;
}

std::vector<uint8_t> EncodeServerStatus(const ServerInfo& info) {
    if (info.name.size() > kMaxServerNameBytes || info.players > info.maxPlayers || !IsReleaseText(info.release)) {
        return {};
    }
    Writer writer;
    WriteHeader(writer, ServerQueryKind::Status);
    writer.U64(info.challenge);
    writer.U64(info.token);
    writer.U16(info.protocolVersion);
    writer.U32(info.buildId);
    writer.U8(info.players);
    writer.U8(info.maxPlayers);
    writer.U8(info.flags);
    writer.String(info.name);
    writer.String(info.release);
    if (info.dlcKnown) {
        writer.U16(static_cast<uint16_t>(info.requiredDlc | kDlcKnownBit));
    }
    return writer.Finish();
}

bool DecodeServerStatus(const uint8_t* data, size_t size, ServerInfo& info) {
    Reader reader(data, size);
    ServerInfo decoded;
    if (size > kServerQueryDatagramBytes || !ReadHeader(reader, ServerQueryKind::Status) ||
        !reader.U64(decoded.challenge) || !reader.U64(decoded.token) || !reader.U16(decoded.protocolVersion) ||
        !reader.U32(decoded.buildId) || !reader.U8(decoded.players) || !reader.U8(decoded.maxPlayers) ||
        !reader.U8(decoded.flags) || !reader.String(decoded.name, kMaxServerNameBytes) ||
        !reader.String(decoded.release, kMaxReleaseBytes) || !IsReleaseText(decoded.release) ||
        decoded.players > decoded.maxPlayers) {
        return false;
    }
    uint16_t dlc = 0;
    if (!reader.Finish() && reader.U16(dlc) && (dlc & kDlcKnownBit) != 0) {
        decoded.dlcKnown = true;
        decoded.requiredDlc = static_cast<uint16_t>(dlc & ~kDlcKnownBit);
    }
    info = std::move(decoded);
    return true;
}

std::vector<uint8_t> EncodeServerHeartbeat(uint16_t protocolVersion, uint32_t buildId, uint64_t token) {
    Writer writer;
    WriteHeader(writer, ServerQueryKind::Heartbeat);
    writer.U16(protocolVersion);
    writer.U32(buildId);
    writer.U64(token);
    return Padded(writer);
}

bool DecodeServerHeartbeat(const uint8_t* data, size_t size, uint16_t& protocolVersion, uint32_t& buildId,
                           uint64_t& token) {
    Reader reader(data, size);
    uint16_t protocol = 0;
    uint32_t build = 0;
    uint64_t value = 0;
    if (size != kServerQueryDatagramBytes || !ReadHeader(reader, ServerQueryKind::Heartbeat) ||
        !reader.U16(protocol) || !reader.U32(build) || !reader.U64(value) || !PaddingIsZero(data, size, 19)) {
        return false;
    }
    protocolVersion = protocol;
    buildId = build;
    token = value;
    return true;
}

std::vector<uint8_t> EncodeServerBye(uint64_t token) {
    Writer writer;
    WriteHeader(writer, ServerQueryKind::Bye);
    writer.U64(token);
    return Padded(writer);
}

bool DecodeServerBye(const uint8_t* data, size_t size, uint64_t& token) {
    Reader reader(data, size);
    uint64_t value = 0;
    if (size != kServerQueryDatagramBytes || !ReadHeader(reader, ServerQueryKind::Bye) || !reader.U64(value) ||
        !PaddingIsZero(data, size, 13)) {
        return false;
    }
    token = value;
    return true;
}

}
