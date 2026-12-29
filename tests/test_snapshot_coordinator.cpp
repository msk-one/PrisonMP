#include "prisonmp/snapshot_coordinator.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "prisonmp/crypto.h"
#include "prisonmp/protocol.h"
#include "stock_fixture.h"
#include "test_support.h"

namespace {

using prisonmp::DisconnectReason;
using prisonmp::Sha256;
using prisonmp::Sha256Digest;
using prisonmp::Sha256Hex;
using prisonmp::SnapshotCoordinator;
using prisonmp::SnapshotProgress;
using prisonmp::SnapshotState;
using prisonmp::test::PatternBlock;
using prisonmp::test::StockChunkCountPayload;
using prisonmp::test::StockChunkPayload;

constexpr uint64_t kT0 = 1000;

uint64_t BeginFor(SnapshotCoordinator& coordinator, uint16_t actor = 2) {
    SnapshotProgress progress{};
    DisconnectReason reason = DisconnectReason::None;
    if (!coordinator.Begin(actor, kT0, progress, reason)) {
        return 0;
    }
    Check(progress.transferId != 0);
    return progress.transferId;
}

Sha256Digest DigestOf(const std::vector<uint8_t>& bytes) {
    Sha256Digest digest{};
    Check(Sha256(bytes.data(), bytes.size(), digest));
    return digest;
}

void DriveToSerializing(SnapshotCoordinator& coordinator, uint64_t id, uint32_t chunks, uint32_t second) {
    Check(coordinator.Paused(id, 2, 1, kT0 + 100));
    Check(coordinator.Drain(id, 2, kT0 + 200));
    Check(coordinator.Serializing(id, chunks, second, kT0 + 300));
}

} // namespace

PRISONMP_TEST(coordinator_begin_publishes_initial_progress) {
    SnapshotCoordinator coordinator;
    Check(coordinator.Progress() != nullptr);
    Check(coordinator.Progress()->state == SnapshotState::Idle);
    Check(coordinator.CompressedSnapshot().empty());

    SnapshotProgress progress{};
    DisconnectReason reason = DisconnectReason::Timeout;
    Check(coordinator.Begin(2, kT0, progress, reason));
    Check(reason == DisconnectReason::None);
    Check(progress.transferId == 1);
    Check(progress.joinerActor == 2);
    Check(progress.state == SnapshotState::Pausing);
    Check(progress.sequence == 0);
    Check(progress.expectedChunks == 0);
    Check(progress.compressedSize == 0);
    Check(progress.previousSpeed == 0);
    Check(progress.abortReason == DisconnectReason::None);
    Check(coordinator.Progress()->state == SnapshotState::Pausing);
}

PRISONMP_TEST(coordinator_rejects_invalid_joiner_actor) {
    SnapshotCoordinator coordinator;
    SnapshotProgress progress{};
    DisconnectReason reason = DisconnectReason::None;
    Check(!coordinator.Begin(0, kT0, progress, reason));
    Check(reason == DisconnectReason::Malformed);
    Check(coordinator.Progress()->state == SnapshotState::Idle);
    Check(!coordinator.Begin(9, kT0, progress, reason));
    Check(reason == DisconnectReason::Malformed);
    Check(coordinator.Progress()->state == SnapshotState::Idle);
    Check(progress.transferId == 0);
}

PRISONMP_TEST(coordinator_begin_while_busy_is_rejected) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    SnapshotProgress progress{};
    DisconnectReason reason = DisconnectReason::None;
    Check(!coordinator.Begin(3, kT0 + 50, progress, reason));
    Check(reason == DisconnectReason::Aborted);
    Check(coordinator.Progress()->state == SnapshotState::Pausing);
    Check(coordinator.Progress()->transferId == id);
}

