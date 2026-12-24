#include "transport_worker.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::TransportWorker;
using prisonmp::TransportWorkerCallbacks;

// The stock interface object is 0x370 bytes; the worker only touches the
// worker slot (+0x118) and the spare room block (+0x158).
struct FakeInterface {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x370, 0);
    void* Slot(size_t offset) const {
        void* value = nullptr;
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    }
    void SetSlot(size_t offset, void* value) { std::memcpy(bytes.data() + offset, &value, sizeof(value)); }
    void* Raw() { return bytes.data(); }
};

struct Recorded {
    int forwards = 0;
    int lastId = -1;
    const void* lastOptions = nullptr;
    const void* lastPayload = nullptr;
    int destroyed = 0;
    void* lastDestroyed = nullptr;
};
Recorded g_recorded;

void RecordForward(int id, const void* options, const void* payload) {
    ++g_recorded.forwards;
    g_recorded.lastId = id;
    g_recorded.lastOptions = options;
    g_recorded.lastPayload = payload;
}

void RecordDestroy(void* gameString) {
    ++g_recorded.destroyed;
    g_recorded.lastDestroyed = gameString;
}

TransportWorkerCallbacks RecordingCallbacks() {
    g_recorded = Recorded{};
    TransportWorkerCallbacks callbacks;
    callbacks.forward = &RecordForward;
    callbacks.destroyString = &RecordDestroy;
    return callbacks;
}

// The game calls the worker through its first qword, a table of 12 slots,
// with the object as the first argument.
template <typename Fn>
Fn SlotOf(void* worker, size_t slot) {
    void* const* table = nullptr;
    std::memcpy(&table, worker, sizeof(table));
    return reinterpret_cast<Fn>(table[slot]);
}

// A stand-in for the game's std::function<void()> argument: 0x40 bytes with
// the callable's impl pointer in the last qword. The impl's table slot 4 is
// its delete-this, called with "is not stored inline".
struct FakeImpl;
struct FakeImplTable {
    void* slots[5];
};
struct FakeImpl {
    const FakeImplTable* table;
    int deletes = 0;
    bool lastHeap = false;
};
void FakeImplDelete(FakeImpl* self, bool heap) {
    ++self->deletes;
    self->lastHeap = heap;
}
const FakeImplTable kFakeImplTable = {{nullptr, nullptr, nullptr, nullptr, reinterpret_cast<void*>(&FakeImplDelete)}};

struct FakeFunction {
    uint8_t storage[0x38] = {};
    void* impl = nullptr;
};
static_assert(sizeof(FakeFunction) == 0x40, "game std::function is 0x40 bytes");

PRISONMP_TEST(transport_worker_table_has_twelve_slots) {
    TransportWorker worker;
    void* const* table = nullptr;
    std::memcpy(&table, &worker, sizeof(table));
    Check(table != nullptr);
    for (size_t slot = 0; slot < prisonmp::kTransportWorkerSlots; ++slot) {
        Check(table[slot] != nullptr);
    }
}

PRISONMP_TEST(transport_worker_installs_only_into_empty_slot) {
    FakeInterface iface;
    TransportWorker worker;
    worker.SetCallbacks(RecordingCallbacks());
    Check(!worker.Install(nullptr));
    Check(worker.Install(iface.Raw()));
    Check(iface.Slot(0x118) == &worker);
    Check(worker.Installed());
    Check(worker.Install(iface.Raw()));

    FakeInterface occupied;
    int stock = 0;
    occupied.SetSlot(0x118, &stock);
    TransportWorker other;
    Check(!other.Install(occupied.Raw()));
    Check(occupied.Slot(0x118) == &stock);
    Check(!other.Installed());
}

PRISONMP_TEST(transport_worker_send_forwards_and_frees_payload) {
    FakeInterface iface;
    TransportWorker worker;
    worker.SetCallbacks(RecordingCallbacks());
    Check(worker.Install(iface.Raw()));
    using SendFn = void (*)(void*, int, const void*, void*);
    int options = 0;
    uint8_t payload[32] = {};
    SlotOf<SendFn>(&worker, 4)(&worker, 9, &options, payload);
    Check(g_recorded.forwards == 1);
    Check(g_recorded.lastId == 9);
    Check(g_recorded.lastOptions == &options);
    Check(g_recorded.lastPayload == payload);
    Check(g_recorded.destroyed == 1);
    Check(g_recorded.lastDestroyed == payload);
    Check(worker.Sends() == 1);
}

