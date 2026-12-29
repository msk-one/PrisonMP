#include "prisonmp/snapshot_coordinator.h"

#include "prisonmp/stock_save.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

static_assert(prisonmp::kSnapshotMaxChunks == prisonmp::kSnapshotMaxChunksEnvelope,
              "coordinator and save-data envelope chunk bounds must stay equal");

namespace prisonmp {

bool SnapshotCoordinator::Active() const {
    return progress_.state != SnapshotState::Idle && progress_.state != SnapshotState::Aborted &&
        progress_.state != SnapshotState::Ready;
}

bool SnapshotCoordinator::IsCurrent(uint64_t transferId, SnapshotState expected) const {
    return Active() && progress_.transferId == transferId && progress_.state == expected;
}

bool SnapshotCoordinator::NextSequence(uint64_t sequence) const {
    return sequence == progress_.sequence + 1;
}

void SnapshotCoordinator::AbortInternal(DisconnectReason reason) {
    progress_.state = SnapshotState::Aborted;
    progress_.abortReason = reason;
    buffer_.clear();
    receivedChunks_ = 0;
}

bool SnapshotCoordinator::Begin(uint16_t joinerActor, uint64_t nowMs, SnapshotProgress& out, DisconnectReason& reason) {
    if (joinerActor == 0 || (joinerActor > kMaxActorId && joinerActor != kCheckpointActorId)) {
        reason = DisconnectReason::Malformed;
        return false;
    }
    if (Active()) {
        reason = DisconnectReason::Aborted;
        return false;
    }
    progress_ = SnapshotProgress{};
    progress_.transferId = nextTransferId_++;
    progress_.joinerActor = joinerActor;
    progress_.state = SnapshotState::Pausing;
    beganMs_ = nowMs;
    stateEnteredMs_ = nowMs;
    lastChunkAtMs_ = nowMs;
    out = progress_;
    reason = DisconnectReason::None;
    return true;
}

bool SnapshotCoordinator::Paused(uint64_t transferId, int32_t previousSpeed, uint64_t sequence, uint64_t nowMs) {
    if (!IsCurrent(transferId, SnapshotState::Pausing) || !NextSequence(sequence)) {
        return false;
    }
    progress_.state = SnapshotState::DrainingGameplay;
    progress_.sequence = sequence;
    progress_.previousSpeed = previousSpeed;
    stateEnteredMs_ = nowMs;
    return true;
}

bool SnapshotCoordinator::Drain(uint64_t transferId, uint64_t sequence, uint64_t nowMs) {
    if (!IsCurrent(transferId, SnapshotState::DrainingGameplay) || !NextSequence(sequence)) {
        return false;
    }
    progress_.state = SnapshotState::Serializing;
    progress_.sequence = sequence;
    stateEnteredMs_ = nowMs;
    return true;
}

bool SnapshotCoordinator::Serializing(uint64_t transferId, uint32_t chunks, uint32_t, uint64_t nowMs) {
    if (!IsCurrent(transferId, SnapshotState::Serializing)) {
        return false;
    }
    if (chunks == 0 || chunks > kSnapshotMaxChunks) {
        AbortInternal(DisconnectReason::Malformed);
        return false;
    }
    buffer_.clear();
    buffer_.reserve(static_cast<size_t>(std::min<uint64_t>(
        static_cast<uint64_t>(chunks) * 32767, kSnapshotMaxCompressedBytes)));
    receivedChunks_ = 0;
    progress_.expectedChunks = chunks;
    progress_.state = SnapshotState::TransferringChunks;
    stateEnteredMs_ = nowMs;
    lastChunkAtMs_ = nowMs;
    return true;
}

bool SnapshotCoordinator::PushChunk(uint64_t transferId, const std::vector<uint8_t>& stockPayload, uint64_t nowMs) {
    if (!IsCurrent(transferId, SnapshotState::TransferringChunks)) {
        return false;
    }
    if (receivedChunks_ >= progress_.expectedChunks) {
        return false;
    }
    StockSaveChunkView view{0, nullptr, 0};
    if (!DecodeStockChunk(stockPayload, view)) {
        return false;
    }
    if (static_cast<uint64_t>(view.size) > kSnapshotMaxCompressedBytes - buffer_.size()) {
        AbortInternal(DisconnectReason::TooLarge);
        return false;
    }
    buffer_.insert(buffer_.end(), view.data, view.data + view.size);
    ++receivedChunks_;
    lastChunkAtMs_ = nowMs;
    if (receivedChunks_ == progress_.expectedChunks) {
        progress_.state = SnapshotState::LoadingOnClient;
        stateEnteredMs_ = nowMs;
    }
    return true;
}

void SnapshotCoordinator::ChunkDelivered(uint64_t transferId, uint64_t nowMs) {
    if (IsCurrent(transferId, SnapshotState::LoadingOnClient)) {
        stateEnteredMs_ = nowMs;
    }
}

bool SnapshotCoordinator::Loaded(uint64_t transferId, uint64_t size, const Sha256Digest& digest, uint64_t nowMs) {
    if (!IsCurrent(transferId, SnapshotState::LoadingOnClient)) {
        return false;
    }
    Sha256Digest actual{};
    const bool matches = size == buffer_.size() && Sha256(buffer_.data(), buffer_.size(), actual) && actual == digest;
    if (!matches) {
        AbortInternal(DisconnectReason::SnapshotMismatch);
        return false;
    }
    progress_.compressedSize = size;
    progress_.state = SnapshotState::ResumingHost;
    stateEnteredMs_ = nowMs;
    return true;
}

bool SnapshotCoordinator::Resumed(uint64_t transferId, uint64_t nowMs) {
    if (!IsCurrent(transferId, SnapshotState::ResumingHost)) {
        return false;
    }
    progress_.state = SnapshotState::Ready;
    stateEnteredMs_ = nowMs;
    return true;
}

bool SnapshotCoordinator::Abort(uint64_t transferId, DisconnectReason reason) {
    if (!Active() || progress_.transferId != transferId) {
        return false;
    }
    if (reason == DisconnectReason::None || static_cast<uint16_t>(reason) > static_cast<uint16_t>(DisconnectReason::Aborted)) {
        return false;
    }
    AbortInternal(reason);
    return true;
}

void SnapshotCoordinator::Tick(uint64_t nowMs) {
    if (!Active()) {
        return;
    }
    // What a big prison may take longer to load, the whole transfer may too.
    const uint64_t loadMs = SnapshotLoadTimeoutMs(buffer_.size());
    const int64_t totalMs = static_cast<int64_t>(nowMs) - static_cast<int64_t>(beganMs_);
    if (totalMs > static_cast<int64_t>(kSnapshotTotalTimeoutMs + (loadMs - kSnapshotLoadResumeTimeoutMs))) {
        AbortInternal(DisconnectReason::Timeout);
        return;
    }
    const int64_t inStateMs = static_cast<int64_t>(nowMs) - static_cast<int64_t>(stateEnteredMs_);
    const int64_t sinceChunkMs = static_cast<int64_t>(nowMs) - static_cast<int64_t>(lastChunkAtMs_);
    switch (progress_.state) {
    case SnapshotState::Pausing:
        if (inStateMs > static_cast<int64_t>(kSnapshotPauseTimeoutMs)) {
            AbortInternal(DisconnectReason::Timeout);
        }
        break;
    case SnapshotState::DrainingGameplay:
        if (inStateMs > static_cast<int64_t>(kSnapshotPauseDrainTimeoutMs)) {
            AbortInternal(DisconnectReason::Timeout);
        }
        break;
    case SnapshotState::TransferringChunks:
        if (sinceChunkMs > static_cast<int64_t>(kSnapshotChunkInactivityTimeoutMs)) {
            AbortInternal(DisconnectReason::Timeout);
        }
        break;
    case SnapshotState::LoadingOnClient:
        if (inStateMs > static_cast<int64_t>(loadMs)) {
            AbortInternal(DisconnectReason::Timeout);
        }
        break;
    case SnapshotState::ResumingHost:
        if (inStateMs > static_cast<int64_t>(kSnapshotLoadResumeTimeoutMs)) {
            AbortInternal(DisconnectReason::Timeout);
        }
        break;
    default:
        break;
    }
}

const SnapshotProgress* SnapshotCoordinator::Progress() const {
    return &progress_;
}

const std::vector<uint8_t>& SnapshotCoordinator::CompressedSnapshot() const {
    return buffer_;
}

} // namespace prisonmp
