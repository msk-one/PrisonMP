#include "prisonmp/protocol.h"
#include "prisonmp/server_query.h"

#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "test_support.h"

using prisonmp::ServerInfo;

PRISONMP_TEST(server_query_roundtrip_and_padding) {
    const auto query = prisonmp::EncodeServerQuery(0xDEADBEEF);
    Check(query.size() == prisonmp::kServerQueryDatagramBytes);
    Check(prisonmp::IsServerQueryDatagram(query.data(), query.size()));
    uint32_t challenge = 0;
    Check(prisonmp::DecodeServerQuery(query.data(), query.size(), challenge) && challenge == 0xDEADBEEF);
    auto shortQuery = query;
    shortQuery.resize(64);
    Check(!prisonmp::DecodeServerQuery(shortQuery.data(), shortQuery.size(), challenge));
    auto dirty = query;
    dirty[100] = 1;
    Check(!prisonmp::DecodeServerQuery(dirty.data(), dirty.size(), challenge));

    ServerInfo info;
    info.challenge = 7;
    info.protocolVersion = prisonmp::kProtocolVersion;
    info.buildId = prisonmp::kBuildId;
    info.players = 3;
    info.maxPlayers = 8;
    info.flags = prisonmp::kServerInfoPassword;
    info.name = std::string(prisonmp::kMaxServerNameBytes, 'n');
    const auto reply = prisonmp::EncodeServerInfo(info);
    Check(!reply.empty() && reply.size() <= prisonmp::kServerQueryDatagramBytes);
    ServerInfo decoded;
    Check(prisonmp::DecodeServerInfo(reply.data(), reply.size(), decoded));
    Check(decoded.challenge == 7 && decoded.players == 3 && decoded.maxPlayers == 8 &&
          decoded.flags == prisonmp::kServerInfoPassword && decoded.name == info.name);
    info.players = 9;
    Check(prisonmp::EncodeServerInfo(info).empty());
    info.players = 1;
    info.name.push_back('x');
    Check(prisonmp::EncodeServerInfo(info).empty());
}

PRISONMP_TEST(server_heartbeat_and_bye_roundtrip) {
    const auto heartbeat = prisonmp::EncodeServerHeartbeat(5, 10630057, 0x0102030405060708ull);
    Check(heartbeat.size() == prisonmp::kServerQueryDatagramBytes);
    uint16_t protocol = 0;
    uint32_t build = 0;
    uint64_t token = 0;
    Check(prisonmp::DecodeServerHeartbeat(heartbeat.data(), heartbeat.size(), protocol, build, token));
    Check(protocol == 5 && build == 10630057 && token == 0x0102030405060708ull);
    Check(!prisonmp::DecodeServerBye(heartbeat.data(), heartbeat.size(), token));
    const auto bye = prisonmp::EncodeServerBye(99);
    Check(prisonmp::DecodeServerBye(bye.data(), bye.size(), token) && token == 99);
    uint32_t challenge = 0;
    Check(!prisonmp::DecodeServerQuery(bye.data(), bye.size(), challenge));
}

// Server query datagrams share the game socket with ENet: the magic must never
// look like an ENet header the server could accept (peer id 77 with the
// compressed flag, which a 16-slot uncompressed listener never uses).
PRISONMP_TEST(server_query_magic_is_not_enet_traffic) {
    const auto query = prisonmp::EncodeServerQuery(1);
    const uint16_t header = static_cast<uint16_t>((query[0] << 8) | query[1]);
    Check((header & 0x4000) != 0);
    Check((header & 0x0FFF) >= 16);
    const std::vector<uint8_t> enetLike = {0x80, 0x00, 0x12, 0x34, 0x01};
    Check(!prisonmp::IsServerQueryDatagram(enetLike.data(), enetLike.size()));
}

PRISONMP_TEST(server_query_decoders_survive_mutation) {
    ServerInfo info;
    info.challenge = 3;
    info.maxPlayers = 8;
    info.name = "fuzz";
    const std::vector<std::vector<uint8_t>> seeds = {
        prisonmp::EncodeServerQuery(5), prisonmp::EncodeServerInfo(info),
        prisonmp::EncodeServerHeartbeat(5, 1, 2), prisonmp::EncodeServerBye(4)};
    std::mt19937 rng(1234);
    for (int round = 0; round < 4000; ++round) {
        std::vector<uint8_t> bytes = seeds[round % seeds.size()];
        const int edits = 1 + static_cast<int>(rng() % 4);
        for (int i = 0; i < edits && !bytes.empty(); ++i) {
            switch (rng() % 3) {
            case 0:
                bytes[rng() % bytes.size()] ^= static_cast<uint8_t>(1u << (rng() % 8));
                break;
            case 1:
                bytes.resize(rng() % (bytes.size() + 1));
                break;
            default:
                bytes.push_back(static_cast<uint8_t>(rng()));
                break;
            }
        }
        uint32_t challenge = 0;
        uint16_t protocol = 0;
        uint32_t build = 0;
        uint64_t token = 0;
        ServerInfo decoded;
        if (prisonmp::DecodeServerInfo(bytes.data(), bytes.size(), decoded)) {
            Check(prisonmp::EncodeServerInfo(decoded) == bytes);
        }
        if (prisonmp::DecodeServerQuery(bytes.data(), bytes.size(), challenge)) {
            Check(prisonmp::EncodeServerQuery(challenge) == bytes);
        }
        if (prisonmp::DecodeServerHeartbeat(bytes.data(), bytes.size(), protocol, build, token)) {
            Check(prisonmp::EncodeServerHeartbeat(protocol, build, token) == bytes);
        }
        if (prisonmp::DecodeServerBye(bytes.data(), bytes.size(), token)) {
            Check(prisonmp::EncodeServerBye(token) == bytes);
        }
    }
}