PRISONMP_TEST(transport_worker_send_without_forward_still_frees_payload) {
    FakeInterface iface;
    TransportWorker worker;
    TransportWorkerCallbacks callbacks = RecordingCallbacks();
    callbacks.forward = nullptr;
    worker.SetCallbacks(callbacks);
    Check(worker.Install(iface.Raw()));
    using SendFn = void (*)(void*, int, const void*, void*);
    uint8_t payload[32] = {};
    SlotOf<SendFn>(&worker, 4)(&worker, 3, nullptr, payload);
    Check(g_recorded.forwards == 0);
    Check(g_recorded.destroyed == 1);
}

PRISONMP_TEST(transport_worker_disconnect_clears_slot_and_frees_completion) {
    FakeInterface iface;
    TransportWorker worker;
    worker.SetCallbacks(RecordingCallbacks());
    Check(worker.Install(iface.Raw()));
    using DisconnectFn = void (*)(void*, void*);

    FakeImpl heapImpl{&kFakeImplTable};
    FakeFunction completion;
    completion.impl = &heapImpl;
    SlotOf<DisconnectFn>(&worker, 2)(&worker, &completion);
    Check(iface.Slot(0x118) == nullptr);
    Check(!worker.Installed());
    Check(heapImpl.deletes == 1);
    Check(heapImpl.lastHeap);
    Check(completion.impl == nullptr);

    // Reinstall after a reset, then a completion stored inline.
    Check(worker.Install(iface.Raw()));
    Check(iface.Slot(0x118) == &worker);
    FakeFunction inlineCompletion;
    auto* inlineImpl = reinterpret_cast<FakeImpl*>(inlineCompletion.storage);
    inlineImpl->table = &kFakeImplTable;
    inlineImpl->deletes = 0;
    inlineCompletion.impl = inlineImpl;
    SlotOf<DisconnectFn>(&worker, 2)(&worker, &inlineCompletion);
    Check(iface.Slot(0x118) == nullptr);
    Check(inlineImpl->deletes == 1);
    Check(!inlineImpl->lastHeap);

    FakeFunction empty;
    Check(worker.Install(iface.Raw()));
    SlotOf<DisconnectFn>(&worker, 2)(&worker, &empty);
    Check(iface.Slot(0x118) == nullptr);
}

PRISONMP_TEST(transport_worker_keeps_room_block_and_hands_it_back) {
    FakeInterface iface;
    TransportWorker worker;
    worker.SetCallbacks(RecordingCallbacks());
    Check(worker.Install(iface.Raw()));
    using RoomBlockFn = void (*)(void*, void*);
    uint8_t block[0xB0] = {};
    SlotOf<RoomBlockFn>(&worker, 11)(&worker, block);
    Check(worker.HeldRoomBlock() == block);
    Check(iface.Slot(0x158) == nullptr);

    using DisconnectFn = void (*)(void*, void*);
    FakeFunction empty;
    SlotOf<DisconnectFn>(&worker, 2)(&worker, &empty);
    Check(iface.Slot(0x158) == block);
    Check(worker.HeldRoomBlock() == nullptr);
}

PRISONMP_TEST(transport_worker_room_ops_and_start_do_nothing) {
    FakeInterface iface;
    TransportWorker worker;
    worker.SetCallbacks(RecordingCallbacks());
    Check(worker.Install(iface.Raw()));
    const std::vector<uint8_t> before = iface.bytes;
    using AnyFn = void (*)(void*, void*, void*, void*);
    uint8_t text[32] = {};
    for (size_t slot : {size_t{1}, size_t{3}, size_t{5}, size_t{6}, size_t{7}, size_t{8}, size_t{9}, size_t{10}}) {
        SlotOf<AnyFn>(&worker, slot)(&worker, text, text, nullptr);
    }
    Check(iface.bytes == before);
    Check(g_recorded.forwards == 0);
    Check(g_recorded.destroyed == 0);
    using DeleteFn = void* (*)(void*, uint32_t);
    Check(SlotOf<DeleteFn>(&worker, 0)(&worker, 1) == &worker);
    Check(iface.Slot(0x118) == &worker);
}

}  // namespace
