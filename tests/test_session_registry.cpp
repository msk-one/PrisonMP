#include "prisonmp/session_registry.h"

#include <cstdint>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::DisconnectReason;
using prisonmp::SessionRecord;
using prisonmp::SessionRegistry;
using prisonmp::SessionRequest;
using prisonmp::SessionState;
using prisonmp::StockRole;

struct Fixture {
    uint64_t tokenSeed = 1000;
    SessionRegistry registry{[this] { return ++tokenSeed; }};
    SessionRecord record;
    DisconnectReason reason = DisconnectReason::None;

    bool Assign(uint16_t transport, StockRole role) {
        SessionRequest request;
        request.role = role;
        return registry.Assign(transport, request, 0, record, reason);
    }

    bool Reconnect(uint16_t transport, StockRole role, uint64_t token) {
        SessionRequest request;
        request.role = role;
        request.reconnectToken = token;
        return registry.Assign(transport, request, 0, record, reason);
    }
};

} // namespace

PRISONMP_TEST(session_assigns_host_actor_one) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.reason == DisconnectReason::None);
    Check(f.record.actorId == 1);
    Check(f.record.role == StockRole::Host);
    Check(f.record.transportId == 10);
    Check(f.record.sessionId != 0);
    Check(f.record.reconnectToken == 1001);
    Check(f.record.state == SessionState::Assigned);
    Check(f.record.transferId == 0);
    Check(f.record.disconnectedAtMs == 0);
    Check(f.registry.HostTransport() == 10);
    Check(f.registry.ActivePlayerCount() == 1);
    const SessionRecord* byTransport = f.registry.FindTransport(10);
    const SessionRecord* byActor = f.registry.FindActor(1);
    Check(byTransport != nullptr && byActor != nullptr);
    Check(byTransport == byActor);
    Check(byTransport->sessionId == f.record.sessionId);
}

PRISONMP_TEST(session_rejects_zero_transport) {
    Fixture f;
    Check(!f.Assign(0, StockRole::Host));
    Check(f.reason == DisconnectReason::Malformed);
    Check(!f.Assign(0, StockRole::Client));
    Check(f.reason == DisconnectReason::Malformed);
    Check(f.registry.ActivePlayerCount() == 0);
}

PRISONMP_TEST(session_rejects_duplicate_transport) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    const uint64_t sessionId = f.record.sessionId;
    Check(!f.Assign(10, StockRole::Client));
    Check(f.reason == DisconnectReason::Malformed);
    Check(f.registry.FindTransport(10)->sessionId == sessionId);
    Check(f.registry.ActivePlayerCount() == 1);
}

PRISONMP_TEST(session_rejects_invalid_role) {
    Fixture f;
    Check(!f.Assign(10, StockRole::Unknown));
    Check(f.reason == DisconnectReason::Malformed);
    Check(!f.Assign(11, static_cast<StockRole>(3)));
    Check(f.reason == DisconnectReason::Malformed);
    Check(f.registry.ActivePlayerCount() == 0);
    Check(f.registry.FindTransport(10) == nullptr);
    Check(f.registry.FindTransport(11) == nullptr);
}

PRISONMP_TEST(session_join_without_host_rejected) {
    Fixture f;
    Check(!f.Assign(20, StockRole::Client));
    Check(f.reason == DisconnectReason::HostUnavailable);
    Check(f.registry.HostTransport() == 0);
    Check(f.registry.ActivePlayerCount() == 0);
    Check(f.registry.FindActor(2) == nullptr);
}

PRISONMP_TEST(session_join_with_server_authority) {
    Fixture f;
    f.registry.SetServerAuthority(true);
    Check(f.Assign(20, StockRole::Client));
    Check(f.record.actorId == 1 && f.record.role == StockRole::Client);
    const uint64_t simulator = f.record.sessionId;
    Check(f.Assign(21, StockRole::Client));
    Check(f.record.actorId == 2);
    const uint64_t player = f.record.sessionId;
    Check(f.registry.HostTransport() == 0);
    Check(f.registry.ActivePlayerCount() == 2);
    // Promotion needs the ready actor-1 player.
    Check(!f.registry.PromoteToHost(simulator));
    Check(f.registry.MarkLoading(simulator, 5) && f.registry.MarkReady(simulator, 5));
    Check(!f.registry.PromoteToHost(player));
    Check(f.registry.PromoteToHost(simulator));
    Check(f.registry.HostTransport() == 20);
    Check(f.registry.FindActor(1)->role == StockRole::Host);
    Check(!f.registry.PromoteToHost(simulator));
    Check(f.Assign(22, StockRole::Client));
    Check(f.record.actorId == 3);
}

