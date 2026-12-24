#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace prisonmp {

// The game builds its network interface (PhotonInterfaceNew, 0x370 bytes)
// in the network manager's constructor and reaches it only through its
// table of 34 functions, plus a second table of 12 at +8 that the Photon
// worker calls back into. In a PrisonMP session this class is built in that
// same buffer instead, so no Photon object, worker, socket or thread exists.
inline constexpr size_t kStockInterfaceBytes = 0x370;
inline constexpr size_t kInterfaceSlots = 34;
inline constexpr size_t kInterfaceEventSlots = 12;
inline constexpr size_t kInterfaceCallbackSlots = 8;
inline constexpr size_t kInterfaceStatsCallback = 1;

// A std::function owned by the game, kept as its raw 0x40 bytes and moved,
// called and destroyed only through its own table, so neither its callable
// nor its memory ever passes through this module's allocator.
class GameFunction {
public:
    GameFunction() = default;
    GameFunction(const GameFunction&) = delete;
    GameFunction& operator=(const GameFunction&) = delete;
    ~GameFunction();

    // Takes the callable out of a game function passed by value; the source
    // is left empty, which is all its caller-side destruction expects.
    void Adopt(void* source);
    void Reset();
    bool Empty() const;
    // Calls a function<void(int, int, bool)>.
    void CallStats(int32_t id, int32_t size, bool inbound) const;

private:
    void* Impl() const;
    alignas(8) unsigned char storage_[0x40] = {};
};

struct InterfaceCallbacks {
    // A stock event leaving the game, on the calling thread: id, the stock
    // send options and the payload (a game std::string, still owned here).
    std::function<void(int32_t id, const void* options, const void* payload)> send;
    // Frees a game std::string handed over by value.
    std::function<void(void* payload)> destroyString;
    // The local player number the game should see, given the stock answer.
    std::function<int32_t(int32_t stockValue)> localPlayerNumber;
    // The room view to report, or null for the empty stock one.
    std::function<const void*()> roomView;
    // Each message as it is handed to the game, on the owner thread.
    std::function<void(int32_t id, int32_t sender)> delivered;
    // Around each outermost Service call on the owner thread.
    std::function<void()> serviceBegin;
    std::function<void()> serviceEnd;
    std::function<void(const char* event, int32_t a, int32_t b)> note;
};

using RpcHandler = std::function<void(int, std::string)>;

class InterfaceTable {
public:
    virtual void Register(int32_t id, RpcHandler handler) = 0;              // 0
    virtual void Remove(int32_t id) = 0;                                      // 1
    virtual void Send(int32_t id, const void* options, void* payload) = 0;   // 2
    virtual void* DeletingDestructor(uint32_t flags) = 0;                    // 3
    virtual void StartWorker(const void* address, void* unused) = 0;         // 4
    virtual uint64_t WorkerSetting() = 0;                                     // 5
    virtual void Stop() = 0;                                                  // 6
    virtual uint64_t Service() = 0;                                           // 7
    virtual int32_t RoomState() = 0;                                          // 8
    virtual void RoomPair(int32_t* first, int32_t* second) = 0;               // 9
    virtual int32_t RoomCount() = 0;                                          // 10
    virtual int32_t LocalPlayerNumber() = 0;                                  // 11
    virtual bool InRoom() = 0;                                                // 12
    virtual void* RoomList() = 0;                                             // 13
    virtual void* LocalPlayerEntry() = 0;                                     // 14
    virtual void* PlayerEntry(int32_t number) = 0;                            // 15
    virtual void* RoomPlayers() = 0;                                          // 16
    virtual const void* RoomView() = 0;                                       // 17
    virtual void* RoomProperties() = 0;                                       // 18
    virtual void SetCallback0(void* function) = 0;                            // 19
    virtual void SetCallback1(void* function) = 0;                            // 20
    virtual void SetCallback2(void* function) = 0;                            // 21
    virtual void SetCallback3(void* function) = 0;                            // 22
    virtual void SetCallback4(void* function) = 0;                            // 23
    virtual void SetCallback5(void* function) = 0;                            // 24
    virtual void SetCallback6(void* function) = 0;                            // 25
    virtual void SetCallback7(void* function) = 0;                            // 26
    virtual uint64_t WorkerFlag() = 0;                                        // 27
    virtual void SetCurrentRpc(int32_t id) = 0;                               // 28
    virtual void CreateRoom(const void* room, bool open, bool visible, int32_t players) = 0;  // 29
    virtual void JoinRoom(const void* room, const void* password) = 0;       // 30
    virtual void LeaveRoom(bool a, bool b) = 0;                               // 31
    virtual void RoomOption(const void* value) = 0;                           // 32
    virtual void SetPlayerName(const void* name) = 0;                         // 33

protected:
    ~InterfaceTable() = default;
};

