#include "game_snapshot.h"

#include "prisonmp/crypto.h"
#include "prisonmp/stock_save.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace prisonmp {

bool SnapshotChunkAcceptor::Begin(uint64_t transferId, uint32_t chunkCount) {
    if (active_ || transferId == 0 || chunkCount == 0 ||
        chunkCount > kSnapshotMaxChunks) {
        return false;
    }
    transferId_ = transferId;
    chunkCount_ = chunkCount;
    nextIndex_ = 0;
    totalBytes_ = 0;
    active_ = true;
    return true;
}

bool SnapshotChunkAcceptor::Accept(uint64_t transferId, uint32_t chunkIndex, size_t payloadSize) {
    if (!active_ || transferId != transferId_ || chunkIndex != nextIndex_ ||
        nextIndex_ >= chunkCount_ || payloadSize > kMaxStockPayloadBytes || payloadSize == 0) {
        return false;
    }
    if (payloadSize > kSnapshotMaxCompressedBytes - totalBytes_) {
        active_ = false;
        return false;
    }
    ++nextIndex_;
    totalBytes_ += payloadSize;
    return true;
}

void SnapshotChunkAcceptor::Abort() {
    transferId_ = 0;
    chunkCount_ = 0;
    nextIndex_ = 0;
    totalBytes_ = 0;
    active_ = false;
}

GameSnapshotDriver::GameSnapshotDriver(Dependencies dependencies)
    : deps_(std::move(dependencies)) {
}

void GameSnapshotDriver::OnSnapshotControl(const SnapshotControl& control, uint16_t localActor,
                                           bool localIsHost) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (control.actorId != localActor) {
        return;
    }
    switch (control.phase) {
    case SnapshotPhase::Pause: {
        if (state_ != SnapshotClientState::Idle &&
            state_ != SnapshotClientState::Complete &&
            state_ != SnapshotClientState::Aborted) {
            deps_.log("snapshot-driver: pause while busy");
            return;
        }
        localIsHost_ = localIsHost;
        transferId_ = control.transferId;
        gameplayTarget_ = control.gameplaySequence;
        pauseStartedMs_ = CurrentTimeMs();
        worldLoadObserved_ = false;
        readySignalled_ = false;
        acceptor_.Abort();
        hashBuffer_.clear();
        outbox_.clear();
        previousSpeed_ = 0;
        speedCapturedOk_ = false;
        appliedSpeedZero_ = false;
        speedChangePending_ = false;
        pausedReported_ = false;
        if (!localIsHost) {
            // A joiner has no world until the snapshot loads,
            // so there is no simulation to pause and no stock speed callback
            // to confirm against, and the save count can arrive right after
            // this control. Resume applies the host's prior speed instead.
            state_ = SnapshotClientState::Paused;
            deps_.log("snapshot-driver: joiner-paused-without-world");
            break;
        }
        // Fail closed: without a valid prior-speed observation we must not
        // request speed 0 (there would be nothing valid to restore), must not
        // arm a restore-to-zero, and must not report Paused. The transfer
        // aborts through the validated server path instead.
        int32_t observed = 0;
        if (!deps_.readSpeed || !deps_.readSpeed(&observed)) {
            deps_.log("snapshot-driver: prior-speed-read-failed");
            FailPauseAndReport(DisconnectReason::Malformed);
            return;
        }
        previousSpeed_ = observed;
        speedCapturedOk_ = true;
        // Deliver speed 0 through the proven wrong-thread dispatch queue: a
        // same-thread submission cannot reach the stock RPC handler (live:
        // +8 misses its map, base never returns), while every queued
        // submission is pumped on the game thread in FIFO order. A local
        // ConfirmSpeed control behind it proves actual application here
        // before Paused is ever emitted.
        QueueSpeedChange(0);
        state_ = SnapshotClientState::AwaitingSpeedConfirm;
        break;
    }
    case SnapshotPhase::Resume: {
        if (transferId_ != control.transferId) {
            return;
        }
        // Best-effort restore through the same proven queued path; the
        // client must never claim an unconfirmed restore, but the transfer
        // outcome no longer depends on it. The in-flight confirmation is
        // moot after resume: clear the pending flag so a stale ConfirmSpeed
        // can never queue a duplicate restore.
        QueueSpeedChange(localIsHost_ ? previousSpeed_ : control.previousSpeed);
        appliedSpeedZero_ = false;
        speedChangePending_ = false;
        if (localIsHost_) {
            SnapshotControl resumed{};
            resumed.transferId = transferId_;
            resumed.phase = SnapshotPhase::Resumed;
            resumed.sequence = 2;
            outbox_.push_back(SnapshotOutgoingEvent{false, 0, resumed});
            state_ = SnapshotClientState::Idle;
            transferId_ = 0;
        } else if (state_ == SnapshotClientState::AwaitingResume ||
                   state_ == SnapshotClientState::Loading) {
            state_ = SnapshotClientState::Complete;
        }
        break;
    }
    case SnapshotPhase::Abort: {
        if (transferId_ != control.transferId && transferId_ != 0) {
            return;
        }
        QueueRestoreIfEligible();
        acceptor_.Abort();
        hashBuffer_.clear();
        // Drop queued server controls (the transfer is dead; the server
        // rejects stale ones anyway) but KEEP queued speed changes: the
        // restore must still reach the stock dispatch queue.
        outbox_.erase(
            std::remove_if(outbox_.begin(), outbox_.end(),
                           [](const SnapshotOutgoingEvent& queued) {
                               return !queued.isSpeedChange;
                           }),
            outbox_.end());
        transferId_ = 0;
        state_ = SnapshotClientState::Aborted;
        break;
    }
    default:
        break;
    }
}

