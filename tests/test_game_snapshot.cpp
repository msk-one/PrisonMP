#include "game_snapshot.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

#include "prisonmp/stock_save.h"
#include "test_support.h"

namespace {

using prisonmp::SnapshotChunkAcceptor;

// Wire stock chunks carry no index; the server adds explicit indexes in the
// SnapshotData envelope and the joiner must reject anything that is not the
// exact next envelope of the current transfer.

PRISONMP_TEST(snapshot_acceptor_requires_valid_begin) {
    SnapshotChunkAcceptor acceptor;
    Check(!acceptor.Begin(0, 3));
    Check(!acceptor.Begin(7, 0));
    Check(!acceptor.Begin(7, prisonmp::kSnapshotMaxChunks + 1));
    Check(acceptor.Begin(7, 3));
    Check(acceptor.TransferId() == 7);
    Check(acceptor.ChunkCount() == 3);
    Check(acceptor.ExpectedIndex() == 0);
    Check(!acceptor.Complete());
    // A second begin while active is rejected.
    Check(!acceptor.Begin(8, 2));
}

PRISONMP_TEST(snapshot_acceptor_accepts_strict_in_order_sequence) {
    SnapshotChunkAcceptor acceptor;
    Check(acceptor.Begin(7, 2));
    Check(acceptor.Accept(7, 0, 10));
    Check(!acceptor.Complete());
    // Duplicate of the previous envelope.
    Check(!acceptor.Accept(7, 0, 10));
    // Out-of-order gap.
    Check(!acceptor.Accept(7, 5, 10));
    // Stale transfer id.
    Check(!acceptor.Accept(6, 1, 10));
    Check(acceptor.Accept(7, 1, 12));
    Check(acceptor.Complete());
    Check(acceptor.TotalBytes() == 22);
    // Overflowing envelope after completion.
    Check(!acceptor.Accept(7, 2, 1));
}

PRISONMP_TEST(snapshot_acceptor_bounds_payload_and_total_bytes) {
    SnapshotChunkAcceptor acceptor;
    Check(acceptor.Begin(7, 2));
    Check(!acceptor.Accept(7, 0, prisonmp::kMaxStockPayloadBytes + 1));
    Check(acceptor.Accept(7, 0, prisonmp::kMaxStockPayloadBytes));
    // A second full-size envelope would exceed the 64 MiB reassembly bound
    // only with a much larger count; drive the bound directly.
    acceptor.Abort();
    Check(acceptor.Begin(9, prisonmp::kSnapshotMaxChunks));
    bool overflowed = false;
    for (uint32_t i = 0; i < prisonmp::kSnapshotMaxChunks; ++i) {
        if (!acceptor.Accept(9, i, prisonmp::kMaxStockPayloadBytes)) {
            overflowed = true;
            break;
        }
    }
    Check(overflowed);
    Check(!acceptor.Complete());
    Check(acceptor.TotalBytes() <= prisonmp::kSnapshotMaxCompressedBytes);
    acceptor.Abort();
    Check(acceptor.TransferId() == 0);
    Check(acceptor.ExpectedIndex() == 0);
}

PRISONMP_TEST(snapshot_acceptor_restarts_for_fresh_full_retry) {
    SnapshotChunkAcceptor acceptor;
    Check(acceptor.Begin(7, 1));
    Check(acceptor.Accept(7, 0, 5));
    Check(acceptor.Complete());
    acceptor.Abort();
    // Abort clears everything: a fresh transfer with a new id runs fully.
    Check(acceptor.Begin(8, 1));
    Check(acceptor.ExpectedIndex() == 0);
    Check(acceptor.Accept(8, 0, 5));
    Check(acceptor.Complete());
}

} // namespace

// --- Queued speed submission + game-thread confirmation -----
// Both synchronous dispatch variants fail: with the +8
// receive interface the RPC 96 lookup misses its registration map (the call
// returns, nothing runs); with the base pointer the call never returns and
// both processes disappear. The
// only path proven to deliver handlers is the wrong-thread FIFO dispatch
// queue (every real stock/proxy dispatch uses it). The driver therefore
// requests speed changes as queued events; the proxy's ENet thread delivers
// them through that proven path and submits a local ConfirmSpeed control
// behind speed 0; the game thread confirms actual application before Paused
// is ever emitted. All failure modes stay fail-closed and bounded.