PRISONMP_TEST(session_promote_needs_server_authority) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    Check(!f.registry.PromoteToHost(f.record.sessionId));
}

PRISONMP_TEST(session_assigns_second_actor) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    Check(f.record.actorId == 2);
    Check(f.record.role == StockRole::Client);
    Check(f.registry.ActivePlayerCount() == 2);
}

PRISONMP_TEST(session_assigns_third_actor) {
    uint64_t token = 100;
    prisonmp::SessionRegistry registry([&] { return ++token; });
    prisonmp::SessionRecord record;
    prisonmp::DisconnectReason reason;
    prisonmp::SessionRequest host;
    host.role = prisonmp::StockRole::Host;
    Check(registry.Assign(10, host, 0, record, reason) && record.actorId == 1);
    for (uint16_t transport : {uint16_t{20}, uint16_t{21}}) {
        prisonmp::SessionRequest player;
        player.role = prisonmp::StockRole::Client;
        Check(registry.Assign(transport, player, 0, record, reason));
    }
    Check(record.actorId == 3 && record.transportId == 21);
}

PRISONMP_TEST(session_assigns_lowest_free_actor) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    Check(f.Assign(21, StockRole::Client));
    Check(f.registry.Abandon(20));
    Check(f.Assign(22, StockRole::Client));
    Check(f.record.actorId == 2);
    Check(f.registry.Abandon(22));
}

PRISONMP_TEST(session_fills_all_eight_actor_slots) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    for (uint16_t i = 0; i < 7; ++i) {
        Check(f.Assign(static_cast<uint16_t>(20 + i), StockRole::Client));
        Check(f.record.actorId == 2 + i);
    }
    Check(f.registry.ActivePlayerCount() == 8);
    for (uint16_t actor = 1; actor <= 8; ++actor) {
        Check(f.registry.FindActor(actor) != nullptr);
    }
}

PRISONMP_TEST(session_rejects_ninth_assign_when_full) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    for (uint16_t i = 0; i < 7; ++i) {
        Check(f.Assign(static_cast<uint16_t>(20 + i), StockRole::Client));
    }
    Check(!f.Assign(30, StockRole::Client));
    Check(f.reason == DisconnectReason::ServerFull);
    Check(f.registry.ActivePlayerCount() == 8);
    Check(f.registry.FindActor(8) != nullptr);
}

PRISONMP_TEST(session_lookup_by_transport_and_actor) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const SessionRecord* host = f.registry.FindTransport(10);
    const SessionRecord* clientByActor = f.registry.FindActor(2);
    Check(host != nullptr && clientByActor != nullptr);
    Check(host->actorId == 1 && clientByActor->transportId == 20);
    Check(f.registry.FindTransport(99) == nullptr);
    Check(f.registry.FindActor(9) == nullptr);
    Check(f.registry.FindActor(0) == nullptr);
}

PRISONMP_TEST(session_disconnect_reserves_actor_for_grace) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const uint64_t sessionId = f.record.sessionId;
    const uint64_t clientToken = f.record.reconnectToken;
    Check(f.registry.Disconnect(20, 5000));
    const SessionRecord* reserved = f.registry.FindActor(2);
    Check(reserved != nullptr);
    Check(reserved->sessionId == sessionId);
    Check(reserved->state == SessionState::Disconnected);
    Check(reserved->transportId == 0);
    Check(reserved->transferId == 0);
    Check(reserved->disconnectedAtMs == 5000);
    Check(reserved->reconnectToken == clientToken);
    Check(f.registry.FindTransport(20) == nullptr);
    Check(f.registry.ActivePlayerCount() == 1);
    Check(f.Assign(30, StockRole::Client));
    Check(f.record.actorId == 3);
    Check(f.registry.FindTransport(30)->actorId == 3);
    Check(f.Reconnect(40, StockRole::Client, clientToken));
    Check(f.record.sessionId == sessionId);
    Check(f.record.actorId == 2 && f.record.transportId == 40);
    Check(f.registry.FindTransport(40)->actorId == 2);
    Check(f.registry.ActivePlayerCount() == 3);
}

