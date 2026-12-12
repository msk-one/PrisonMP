#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace prisonmp {

// Connectionless datagrams on the game server's UDP port, outside ENet: the
// launcher and the master server query a server's public info, and a listed
// server heartbeats the master from that same port. Every request the server
// or master answers is padded to kServerQueryDatagramBytes, at least the size
// of any reply, so a spoofed source never gets more bytes back than it sent.
constexpr size_t kServerQueryDatagramBytes = 128;
constexpr uint8_t kServerQueryVersion = 1;

enum class ServerQueryKind : uint8_t {
    Query = 1,     // launcher or master -> game server
    Reply = 2,     // game server -> asker
    Heartbeat = 3, // game server -> master (listed servers only)
    Bye = 4,       // game server -> master at shutdown
};

constexpr uint8_t kServerInfoPassword = 1;
// Game speed is fixed by the server (1x unless a server resource changes
// it); every protocol 7 server sets this.
constexpr uint8_t kServerInfoServerSpeed = 2;

struct ServerInfo {
    uint32_t challenge = 0;
    uint16_t protocolVersion = 0;
    uint32_t buildId = 0;
    uint8_t players = 0;
    uint8_t maxPlayers = 0;
    uint8_t flags = 0;
    std::string name;
};

// True when the datagram starts with the query magic, so the server's ENet
// intercept knows it is not ENet traffic.
bool IsServerQueryDatagram(const uint8_t* data, size_t size);
ServerQueryKind ServerQueryKindOf(const uint8_t* data, size_t size);

std::vector<uint8_t> EncodeServerQuery(uint32_t challenge);
bool DecodeServerQuery(const uint8_t* data, size_t size, uint32_t& challenge);
std::vector<uint8_t> EncodeServerInfo(const ServerInfo& info);
bool DecodeServerInfo(const uint8_t* data, size_t size, ServerInfo& info);
// The heartbeat carries the server's protocol, build and a random token for
// this run; a Bye must repeat the token, so nobody off-path can delist it.
std::vector<uint8_t> EncodeServerHeartbeat(uint16_t protocolVersion, uint32_t buildId, uint64_t token);
bool DecodeServerHeartbeat(const uint8_t* data, size_t size, uint16_t& protocolVersion, uint32_t& buildId,
                           uint64_t& token);
std::vector<uint8_t> EncodeServerBye(uint64_t token);
bool DecodeServerBye(const uint8_t* data, size_t size, uint64_t& token);

}