using prisonmp::GameSnapshotDriver;
using prisonmp::SnapshotClientState;
using prisonmp::SnapshotControl;
using prisonmp::SnapshotOutgoingEvent;
using prisonmp::SnapshotPhase;

GameSnapshotDriver MakeDriver(
                              const std::function<bool(int32_t*)>& readSpeed,
                              const std::function<bool()>& drained) {
    GameSnapshotDriver::Dependencies deps;
    deps.readSpeed = readSpeed;
    deps.receivedGameplay = [] { return uint64_t{0}; };
    deps.outboundDrained = drained;
    deps.log = [](const char*) {};
    return GameSnapshotDriver(std::move(deps));
}

SnapshotControl MakeControl(uint64_t transferId, uint16_t actor, SnapshotPhase phase) {
    SnapshotControl control;
    control.transferId = transferId;
    control.actorId = actor;
    control.phase = phase;
    return control;
}

PRISONMP_TEST(snapshot_driver_pause_queues_speed_change_and_awaits_confirmation) {

    int reads = 0;
    auto driver = MakeDriver(

        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 3 : 99; // valid prior read; confirm read later
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Pause), 1, true);
    Check(driver.State() == SnapshotClientState::AwaitingSpeedConfirm);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event));
    Check(event.isSpeedChange && event.speed == 0);
    // Paused is never emitted before confirmed application.
    SnapshotControl control;
    Check(!driver.PollEvent(event) || event.isSpeedChange || event.control.phase != SnapshotPhase::Paused);
}

PRISONMP_TEST(snapshot_driver_speed_confirm_zero_enters_paused) {

    int reads = 0;
    auto driver = MakeDriver(

        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 4 : 0; // confirmation observes applied zero
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    driver.OnSpeedConfirm();
    Check(driver.State() == SnapshotClientState::Paused);
    // Host: with the barrier satisfied, Paused is emitted with the prior speed.
    Check(driver.PollEvent(event));
    Check(!event.isSpeedChange && event.control.phase == SnapshotPhase::Paused);
    Check(event.control.previousSpeed == 4);
}

// Stock runs the typed RPC 96 callback in a later dispatch
// stage than the ConfirmSpeed control queued behind it, so the control can
// see the old speed. A nonzero confirmation only defers; the observed stock
// callback completes it. Paused is still never emitted without applied zero.
PRISONMP_TEST(snapshot_driver_speed_confirm_before_callback_defers_until_observed) {
    int reads = 0;
    auto driver = MakeDriver(
        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads <= 2 ? 4 : 0; // prior, early confirm, then applied
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    driver.OnSpeedConfirm();
    Check(driver.State() == SnapshotClientState::AwaitingSpeedConfirm);
    SnapshotOutgoingEvent extra;
    Check(!driver.PollEvent(extra)); // no Paused, no Abort yet
    driver.OnSpeedObserved(0);
    Check(driver.State() == SnapshotClientState::Paused);
    Check(driver.PollEvent(event) && !event.isSpeedChange &&
          event.control.phase == SnapshotPhase::Paused && event.control.previousSpeed == 4);
}

PRISONMP_TEST(snapshot_driver_speed_never_applied_waits_then_abort_restores) {
    int reads = 0;
    auto driver = MakeDriver(
        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 3 : 2; // application never took effect
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    driver.OnSpeedConfirm();
    driver.OnSpeedObserved(2); // a different stock speed is not confirmation
    Check(driver.State() == SnapshotClientState::AwaitingSpeedConfirm);
    SnapshotOutgoingEvent extra;
    Check(!driver.PollEvent(extra)); // never Paused
    // The server pause timeout aborts; the observed prior speed is restored.
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Abort), 1, true);
    Check(driver.State() == SnapshotClientState::Aborted);
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 3);
    Check(!driver.PollEvent(extra));
}

