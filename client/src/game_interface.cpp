#include "game_interface.h"

#include <cstring>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace prisonmp {
namespace {

uint32_t CurrentThreadNumber() {
#ifdef _WIN32
    return static_cast<uint32_t>(GetCurrentThreadId());
#else
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pthread_self()));
#endif
}

// MSVC x64 std::function: 0x40 bytes, the callable's impl pointer in the last
// qword. Its table: 0 copy, 1 move to a new place, 2 call, 3 target type,
// 4 delete (told whether it lives outside the function's inline storage).
constexpr size_t kImplOffset = 0x38;
constexpr size_t kMoveSlot = 1;
constexpr size_t kCallSlot = 2;
constexpr size_t kDeleteSlot = 4;

void* ReadPointer(const void* base, size_t offset) {
    void* value = nullptr;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(value));
    return value;
}

void WritePointer(void* base, size_t offset, void* value) {
    std::memcpy(static_cast<unsigned char*>(base) + offset, &value, sizeof(value));
}

void* const* TableOf(void* impl) { return static_cast<void* const*>(ReadPointer(impl, 0)); }

// An empty MSVC x64 std::string in its small form: size 0, capacity 15.
void WriteEmptyString(unsigned char* at) {
    std::memset(at, 0, 0x20);
    const uint64_t capacity = 15;
    std::memcpy(at + 0x18, &capacity, sizeof(capacity));
}

}  // namespace

GameFunction::~GameFunction() { Reset(); }

void* GameFunction::Impl() const { return ReadPointer(storage_, kImplOffset); }

bool GameFunction::Empty() const { return Impl() == nullptr; }

void GameFunction::Reset() {
    void* impl = Impl();
    if (impl == nullptr) {
        return;
    }
    using DeleteFn = void (*)(void*, bool);
    reinterpret_cast<DeleteFn>(TableOf(impl)[kDeleteSlot])(impl, impl != static_cast<void*>(storage_));
    WritePointer(storage_, kImplOffset, nullptr);
}

void GameFunction::Adopt(void* source) {
    Reset();
    if (source == nullptr) {
        return;
    }
    void* impl = ReadPointer(source, kImplOffset);
    if (impl == nullptr) {
        return;
    }
    if (impl == source) {
        using MoveFn = void* (*)(void*, void*);
        void* moved = reinterpret_cast<MoveFn>(TableOf(impl)[kMoveSlot])(impl, storage_);
        using DeleteFn = void (*)(void*, bool);
        reinterpret_cast<DeleteFn>(TableOf(impl)[kDeleteSlot])(impl, false);
        WritePointer(storage_, kImplOffset, moved);
    } else {
        WritePointer(storage_, kImplOffset, impl);
    }
    WritePointer(source, kImplOffset, nullptr);
}

void GameFunction::CallStats(int32_t id, int32_t size, bool inbound) const {
    void* impl = Impl();
    if (impl == nullptr) {
        return;
    }
    int32_t flag = inbound ? 1 : 0;
    using CallFn = void (*)(void*, int32_t*, int32_t*, int32_t*);
    reinterpret_cast<CallFn>(TableOf(impl)[kCallSlot])(impl, &id, &size, &flag);
}

struct PrisonMPInterface::State {
    struct Inbound {
        int32_t id = 0;
        int32_t sender = 0;
        std::string payload;
    };
    InterfaceCallbacks callbacks;
    uint32_t ownerThread = 0;
    bool attached = false;
    int32_t currentRpc = -1;
    bool roomOpen = false;
    uint64_t roomEpoch = 0;
    std::map<int32_t, RpcHandler> handlers;
    std::mutex inboundMutex;
    std::deque<Inbound> inbound;
    GameFunction callbacksStored[kInterfaceCallbackSlots];
    alignas(8) unsigned char roomList[0x18] = {};
    alignas(8) unsigned char roomBlock[0xB0] = {};
};

PrisonMPInterface::PrisonMPInterface(InterfaceCallbacks callbacks) : state_(std::make_unique<State>()) {
    state_->callbacks = std::move(callbacks);
    state_->ownerThread = CurrentThreadNumber();
    WriteEmptyString(state_->roomBlock + 0x28);
    WriteEmptyString(state_->roomBlock + 0x48);
    WriteEmptyString(state_->roomBlock + 0x68);
}

uint32_t PrisonMPInterface::OwnerThread() const { return state_->ownerThread; }

int32_t PrisonMPInterface::CurrentRpc() const { return state_->currentRpc; }

PrisonMPInterface::~PrisonMPInterface() = default;

bool PrisonMPInterface::OnOwnerThread() const { return CurrentThreadNumber() == state_->ownerThread; }

