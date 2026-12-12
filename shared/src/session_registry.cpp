#include "prisonmp/session_registry.h"

#include <utility>

namespace prisonmp {

namespace {

constexpr uint16_t kHostActor = 1;
constexpr uint16_t kFirstPlayerActor = 2;
constexpr int kMaxTokenAttempts = 16;

bool IsActive(const SessionRecord& record) {
    return record.state != SessionState::Disconnected;
}

} // namespace

SessionRegistry::SessionRegistry(TokenGenerator tokens) : tokens_(std::move(tokens)) {}

bool SessionRegistry::Assign(uint16_t transportId, const SessionRequest& request, uint64_t nowMs, SessionRecord& out, DisconnectReason& reason) {
    (void)nowMs;
    if (transportId == 0) {
        reason = DisconnectReason::Malformed;
        return false;
    }
    if (FindTransport(transportId) != nullptr) {
        reason = DisconnectReason::Malformed;
        return false;
    }
    if (request.role != StockRole::Host && request.role != StockRole::Client) {
        reason = DisconnectReason::Malformed;
        return false;
    }
    if (request.reconnectToken != 0) {
        auto it = FindDisconnected(request.reconnectToken, request.role);
        if (it == records_.end()) {
            reason = DisconnectReason::InvalidSession;
            return false;
        }
        SessionRecord& record = it->second;
        record.transportId = transportId;
        record.state = SessionState::Loading;
        record.transferId = 0;
        record.disconnectedAtMs = 0;
        reason = DisconnectReason::None;
        out = record;
        return true;
    }
    if (request.role == StockRole::Host) {
        for (const auto& entry : records_) {
            if (entry.second.role == StockRole::Host) {
                reason = DisconnectReason::HostConflict;
                return false;
            }
        }
        SessionRecord record = MakeRecord(transportId, kHostActor, StockRole::Host);
        auto inserted = records_.emplace(record.sessionId, record);
        reason = DisconnectReason::None;
        out = inserted.first->second;
        return true;
    }
    bool hostActive = false;
    for (const auto& entry : records_) {
        if (entry.second.role == StockRole::Host && IsActive(entry.second)) {
            hostActive = true;
            break;
        }
    }
    if (!hostActive && !serverAuthority_) {
        reason = DisconnectReason::HostUnavailable;
        return false;
    }
    // With the server as the authority the first free player takes actor 1:
    // it joins like any player and becomes the simulator once loaded.
    const uint16_t firstActor =
        serverAuthority_ && FindActor(kHostActor) == nullptr ? kHostActor : kFirstPlayerActor;
    for (uint16_t actor = firstActor; actor <= kMaxActorId; ++actor) {
        if (FindActor(actor) != nullptr) {
            continue;
        }
        SessionRecord record = MakeRecord(transportId, actor, StockRole::Client);
        auto inserted = records_.emplace(record.sessionId, record);
        reason = DisconnectReason::None;
        out = inserted.first->second;
        return true;
    }
    reason = DisconnectReason::ServerFull;
    return false;
}

bool SessionRegistry::PromoteToHost(uint64_t sessionId) {
    auto it = records_.find(sessionId);
    if (!serverAuthority_ || it == records_.end() || it->second.actorId != kHostActor ||
        it->second.role != StockRole::Client || it->second.state != SessionState::Ready) {
        return false;
    }
    it->second.role = StockRole::Host;
    it->second.transferId = 0;
    return true;
}

bool SessionRegistry::MarkLoading(uint64_t sessionId, uint64_t transferId) {
    auto it = records_.find(sessionId);
    if (it == records_.end() || !IsActive(it->second) || transferId == 0) {
        return false;
    }
    it->second.state = SessionState::Loading;
    it->second.transferId = transferId;
    return true;
}

bool SessionRegistry::MarkReady(uint64_t sessionId, uint64_t transferId) {
    auto it = records_.find(sessionId);
    if (it == records_.end() || !IsActive(it->second)) {
        return false;
    }
    SessionRecord& record = it->second;
    if (record.role == StockRole::Host) {
        if (transferId != 0) {
            return false;
        }
        record.state = SessionState::Ready;
        record.transferId = 0;
        return true;
    }
    if (transferId == 0 || record.state != SessionState::Loading || record.transferId != transferId) {
        return false;
    }
    record.state = SessionState::Ready;
    return true;
}

bool SessionRegistry::ClearTransfer(uint64_t sessionId) {
    auto it = records_.find(sessionId);
    if (it == records_.end() || !IsActive(it->second) || it->second.transferId == 0) {
        return false;
    }
    it->second.transferId = 0;
    return true;
}

bool SessionRegistry::Disconnect(uint16_t transportId, uint64_t nowMs) {
    for (auto& entry : records_) {
        SessionRecord& record = entry.second;
        if (record.transportId != transportId || !IsActive(record)) {
            continue;
        }
        record.state = SessionState::Disconnected;
        record.transportId = 0;
        record.transferId = 0;
        record.disconnectedAtMs = nowMs;
        return true;
    }
    return false;
}

bool SessionRegistry::Abandon(uint16_t transportId) {
    if (transportId == 0) {
        return false;
    }
    for (auto it = records_.begin(); it != records_.end(); ++it) {
        if (it->second.transportId == transportId && IsActive(it->second)) {
            records_.erase(it);
            return true;
        }
    }
    return false;
}

std::vector<SessionRecord> SessionRegistry::Expire(uint64_t nowMs) {
    std::vector<SessionRecord> expired;
    for (auto it = records_.begin(); it != records_.end();) {
        const SessionRecord& record = it->second;
        const bool due = record.state == SessionState::Disconnected &&
            nowMs >= record.disconnectedAtMs &&
            nowMs - record.disconnectedAtMs >= graceMs_;
        if (!due) {
            ++it;
            continue;
        }
        expired.push_back(record);
        it = records_.erase(it);
    }
    return expired;
}

const SessionRecord* SessionRegistry::FindTransport(uint16_t transportId) const {
    for (const auto& entry : records_) {
        if (entry.second.transportId == transportId) {
            return &entry.second;
        }
    }
    return nullptr;
}

const SessionRecord* SessionRegistry::FindActor(uint16_t actorId) const {
    for (const auto& entry : records_) {
        if (entry.second.actorId == actorId) {
            return &entry.second;
        }
    }
    return nullptr;
}

uint16_t SessionRegistry::HostTransport() const {
    for (const auto& entry : records_) {
        if (entry.second.role == StockRole::Host && IsActive(entry.second)) {
            return entry.second.transportId;
        }
    }
    return 0;
}

size_t SessionRegistry::ActivePlayerCount() const {
    size_t count = 0;
    for (const auto& entry : records_) {
        if (IsActive(entry.second)) {
            ++count;
        }
    }
    return count;
}

void SessionRegistry::ClearWorld() {
    records_.clear();
}

std::map<uint64_t, SessionRecord>::iterator SessionRegistry::FindDisconnected(uint64_t token, StockRole role) {
    for (auto it = records_.begin(); it != records_.end(); ++it) {
        const SessionRecord& record = it->second;
        if (record.state == SessionState::Disconnected && record.reconnectToken == token && record.role == role) {
            return it;
        }
    }
    return records_.end();
}

SessionRecord SessionRegistry::MakeRecord(uint16_t transportId, uint16_t actorId, StockRole role) {
    SessionRecord record;
    record.sessionId = nextSessionId_++;
    record.transportId = transportId;
    record.actorId = actorId;
    record.role = role;
    record.reconnectToken = NextToken();
    record.state = SessionState::Assigned;
    return record;
}

uint64_t SessionRegistry::NextToken() {
    for (int attempt = 0; attempt < kMaxTokenAttempts; ++attempt) {
        const uint64_t token = tokens_();
        if (token != 0) {
            return token;
        }
    }
    return nextSessionId_;
}

} // namespace prisonmp