PRISONMP_TEST(snapshot_driver_speed_observation_outside_pause_is_ignored) {
    auto driver = MakeDriver(
        [](int32_t* speed) {
            *speed = 0;
            return true;
        },
        [] { return true; });
    driver.OnSpeedObserved(0);
    Check(driver.State() == SnapshotClientState::Idle);
    SnapshotOutgoingEvent extra;
    Check(!driver.PollEvent(extra));
}

PRISONMP_TEST(snapshot_driver_speed_confirm_unreadable_fails_closed) {
    int reads = 0;
    auto driver = MakeDriver(

        [&reads](int32_t* speed) {
            ++reads;
            if (reads == 1) {
                *speed = 3;
                return true;
            }
            return false; // confirmation read fails
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    driver.OnSpeedConfirm();
    Check(driver.State() == SnapshotClientState::Aborted);
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 3);
    Check(driver.PollEvent(event) && !event.isSpeedChange &&
          event.control.phase == SnapshotPhase::Abort);
}

PRISONMP_TEST(snapshot_driver_stale_and_duplicate_confirms_are_ignored) {

    int reads = 0;
    auto driver = MakeDriver(

        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 4 : 0;
            return true;
        },
        [] { return true; });
    // Confirm before any pause: ignored.
    driver.OnSpeedConfirm();
    Check(driver.State() == SnapshotClientState::Idle);
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange);
    driver.OnSpeedConfirm();
    Check(driver.State() == SnapshotClientState::Paused);
    // Duplicate confirm after success: ignored, still Paused, no extra events.
    driver.OnSpeedConfirm();
    Check(driver.State() == SnapshotClientState::Paused);
    SnapshotOutgoingEvent extra;
    Check(driver.PollEvent(extra));
    Check(!extra.isSpeedChange && extra.control.phase == SnapshotPhase::Paused);
    Check(!driver.PollEvent(extra));
}

PRISONMP_TEST(snapshot_driver_resume_and_abort_restore_via_queued_events) {

    int reads = 0;
    auto driver = MakeDriver(

        [&reads](int32_t* speed) {
            ++reads;
            // Odd reads are prior-speed observations (5); even reads are
            // post-application confirmations (0).
            *speed = (reads % 2 == 1) ? 5 : 0;
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(9, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    driver.OnSpeedConfirm();
    Check(driver.State() == SnapshotClientState::Paused);
    Check(driver.PollEvent(event) && !event.isSpeedChange &&
          event.control.phase == SnapshotPhase::Paused);
    driver.OnSnapshotControl(MakeControl(9, 1, SnapshotPhase::Resume), 1, true);
    Check(driver.State() == SnapshotClientState::Idle);
    // Restore is queued (proven path), Resumed follows; nothing inline.
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 5);
    Check(driver.PollEvent(event) && !event.isSpeedChange &&
          event.control.phase == SnapshotPhase::Resumed);

    // Abort path restores too: fresh transfer, confirm, then server abort.
    driver.OnSnapshotControl(MakeControl(10, 1, SnapshotPhase::Pause), 1, true);
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    driver.OnSpeedConfirm();
    Check(driver.PollEvent(event) && !event.isSpeedChange);
    driver.OnSnapshotControl(MakeControl(10, 1, SnapshotPhase::Abort), 1, true);
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 5);
    Check(driver.State() == SnapshotClientState::Aborted);
}

PRISONMP_TEST(snapshot_driver_drain_timeout_aborts_without_paused) {

    int reads = 0;
    auto driver = MakeDriver(

        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 5 : 0;
            return true;
        },
        [] { return false; }); // queue-thread sends never drain
    driver.SetPauseDrainDeadlineMs(40);
    driver.OnSnapshotControl(MakeControl(9, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    driver.OnSpeedConfirm();
    Check(driver.State() == SnapshotClientState::Paused);
    // Drain is false: Paused is correctly gated and never emitted.
    SnapshotOutgoingEvent drainProbe;
    Check(!driver.PollEvent(drainProbe));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    // Deadline exceeded without drain: bounded fail-closed abort, no Paused.
    bool sawPaused = false;
    bool sawAbort = false;
    bool sawRestore = false;
    for (int i = 0; i < 6 && driver.PollEvent(event); ++i) {
        if (!event.isSpeedChange && event.control.phase == SnapshotPhase::Paused) {
            sawPaused = true;
        }
        if (event.isSpeedChange && event.speed == 5) {
            sawRestore = true;
        }
        if (!event.isSpeedChange && event.control.phase == SnapshotPhase::Abort) {
            sawAbort = true;
        }
    }
    Check(!sawPaused);
    Check(sawRestore);
    Check(sawAbort);
    Check(driver.State() == SnapshotClientState::Aborted);
}

PRISONMP_TEST(snapshot_driver_prior_speed_read_failure_requests_no_change) {

    auto driver = MakeDriver([](int32_t*) { return false; }, [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Pause), 1, true);
    Check(driver.State() == SnapshotClientState::Aborted);
    // No speed change is ever requested; Abort is reported exactly once.
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && !event.isSpeedChange &&
          event.control.phase == SnapshotPhase::Abort && event.control.transferId == 7);
    Check(!driver.PollEvent(event));
}

// --- Review finding: restore must cover the applied-but-unconfirmed window --
// A queued speed 0 may already have run on the stock game-thread pump while
// the ConfirmSpeed control is still in flight. An abort in that window must
// still queue the observed prior speed exactly once; a stale ConfirmSpeed
// afterwards must not undo the restore or queue anything further.

PRISONMP_TEST(snapshot_driver_server_abort_while_confirm_pending_restores_once) {
    int reads = 0;
    auto driver = MakeDriver(
        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 3 : 0;
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    // Abort arrives while the confirmation is still in flight.
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Abort), 1, true);
    Check(driver.State() == SnapshotClientState::Aborted);
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 3);
    Check(!driver.PollEvent(event)); // exactly one restore, no Paused
    // Stale ConfirmSpeed must be ignored: no undo, no extra events.
    driver.OnSpeedConfirm();
    Check(driver.State() == SnapshotClientState::Aborted);
    SnapshotOutgoingEvent extra;
    Check(!driver.PollEvent(extra));
}

