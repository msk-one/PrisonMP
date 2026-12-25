#include "server_query_client.h"

#include "prisonmp/protocol.h"

#include <enet/enet.h>

#include <random>

namespace prisonmp {

bool QueryServerInfo(const std::string& host, uint16_t port, uint32_t timeoutMs, ServerInfo& info,
                     uint32_t& rttMs, std::string& error, ServerQueryFormat format) {
    ENetAddress address{};
    if (enet_address_set_host(&address, host.c_str()) != 0) {
        error = "cannot resolve " + host;
        return false;
    }
    address.port = port;
    const ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if (socket == ENET_SOCKET_NULL) {
        error = "cannot open a UDP socket";
        return false;
    }
    enet_socket_set_option(socket, ENET_SOCKOPT_NONBLOCK, 1);
    std::random_device random;
    const uint32_t challenge = random() | 1u;
    const auto query = EncodeServerQuery(challenge);
    const auto statusQuery = EncodeServerStatusQuery(challenge, 0);
    const uint32_t attemptMs = timeoutMs / 3 == 0 ? 1 : timeoutMs / 3;
    const auto send = [&](const std::vector<uint8_t>& datagram) {
        ENetBuffer out;
        out.data = const_cast<uint8_t*>(datagram.data());
        out.dataLength = datagram.size();
        return enet_socket_send(socket, &address, &out, 1) >= 0;
    };
    bool ok = false;
    error = "no reply from " + host + ":" + std::to_string(port);
    for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
        uint64_t sentAt = CurrentTimeMs();
        const uint64_t attemptEnd = sentAt + attemptMs;
        // Servers up to 0.1.2 only know the first format, so it follows when
        // the other one stays unanswered.
        const uint64_t fallbackAt = sentAt + attemptMs / 2;
        bool fallback = format == ServerQueryFormat::FirstOnly;
        if (!send(fallback ? query : statusQuery)) {
            error = "cannot send to " + host;
            break;
        }
        while (!ok && CurrentTimeMs() < attemptEnd) {
            if (!fallback && CurrentTimeMs() >= fallbackAt) {
                fallback = true;
                sentAt = CurrentTimeMs();
                send(query);
            }
            enet_uint32 condition = ENET_SOCKET_WAIT_RECEIVE;
            if (enet_socket_wait(socket, &condition, 50) != 0 || !(condition & ENET_SOCKET_WAIT_RECEIVE)) {
                continue;
            }
            uint8_t data[512];
            ENetBuffer in;
            in.data = data;
            in.dataLength = sizeof(data);
            ENetAddress from{};
            const int received = enet_socket_receive(socket, &from, &in, 1);
            ServerInfo reply;
            if (received > 0 && from.host == address.host && from.port == address.port &&
                (DecodeServerStatus(data, static_cast<size_t>(received), reply) ||
                 DecodeServerInfo(data, static_cast<size_t>(received), reply)) &&
                reply.challenge == challenge) {
                info = reply;
                rttMs = static_cast<uint32_t>(CurrentTimeMs() - sentAt);
                ok = true;
            }
        }
    }
    enet_socket_destroy(socket);
    if (ok) {
        error.clear();
    }
    return ok;
}

}