PRISONMP_TEST(coordinator_reassembles_abc_and_verifies_sha256) {
    SnapshotCoordinator coordinator;
    SnapshotProgress progress{};
    DisconnectReason reason = DisconnectReason::None;
    Check(coordinator.Begin(2, kT0, progress, reason));
    const uint64_t transferId = progress.transferId;

    Check(coordinator.Paused(transferId, 2, 1, kT0 + 100));
    Check(coordinator.Drain(transferId, 2, kT0 + 200));
    Check(coordinator.Serializing(transferId, 1, 3, kT0 + 300));

    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    const auto chunkPayload = StockChunkPayload(block);
    Check(coordinator.PushChunk(transferId, chunkPayload, kT0 + 400));
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);

    const auto digest = DigestOf(block);
    Check(coordinator.Loaded(transferId, 3, digest, kT0 + 500));
    Check(coordinator.Progress()->state == SnapshotState::ResumingHost);
    Check(coordinator.Progress()->compressedSize == 3);
    Check(coordinator.Resumed(transferId, kT0 + 600));
    Check(coordinator.Progress()->state == SnapshotState::Ready);

    const std::string hex = Sha256Hex(
        coordinator.CompressedSnapshot().data(),
        coordinator.CompressedSnapshot().size());
    Check(hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

PRISONMP_TEST(coordinator_happy_path_two_chunks) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 3);
    DriveToSerializing(coordinator, id, 2, 7);

    const std::vector<uint8_t> first = PatternBlock(300, 0x11);
    const std::vector<uint8_t> second = PatternBlock(20, 0x22);
    Check(coordinator.PushChunk(id, StockChunkPayload(first), kT0 + 400));
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
    Check(coordinator.PushChunk(id, StockChunkPayload(second), kT0 + 500));
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);

    std::vector<uint8_t> expected = first;
    expected.insert(expected.end(), second.begin(), second.end());
    const auto digest = DigestOf(expected);
    Check(coordinator.Loaded(id, expected.size(), digest, kT0 + 600));
    Check(coordinator.Resumed(id, kT0 + 700));
    Check(coordinator.Progress()->state == SnapshotState::Ready);
    Check(coordinator.Progress()->joinerActor == 3);
    Check(coordinator.Progress()->expectedChunks == 2);
    Check(coordinator.Progress()->previousSpeed == 2);
    Check(coordinator.Progress()->sequence == 2);
    Check(coordinator.CompressedSnapshot() == expected);
}

PRISONMP_TEST(coordinator_stale_transfer_id_is_rejected) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    const uint64_t stale = id + 1;
    SnapshotProgress before = *coordinator.Progress();

    Check(!coordinator.Paused(stale, 2, 1, kT0 + 100));
    Check(!coordinator.Drain(stale, 1, kT0 + 100));
    Check(!coordinator.Serializing(stale, 1, 1, kT0 + 100));
    Check(!coordinator.PushChunk(stale, StockChunkPayload({'x'}), kT0 + 100));
    Check(!coordinator.Loaded(stale, 0, Sha256Digest{}, kT0 + 100));
    Check(!coordinator.Resumed(stale, kT0 + 100));
    Check(!coordinator.Abort(stale, DisconnectReason::Timeout));

    SnapshotProgress after = *coordinator.Progress();
    Check(after.state == before.state);
    Check(after.sequence == before.sequence);
    Check(after.transferId == before.transferId);
    Check(after.abortReason == before.abortReason);
}

PRISONMP_TEST(coordinator_wrong_sequence_is_rejected) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);

    Check(!coordinator.Paused(id, 2, 0, kT0 + 100));
    Check(!coordinator.Paused(id, 2, 2, kT0 + 100));
    Check(coordinator.Progress()->state == SnapshotState::Pausing);
    Check(coordinator.Progress()->sequence == 0);

    Check(coordinator.Paused(id, 2, 1, kT0 + 100));
    // Replayed and older sequences cannot advance the transfer.
    Check(!coordinator.Paused(id, 2, 1, kT0 + 110));
    Check(!coordinator.Drain(id, 1, kT0 + 110));
    Check(!coordinator.Drain(id, 0, kT0 + 110));
    Check(coordinator.Progress()->state == SnapshotState::DrainingGameplay);
    Check(coordinator.Progress()->sequence == 1);
    Check(!coordinator.Serializing(id, 2, 3, kT0 + 120));
    Check(!coordinator.Serializing(id, 1, 2, kT0 + 120));
    Check(coordinator.Progress()->state == SnapshotState::DrainingGameplay);
}