void PrisonMPInterface::Note(const char* event, int32_t a, int32_t b) const {
    if (state_->callbacks.note) {
        state_->callbacks.note(event, a, b);
    }
}

void PrisonMPInterface::Attach() { state_->attached = true; }

bool PrisonMPInterface::Attached() const { return state_->attached; }

size_t PrisonMPInterface::Pending() const {
    std::lock_guard<std::mutex> lock(state_->inboundMutex);
    return state_->inbound.size();
}

uint64_t PrisonMPInterface::RoomEpoch() const {
    std::lock_guard<std::mutex> lock(state_->inboundMutex);
    return state_->roomEpoch;
}

size_t PrisonMPInterface::EndRoom(int32_t keepId) {
    std::lock_guard<std::mutex> lock(state_->inboundMutex);
    ++state_->roomEpoch;
    const size_t before = state_->inbound.size();
    std::deque<State::Inbound> kept;
    for (auto& message : state_->inbound) {
        if (message.id == keepId) {
            kept.push_back(std::move(message));
        }
    }
    state_->inbound.swap(kept);
    return before - state_->inbound.size();
}

bool PrisonMPInterface::HasHandler(int32_t id) const { return state_->handlers.count(id) != 0; }

bool PrisonMPInterface::CallbackSet(size_t index) const {
    return index < kInterfaceCallbackSlots && !state_->callbacksStored[index].Empty();
}

void PrisonMPInterface::Dispatch(int32_t id, int32_t sender, std::string payload) {
    if (!OnOwnerThread()) {
        std::lock_guard<std::mutex> lock(state_->inboundMutex);
        state_->inbound.push_back(State::Inbound{id, sender, std::move(payload)});
        return;
    }
    Deliver(id, sender, std::move(payload));
}

bool PrisonMPInterface::DispatchRoom(int32_t id, int32_t sender, std::string payload, uint64_t epoch) {
    {
        std::lock_guard<std::mutex> lock(state_->inboundMutex);
        if (epoch != state_->roomEpoch) {
            Note("room-traffic-refused", id, sender);
            return false;
        }
        if (!OnOwnerThread()) {
            state_->inbound.push_back(State::Inbound{id, sender, std::move(payload)});
            return true;
        }
    }
    Deliver(id, sender, std::move(payload));
    return true;
}

void PrisonMPInterface::Deliver(int32_t id, int32_t sender, std::string payload) {
    if (state_->callbacks.delivered) {
        state_->callbacks.delivered(id, sender);
    }
    const int32_t size = static_cast<int32_t>(payload.size());
    const auto it = state_->handlers.find(id);
    if (it == state_->handlers.end()) {
        Note("rpc-unregistered", id, sender);
        state_->callbacksStored[kInterfaceStatsCallback].CallStats(id, size, true);
        return;
    }
    SetCurrentRpc(id);
    it->second(sender, std::move(payload));
    state_->callbacksStored[kInterfaceStatsCallback].CallStats(state_->currentRpc, size, true);
}

void PrisonMPInterface::Register(int32_t id, RpcHandler handler) {
    if (!state_->handlers.emplace(id, std::move(handler)).second) {
        Note("rpc-register-duplicate", id, 0);
    }
}

void PrisonMPInterface::Remove(int32_t id) {
    if (state_->handlers.erase(id) == 0) {
        Note("rpc-remove-unknown", id, 0);
    }
}

void PrisonMPInterface::Send(int32_t id, const void* options, void* payload) {
    if (state_->attached && state_->callbacks.send) {
        state_->callbacks.send(id, options, payload);
    } else {
        Note("send-detached", id, 0);
    }
    if (payload != nullptr && state_->callbacks.destroyString) {
        state_->callbacks.destroyString(payload);
    }
}

void* PrisonMPInterface::DeletingDestructor(uint32_t) {
    Note("delete-kept", 0, 0);
    this->~PrisonMPInterface();
    return this;
}

void PrisonMPInterface::StartWorker(const void*, void*) { Note("worker-refused", 4, 0); }

uint64_t PrisonMPInterface::WorkerSetting() { return 0; }

void PrisonMPInterface::Stop() {
    state_->attached = false;
    Note("stopped", 6, static_cast<int32_t>(Pending()));
}

uint64_t PrisonMPInterface::Service() {
    if (!state_->attached) {
        return 0;
    }
    if (state_->callbacks.serviceBegin) {
        state_->callbacks.serviceBegin();
    }
    for (;;) {
        State::Inbound next;
        {
            std::lock_guard<std::mutex> lock(state_->inboundMutex);
            if (state_->inbound.empty()) {
                break;
            }
            next = std::move(state_->inbound.front());
            state_->inbound.pop_front();
        }
        Deliver(next.id, next.sender, std::move(next.payload));
    }
    if (state_->callbacks.serviceEnd) {
        state_->callbacks.serviceEnd();
    }
    return 0;
}