bool GameSnapshotDriver::OnSaveCount(uint64_t transferId, uint32_t chunks) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (transferId_ != transferId || localIsHost_ ||
        (state_ != SnapshotClientState::Paused && state_ != SnapshotClientState::Loading)) {
        return false;
    }
    if (!acceptor_.Begin(transferId, chunks)) {
        return false;
    }
    hashBuffer_.clear();
    state_ = SnapshotClientState::Loading;
    return true;
}

bool GameSnapshotDriver::OnSaveData(uint64_t transferId, uint32_t chunkIndex, uint32_t chunkCount,
                                    const std::vector<uint8_t>& stockPayload) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (transferId_ != transferId || !acceptor_.Active() ||
        chunkCount != acceptor_.ChunkCount() ||
        state_ != SnapshotClientState::Loading) {
        return false;
    }
    // Hash the actual stock bytes: the extracted MemoryBlock content, exactly
    // what the coordinator reassembles and what the stock receiver consumes.
    StockSaveChunkView view{0, nullptr, 0};
    if (!DecodeStockChunk(stockPayload, view)) {
        return false;
    }
    if (!acceptor_.Accept(transferId, chunkIndex, view.size)) {
        return false;
    }
    hashBuffer_.insert(hashBuffer_.end(), view.data, view.data + view.size);
    return true;
}

void GameSnapshotDriver::OnSaveDecompressSucceeded() {
    // Diagnostics only: the earlier-stage decompression signal. The sole
    // Loaded-releasing evidence is the correlated SaveWorldLoad success.
    std::lock_guard<std::mutex> lock(mutex_);
    deps_.log("snapshot-driver: decompress-succeeded (earlier-stage, not a Loaded gate)");
}

void GameSnapshotDriver::OnWorldLoadSucceeded() {
    std::lock_guard<std::mutex> lock(mutex_);
    worldLoadObserved_ = true;
}

