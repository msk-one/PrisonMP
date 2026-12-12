#pragma once

#include "prisonmp/protocol.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

namespace prisonmp {

enum class SessionState : uint8_t { Assigned, Loading, Ready, Disconnected };

struct SessionRecord {
    uint64_t sessionId = 0;
    uint16_t transportId = 0;
    uint16_t actorId = 0;
    StockRole role = StockRole::Unknown;
    uint64_t reconnectToken = 0;
    SessionState state = SessionState::Assigned;
    uint64_t transferId = 0;
    uint64_t disconnectedAtMs = 0;
};

using TokenGenerator = std::function<uint64_t()>;

// A disconnected actor stays reserved for exactly this long before Expire
// releases it. Expire treats elapsed time >= kReconnectGraceMs as expired.
constexpr uint64_t kReconnectGraceMs = 30000;

class SessionRegistry {
public:
    explicit SessionRegistry(TokenGenerator tokens);
    // Tests only: a shorter grace than kReconnectGraceMs.
    void SetReconnectGraceMs(uint64_t graceMs) { graceMs_ = graceMs; }

    // On success returns true, sets reason to None, and writes the assigned or
    // reclaimed record to out. On failure returns false, sets reason, and
    // leaves out untouched. A transportId of 0 is reserved as the "no
    // transport" sentinel and is rejected.
    bool Assign(uint16_t transportId, const SessionRequest& request, uint64_t nowMs, SessionRecord& out, DisconnectReason& reason);
    bool MarkLoading(uint64_t sessionId, uint64_t transferId);
    bool MarkReady(uint64_t sessionId, uint64_t transferId);
    // Abort cleanup: drops the transfer binding of a Loading session without
    // touching its reconnect token, so a failed joiner can never become ready
    // through the old transfer id and can re-bind to a fresh transfer.
    bool ClearTransfer(uint64_t sessionId);
    bool Disconnect(uint16_t transportId, uint64_t nowMs);
    bool Abandon(uint16_t transportId);
    std::vector<SessionRecord> Expire(uint64_t nowMs);

    // Returned pointers reference live records; they stay valid until that
    // record is erased (Abandon, Expire, or ClearWorld).
    const SessionRecord* FindTransport(uint16_t transportId) const;
    const SessionRecord* FindActor(uint16_t actorId) const;
    uint16_t HostTransport() const;
    // Number of records not in the Disconnected state (host plus players).
    size_t ActivePlayerCount() const;
    void ClearWorld();
    // The server serves its own world: players join without a host session,
    // and the first free player gets actor 1 as a Client.
    void SetServerAuthority(bool enabled) { serverAuthority_ = enabled; }
    // Makes the ready actor-1 player of a server-authority world the stock
    // host: the elected simulator.
    bool PromoteToHost(uint64_t sessionId);

private:
    std::map<uint64_t, SessionRecord>::iterator FindDisconnected(uint64_t token, StockRole role);
    SessionRecord MakeRecord(uint16_t transportId, uint16_t actorId, StockRole role);
    uint64_t NextToken();

    TokenGenerator tokens_;
    std::map<uint64_t, SessionRecord> records_;
    uint64_t nextSessionId_ = 1;
    bool serverAuthority_ = false;
    uint64_t graceMs_ = kReconnectGraceMs;
};

} // namespace prisonmp
