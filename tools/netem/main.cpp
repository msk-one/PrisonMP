#include "netem.h"

#include <enet/enet.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <queue>
#include <string>
#include <vector>

// prisonmp_netem: a seeded UDP relay for soak tests. Clients connect to the
// listen port; each client address gets its own upstream socket to the
// server, so the server sees one peer per client. Every datagram in either
// direction goes through ImpairmentModel (blackhole, loss, delay, jitter).
// Localhost test tool only; it never logs payload bytes.

namespace {

using prisonmp::netem::Blackhole;
using prisonmp::netem::Direction;
using prisonmp::netem::ImpairmentConfig;
using prisonmp::netem::ImpairmentModel;

constexpr size_t kMaxDatagram = 65536;
constexpr uint64_t kSessionIdleMs = 60000;
constexpr uint64_t kStatsEveryMs = 5000;

uint64_t NowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

std::ofstream g_log;

void Logf(const char* format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    std::printf("%s\n", buffer);
    std::fflush(stdout);
    if (g_log.is_open()) {
        g_log << buffer << '\n';
        g_log.flush();
    }
}

struct Session {
    uint32_t index = 0;
    ENetAddress client{};
    ENetSocket upstream = ENET_SOCKET_NULL;
    uint64_t startMs = 0;
    uint64_t lastSeenMs = 0;
};

struct Pending {
    uint64_t releaseMs = 0;
    uint64_t order = 0;
    Direction direction = Direction::Up;
    uint32_t session = 0;
    std::vector<uint8_t> bytes;
    bool operator>(const Pending& other) const {
        return releaseMs != other.releaseMs ? releaseMs > other.releaseMs : order > other.order;
    }
};

struct Stats {
    uint64_t upReceived = 0;
    uint64_t upDropped = 0;
    uint64_t downReceived = 0;
    uint64_t downDropped = 0;
    uint32_t sessions = 0;
};

uint64_t AddressKey(const ENetAddress& address) {
    return (static_cast<uint64_t>(address.host) << 16) | address.port;
}

bool ParseNumber(const char* text, uint64_t& out) {
    char* end = nullptr;
    out = std::strtoull(text, &end, 10);
    return end != text && *end == '\0';
}

int Usage() {
    std::fprintf(stderr,
                 "usage: prisonmp_netem --listen-port N --upstream-port N [--upstream-host IP] "
                 "[--delay-ms N] [--jitter-ms N] [--loss-pct P] [--up-loss-pct P] "
                 "[--down-loss-pct P] [--seed N] [--blackhole SESSION:START_MS:DURATION_MS]... "
                 "[--duration-seconds N] [--log-path PATH]\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    ImpairmentConfig config;
    uint64_t listenPort = 0;
    uint64_t upstreamPort = 0;
    uint64_t durationSeconds = 0;
    std::string upstreamHost = "127.0.0.1";
    std::string logPath;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool hasValue = i + 1 < argc;
        uint64_t number = 0;
        if (arg == "--listen-port" && hasValue && ParseNumber(argv[++i], listenPort)) {
        } else if (arg == "--upstream-port" && hasValue && ParseNumber(argv[++i], upstreamPort)) {
        } else if (arg == "--upstream-host" && hasValue) {
            upstreamHost = argv[++i];
        } else if (arg == "--delay-ms" && hasValue && ParseNumber(argv[++i], number)) {
            config.delayMs = static_cast<uint32_t>(number);
        } else if (arg == "--jitter-ms" && hasValue && ParseNumber(argv[++i], number)) {
            config.jitterMs = static_cast<uint32_t>(number);
        } else if (arg == "--loss-pct" && hasValue) {
            config.upLossPercent = config.downLossPercent = std::atof(argv[++i]);
        } else if (arg == "--up-loss-pct" && hasValue) {
            config.upLossPercent = std::atof(argv[++i]);
        } else if (arg == "--down-loss-pct" && hasValue) {
            config.downLossPercent = std::atof(argv[++i]);
        } else if (arg == "--seed" && hasValue && ParseNumber(argv[++i], number)) {
            config.seed = static_cast<uint32_t>(number);
        } else if (arg == "--blackhole" && hasValue) {
            Blackhole hole;
            if (!prisonmp::netem::ParseBlackhole(argv[++i], hole)) {
                return Usage();
            }
            config.blackholes.push_back(hole);
        } else if (arg == "--duration-seconds" && hasValue &&
                   ParseNumber(argv[++i], durationSeconds)) {
        } else if (arg == "--log-path" && hasValue) {
            logPath = argv[++i];
        } else {
            return Usage();
        }
    }
    if (listenPort == 0 || listenPort > 65535 || upstreamPort == 0 || upstreamPort > 65535 ||
        config.jitterMs > config.delayMs + 1000) {
        return Usage();
    }
    if (!logPath.empty()) {
        g_log.open(logPath, std::ios::out | std::ios::trunc);
    }
    if (enet_initialize() != 0) {
        Logf("error=enet-initialize");
        return 1;
    }

    ENetAddress listenAddress{};
    enet_address_set_host_ip(&listenAddress, "127.0.0.1");
    listenAddress.port = static_cast<enet_uint16>(listenPort);
    ENetAddress serverAddress{};
    if (enet_address_set_host_ip(&serverAddress, upstreamHost.c_str()) != 0) {
        return Usage();
    }
    serverAddress.port = static_cast<enet_uint16>(upstreamPort);

    ENetSocket listener = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if (listener == ENET_SOCKET_NULL || enet_socket_bind(listener, &listenAddress) != 0) {
        Logf("error=listen-bind port=%llu", static_cast<unsigned long long>(listenPort));
        return 1;
    }
    enet_socket_set_option(listener, ENET_SOCKOPT_NONBLOCK, 1);

    ImpairmentModel model(config);
    std::map<uint64_t, Session> sessions;
    std::map<uint32_t, uint64_t> sessionKeys;
    std::priority_queue<Pending, std::vector<Pending>, std::greater<Pending>> queue;
    Stats stats;
    uint64_t order = 0;
    const uint64_t startMs = NowMs();
    uint64_t nextStatsMs = startMs + kStatsEveryMs;
    std::vector<uint8_t> buffer(kMaxDatagram);
    Logf("event=netem-start listen=%llu upstream=%s:%llu delay-ms=%u jitter-ms=%u up-loss-pct=%.2f "
         "down-loss-pct=%.2f seed=%u blackholes=%zu",
         static_cast<unsigned long long>(listenPort), upstreamHost.c_str(),
         static_cast<unsigned long long>(upstreamPort), config.delayMs, config.jitterMs,
         config.upLossPercent, config.downLossPercent, config.seed, config.blackholes.size());

    const auto logStats = [&](const char* event) {
        Logf("event=%s up-rx=%llu up-drop=%llu down-rx=%llu down-drop=%llu sessions=%u queued=%zu",
             event, static_cast<unsigned long long>(stats.upReceived),
             static_cast<unsigned long long>(stats.upDropped),
             static_cast<unsigned long long>(stats.downReceived),
             static_cast<unsigned long long>(stats.downDropped), stats.sessions, queue.size());
    };

    const auto enqueue = [&](Direction direction, const Session& session, size_t size) {
        const uint64_t now = NowMs();
        const auto verdict = model.Decide(direction, session.index, now, session.startMs, startMs);
        uint64_t& received = direction == Direction::Up ? stats.upReceived : stats.downReceived;
        uint64_t& dropped = direction == Direction::Up ? stats.upDropped : stats.downDropped;
        ++received;
        if (verdict.drop) {
            ++dropped;
            return;
        }
        Pending pending;
        pending.releaseMs = verdict.releaseMs;
        pending.order = order++;
        pending.direction = direction;
        pending.session = session.index;
        pending.bytes.assign(buffer.begin(), buffer.begin() + static_cast<ptrdiff_t>(size));
        queue.push(std::move(pending));
    };

    while (durationSeconds == 0 || NowMs() - startMs < durationSeconds * 1000) {
        const uint64_t now = NowMs();
        while (!queue.empty() && queue.top().releaseMs <= now) {
            const Pending& top = queue.top();
            const auto keyIt = sessionKeys.find(top.session);
            if (keyIt != sessionKeys.end()) {
                Session& session = sessions[keyIt->second];
                ENetBuffer out;
                out.data = const_cast<uint8_t*>(top.bytes.data());
                out.dataLength = top.bytes.size();
                if (top.direction == Direction::Up) {
                    enet_socket_send(session.upstream, &serverAddress, &out, 1);
                } else {
                    enet_socket_send(listener, &session.client, &out, 1);
                }
            }
            queue.pop();
        }

        ENetSocketSet readSet;
        ENET_SOCKETSET_EMPTY(readSet);
        ENET_SOCKETSET_ADD(readSet, listener);
        ENetSocket highest = listener;
        for (const auto& [key, session] : sessions) {
            ENET_SOCKETSET_ADD(readSet, session.upstream);
            highest = session.upstream > highest ? session.upstream : highest;
        }
        uint32_t waitMs = 5;
        if (!queue.empty()) {
            const uint64_t due = queue.top().releaseMs;
            waitMs = due <= now ? 0 : static_cast<uint32_t>(due - now < 5 ? due - now : 5);
        }
        if (enet_socketset_select(highest, &readSet, nullptr, waitMs) < 0) {
            continue;
        }

        if (ENET_SOCKETSET_CHECK(readSet, listener)) {
            for (;;) {
                ENetAddress from{};
                ENetBuffer in;
                in.data = buffer.data();
                in.dataLength = buffer.size();
                const int received = enet_socket_receive(listener, &from, &in, 1);
                if (received <= 0) {
                    break;
                }
                const uint64_t key = AddressKey(from);
                auto it = sessions.find(key);
                if (it == sessions.end()) {
                    Session session;
                    session.index = ++stats.sessions;
                    session.client = from;
                    session.startMs = NowMs();
                    session.upstream = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
                    ENetAddress any{};
                    enet_address_set_host_ip(&any, "127.0.0.1");
                    any.port = 0;
                    if (session.upstream == ENET_SOCKET_NULL ||
                        enet_socket_bind(session.upstream, &any) != 0) {
                        Logf("error=upstream-bind session=%u", session.index);
                        --stats.sessions;
                        continue;
                    }
                    enet_socket_set_option(session.upstream, ENET_SOCKOPT_NONBLOCK, 1);
                    Logf("event=netem-session session=%u client-port=%u", session.index,
                         static_cast<unsigned>(from.port));
                    sessionKeys[session.index] = key;
                    it = sessions.emplace(key, session).first;
                }
                it->second.lastSeenMs = NowMs();
                enqueue(Direction::Up, it->second, static_cast<size_t>(received));
            }
        }
        for (auto& [key, session] : sessions) {
            if (!ENET_SOCKETSET_CHECK(readSet, session.upstream)) {
                continue;
            }
            for (;;) {
                ENetAddress from{};
                ENetBuffer in;
                in.data = buffer.data();
                in.dataLength = buffer.size();
                const int received = enet_socket_receive(session.upstream, &from, &in, 1);
                if (received <= 0) {
                    break;
                }
                session.lastSeenMs = NowMs();
                enqueue(Direction::Down, session, static_cast<size_t>(received));
            }
        }

        const uint64_t after = NowMs();
        for (auto it = sessions.begin(); it != sessions.end();) {
            if (after - it->second.lastSeenMs > kSessionIdleMs) {
                Logf("event=netem-session-idle session=%u", it->second.index);
                enet_socket_destroy(it->second.upstream);
                sessionKeys.erase(it->second.index);
                it = sessions.erase(it);
            } else {
                ++it;
            }
        }
        if (after >= nextStatsMs) {
            logStats("netem-stats");
            nextStatsMs = after + kStatsEveryMs;
        }
    }
    logStats("netem-final");
    for (auto& [key, session] : sessions) {
        enet_socket_destroy(session.upstream);
    }
    enet_socket_destroy(listener);
    enet_deinitialize();
    return 0;
}