void GameSnapshotDriver::OnSaveDecompressFailed() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != SnapshotClientState::Loading &&
        state_ != SnapshotClientState::AwaitingSpeedConfirm &&
        state_ != SnapshotClientState::Paused) {
        deps_.log("snapshot-driver: decompress-failed-unexpected");
        return;
    }
    deps_.log("snapshot-driver: decompress-failed");
    FailPauseAndReport(DisconnectReason::Malformed);
}

void GameSnapshotDriver::OnWorldLoadFailed() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != SnapshotClientState::Loading) {
        deps_.log("snapshot-driver: world-load-failed-unexpected");
        return;
    }
    deps_.log("snapshot-driver: world-load-failed");
    FailPauseAndReport(DisconnectReason::Malformed);
}

void GameSnapshotDriver::AbortLocal(DisconnectReason reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    QueueRestoreIfEligible();
    acceptor_.Abort();
    hashBuffer_.clear();
    // Keep queued speed changes (the restore must reach the stock dispatch
    // queue); drop any pending server controls.
    outbox_.erase(
        std::remove_if(outbox_.begin(), outbox_.end(),
                       [](const SnapshotOutgoingEvent& queued) {
                           return !queued.isSpeedChange;
                       }),
        outbox_.end());
    transferId_ = 0;
    abortReason_ = reason;
    state_ = SnapshotClientState::Aborted;
}

void GameSnapshotDriver::QueueSpeedChange(int32_t speed) {
    SnapshotOutgoingEvent event{};
    event.isSpeedChange = true;
    event.speed = speed;
    outbox_.push_back(event);
    if (speed == 0) {
        speedChangePending_ = true;
    }
}

void GameSnapshotDriver::QueueRestoreIfEligible() {
    // Restore when this client either confirmed speed 0 or REQUESTED it and
    // the confirmation is still in flight: a queued speed 0 may already have
    // run on the stock game-thread pump while ConfirmSpeed is behind it on
    // the FIFO queue, and an abort in that window must not leave the host
    // frozen at speed 0. Exactly one restore is ever queued; a client that
    // never requested speed 0 with a valid prior observation restores
    // nothing (no invented prior speed).
    const bool restoreDue =
        (appliedSpeedZero_ || speedChangePending_) && speedCapturedOk_;
    appliedSpeedZero_ = false;
    speedChangePending_ = false;
    if (restoreDue) {
        QueueSpeedChange(previousSpeed_);
        // Restoring a paused room is no new pause of ours to undo.
        speedChangePending_ = false;
    }
}

void GameSnapshotDriver::OnSpeedConfirm() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != SnapshotClientState::AwaitingSpeedConfirm) {
        deps_.log("snapshot-driver: speed-confirm-unexpected");
        return;
    }
    int32_t applied = -1;
    if (!deps_.readSpeed || !deps_.readSpeed(&applied)) {
        // Fail closed: without a readable speed nothing can be confirmed.
        deps_.log("snapshot-driver: speed-confirm-failed applied=unreadable");
        FailPauseAndReport(DisconnectReason::Malformed);
        return;
    }
    if (applied == 0) {
        MarkSpeedZeroApplied();
        return;
    }
    // Stock runs the typed RPC 96 callback in a later
    // dispatch stage than this control, so the old speed here only means the
    // callback has not run yet. OnSpeedObserved completes the confirmation;
    // the server pause timeout bounds the wait and its Abort restores speed.
    char note[96];
    std::snprintf(note, sizeof(note),
                  "snapshot-driver: speed-confirm-deferred applied=%d", applied);
    deps_.log(note);
}

void GameSnapshotDriver::OnSpeedObserved(int32_t value) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != SnapshotClientState::AwaitingSpeedConfirm) {
        return;
    }
    int32_t applied = -1;
    if (value == 0 && deps_.readSpeed && deps_.readSpeed(&applied) && applied == 0) {
        MarkSpeedZeroApplied();
        return;
    }
    char note[96];
    std::snprintf(note, sizeof(note),
                  "snapshot-driver: speed-observed-not-zero value=%d applied=%d", value, applied);
    deps_.log(note);
}