PRISONMP_TEST(coordinator_pause_drain_order_is_enforced) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);

    Check(!coordinator.Drain(id, 1, kT0 + 100));
    Check(!coordinator.Serializing(id, 1, 1, kT0 + 100));
    Check(!coordinator.PushChunk(id, StockChunkPayload({'x'}), kT0 + 100));
    Check(!coordinator.Loaded(id, 1, Sha256Digest{}, kT0 + 100));
    Check(!coordinator.Resumed(id, kT0 + 100));
    Check(coordinator.Progress()->state == SnapshotState::Pausing);

    Check(coordinator.Paused(id, 2, 1, kT0 + 100));
    Check(!coordinator.Serializing(id, 1, 1, kT0 + 110));
    Check(!coordinator.Loaded(id, 1, Sha256Digest{}, kT0 + 110));
    Check(coordinator.Progress()->state == SnapshotState::DrainingGameplay);

    Check(coordinator.Drain(id, 2, kT0 + 200));
    Check(coordinator.Progress()->state == SnapshotState::Serializing);
    Check(!coordinator.Paused(id, 2, 3, kT0 + 210));
    Check(!coordinator.Drain(id, 3, kT0 + 210));
}

PRISONMP_TEST(coordinator_chunk_before_serialization_is_rejected) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    Check(coordinator.Paused(id, 2, 1, kT0 + 100));
    Check(coordinator.Drain(id, 2, kT0 + 200));
    Check(!coordinator.PushChunk(id, StockChunkPayload({'x'}), kT0 + 300));
    Check(coordinator.Progress()->state == SnapshotState::Serializing);
    Check(coordinator.CompressedSnapshot().empty());
}

PRISONMP_TEST(coordinator_loaded_requires_completed_transfer) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 2, 4);
    const std::vector<uint8_t> first = PatternBlock(10, 0x01);
    Check(coordinator.PushChunk(id, StockChunkPayload(first), kT0 + 400));
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
    const auto digest = DigestOf(first);
    Check(!coordinator.Loaded(id, first.size(), digest, kT0 + 500));
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
    Check(!coordinator.Resumed(id, kT0 + 600));
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
}

PRISONMP_TEST(coordinator_duplicate_chunk_after_completion_is_rejected) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    const auto payload = StockChunkPayload(block);
    Check(coordinator.PushChunk(id, payload, kT0 + 400));
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);
    // A duplicate chunk once the final chunk already moved the transfer on.
    Check(!coordinator.PushChunk(id, payload, kT0 + 410));
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);

    Check(coordinator.Loaded(id, 3, DigestOf(block), kT0 + 500));
    Check(!coordinator.PushChunk(id, payload, kT0 + 510));
    Check(coordinator.Resumed(id, kT0 + 600));
    Check(!coordinator.PushChunk(id, payload, kT0 + 610));
    Check(coordinator.Progress()->state == SnapshotState::Ready);
    Check(coordinator.CompressedSnapshot().size() == 3);
}

PRISONMP_TEST(coordinator_malformed_chunk_rejected_without_partial_state) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);

    const std::vector<uint8_t> bad = {0x13, 0xFF, 0x7F, 'a'};
    Check(!coordinator.PushChunk(id, bad, kT0 + 400));
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
    Check(coordinator.CompressedSnapshot().empty());

    // The exact expected chunk still arrives next; nothing was mutated.
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 500));
    Check(coordinator.Loaded(id, 3, DigestOf(block), kT0 + 600));
    Check(coordinator.Resumed(id, kT0 + 700));
    Check(coordinator.Progress()->state == SnapshotState::Ready);
}

