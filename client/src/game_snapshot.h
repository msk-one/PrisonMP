#pragma once

// Game-side coordinated snapshot driver. The pure envelope validator
// (SnapshotChunkAcceptor) is covered directly by unit tests; GameSnapshotDriver
// is the thin policy layer the game proxy wires to the signature-proven stock
// operations. Game-facing calls only ever run on the game thread (via custom
// RPC 144 control dispatch); save-data envelopes are validated on the ENet
// worker and re-sent to stock through the receive dispatcher, which marshals
// onto the game thread itself.

#include "prisonmp/protocol.h"
#include "prisonmp/snapshot_coordinator.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace prisonmp {

// Bound for the short internal polls that check queue-thread send drain
// before the host reports Paused. Missing the bound aborts the transfer; it
// never emits an unproven Paused claim.
constexpr uint64_t kPauseDrainDeadlineMs = 2000;

// Strict validator for the numbered save-data envelopes the server adds
// around stock RPC 3 chunks (the stock wire itself carries no index).
// Rejects stale transfer ids, duplicates, gaps, and byte overflows.
class SnapshotChunkAcceptor {
public:
    bool Begin(uint64_t transferId, uint32_t chunkCount);
    bool Accept(uint64_t transferId, uint32_t chunkIndex, size_t payloadSize);
    void Abort();

    uint64_t TransferId() const { return transferId_; }
    uint32_t ChunkCount() const { return chunkCount_; }
    uint32_t ExpectedIndex() const { return nextIndex_; }
    uint64_t TotalBytes() const { return totalBytes_; }
    bool Active() const { return active_; }
    bool Complete() const { return active_ && nextIndex_ == chunkCount_; }

private:
    uint64_t transferId_ = 0;
    uint32_t chunkCount_ = 0;
    uint32_t nextIndex_ = 0;
    uint64_t totalBytes_ = 0;
    bool active_ = false;
};

enum class SnapshotClientState {
    Idle,
    AwaitingSpeedConfirm, // speed 0 requested through the proven queued path; awaiting the game-thread confirmation control
    Paused,               // speed zero confirmed applied; awaiting Resume or Abort
    Loading,              // joiner: accepting save-data envelopes
    AwaitingResume,       // joiner: Loaded reported; waiting for the Resume control
    Complete,             // joiner: SessionReady signalled for the transfer
    Aborted,
};

// One queued action for the transport thread: either a snapshot control to
// send to the server, or a stock game-speed change to deliver through the
// proven wrong-thread dispatch queue (followed by a local ConfirmSpeed
// control so the game thread confirms actual application before Paused).
struct SnapshotOutgoingEvent {
    bool isSpeedChange = false;
    int32_t speed = 0;
    SnapshotControl control{};
};

class GameSnapshotDriver {
public:
    struct Dependencies {
        // Reads the stock speed float through the signature-proven location
        // (SEH-guarded inside the proxy implementation). False when the value
        // cannot be observed; the driver then fails closed.
        std::function<bool(int32_t* speedOut)> readSpeed;
        // Count of reliable gameplay messages the transport has received so
        // far (server gameplay sequence barrier echo).
        std::function<uint64_t()> receivedGameplay;
        // True once the host's queue-thread stock sends have drained.
        std::function<bool()> outboundDrained;
        std::function<void(const char* note)> log;
    };

    explicit GameSnapshotDriver(Dependencies dependencies);

    // --- game thread (custom RPC 144 control dispatch) ---
    void OnSnapshotControl(const SnapshotControl& control, uint16_t localActor, bool localIsHost);
    // Local confirmation control, submitted behind a queued speed change on
    // the same FIFO dispatch queue: proves actual application on the game
    // thread before Paused is ever emitted.
    void OnSpeedConfirm();
    // Stock GameSpeedCallback observation (after the original wrote the
    // value). Stock runs that callback in a later dispatch stage than the
    // ConfirmSpeed control, so this completes a deferred confirmation.
    void OnSpeedObserved(int32_t value);

    // --- transport thread (ENet worker) ---
    // Binds the stock save count (RPC 1) to the active transfer.
    bool OnSaveCount(uint64_t transferId, uint32_t chunks);
    // Validates one save-data envelope and records the exact stock bytes for
    // the load digest. Returns false on stale/duplicate/out-of-order or
    // overflowing envelopes. `stockPayload` is the wire-framed RPC 3 payload;
    // the hashed bytes are the decoded block content.
    bool OnSaveData(uint64_t transferId, uint32_t chunkIndex, uint32_t chunkCount,
                    const std::vector<uint8_t>& stockPayload);
    // Observed through the pinned stock save decompression continuation
    // (invoked once per save after the final chunk): the second argument is
    // the decompressed block - non-null on success, null on failure. This is
    // an earlier-stage signal: it must NEVER release Loaded by itself.
    void OnSaveDecompressSucceeded();
    // Decompression failed (null block on the continuation): fail closed
    // immediately instead of waiting for the bounded timeout.
    void OnSaveDecompressFailed();
    // Observed through the pinned synchronous save/world-load result point
    // (0x7CC2D0, correlated to the active continuation's block): only this
    // releases Loaded, after the complete valid transfer.
    void OnWorldLoadSucceeded();
    // The world-load result reported failure: fail closed immediately.
    void OnWorldLoadFailed();
    void AbortLocal(DisconnectReason reason);

    // --- transport thread (polled by the session driver) ---
    // Fills the next queued action (server control or stock speed change).
    bool PollEvent(SnapshotOutgoingEvent& out);
    // Joiner only: true exactly once after Resume has been applied locally;
    // the proxy then sends SessionReady with the bound transfer id.
    bool PollSessionReady(uint64_t* transferIdOut);

    // Test-only tuning for the bounded drain polls (same pattern as the
    // session adapter's awaiting timeout); production keeps the default.
    void SetPauseDrainDeadlineMs(uint64_t ms) { pauseDrainDeadlineMs_ = ms; }

    SnapshotClientState State() const;
    uint64_t TransferId() const;

private:
    bool TryEmitPaused(SnapshotControl& out);
    bool TryEmitLoaded(SnapshotControl& out);
    // Queues the observed prior speed exactly once when speed 0 was either
    // confirmed applied or requested and still awaiting confirmation.
    void QueueRestoreIfEligible();
    // Fail-closed pause failure: report Abort for the current transfer on the
    // validated server path. Speed is restored (via QueueRestoreIfEligible)
    // only when this client applied or requested speed 0 with a valid prior
    // observation.
    void FailPauseAndReport(DisconnectReason reason);
    void MarkSpeedZeroApplied();
    void QueueSpeedChange(int32_t speed);

    Dependencies deps_;
    mutable std::mutex mutex_;
    SnapshotClientState state_ = SnapshotClientState::Idle;
    uint64_t transferId_ = 0;
    bool localIsHost_ = false;
    int32_t previousSpeed_ = 0;
    bool appliedSpeedZero_ = false;
    bool speedChangePending_ = false;
    uint64_t gameplayTarget_ = 0;
    uint64_t pauseStartedMs_ = 0;
    uint64_t pauseDrainDeadlineMs_ = kPauseDrainDeadlineMs;
    bool worldLoadObserved_ = false;
    bool readySignalled_ = false;
    bool pausedReported_ = false;
    bool speedCapturedOk_ = false;
    DisconnectReason abortReason_ = DisconnectReason::None;
    SnapshotChunkAcceptor acceptor_;
    std::vector<uint8_t> hashBuffer_;
    std::vector<SnapshotOutgoingEvent> outbox_;
};

} // namespace prisonmp