PRISONMP_TEST(snapshot_driver_transport_abort_while_confirm_pending_restores_once) {
    int reads = 0;
    auto driver = MakeDriver(
        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 4 : 0;
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(8, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    driver.AbortLocal(prisonmp::DisconnectReason::Aborted);
    Check(driver.State() == SnapshotClientState::Aborted);
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 4);
    Check(!driver.PollEvent(event));
    driver.OnSpeedConfirm();
    SnapshotOutgoingEvent extra;
    Check(!driver.PollEvent(extra));
}

PRISONMP_TEST(snapshot_driver_resume_while_confirm_pending_needs_no_abort_restore) {
    int reads = 0;
    auto driver = MakeDriver(
        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 3 : 0;
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Pause), 1, true);
    SnapshotOutgoingEvent event;
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 0);
    // Resume races the in-flight confirmation: restore + Resumed, no abort,
    // and the stale confirm must not queue a duplicate restore.
    driver.OnSnapshotControl(MakeControl(7, 1, SnapshotPhase::Resume), 1, true);
    driver.OnSpeedConfirm();
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 3);
    Check(driver.PollEvent(event) && !event.isSpeedChange &&
          event.control.phase == SnapshotPhase::Resumed);
    Check(!driver.PollEvent(event));
}

// --- Review finding: Loaded must follow proven decompression success -------
// Stock's save receive runs per chunk and finishes asynchronously: the
// per-chunk SaveReceive hook never evidences completion. Loaded may only be
// emitted after the complete valid transfer AND the pinned observation of
// the stock decompression-success path; absent or failed completion stays
// bounded-fail-closed (never Ready).