PRISONMP_TEST(coordinator_wrong_final_size_aborts) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 400));

    const auto digest = DigestOf(block);
    Check(!coordinator.Loaded(id, 4, digest, kT0 + 500));
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::SnapshotMismatch);
    Check(coordinator.CompressedSnapshot().empty());
    Check(!coordinator.Resumed(id, kT0 + 600));
    Check(!coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 610));
}

PRISONMP_TEST(coordinator_wrong_final_hash_aborts) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 400));

    Sha256Digest wrong{};
    wrong[0] = 0xFF;
    Check(!coordinator.Loaded(id, 3, wrong, kT0 + 500));
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::SnapshotMismatch);
    Check(coordinator.CompressedSnapshot().empty());
}

PRISONMP_TEST(coordinator_count_bounds_are_enforced) {
    SnapshotCoordinator coordinator;
    {
        const uint64_t id = BeginFor(coordinator, 2);
        Check(coordinator.Paused(id, 2, 1, kT0 + 100));
        Check(coordinator.Drain(id, 2, kT0 + 200));
        Check(!coordinator.Serializing(id, 0, 0, kT0 + 300));
        Check(coordinator.Progress()->state == SnapshotState::Aborted);
        Check(coordinator.Progress()->abortReason == DisconnectReason::Malformed);
    }
    {
        const uint64_t id = BeginFor(coordinator, 2);
        Check(coordinator.Paused(id, 2, 1, kT0 + 100));
        Check(coordinator.Drain(id, 2, kT0 + 200));
        Check(!coordinator.Serializing(id, 2049, 0, kT0 + 300));
        Check(coordinator.Progress()->state == SnapshotState::Aborted);
        Check(coordinator.Progress()->abortReason == DisconnectReason::Malformed);
    }
    {
        const uint64_t id = BeginFor(coordinator, 2);
        Check(coordinator.Paused(id, 2, 1, kT0 + 100));
        Check(coordinator.Drain(id, 2, kT0 + 200));
        Check(coordinator.Serializing(id, 2048, 1160346, kT0 + 300));
        Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
        Check(coordinator.Progress()->expectedChunks == 2048);
    }
}

PRISONMP_TEST(coordinator_total_size_over_64mib_aborts) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 2, 1);

    const std::vector<uint8_t> big = PatternBlock(40 * 1024 * 1024, 0x09);
    Check(coordinator.PushChunk(id, StockChunkPayload(big), kT0 + 400));
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);

    const std::vector<uint8_t> overflow = PatternBlock(40 * 1024 * 1024, 0x0A);
    Check(!coordinator.PushChunk(id, StockChunkPayload(overflow), kT0 + 500));
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::TooLarge);
    Check(coordinator.CompressedSnapshot().empty());
}

PRISONMP_TEST(coordinator_abort_clears_buffers_and_preserves_reason) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 400));
    Check(!coordinator.CompressedSnapshot().empty());

    Check(!coordinator.Abort(id, DisconnectReason::None));
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);

    Check(coordinator.Abort(id, DisconnectReason::Aborted));
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Aborted);
    Check(coordinator.Progress()->transferId == id);
    Check(coordinator.CompressedSnapshot().empty());

    Check(!coordinator.Paused(id, 2, 9, kT0 + 500));
    Check(!coordinator.Resumed(id, kT0 + 500));
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
}