int32_t PrisonMPInterface::RoomState() { return 0; }

void PrisonMPInterface::RoomPair(int32_t* first, int32_t* second) {
    if (first != nullptr) {
        *first = 0;
    }
    if (second != nullptr) {
        *second = 0;
    }
}

int32_t PrisonMPInterface::RoomCount() { return 0; }

int32_t PrisonMPInterface::LocalPlayerNumber() {
    return state_->callbacks.localPlayerNumber ? state_->callbacks.localPlayerNumber(-1) : -1;
}

bool PrisonMPInterface::InRoom() { return false; }

void* PrisonMPInterface::RoomList() { return state_->roomList; }

void* PrisonMPInterface::LocalPlayerEntry() { return nullptr; }

void* PrisonMPInterface::PlayerEntry(int32_t) { return nullptr; }

void* PrisonMPInterface::RoomPlayers() { return state_->roomBlock + 0x10; }

const void* PrisonMPInterface::RoomView() {
    const void* view = state_->callbacks.roomView ? state_->callbacks.roomView() : nullptr;
    return view != nullptr ? view : state_->roomBlock + 0x28;
}

void* PrisonMPInterface::RoomProperties() { return state_->roomBlock + 0x98; }

void PrisonMPInterface::SetCallback(size_t index, void* function) { state_->callbacksStored[index].Adopt(function); }
void PrisonMPInterface::SetCallback0(void* function) { SetCallback(0, function); }
void PrisonMPInterface::SetCallback1(void* function) { SetCallback(1, function); }
void PrisonMPInterface::SetCallback2(void* function) { SetCallback(2, function); }
void PrisonMPInterface::SetCallback3(void* function) { SetCallback(3, function); }
void PrisonMPInterface::SetCallback4(void* function) { SetCallback(4, function); }
void PrisonMPInterface::SetCallback5(void* function) { SetCallback(5, function); }
void PrisonMPInterface::SetCallback6(void* function) { SetCallback(6, function); }
void PrisonMPInterface::SetCallback7(void* function) { SetCallback(7, function); }

uint64_t PrisonMPInterface::WorkerFlag() { return 0; }

void PrisonMPInterface::SetCurrentRpc(int32_t id) { state_->currentRpc = id; }

void PrisonMPInterface::CreateRoom(const void*, bool open, bool, int32_t) {
    state_->roomOpen = open;
    Note("room-op-ignored", 29, 0);
}

void PrisonMPInterface::JoinRoom(const void*, const void*) { Note("room-op-ignored", 30, 0); }

void PrisonMPInterface::LeaveRoom(bool, bool) { Note("room-op-ignored", 31, 0); }

void PrisonMPInterface::RoomOption(const void*) { Note("room-op-ignored", 32, 0); }

void PrisonMPInterface::SetPlayerName(const void*) { Note("room-op-ignored", 33, 0); }

void PrisonMPInterface::ReceiveDispatch(int32_t id, int32_t sender, void* payload) {
    std::string copy;
    if (payload != nullptr) {
        copy = *static_cast<const std::string*>(payload);
        if (state_->callbacks.destroyString) {
            state_->callbacks.destroyString(payload);
        }
    }
    Dispatch(id, sender, std::move(copy));
}

void PrisonMPInterface::WorkerEvent0() { Note("worker-event-ignored", 0, 0); }
void PrisonMPInterface::WorkerEvent1() { Note("worker-event-ignored", 1, 0); }
void PrisonMPInterface::WorkerEvent3() { Note("worker-event-ignored", 3, 0); }
void PrisonMPInterface::WorkerEvent4() { Note("worker-event-ignored", 4, 0); }
void PrisonMPInterface::WorkerEvent5() { Note("worker-event-ignored", 5, 0); }
void PrisonMPInterface::WorkerEvent6() { Note("worker-event-ignored", 6, 0); }
void PrisonMPInterface::WorkerEvent7() { Note("worker-event-ignored", 7, 0); }
void PrisonMPInterface::WorkerEvent8() { Note("worker-event-ignored", 8, 0); }
void PrisonMPInterface::WorkerEvent9() { Note("worker-event-ignored", 9, 0); }
void PrisonMPInterface::WorkerEvent10() { Note("worker-event-ignored", 10, 0); }
void PrisonMPInterface::WorkerEvent11() { Note("worker-event-ignored", 11, 0); }

}  // namespace prisonmp