PRISONMP_TEST(session_disconnect_by_transport) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(!f.registry.Disconnect(99, 1000));
    Check(f.registry.Disconnect(10, 1000));
    Check(f.registry.HostTransport() == 0);
    Check(f.registry.FindActor(1)->state == SessionState::Disconnected);
    Check(!f.registry.Disconnect(10, 2000));
}

PRISONMP_TEST(session_reconnect_restores_session_on_new_transport) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const uint64_t sessionId = f.record.sessionId;
    const uint64_t token = f.record.reconnectToken;
    Check(f.registry.MarkLoading(sessionId, 7));
    Check(f.registry.MarkReady(sessionId, 7));
    Check(f.registry.Disconnect(20, 6000));
    Check(f.Reconnect(21, StockRole::Client, token));
    Check(f.reason == DisconnectReason::None);
    Check(f.record.sessionId == sessionId);
    Check(f.record.actorId == 2);
    Check(f.record.transportId == 21);
    Check(f.record.role == StockRole::Client);
    Check(f.record.reconnectToken == token);
    Check(f.record.state == SessionState::Loading);
    Check(f.record.transferId == 0);
    Check(f.record.disconnectedAtMs == 0);
    Check(f.registry.FindTransport(21)->sessionId == sessionId);
    Check(f.registry.FindTransport(20) == nullptr);
    Check(f.registry.ActivePlayerCount() == 2);
}

PRISONMP_TEST(session_reconnect_requires_fresh_snapshot_before_ready) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const uint64_t sessionId = f.record.sessionId;
    const uint64_t token = f.record.reconnectToken;
    Check(f.registry.MarkLoading(sessionId, 7));
    Check(f.registry.MarkReady(sessionId, 7));
    Check(f.registry.Disconnect(20, 6000));
    Check(f.Reconnect(21, StockRole::Client, token));
    Check(f.record.state == SessionState::Loading);
    Check(!f.registry.MarkReady(sessionId, 7));
    Check(f.registry.FindActor(2)->state == SessionState::Loading);
    Check(f.registry.MarkLoading(sessionId, 9));
    Check(!f.registry.MarkReady(sessionId, 8));
    Check(f.registry.MarkReady(sessionId, 9));
    const SessionRecord* ready = f.registry.FindActor(2);
    Check(ready->state == SessionState::Ready && ready->transferId == 9);
}

PRISONMP_TEST(session_rejects_reconnect_with_wrong_token) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const uint64_t token = f.record.reconnectToken;
    Check(f.registry.Disconnect(20, 6000));
    Check(!f.Reconnect(21, StockRole::Client, token + 1));
    Check(f.reason == DisconnectReason::InvalidSession);
    const SessionRecord* reserved = f.registry.FindActor(2);
    Check(reserved != nullptr && reserved->state == SessionState::Disconnected);
    Check(reserved->transportId == 0);
    Check(f.registry.FindTransport(21) == nullptr);
}

PRISONMP_TEST(session_rejects_reconnect_token_with_wrong_role) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    const uint64_t hostToken = f.record.reconnectToken;
    Check(f.Assign(20, StockRole::Client));
    const uint64_t clientToken = f.record.reconnectToken;
    Check(f.registry.Disconnect(10, 1000));
    Check(f.registry.Disconnect(20, 1000));
    Check(!f.Reconnect(30, StockRole::Client, hostToken));
    Check(f.reason == DisconnectReason::InvalidSession);
    Check(!f.Reconnect(31, StockRole::Host, clientToken));
    Check(f.reason == DisconnectReason::InvalidSession);
    Check(f.registry.FindActor(1) != nullptr);
    Check(f.registry.FindActor(2) != nullptr);
    Check(f.registry.FindTransport(30) == nullptr);
    Check(f.registry.FindTransport(31) == nullptr);
}

PRISONMP_TEST(session_rejects_reconnect_of_active_session) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const uint64_t token = f.record.reconnectToken;
    Check(!f.Reconnect(30, StockRole::Client, token));
    Check(f.reason == DisconnectReason::InvalidSession);
    Check(f.registry.FindTransport(20) != nullptr);
    Check(f.registry.FindTransport(30) == nullptr);
    Check(f.registry.ActivePlayerCount() == 2);
}