PRISONMP_TEST(coordinator_fresh_full_retry_after_abort) {
    SnapshotCoordinator coordinator;
    uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 400));
    Check(coordinator.Abort(id, DisconnectReason::Timeout));
    Check(coordinator.Progress()->state == SnapshotState::Aborted);

    SnapshotProgress progress{};
    DisconnectReason reason = DisconnectReason::None;
    Check(coordinator.Begin(4, kT0 + 1000, progress, reason));
    Check(progress.transferId > id);
    Check(progress.state == SnapshotState::Pausing);
    Check(progress.abortReason == DisconnectReason::None);
    Check(progress.joinerActor == 4);
    const uint64_t retry = progress.transferId;

    Check(coordinator.Paused(retry, 1, 1, kT0 + 1100));
    Check(coordinator.Drain(retry, 2, kT0 + 1200));
    Check(coordinator.Serializing(retry, 1, 3, kT0 + 1300));
    Check(coordinator.PushChunk(retry, StockChunkPayload(block), kT0 + 1400));
    Check(coordinator.Loaded(retry, 3, DigestOf(block), kT0 + 1500));
    Check(coordinator.Resumed(retry, kT0 + 1600));
    Check(coordinator.Progress()->state == SnapshotState::Ready);
    Check(coordinator.Progress()->transferId == retry);
    Check(coordinator.CompressedSnapshot() == block);
}

PRISONMP_TEST(coordinator_pause_drain_timeout_boundary) {
    SnapshotCoordinator coordinator;
    BeginFor(coordinator, 2);

    // A simulating game that is busy with a land purchase answers late.
    coordinator.Tick(kT0 + 5001);
    Check(coordinator.Progress()->state == SnapshotState::Pausing);
    coordinator.Tick(kT0 + 15000);
    Check(coordinator.Progress()->state == SnapshotState::Pausing);
    coordinator.Tick(kT0 + 15001);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Timeout);
}

PRISONMP_TEST(coordinator_drain_phase_timeout_boundary) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    Check(coordinator.Paused(id, 2, 1, kT0 + 100));

    coordinator.Tick(kT0 + 100 + 5000);
    Check(coordinator.Progress()->state == SnapshotState::DrainingGameplay);
    coordinator.Tick(kT0 + 100 + 5001);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Timeout);
}

PRISONMP_TEST(coordinator_chunk_inactivity_timeout_boundary) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 2, 4);
    const std::vector<uint8_t> first = PatternBlock(9, 0x01);
    Check(coordinator.PushChunk(id, StockChunkPayload(first), kT0 + 1000));

    coordinator.Tick(kT0 + 1000 + 14999);
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
    coordinator.Tick(kT0 + 1000 + 15000);
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
    coordinator.Tick(kT0 + 1000 + 15001);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Timeout);
}

PRISONMP_TEST(coordinator_chunk_activity_refreshes_inactivity_clock) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 3, 4);
    const std::vector<uint8_t> first = PatternBlock(9, 0x01);
    Check(coordinator.PushChunk(id, StockChunkPayload(first), kT0 + 1000));
    coordinator.Tick(kT0 + 14000);
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
    const std::vector<uint8_t> second = PatternBlock(7, 0x02);
    Check(coordinator.PushChunk(id, StockChunkPayload(second), kT0 + 14500));
    coordinator.Tick(kT0 + 29000);
    Check(coordinator.Progress()->state == SnapshotState::TransferringChunks);
    coordinator.Tick(kT0 + 29501);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Timeout);
}

PRISONMP_TEST(coordinator_load_resume_timeout_boundary) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 1000));
    Check(coordinator.Loaded(id, 3, DigestOf(block), kT0 + 1100));
    Check(coordinator.Progress()->state == SnapshotState::ResumingHost);

    coordinator.Tick(kT0 + 1100 + 29999);
    Check(coordinator.Progress()->state == SnapshotState::ResumingHost);
    coordinator.Tick(kT0 + 1100 + 30000);
    Check(coordinator.Progress()->state == SnapshotState::ResumingHost);
    coordinator.Tick(kT0 + 1100 + 30001);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Timeout);
}

PRISONMP_TEST(coordinator_loading_phase_timeout_boundary) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 1000));

    coordinator.Tick(kT0 + 1000 + 30000);
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);
    coordinator.Tick(kT0 + 1000 + 30001);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Timeout);
}

