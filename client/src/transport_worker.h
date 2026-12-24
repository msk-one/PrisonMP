#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace prisonmp {

// Offsets inside the stock interface object (PhotonInterfaceNew, 0x370 bytes)
// that every network-facing method reads first: the worker pointer, and the
// spare room-state block the per-frame service hands to the worker.
inline constexpr size_t kInterfaceWorkerOffset = 0x118;
inline constexpr size_t kInterfaceSpareRoomBlockOffset = 0x158;
inline constexpr size_t kTransportWorkerSlots = 12;

struct TransportWorkerCallbacks {
    // A stock event leaving the game: RPC id, the stock send options and the
    // payload (a game std::string, still owned by the worker).
    void (*forward)(int id, const void* options, const void* payload) = nullptr;
    // The game's own std::string destructor, for by-value strings the game
    // hands over.
    void (*destroyString)(void* gameString) = nullptr;
    // Optional one-line log, given the slot that was called.
    void (*note)(const char* event, size_t slot) = nullptr;
};

// PrisonMP's stand-in for the game's Photon interface thread. The stock
// interface reaches the network only through the worker in its +0x118 slot:
// it sends through slot 4, pumps its game-thread job queue only while the slot
// is set, and stops by asking slot 2 to disconnect. This object fills that
// slot with the same 12-entry table and the same calling convention, so
// sends go to PrisonMP's transport and no stock Photon client, socket or
// thread is ever created. Room operations do nothing.
class TransportWorker {
public:
    TransportWorker();
    TransportWorker(const TransportWorker&) = delete;
    TransportWorker& operator=(const TransportWorker&) = delete;

    void SetCallbacks(const TransportWorkerCallbacks& callbacks);
    // Puts this worker into rawInterface+0x118 when the slot is empty (or
    // already holds it). Fails closed when the slot holds anything else.
    bool Install(void* rawInterface);
    bool Installed() const;
    uint64_t Sends() const;
    void* HeldRoomBlock() const;

private:
    static void* DeletingDestructor(TransportWorker* self, uint32_t flags);
    static void Disconnect(TransportWorker* self, void* completion);
    static void Send(TransportWorker* self, int id, const void* options, void* payload);
    static void KeepRoomBlock(TransportWorker* self, void* block);
    template <size_t Slot>
    static void Ignore(TransportWorker* self);
    static void* const kTable[kTransportWorkerSlots];

    void* const* table_;
    std::atomic<void*> interface_{nullptr};
    void* roomBlock_ = nullptr;
    TransportWorkerCallbacks callbacks_;
    std::atomic<uint64_t> sends_{0};
};

}  // namespace prisonmp
