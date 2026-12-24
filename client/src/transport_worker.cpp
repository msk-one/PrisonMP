#include "transport_worker.h"

#include <cstring>

namespace prisonmp {
namespace {

void* ReadPointer(const void* base, size_t offset) {
    void* value = nullptr;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

void WritePointer(void* base, size_t offset, void* value) {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(value));
}

// The game's std::function is 0x40 bytes with its callable's impl pointer in
// the last qword; the impl's table slot 4 deletes it, told whether it lives
// outside the function's inline storage. This is what the game's own
// by-value std::function parameters get from their callee.
constexpr size_t kGameFunctionImplOffset = 0x38;
constexpr size_t kGameFunctionDeleteSlot = 4;

void DestroyGameFunction(void* function) {
    if (function == nullptr) {
        return;
    }
    void* impl = ReadPointer(function, kGameFunctionImplOffset);
    if (impl == nullptr) {
        return;
    }
    void* const* table = static_cast<void* const*>(ReadPointer(impl, 0));
    using DeleteThisFn = void (*)(void*, bool);
    reinterpret_cast<DeleteThisFn>(table[kGameFunctionDeleteSlot])(impl, impl != function);
    WritePointer(function, kGameFunctionImplOffset, nullptr);
}

}  // namespace

// Slot order of the stock worker table: 0 deleting destructor, 1 start, 2
// disconnect, 3 set a setting string, 4 send, 5 a flag, 6 create room, 7 join
// room, 8 leave room, 9 an option, 10 set player name, 11 take the spare
// room-state block.
void* const TransportWorker::kTable[kTransportWorkerSlots] = {
    reinterpret_cast<void*>(&TransportWorker::DeletingDestructor),
    reinterpret_cast<void*>(&TransportWorker::Ignore<1>),
    reinterpret_cast<void*>(&TransportWorker::Disconnect),
    reinterpret_cast<void*>(&TransportWorker::Ignore<3>),
    reinterpret_cast<void*>(&TransportWorker::Send),
    reinterpret_cast<void*>(&TransportWorker::Ignore<5>),
    reinterpret_cast<void*>(&TransportWorker::Ignore<6>),
    reinterpret_cast<void*>(&TransportWorker::Ignore<7>),
    reinterpret_cast<void*>(&TransportWorker::Ignore<8>),
    reinterpret_cast<void*>(&TransportWorker::Ignore<9>),
    reinterpret_cast<void*>(&TransportWorker::Ignore<10>),
    reinterpret_cast<void*>(&TransportWorker::KeepRoomBlock),
};

TransportWorker::TransportWorker() : table_(kTable) {}

void TransportWorker::SetCallbacks(const TransportWorkerCallbacks& callbacks) { callbacks_ = callbacks; }

bool TransportWorker::Install(void* rawInterface) {
    if (rawInterface == nullptr) {
        return false;
    }
    void* current = ReadPointer(rawInterface, kInterfaceWorkerOffset);
    if (current != nullptr && current != this) {
        return false;
    }
    WritePointer(rawInterface, kInterfaceWorkerOffset, this);
    interface_.store(rawInterface);
    return true;
}

bool TransportWorker::Installed() const {
    void* rawInterface = interface_.load();
    return rawInterface != nullptr && ReadPointer(rawInterface, kInterfaceWorkerOffset) == this;
}

uint64_t TransportWorker::Sends() const { return sends_.load(); }

void* TransportWorker::HeldRoomBlock() const { return roomBlock_; }

void* TransportWorker::DeletingDestructor(TransportWorker* self, uint32_t) {
    if (self->callbacks_.note) {
        self->callbacks_.note("delete-ignored", 0);
    }
    return self;
}

void TransportWorker::Disconnect(TransportWorker* self, void* completion) {
    void* rawInterface = self->interface_.load();
    if (rawInterface != nullptr) {
        if (ReadPointer(rawInterface, kInterfaceWorkerOffset) == self) {
            WritePointer(rawInterface, kInterfaceWorkerOffset, nullptr);
        }
        if (self->roomBlock_ != nullptr && ReadPointer(rawInterface, kInterfaceSpareRoomBlockOffset) == nullptr) {
            WritePointer(rawInterface, kInterfaceSpareRoomBlockOffset, self->roomBlock_);
            self->roomBlock_ = nullptr;
        }
    }
    DestroyGameFunction(completion);
    if (self->callbacks_.note) {
        self->callbacks_.note("disconnected", 2);
    }
}

void TransportWorker::Send(TransportWorker* self, int id, const void* options, void* payload) {
    self->sends_.fetch_add(1);
    if (self->callbacks_.forward) {
        self->callbacks_.forward(id, options, payload);
    }
    if (payload != nullptr && self->callbacks_.destroyString) {
        self->callbacks_.destroyString(payload);
    }
}

void TransportWorker::KeepRoomBlock(TransportWorker* self, void* block) {
    if (self->roomBlock_ == nullptr) {
        self->roomBlock_ = block;
    }
}

template <size_t Slot>
void TransportWorker::Ignore(TransportWorker* self) {
    if (self->callbacks_.note) {
        self->callbacks_.note("ignored", Slot);
    }
}

}  // namespace prisonmp