PRISONMP_TEST(session_abandon_releases_actor_immediately) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    Check(f.registry.Abandon(20));
    Check(f.registry.FindActor(2) == nullptr);
    Check(f.registry.FindTransport(20) == nullptr);
    Check(f.registry.ActivePlayerCount() == 1);
    Check(f.Assign(21, StockRole::Client));
    Check(f.record.actorId == 2);
    Check(!f.registry.Abandon(99));
    Check(!f.registry.Abandon(20));
}

PRISONMP_TEST(session_abandon_rejects_zero_transport) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const uint64_t sessionId = f.record.sessionId;
    const uint64_t token = f.record.reconnectToken;
    Check(f.registry.Disconnect(20, 1000));
    Check(!f.registry.Abandon(0));
    const SessionRecord* reserved = f.registry.FindActor(2);
    Check(reserved != nullptr);
    Check(reserved->sessionId == sessionId);
    Check(reserved->reconnectToken == token);
    Check(reserved->state == SessionState::Disconnected);
    Check(f.registry.ActivePlayerCount() == 1);
    Check(f.Reconnect(30, StockRole::Client, token));
    Check(f.record.actorId == 2);
    Check(f.record.sessionId == sessionId);
}

PRISONMP_TEST(session_reservation_survives_just_before_grace) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    Check(f.registry.Disconnect(20, 1000));
    std::vector<SessionRecord> expired = f.registry.Expire(1000 + 29999);
    Check(expired.empty());
    Check(f.registry.FindActor(2) != nullptr);
    Check(f.Assign(30, StockRole::Client));
    Check(f.record.actorId == 3);
}

PRISONMP_TEST(session_reservation_expires_exactly_at_grace) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const uint64_t sessionId = f.record.sessionId;
    Check(f.registry.Disconnect(20, 1000));
    std::vector<SessionRecord> expired = f.registry.Expire(1000 + 30000);
    Check(expired.size() == 1);
    Check(expired[0].sessionId == sessionId);
    Check(expired[0].actorId == 2);
    Check(expired[0].role == StockRole::Client);
    Check(expired[0].state == SessionState::Disconnected);
    Check(f.registry.FindActor(2) == nullptr);
    Check(f.Assign(30, StockRole::Client));
    Check(f.record.actorId == 2);
}

PRISONMP_TEST(session_reservation_expires_after_grace) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    Check(f.registry.Disconnect(20, 1000));
    std::vector<SessionRecord> expired = f.registry.Expire(1000 + 30001);
    Check(expired.size() == 1);
    Check(expired[0].actorId == 2);
    Check(f.registry.FindActor(2) == nullptr);
}

PRISONMP_TEST(session_expire_leaves_active_sessions_untouched) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    Check(f.Assign(21, StockRole::Client));
    const uint64_t droppedSession = f.record.sessionId;
    Check(f.registry.Disconnect(21, 1000));
    const uint64_t farFuture = 1000 + 30000 + 5000;
    std::vector<SessionRecord> expired = f.registry.Expire(farFuture);
    Check(expired.size() == 1);
    Check(expired[0].sessionId == droppedSession);
    Check(f.registry.FindActor(1) != nullptr);
    Check(f.registry.FindActor(2) != nullptr);
    Check(f.registry.FindTransport(20) != nullptr);
    Check(f.registry.FindTransport(21) == nullptr);
    Check(f.registry.ActivePlayerCount() == 2);
    Check(f.registry.Expire(farFuture).empty());
}

PRISONMP_TEST(session_expire_returns_identities_in_session_order) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const uint64_t first = f.record.sessionId;
    Check(f.Assign(21, StockRole::Client));
    const uint64_t second = f.record.sessionId;
    Check(f.registry.Disconnect(21, 1000));
    Check(f.registry.Disconnect(20, 2000));
    std::vector<SessionRecord> expired = f.registry.Expire(2000 + 30000);
    Check(expired.size() == 2);
    Check(expired[0].sessionId == first && expired[1].sessionId == second);
    Check(expired[0].actorId == 2 && expired[1].actorId == 3);
}

PRISONMP_TEST(session_rejects_second_host_with_host_conflict) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    const uint64_t firstSession = f.record.sessionId;
    Check(!f.Assign(11, StockRole::Host));
    Check(f.reason == DisconnectReason::HostConflict);
    Check(f.registry.HostTransport() == 10);
    Check(f.registry.FindActor(1)->sessionId == firstSession);
}

