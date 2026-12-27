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
    StatusQuery = 5, // launcher or master -> game server
    Status = 6,      // game server -> asker
};

constexpr uint8_t kServerInfoPassword = 1;
// Game speed is set by the server, never by a player's game; every server
// sets this.
constexpr uint8_t kServerInfoServerSpeed = 2;

struct ServerInfo {
    // Only 32 bits of it in the first query format.
    uint64_t challenge = 0;
    // The listing token the query named, 0 for everyone but the master.
    uint64_t token = 0;
    uint16_t protocolVersion = 0;
    uint32_t buildId = 0;
    uint8_t players = 0;
    uint8_t maxPlayers = 0;
    uint8_t flags = 0;
    std::string name;
    // The server's PrisonMP release; empty in a Reply, which cannot carry it.
    std::string release;
    // The DLC a player needs to join (dlc.h). Only a Status of 0.3.1 or newer
    // says it; dlcKnown is false for every other answer.
    bool dlcKnown = false;
    uint16_t requiredDlc = 0;
};

// True when the datagram starts with the query magic, so the server's ENet
// intercept knows it is not ENet traffic.
bool IsServerQueryDatagram(const uint8_t* data, size_t size);
ServerQueryKind ServerQueryKindOf(const uint8_t* data, size_t size);

// Query and Reply are the first format. They never change, because launchers
// up to 0.1.2 only know these: that is how they learn that a server runs
// another version.
std::vector<uint8_t> EncodeServerQuery(uint32_t challenge);
bool DecodeServerQuery(const uint8_t* data, size_t size, uint32_t& challenge);
std::vector<uint8_t> EncodeServerInfo(const ServerInfo& info);
bool DecodeServerInfo(const uint8_t* data, size_t size, ServerInfo& info);
// StatusQuery and Status are the second format. A server answers a nonzero
// token only when it is its own from this run, so the master, which copies it
// from a heartbeat, gets no answer when somebody else sent that heartbeat.
// Readers skip what follows the release, so a Status can grow: 0.3.1 added
// the DLC a player needs.
std::vector<uint8_t> EncodeServerStatusQuery(uint64_t challenge, uint64_t token);
bool DecodeServerStatusQuery(const uint8_t* data, size_t size, uint64_t& challenge, uint64_t& token);
std::vector<uint8_t> EncodeServerStatus(const ServerInfo& info);
bool DecodeServerStatus(const uint8_t* data, size_t size, ServerInfo& info);
// The heartbeat carries the server's protocol, build and a random token for
// this run; a Bye must repeat the token, so nobody off-path can delist it.
std::vector<uint8_t> EncodeServerHeartbeat(uint16_t protocolVersion, uint32_t buildId, uint64_t token);
bool DecodeServerHeartbeat(const uint8_t* data, size_t size, uint16_t& protocolVersion, uint32_t& buildId,
                           uint64_t& token);
std::vector<uint8_t> EncodeServerBye(uint64_t token);
bool DecodeServerBye(const uint8_t* data, size_t size, uint64_t& token);

}