// What the Photon worker calls back into; slot 2 is the receive dispatcher
// every inbound message goes through.
class InterfaceEventTable {
public:
    virtual void WorkerEvent0() = 0;
    virtual void WorkerEvent1() = 0;
    virtual void ReceiveDispatch(int32_t id, int32_t sender, void* payload) = 0;
    virtual void WorkerEvent3() = 0;
    virtual void WorkerEvent4() = 0;
    virtual void WorkerEvent5() = 0;
    virtual void WorkerEvent6() = 0;
    virtual void WorkerEvent7() = 0;
    virtual void WorkerEvent8() = 0;
    virtual void WorkerEvent9() = 0;
    virtual void WorkerEvent10() = 0;
    virtual void WorkerEvent11() = 0;

protected:
    ~InterfaceEventTable() = default;
};

class PrisonMPInterface final : public InterfaceTable, public InterfaceEventTable {
public:
    explicit PrisonMPInterface(InterfaceCallbacks callbacks);
    PrisonMPInterface(const PrisonMPInterface&) = delete;
    PrisonMPInterface& operator=(const PrisonMPInterface&) = delete;
    ~PrisonMPInterface();

    // PrisonMP's own entry for one inbound message: on the owner thread it
    // reaches the handler now, from any other thread it waits for Service.
    void Dispatch(int32_t id, int32_t sender, std::string payload);
    // Sends and the per-frame pump run only while attached; Stop detaches.
    void Attach();
    bool Attached() const;
    uint32_t OwnerThread() const;
    size_t Pending() const;
    // Room traffic carries the epoch read before its session check.
    uint64_t RoomEpoch() const;
    // Ends the current room on the owner thread: room traffic carrying an
    // older epoch is refused from now on, and every queued message except
    // those for keepId is dropped. Returns how many were dropped.
    size_t EndRoom(int32_t keepId);
    // Dispatch for room traffic; false, with nothing delivered or queued,
    // once the room it was admitted for has ended.
    bool DispatchRoom(int32_t id, int32_t sender, std::string payload, uint64_t epoch);
    bool HasHandler(int32_t id) const;
    int32_t CurrentRpc() const;
    bool CallbackSet(size_t index) const;

    void Register(int32_t id, RpcHandler handler) override;
    void Remove(int32_t id) override;
    void Send(int32_t id, const void* options, void* payload) override;
    void* DeletingDestructor(uint32_t flags) override;
    void StartWorker(const void* address, void* unused) override;
    uint64_t WorkerSetting() override;
    void Stop() override;
    uint64_t Service() override;
    int32_t RoomState() override;
    void RoomPair(int32_t* first, int32_t* second) override;
    int32_t RoomCount() override;
    int32_t LocalPlayerNumber() override;
    bool InRoom() override;
    void* RoomList() override;
    void* LocalPlayerEntry() override;
    void* PlayerEntry(int32_t number) override;
    void* RoomPlayers() override;
    const void* RoomView() override;
    void* RoomProperties() override;
    void SetCallback0(void* function) override;
    void SetCallback1(void* function) override;
    void SetCallback2(void* function) override;
    void SetCallback3(void* function) override;
    void SetCallback4(void* function) override;
    void SetCallback5(void* function) override;
    void SetCallback6(void* function) override;
    void SetCallback7(void* function) override;
    uint64_t WorkerFlag() override;
    void SetCurrentRpc(int32_t id) override;
    void CreateRoom(const void* room, bool open, bool visible, int32_t players) override;
    void JoinRoom(const void* room, const void* password) override;
    void LeaveRoom(bool a, bool b) override;
    void RoomOption(const void* value) override;
    void SetPlayerName(const void* name) override;

    void WorkerEvent0() override;
    void WorkerEvent1() override;
    void ReceiveDispatch(int32_t id, int32_t sender, void* payload) override;
    void WorkerEvent3() override;
    void WorkerEvent4() override;
    void WorkerEvent5() override;
    void WorkerEvent6() override;
    void WorkerEvent7() override;
    void WorkerEvent8() override;
    void WorkerEvent9() override;
    void WorkerEvent10() override;
    void WorkerEvent11() override;

private:
    bool OnOwnerThread() const;
    void Deliver(int32_t id, int32_t sender, std::string payload);
    void SetCallback(size_t index, void* function);
    void Note(const char* event, int32_t a = 0, int32_t b = 0) const;

    // Everything lives behind one pointer so the object fits the game's
    // buffer whatever the size of the standard containers.
    struct State;
    std::unique_ptr<State> state_;
};

static_assert(sizeof(PrisonMPInterface) <= kStockInterfaceBytes, "PrisonMPInterface must fit the game's buffer");

}  // namespace prisonmp