PRISONMP_TEST(session_host_disconnect_clears_world_ownership) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    Check(f.registry.Disconnect(10, 4000));
    Check(f.registry.HostTransport() == 0);
    Check(f.registry.FindActor(1)->state == SessionState::Disconnected);
    Check(!f.Assign(30, StockRole::Host));
    Check(f.reason == DisconnectReason::HostConflict);
    Check(!f.Assign(32, StockRole::Client));
    Check(f.reason == DisconnectReason::HostUnavailable);
    std::vector<SessionRecord> expired = f.registry.Expire(4000 + 30000);
    Check(expired.size() == 1 && expired[0].actorId == 1);
    Check(f.Assign(31, StockRole::Host));
    Check(f.record.actorId == 1);
    Check(f.registry.HostTransport() == 31);
}

PRISONMP_TEST(session_host_reconnect_restores_world_ownership) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    const uint64_t sessionId = f.record.sessionId;
    const uint64_t token = f.record.reconnectToken;
    Check(f.registry.Disconnect(10, 4000));
    Check(f.registry.HostTransport() == 0);
    Check(f.Reconnect(11, StockRole::Host, token));
    Check(f.record.sessionId == sessionId);
    Check(f.record.actorId == 1);
    Check(f.record.transportId == 11);
    Check(f.record.state == SessionState::Loading);
    Check(f.registry.HostTransport() == 11);
    Check(!f.registry.MarkReady(sessionId, 5));
    Check(f.registry.MarkReady(sessionId, 0));
    const SessionRecord* ready = f.registry.FindActor(1);
    Check(ready->state == SessionState::Ready && ready->transferId == 0);
}

PRISONMP_TEST(session_client_ready_requires_matching_inflight_transfer) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    Check(f.Assign(20, StockRole::Client));
    const uint64_t sessionId = f.record.sessionId;
    Check(!f.registry.MarkReady(sessionId, 5));
    Check(!f.registry.MarkLoading(sessionId, 0));
    Check(!f.registry.MarkLoading(9999, 5));
    Check(!f.registry.MarkReady(9999, 5));
    Check(f.registry.MarkLoading(sessionId, 7));
    Check(f.registry.FindActor(2)->state == SessionState::Loading);
    Check(f.registry.FindActor(2)->transferId == 7);
    Check(!f.registry.MarkReady(sessionId, 8));
    Check(f.registry.MarkReady(sessionId, 7));
    const SessionRecord* ready = f.registry.FindActor(2);
    Check(ready->state == SessionState::Ready && ready->transferId == 7);
    Check(!f.registry.MarkReady(sessionId, 7));
    Check(f.registry.Disconnect(20, 1000));
    Check(!f.registry.MarkLoading(sessionId, 9));
    Check(!f.registry.MarkReady(sessionId, 9));
}

PRISONMP_TEST(session_host_ready_uses_zero_transfer) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    const uint64_t sessionId = f.record.sessionId;
    Check(!f.registry.MarkReady(sessionId, 9));
    Check(f.registry.MarkReady(sessionId, 0));
    const SessionRecord* ready = f.registry.FindActor(1);
    Check(ready->state == SessionState::Ready && ready->transferId == 0);
}

PRISONMP_TEST(session_reserved_actor_counts_against_capacity_until_reclaimed) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    uint64_t token = 0;
    for (uint16_t i = 0; i < 7; ++i) {
        Check(f.Assign(static_cast<uint16_t>(20 + i), StockRole::Client));
        if (i == 0) {
            token = f.record.reconnectToken;
        }
    }
    Check(f.registry.ActivePlayerCount() == 8);
    Check(f.registry.Disconnect(20, 1000));
    Check(!f.Assign(30, StockRole::Client));
    Check(f.reason == DisconnectReason::ServerFull);
    Check(f.Reconnect(31, StockRole::Client, token));
    Check(f.record.actorId == 2);
    Check(f.registry.ActivePlayerCount() == 8);
    Check(f.registry.Disconnect(31, 2000));
    std::vector<SessionRecord> expired = f.registry.Expire(2000 + 30000);
    Check(expired.size() == 1);
    Check(f.Assign(32, StockRole::Client));
    Check(f.record.actorId == 2);
}

