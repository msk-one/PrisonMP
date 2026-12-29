#pragma once

#include "prisonmp/crypto.h"
#include "prisonmp/protocol.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace prisonmp {

constexpr uint32_t kSnapshotMaxChunks = 2048;
constexpr uint64_t kSnapshotMaxCompressedBytes = 64ull * 1024 * 1024;
// How long the simulating game may take to answer a pause. A game that just
// bought land is busy making its prison bigger, on a big prison for ten
// seconds and more, while everyone else already asks for the new world.
constexpr uint64_t kSnapshotPauseTimeoutMs = 15000;
constexpr uint64_t kSnapshotPauseDrainTimeoutMs = 5000;
constexpr uint64_t kSnapshotChunkInactivityTimeoutMs = 15000;
constexpr uint64_t kSnapshotLoadResumeTimeoutMs = 30000;
constexpr uint64_t kSnapshotTotalTimeoutMs = 120000;
// A game reads a big prison for a long time after the last chunk arrived: 20
// to 42 s were seen for one of 1.8 MB compressed (17 MB as text). A server
// that gave up after 30 s sent that prison again, and the game then loaded
// it twice. So the time to load grows with the size, 100 s for each megabyte:
// the same prison took a second game on one PC 71 s.
constexpr uint64_t kSnapshotLoadPerCompressedKibMs = 100;
constexpr uint64_t kSnapshotLoadMaxMs = 300000;
constexpr uint64_t SnapshotLoadTimeoutMs(uint64_t compressedBytes) {
    const uint64_t wanted = kSnapshotLoadResumeTimeoutMs + compressedBytes / 1024 * kSnapshotLoadPerCompressedKibMs;
    return wanted < kSnapshotLoadMaxMs ? wanted : kSnapshotLoadMaxMs;
}

enum class SnapshotState {
    Idle,
    AwaitingResources,
    AwaitingHost,
    Pausing,
    DrainingGameplay,
    Serializing,
    TransferringChunks,
    LoadingOnClient,
    ResumingHost,
    Ready,
    Aborted,
};

struct SnapshotProgress {
    uint64_t transferId = 0;
    uint16_t joinerActor = 0;
    SnapshotState state = SnapshotState::Idle;
    uint64_t sequence = 0;
    uint32_t expectedChunks = 0;
    uint64_t compressedSize = 0;
    int32_t previousSpeed = 0;
    DisconnectReason abortReason = DisconnectReason::None;
};

class SnapshotCoordinator {
public:
    bool Begin(uint16_t joinerActor, uint64_t nowMs, SnapshotProgress& out, DisconnectReason& reason);
    bool Paused(uint64_t transferId, int32_t previousSpeed, uint64_t sequence, uint64_t nowMs);
    bool Drain(uint64_t transferId, uint64_t sequence, uint64_t nowMs);
    bool Serializing(uint64_t transferId, uint32_t chunks, uint32_t uncompressedSize, uint64_t nowMs);
    bool PushChunk(uint64_t transferId, const std::vector<uint8_t>& stockPayload, uint64_t nowMs);
    // The joiner acknowledged a chunk that was sent ahead of its load: the
    // download is still making progress, so the time allowed for loading
    // starts again. The total timeout still ends a transfer that never ends.
    void ChunkDelivered(uint64_t transferId, uint64_t nowMs);
    bool Loaded(uint64_t transferId, uint64_t size, const Sha256Digest& digest, uint64_t nowMs);
    bool Resumed(uint64_t transferId, uint64_t nowMs);
    bool Abort(uint64_t transferId, DisconnectReason reason);
    void Tick(uint64_t nowMs);
    const SnapshotProgress* Progress() const;
    const std::vector<uint8_t>& CompressedSnapshot() const;

private:
    bool Active() const;
    bool IsCurrent(uint64_t transferId, SnapshotState expected) const;
    bool NextSequence(uint64_t sequence) const;
    void AbortInternal(DisconnectReason reason);

    SnapshotProgress progress_{};
    uint64_t nextTransferId_ = 1;
    uint64_t beganMs_ = 0;
    uint64_t stateEnteredMs_ = 0;
    uint64_t lastChunkAtMs_ = 0;
    uint32_t receivedChunks_ = 0;
    std::vector<uint8_t> buffer_;
};

} // namespace prisonmp