void GameSnapshotDriver::MarkSpeedZeroApplied() {
    appliedSpeedZero_ = true;
    speedChangePending_ = false;
    deps_.log("snapshot-driver: speed-zero-applied");
    state_ = SnapshotClientState::Paused;
}

void GameSnapshotDriver::FailPauseAndReport(DisconnectReason reason) {
    // Restore when speed 0 was either confirmed or is still in flight behind
    // its confirmation control; a client that never requested speed 0 with a
    // valid prior observation restores nothing (no invented prior speed).
    QueueRestoreIfEligible();
    acceptor_.Abort();
    hashBuffer_.clear();
    SnapshotOutgoingEvent event{};
    event.control.transferId = transferId_;
    event.control.phase = SnapshotPhase::Abort;
    event.control.reason = reason;
    outbox_.push_back(event);
    transferId_ = 0;
    state_ = SnapshotClientState::Aborted;
}

bool GameSnapshotDriver::TryEmitPaused(SnapshotControl& out) {
    // Host only: report Paused once the gameplay barrier echo has caught up
    // and the queue-thread stock sends have drained. Short bounded polls: the
    // ENet worker polls this; the game thread is never waited on. A drain
    // that has not completed by the deadline fails closed: no Paused claim,
    // no authorization replay - the transfer aborts through the server path.
    if (!localIsHost_ || state_ != SnapshotClientState::Paused || pausedReported_) {
        return false;
    }
    const uint64_t received = deps_.receivedGameplay ? deps_.receivedGameplay() : 0;
    if (received < gameplayTarget_) {
        return false;
    }
    if (deps_.outboundDrained && !deps_.outboundDrained()) {
        if (CurrentTimeMs() - pauseStartedMs_ < pauseDrainDeadlineMs_) {
            return false;
        }
        deps_.log("snapshot-driver: pause-drain-timeout");
        FailPauseAndReport(DisconnectReason::Timeout);
        return false;
    }
    out = SnapshotControl{};
    out.transferId = transferId_;
    out.phase = SnapshotPhase::Paused;
    out.sequence = 1;
    out.previousSpeed = previousSpeed_;
    out.gameplaySequence = received;
    outbox_.push_back(SnapshotOutgoingEvent{false, 0, out});
    pausedReported_ = true;
    return true;
}

bool GameSnapshotDriver::TryEmitLoaded(SnapshotControl& out) {
    if (localIsHost_ || state_ != SnapshotClientState::Loading || !acceptor_.Complete() ||
        !worldLoadObserved_) {
        return false;
    }
    Sha256Digest digest{};
    if (!Sha256(hashBuffer_.data(), hashBuffer_.size(), digest)) {
        return false;
    }
    out = SnapshotControl{};
    out.transferId = transferId_;
    out.phase = SnapshotPhase::Loaded;
    out.sequence = 2;
    out.compressedSize = acceptor_.TotalBytes();
    out.digest = digest;
    outbox_.push_back(SnapshotOutgoingEvent{false, 0, out});
    state_ = SnapshotClientState::AwaitingResume;
    return true;
}

bool GameSnapshotDriver::PollEvent(SnapshotOutgoingEvent& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    SnapshotControl emitted;
    TryEmitPaused(emitted);
    TryEmitLoaded(emitted);
    if (outbox_.empty()) {
        return false;
    }
    out = outbox_.front();
    outbox_.erase(outbox_.begin());
    return true;
}

bool GameSnapshotDriver::PollSessionReady(uint64_t* transferIdOut) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (localIsHost_ || state_ != SnapshotClientState::Complete || readySignalled_) {
        return false;
    }
    readySignalled_ = true;
    *transferIdOut = transferId_;
    return true;
}

SnapshotClientState GameSnapshotDriver::State() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

uint64_t GameSnapshotDriver::TransferId() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return transferId_;
}

} // namespace prisonmp
