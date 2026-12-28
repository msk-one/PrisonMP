#include "prisonmp/protocol.h"
#include "prisonmp/server_query.h"

#include <algorithm>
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

PRISONMP_TEST(server_status_roundtrip_layout_and_growth) {
    const auto query = prisonmp::EncodeServerStatusQuery(0x1122334455667788ull, 0x0102030405060708ull);
    Check(query.size() == prisonmp::kServerQueryDatagramBytes);
    Check(query[4] == 5 && query[5] == 0x88 && query[12] == 0x11 && query[13] == 0x08 && query[20] == 0x01);
    uint64_t challenge = 0;
    uint64_t token = 0;
    Check(prisonmp::DecodeServerStatusQuery(query.data(), query.size(), challenge, token));
    Check(challenge == 0x1122334455667788ull && token == 0x0102030405060708ull);
    auto dirty = query;
    dirty[21] = 1;
    Check(!prisonmp::DecodeServerStatusQuery(dirty.data(), dirty.size(), challenge, token));
    Check(!prisonmp::DecodeServerStatusQuery(query.data(), query.size() - 1, challenge, token));
    uint32_t first = 0;
    Check(!prisonmp::DecodeServerQuery(query.data(), query.size(), first));

    ServerInfo info;
    info.challenge = 0x1122334455667788ull;
    info.token = 9;
    info.protocolVersion = prisonmp::kProtocolVersion;
    info.buildId = prisonmp::kBuildId;
    info.players = 3;
    info.maxPlayers = 8;
    info.flags = prisonmp::kServerInfoServerSpeed;
    info.name = std::string(prisonmp::kMaxServerNameBytes, 'n');
    info.release = std::string(prisonmp::kMaxReleaseBytes, '9');
    const auto longest = prisonmp::EncodeServerStatus(info);
    // Never more bytes than the query that asked for them.
    Check(!longest.empty() && longest.size() <= prisonmp::kServerQueryDatagramBytes);
    info.name = "Cell Block";
    info.release = "0.2.0";
    auto status = prisonmp::EncodeServerStatus(info);
    Check(status[4] == 6 && status[27] == 3 && status[28] == 8 && status[30] == 10 && status[32] == 'C');
    ServerInfo decoded;
    Check(prisonmp::DecodeServerStatus(status.data(), status.size(), decoded));
    Check(decoded.challenge == info.challenge && decoded.token == 9 && decoded.players == 3 &&
          decoded.maxPlayers == 8 && decoded.name == "Cell Block" && decoded.release == "0.2.0");
    for (size_t size = 0; size < status.size(); ++size) {
        Check(!prisonmp::DecodeServerStatus(status.data(), size, decoded));
    }
    // Up to 0.3.0 a Status ends here, which says nothing about DLC.
    Check(!decoded.dlcKnown && decoded.requiredDlc == 0);
    // A later release adds a field; this one still reads the rest.
    status.push_back(0x77);
    Check(prisonmp::DecodeServerStatus(status.data(), status.size(), decoded) && decoded.release == "0.2.0");
    Check(!decoded.dlcKnown);

    // From 0.3.1 it ends in the DLC a player needs, also when that is none.
    info.dlcKnown = true;
    info.requiredDlc = (1u << 5) | (1u << 10);
    auto withDlc = prisonmp::EncodeServerStatus(info);
    Check(withDlc.size() == status.size() + 1);
    Check(prisonmp::DecodeServerStatus(withDlc.data(), withDlc.size(), decoded));
    Check(decoded.dlcKnown && decoded.requiredDlc == info.requiredDlc && decoded.release == "0.2.0");
    withDlc.push_back(0x77);
    Check(prisonmp::DecodeServerStatus(withDlc.data(), withDlc.size(), decoded) && decoded.dlcKnown &&
          decoded.requiredDlc == info.requiredDlc);
    info.requiredDlc = 0;
    withDlc = prisonmp::EncodeServerStatus(info);
    Check(prisonmp::DecodeServerStatus(withDlc.data(), withDlc.size(), decoded) && decoded.dlcKnown &&
          decoded.requiredDlc == 0);
    info.name = std::string(prisonmp::kMaxServerNameBytes, 'n');
    info.release = std::string(prisonmp::kMaxReleaseBytes, '9');
    Check(prisonmp::EncodeServerStatus(info).size() <= prisonmp::kServerQueryDatagramBytes);
    info.name = "Cell Block";
    info.dlcKnown = false;
    status.resize(prisonmp::kServerQueryDatagramBytes + 1);
    Check(!prisonmp::DecodeServerStatus(status.data(), status.size(), decoded));

    info.release = "0.2 0";
    Check(prisonmp::EncodeServerStatus(info).empty());
    info.release = "0.2.0";
    info.players = 9;
    Check(prisonmp::EncodeServerStatus(info).empty());
}

// Launchers and masters up to 0.1.2 read exactly this and nothing longer.
PRISONMP_TEST(server_query_first_format_never_changes) {
    ServerInfo info;
    info.challenge = 0x11223344;
    info.protocolVersion = 14;
    info.buildId = 10630057;
    info.players = 3;
    info.maxPlayers = 8;
    info.flags = 3;
    info.name = "Yard";
    info.release = "0.2.0";
    Check(prisonmp::EncodeServerInfo(info) ==
          std::vector<uint8_t>({'P', 'M', 'Q', 1, 2, 0x44, 0x33, 0x22, 0x11, 14, 0, 0xA9, 0x33, 0xA2, 0, 3, 8, 3, 4, 0,
                                'Y', 'a', 'r', 'd'}));
    std::vector<uint8_t> query = {'P', 'M', 'Q', 1, 1, 0xEF, 0xBE, 0xAD, 0xDE};
    query.resize(128, 0);
    Check(prisonmp::EncodeServerQuery(0xDEADBEEF) == query);
    info.challenge = 0x1'0000'0000ull;
    Check(prisonmp::EncodeServerInfo(info).empty());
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
    info.release = "0.2.0";
    const std::vector<std::vector<uint8_t>> seeds = {
        prisonmp::EncodeServerStatusQuery(5, 6), prisonmp::EncodeServerStatus(info),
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
        if (prisonmp::DecodeServerStatus(bytes.data(), bytes.size(), decoded)) {
            const auto again = prisonmp::EncodeServerStatus(decoded);
            Check(!again.empty() && again.size() <= bytes.size() &&
                  std::equal(again.begin(), again.end(), bytes.begin()));
        }
        uint64_t wideChallenge = 0;
        if (prisonmp::DecodeServerStatusQuery(bytes.data(), bytes.size(), wideChallenge, token)) {
            Check(prisonmp::EncodeServerStatusQuery(wideChallenge, token) == bytes);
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