// A world sent ahead of the load: every acknowledged chunk starts the load's
// time again, so a slow download that keeps moving is not cut off.
PRISONMP_TEST(coordinator_delivered_chunks_restart_the_load_time) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 1000));
    coordinator.ChunkDelivered(id, kT0 + 1000 + 25000);
    coordinator.Tick(kT0 + 1000 + 30001);
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);
    coordinator.Tick(kT0 + 1000 + 25000 + 30000);
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);
    coordinator.Tick(kT0 + 1000 + 25000 + 30001);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Timeout);
    // Another transfer's acknowledgement changes nothing.
    SnapshotCoordinator other;
    const uint64_t second = BeginFor(other, 2);
    DriveToSerializing(other, second, 1, 3);
    Check(other.PushChunk(second, StockChunkPayload(block), kT0 + 1000));
    other.ChunkDelivered(second + 1, kT0 + 1000 + 25000);
    other.Tick(kT0 + 1000 + 30001);
    Check(other.Progress()->state == SnapshotState::Aborted);
}

// A big prison gets longer to load: 100 s for each megabyte it has compressed,
// on top of the 30 s every prison has, and never more than five minutes.
PRISONMP_TEST(coordinator_big_prisons_get_longer_to_load) {
    Check(prisonmp::SnapshotLoadTimeoutMs(0) == 30000 && prisonmp::SnapshotLoadTimeoutMs(1023) == 30000);
    Check(prisonmp::SnapshotLoadTimeoutMs(1024 * 1024) == 30000 + 102400);
    Check(prisonmp::SnapshotLoadTimeoutMs(1891402) == 30000 + 1847 * 100);
    Check(prisonmp::SnapshotLoadTimeoutMs(64ull * 1024 * 1024) == 300000);

    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 20, 3);
    const std::vector<uint8_t> block(30000, 'x');
    for (int i = 0; i < 20; ++i) {
        Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 1000));
    }
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);
    const uint64_t allowed = prisonmp::SnapshotLoadTimeoutMs(20 * 30000);
    Check(allowed == 30000 + 585 * 100);
    coordinator.Tick(kT0 + 1000 + allowed);
    Check(coordinator.Progress()->state == SnapshotState::LoadingOnClient);
    coordinator.Tick(kT0 + 1000 + allowed + 1);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Timeout);
}

PRISONMP_TEST(coordinator_total_timeout_boundary) {
    SnapshotCoordinator coordinator;
    const uint64_t id = BeginFor(coordinator, 2);
    Check(coordinator.Paused(id, 2, 1, kT0 + 100));
    Check(coordinator.Drain(id, 2, kT0 + 200));
    // Serializing has no phase timeout; only the 120-second total applies.
    Check(coordinator.Progress()->state == SnapshotState::Serializing);

    coordinator.Tick(kT0 + 120000);
    Check(coordinator.Progress()->state == SnapshotState::Serializing);
    coordinator.Tick(kT0 + 120001);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Timeout);
}

PRISONMP_TEST(coordinator_tick_is_inert_outside_active_transfer) {
    SnapshotCoordinator coordinator;
    coordinator.Tick(999999999);
    Check(coordinator.Progress()->state == SnapshotState::Idle);

    const uint64_t id = BeginFor(coordinator, 2);
    DriveToSerializing(coordinator, id, 1, 3);
    const std::vector<uint8_t> block = {'a', 'b', 'c'};
    Check(coordinator.PushChunk(id, StockChunkPayload(block), kT0 + 400));
    Check(coordinator.Loaded(id, 3, DigestOf(block), kT0 + 500));
    Check(coordinator.Resumed(id, kT0 + 600));
    coordinator.Tick(999999999);
    Check(coordinator.Progress()->state == SnapshotState::Ready);

    SnapshotProgress progress{};
    DisconnectReason reason = DisconnectReason::None;
    Check(coordinator.Begin(5, 5000000, progress, reason));
    Check(coordinator.Abort(progress.transferId, DisconnectReason::Aborted));
    coordinator.Tick(999999999);
    Check(coordinator.Progress()->state == SnapshotState::Aborted);
    Check(coordinator.Progress()->abortReason == DisconnectReason::Aborted);
}