PRISONMP_TEST(snapshot_driver_loaded_waits_for_world_load_success) {
    int reads = 0;
    auto driver = MakeDriver(
        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 3 : 0;
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 2, SnapshotPhase::Pause), 2, false);
    SnapshotOutgoingEvent event;
    Check(driver.State() == SnapshotClientState::Paused);
    Check(driver.OnSaveCount(7, 2));
    std::vector<uint8_t> block(4, 0xAA);
    const auto chunk0 = prisonmp::EncodeStockChunk(block);
    const auto chunk1 = prisonmp::EncodeStockChunk(block);
    Check(driver.OnSaveData(7, 0, 2, chunk0));
    Check(driver.OnSaveData(7, 1, 2, chunk1));
    // Complete transfer, but no completion observation yet: Loaded must NOT
    // be emitted on chunk receipt alone - nothing is due.
    Check(!driver.PollEvent(event));
    // Stale/wrong-transfer evidence cannot release Loaded either.
    Check(!driver.OnSaveCount(7, 2)); // same transfer re-bind is rejected
    // Decompression success ALONE must never release Loaded.
    driver.OnSaveDecompressSucceeded();
    Check(!driver.PollEvent(event));
    // Only the proven world-load success releases Loaded.
    driver.OnWorldLoadSucceeded();
    Check(driver.PollEvent(event));
    Check(!event.isSpeedChange && event.control.phase == SnapshotPhase::Loaded);
    Check(event.control.transferId == 7);
    Check(driver.State() == SnapshotClientState::AwaitingResume);
}

PRISONMP_TEST(snapshot_driver_world_load_failure_fails_closed_without_ready) {
    int reads = 0;
    auto driver = MakeDriver(
        [&reads](int32_t* speed) {
            ++reads;
            *speed = reads == 1 ? 3 : 0;
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(7, 2, SnapshotPhase::Pause), 2, false);
    SnapshotOutgoingEvent event;
    Check(driver.State() == SnapshotClientState::Paused);
    Check(driver.OnSaveCount(7, 2));
    std::vector<uint8_t> block(4, 0xAA);
    Check(driver.OnSaveData(7, 0, 2, prisonmp::EncodeStockChunk(block)));
    Check(driver.OnSaveData(7, 1, 2, prisonmp::EncodeStockChunk(block)));
    driver.OnSaveDecompressSucceeded();
    // The proven world-load result reports failure: immediate fail-closed
    // abort, never Loaded/Ready. The joiner never changed speed, so nothing
    // is restored.
    driver.OnWorldLoadFailed();
    Check(driver.State() == SnapshotClientState::Aborted);
    Check(driver.PollEvent(event) && !event.isSpeedChange &&
          event.control.phase == SnapshotPhase::Abort && event.control.transferId == 7);
    Check(!driver.PollEvent(event));
}

// The joiner has no world while it waits for the snapshot,
// so Pause must not touch stock speed (no callback would ever confirm it) and
// must accept the save count immediately. Resume applies the host's prior
// speed from the server, since the loaded save was serialized at speed 0.
PRISONMP_TEST(snapshot_driver_joiner_pause_needs_no_world_and_resume_adopts_host_speed) {
    int reads = 0;
    auto driver = MakeDriver(
        [&reads](int32_t* speed) {
            ++reads;
            *speed = 7;
            return true;
        },
        [] { return true; });
    driver.OnSnapshotControl(MakeControl(5, 2, SnapshotPhase::Pause), 2, false);
    Check(driver.State() == SnapshotClientState::Paused);
    Check(reads == 0);
    SnapshotOutgoingEvent event;
    Check(!driver.PollEvent(event));
    Check(driver.OnSaveCount(5, 1));
    std::vector<uint8_t> block(4, 0xAB);
    Check(driver.OnSaveData(5, 0, 1, prisonmp::EncodeStockChunk(block)));
    driver.OnWorldLoadSucceeded();
    Check(driver.PollEvent(event) && !event.isSpeedChange &&
          event.control.phase == SnapshotPhase::Loaded);
    SnapshotControl resume = MakeControl(5, 2, SnapshotPhase::Resume);
    resume.previousSpeed = 1;
    driver.OnSnapshotControl(resume, 2, false);
    Check(driver.State() == SnapshotClientState::Complete);
    Check(driver.PollEvent(event) && event.isSpeedChange && event.speed == 1);
    Check(!driver.PollEvent(event));
}