PRISONMP_TEST(session_clear_world_allows_new_world_with_fresh_identities) {
    Fixture f;
    Check(f.Assign(10, StockRole::Host));
    const uint64_t firstSession = f.record.sessionId;
    Check(f.Assign(20, StockRole::Client));
    Check(f.registry.MarkReady(firstSession, 0));
    f.registry.ClearWorld();
    Check(f.registry.ActivePlayerCount() == 0);
    Check(f.registry.HostTransport() == 0);
    Check(f.registry.FindTransport(10) == nullptr);
    Check(f.registry.FindTransport(20) == nullptr);
    Check(f.registry.FindActor(1) == nullptr);
    Check(f.registry.FindActor(2) == nullptr);
    Check(f.registry.Expire(~0ULL).empty());
    Check(f.Assign(11, StockRole::Host));
    Check(f.record.actorId == 1);
    Check(f.record.sessionId > firstSession);
    Check(f.registry.HostTransport() == 11);
}

PRISONMP_TEST(session_ids_are_monotonic_and_nonzero) {
    uint64_t token = 7;
    prisonmp::SessionRegistry registry([&] { return ++token; });
    prisonmp::SessionRecord record;
    prisonmp::DisconnectReason reason;
    uint64_t previous = 0;
    for (uint16_t transport : {uint16_t{10}, uint16_t{20}, uint16_t{21}, uint16_t{22}}) {
        prisonmp::SessionRequest request;
        request.role = transport == 10 ? prisonmp::StockRole::Host : prisonmp::StockRole::Client;
        Check(registry.Assign(transport, request, 0, record, reason));
        Check(record.sessionId > previous);
        previous = record.sessionId;
    }
    Check(previous != 0);
}

PRISONMP_TEST(session_tokens_follow_injected_sequence) {
    uint64_t token = 5000;
    prisonmp::SessionRegistry registry([&] { return ++token; });
    prisonmp::SessionRecord record;
    prisonmp::DisconnectReason reason;
    prisonmp::SessionRequest host;
    host.role = prisonmp::StockRole::Host;
    Check(registry.Assign(10, host, 0, record, reason));
    Check(record.reconnectToken == 5001);
    prisonmp::SessionRequest client;
    client.role = prisonmp::StockRole::Client;
    Check(registry.Assign(20, client, 0, record, reason));
    Check(record.reconnectToken == 5002);
    Check(registry.FindActor(1)->reconnectToken != registry.FindActor(2)->reconnectToken);
}

PRISONMP_TEST(session_skips_zero_tokens_from_generator) {
    uint64_t calls = 0;
    uint64_t token = 6000;
    prisonmp::SessionRegistry registry([&]() -> uint64_t {
        ++calls;
        if (calls == 1) {
            return 0;
        }
        return ++token;
    });
    prisonmp::SessionRecord record;
    prisonmp::DisconnectReason reason;
    prisonmp::SessionRequest host;
    host.role = prisonmp::StockRole::Host;
    Check(registry.Assign(10, host, 0, record, reason));
    Check(record.reconnectToken == 6001);
    Check(registry.FindActor(1) != nullptr);
}

PRISONMP_TEST(session_clear_transfer_releases_loading_binding) {
    prisonmp::SessionRegistry registry([] { return uint64_t{1}; });
    prisonmp::SessionRecord record;
    prisonmp::DisconnectReason reason;
    prisonmp::SessionRequest host;
    host.role = prisonmp::StockRole::Host;
    Check(registry.Assign(10, host, 0, record, reason));
    prisonmp::SessionRequest client;
    client.role = prisonmp::StockRole::Client;
    Check(registry.Assign(20, client, 0, record, reason));
    Check(registry.MarkLoading(record.sessionId, 77));
    Check(registry.FindTransport(20)->state == prisonmp::SessionState::Loading);
    Check(registry.FindTransport(20)->transferId == 77);
    // A failed transfer must never leave a path to readiness through the old id.
    Check(registry.ClearTransfer(record.sessionId));
    Check(registry.FindTransport(20)->state == prisonmp::SessionState::Loading);
    Check(registry.FindTransport(20)->transferId == 0);
    Check(!registry.MarkReady(record.sessionId, 77));
    // A fresh transfer can re-bind the same session.
    Check(registry.MarkLoading(record.sessionId, 78));
    Check(registry.MarkReady(record.sessionId, 78));
    Check(registry.FindTransport(20)->state == prisonmp::SessionState::Ready);
    // Clearing the stale binding of a ready session is safe cleanup.
    Check(registry.ClearTransfer(record.sessionId));
    Check(registry.FindTransport(20)->transferId == 0);
    Check(!registry.ClearTransfer(record.sessionId));
    Check(!registry.ClearTransfer(999999));
}
