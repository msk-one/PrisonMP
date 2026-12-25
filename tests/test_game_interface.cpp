// PrisonMP's network interface for the game, which runs on Windows only.
#ifdef _WIN32

#include "game_interface.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::InterfaceCallbacks;
using prisonmp::PrisonMPInterface;
using prisonmp::RpcHandler;

struct Recorder {
    std::vector<std::string> notes;
    std::vector<int32_t> sentIds;
    std::vector<const void*> sentOptions;
    std::vector<const void*> sentPayloads;
    std::vector<void*> destroyed;
    int serviceBegins = 0;
    int serviceEnds = 0;
    int32_t localPlayer = -1;
    const void* roomView = nullptr;
    std::vector<std::string> delivered;
};

InterfaceCallbacks CallbacksFor(Recorder& recorder) {
    InterfaceCallbacks callbacks;
    callbacks.send = [&recorder](int32_t id, const void* options, const void* payload) {
        recorder.sentIds.push_back(id);
        recorder.sentOptions.push_back(options);
        recorder.sentPayloads.push_back(payload);
    };
    callbacks.destroyString = [&recorder](void* payload) {
        recorder.destroyed.push_back(payload);
        static_cast<std::string*>(payload)->~basic_string();
    };
    callbacks.localPlayerNumber = [&recorder](int32_t stockValue) {
        return recorder.localPlayer == -1 ? stockValue : recorder.localPlayer;
    };
    callbacks.roomView = [&recorder] { return recorder.roomView; };
    callbacks.delivered = [&recorder](int32_t id, int32_t sender) {
        recorder.delivered.push_back(std::to_string(id) + "/" + std::to_string(sender));
    };
    callbacks.serviceBegin = [&recorder] { ++recorder.serviceBegins; };
    callbacks.serviceEnd = [&recorder] { ++recorder.serviceEnds; };
    callbacks.note = [&recorder](const char* event, int32_t a, int32_t) {
        recorder.notes.push_back(std::string(event) + " " + std::to_string(a));
    };
    return callbacks;
}

bool Noted(const Recorder& recorder, const std::string& line) {
    for (const auto& note : recorder.notes) {
        if (note == line) {
            return true;
        }
    }
    return false;
}

// The game calls the interface through its table only. These read entry N of
// the table at +0 (or +8) and call it with the object as the first argument,
// the way the game's compiled code does.
template <typename Fn>
Fn Entry(void* object, size_t offset, size_t index) {
    void* const* table = nullptr;
    std::memcpy(&table, static_cast<unsigned char*>(object) + offset, sizeof(table));
    return reinterpret_cast<Fn>(table[index]);
}

void* Raw(PrisonMPInterface& iface) { return static_cast<void*>(static_cast<prisonmp::InterfaceTable*>(&iface)); }

// A by-value std::string or std::function argument is a caller temporary the
// callee destroys. Built in raw storage so the test never destroys it twice.
template <typename T>
struct Temporary {
    alignas(T) unsigned char bytes[sizeof(T)];
    template <typename... Args>
    explicit Temporary(Args&&... args) {
        new (bytes) T(std::forward<Args>(args)...);
    }
    T* get() { return reinterpret_cast<T*>(bytes); }
};

void RawRegister(PrisonMPInterface& iface, int32_t id, RpcHandler handler) {
    Temporary<RpcHandler> temporary(std::move(handler));
    Entry<void (*)(void*, int32_t, RpcHandler*)>(Raw(iface), 0, 0)(Raw(iface), id, temporary.get());
}

void RawReceive(PrisonMPInterface& iface, int32_t id, int32_t sender, const std::string& payload) {
    Temporary<std::string> temporary(payload);
    Entry<void (*)(void*, int32_t, int32_t, std::string*)>(Raw(iface), 8, 2)(
        static_cast<unsigned char*>(Raw(iface)) + 8, id, sender, temporary.get());
}

}  // namespace

PRISONMP_TEST(game_interface_has_the_stock_shape) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    Check(sizeof(PrisonMPInterface) <= prisonmp::kStockInterfaceBytes);
    const auto base = reinterpret_cast<uintptr_t>(Raw(iface));
    const auto events = reinterpret_cast<uintptr_t>(static_cast<prisonmp::InterfaceEventTable*>(&iface));
    Check(events - base == 8);
}

PRISONMP_TEST(game_interface_owner_thread_dispatch_is_synchronous) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    std::vector<std::string> seen;
    RawRegister(iface, 9, [&seen](int sender, std::string payload) {
        seen.push_back(std::to_string(sender) + ":" + payload);
    });
    RawReceive(iface, 9, 2, "now");
    Check(seen.size() == 1 && seen[0] == "2:now");
    Check(iface.Pending() == 0);
}

PRISONMP_TEST(game_interface_other_threads_only_queue_and_service_drains_in_order) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    iface.Attach();
    std::vector<std::string> seen;
    std::vector<uint32_t> threads;
    for (int32_t id : {1, 2, 3}) {
        RawRegister(iface, id, [&seen, &threads, id](int, std::string payload) {
            seen.push_back(std::to_string(id) + payload);
            threads.push_back(static_cast<uint32_t>(GetCurrentThreadId()));
        });
    }
    std::thread network([&iface] {
        iface.Dispatch(2, 1, "a");
        iface.Dispatch(1, 1, "b");
        iface.Dispatch(3, 1, "c");
    });
    network.join();
    Check(seen.empty());
    Check(iface.Pending() == 3);
    Entry<uint64_t (*)(void*)>(Raw(iface), 0, 7)(Raw(iface));
    Check(seen.size() == 3 && seen[0] == "2a" && seen[1] == "1b" && seen[2] == "3c");
    for (uint32_t thread : threads) {
        Check(thread == iface.OwnerThread());
    }
    Check(recorder.serviceBegins == 1 && recorder.serviceEnds == 1);
}

PRISONMP_TEST(game_interface_service_drains_messages_queued_during_the_drain) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    iface.Attach();
    std::vector<std::string> seen;
    RawRegister(iface, 5, [&](int, std::string payload) {
        seen.push_back(payload);
        if (payload == "first") {
            std::thread late([&iface] { iface.Dispatch(5, 1, "late"); });
            late.join();
        }
    });
    std::thread network([&iface] { iface.Dispatch(5, 1, "first"); });
    network.join();
    iface.Service();
    Check(seen.size() == 2 && seen[0] == "first" && seen[1] == "late");
    Check(iface.Pending() == 0);
}

PRISONMP_TEST(game_interface_keys_handlers_on_the_full_32_bit_id) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    std::vector<int32_t> seen;
    RawRegister(iface, 96, [&seen](int, std::string) { seen.push_back(96); });
    RawRegister(iface, 96 + 0x100, [&seen](int, std::string) { seen.push_back(96 + 0x100); });
    RawReceive(iface, 96, 0, "speed");
    RawReceive(iface, 96 + 0x100, 0, "other");
    Check(seen.size() == 2 && seen[0] == 96 && seen[1] == 96 + 0x100);
}

PRISONMP_TEST(game_interface_registration_rules) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    std::vector<std::string> seen;
    int32_t currentDuringCall = 0;
    RawRegister(iface, 144, [&](int, std::string payload) {
        seen.push_back("first " + payload);
        currentDuringCall = iface.CurrentRpc();
    });
    RawRegister(iface, 144, [&](int, std::string payload) { seen.push_back("second " + payload); });
    Check(Noted(recorder, "rpc-register-duplicate 144"));
    RawReceive(iface, 144, 0, "x");
    Check(seen.size() == 1 && seen[0] == "first x");
    Check(currentDuringCall == 144);
    RawReceive(iface, 7, 0, "nobody");
    Check(Noted(recorder, "rpc-unregistered 7"));
    Entry<void (*)(void*, int32_t)>(Raw(iface), 0, 1)(Raw(iface), 144);
    Check(!iface.HasHandler(144));
    RawReceive(iface, 144, 0, "gone");
    Check(seen.size() == 1);
}

PRISONMP_TEST(game_interface_reports_each_dispatch_to_the_stats_callback) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    std::vector<std::string> stats;
    {
        Temporary<std::function<void(int, int, bool)>> stat(
            [&stats](int id, int size, bool inbound) {
                stats.push_back(std::to_string(id) + "/" + std::to_string(size) + "/" + (inbound ? "in" : "out"));
            });
        Entry<void (*)(void*, void*)>(Raw(iface), 0, 20)(Raw(iface), stat.get());
        stat.get()->~function();
    }
    RawRegister(iface, 12, [](int, std::string) {});
    RawReceive(iface, 12, 1, "abcd");
    RawReceive(iface, 13, 1, "xy");
    Check(stats.size() == 2 && stats[0] == "12/4/in" && stats[1] == "13/2/in");
}

// Every message handed to the game is reported once, on the owner thread,
// as it reaches the handler, whether it was delivered at once or queued; a
// message refused or dropped never is.
PRISONMP_TEST(game_interface_reports_each_delivery) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    iface.Attach();
    std::vector<std::string> order;
    RawRegister(iface, 9, [&order, &recorder](int, std::string payload) {
        order.push_back(payload + " after " + std::to_string(recorder.delivered.size()));
    });
    iface.Dispatch(9, 2, "now");
    iface.Dispatch(40, 3, "unregistered");
    const uint64_t epoch = iface.RoomEpoch();
    std::thread network([&iface, epoch] {
        iface.Dispatch(9, 4, "queued");
        Check(iface.DispatchRoom(9, 5, "dropped", epoch));
    });
    network.join();
    Check(recorder.delivered.size() == 2);
    Check(iface.EndRoom(144) == 2);
    Check(!iface.DispatchRoom(9, 6, "refused", epoch));
    std::thread again([&iface] { iface.Dispatch(9, 7, "later"); });
    again.join();
    iface.Service();
    Check(recorder.delivered.size() == 3);
    Check(recorder.delivered[0] == "9/2" && recorder.delivered[1] == "40/3" && recorder.delivered[2] == "9/7");
    Check(order.size() == 2 && order[0] == "now after 1" && order[1] == "later after 3");
}

PRISONMP_TEST(game_interface_send_forwards_and_frees_the_payload_once) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    const int options = 0;
    using SendFn = void (*)(void*, int32_t, const void*, std::string*);
    Temporary<std::string> detached(std::string(40, 'd'));
    Entry<SendFn>(Raw(iface), 0, 2)(Raw(iface), 60, &options, detached.get());
    Check(recorder.sentIds.empty());
    Check(recorder.destroyed.size() == 1 && recorder.destroyed[0] == detached.get());
    iface.Attach();
    Temporary<std::string> attached(std::string(40, 'a'));
    Entry<SendFn>(Raw(iface), 0, 2)(Raw(iface), 61, &options, attached.get());
    Check(recorder.sentIds.size() == 1 && recorder.sentIds[0] == 61);
    Check(recorder.sentOptions[0] == &options && recorder.sentPayloads[0] == attached.get());
    Check(recorder.destroyed.size() == 2 && recorder.destroyed[1] == attached.get());
}

PRISONMP_TEST(game_interface_stop_keeps_queued_messages_for_the_next_attach) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    iface.Attach();
    std::vector<std::string> seen;
    RawRegister(iface, 4, [&seen](int, std::string payload) { seen.push_back(payload); });
    std::thread network([&iface] { iface.Dispatch(4, 1, "kept"); });
    network.join();
    Entry<void (*)(void*)>(Raw(iface), 0, 6)(Raw(iface));
    Check(!iface.Attached());
    Check(iface.Pending() == 1);
    iface.Service();
    Check(seen.empty());
    Check(recorder.serviceBegins == 0);
    iface.Attach();
    iface.Service();
    Check(seen.size() == 1 && seen[0] == "kept");
}

// Ending the room drops room traffic still queued for the owner thread but
// keeps control messages.
PRISONMP_TEST(game_interface_ending_the_room_drops_queued_room_traffic_but_keeps_control) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    iface.Attach();
    std::vector<std::string> seen;
    RawRegister(iface, 9, [&seen](int, std::string payload) { seen.push_back("9 " + payload); });
    RawRegister(iface, 144, [&seen](int, std::string payload) { seen.push_back("144 " + payload); });
    const uint64_t epoch = iface.RoomEpoch();
    std::thread network([&iface, epoch] {
        Check(iface.DispatchRoom(9, 1, "a", epoch));
        iface.Dispatch(144, 0, "control");
        Check(iface.DispatchRoom(9, 1, "b", epoch));
    });
    network.join();
    Check(iface.EndRoom(144) == 2);
    iface.Service();
    Check(seen.size() == 1 && seen[0] == "144 control");
}

// The network thread reads the epoch before it checks that a session is
// active. A message that passed that check just before the game left is
// refused once the room has ended, whether it is queued from another thread
// or delivered on the owner thread, so it can never reach the next prison.
PRISONMP_TEST(game_interface_refuses_room_traffic_admitted_before_the_room_ended) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    iface.Attach();
    std::vector<std::string> seen;
    RawRegister(iface, 9, [&seen](int, std::string payload) { seen.push_back("9 " + payload); });
    RawRegister(iface, 144, [&seen](int, std::string payload) { seen.push_back("144 " + payload); });
    const uint64_t admitted = iface.RoomEpoch();
    Check(iface.EndRoom(144) == 0);
    Check(iface.RoomEpoch() != admitted);
    bool late = true;
    std::thread network([&iface, &late, admitted] {
        late = iface.DispatchRoom(9, 1, "late", admitted);
        iface.Dispatch(144, 0, "control");
    });
    network.join();
    Check(!late);
    Check(iface.Pending() == 1);
    Check(!iface.DispatchRoom(9, 1, "late-here", admitted));
    Check(seen.empty());
    Check(Noted(recorder, "room-traffic-refused 9"));
    iface.Service();
    Check(seen.size() == 1 && seen[0] == "144 control");
    const uint64_t next = iface.RoomEpoch();
    std::thread again([&iface, next] { Check(iface.DispatchRoom(9, 2, "next", next)); });
    again.join();
    Check(iface.DispatchRoom(9, 3, "next-here", next));
    iface.Service();
    Check(seen.size() == 3 && seen[1] == "9 next-here" && seen[2] == "9 next");
}

PRISONMP_TEST(game_interface_room_answers) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    void* raw = Raw(iface);
    Check(Entry<int32_t (*)(void*)>(raw, 0, 8)(raw) == 0);
    int32_t first = 7;
    int32_t second = 7;
    Entry<void (*)(void*, int32_t*, int32_t*)>(raw, 0, 9)(raw, &first, &second);
    Check(first == 0 && second == 0);
    Check(Entry<int32_t (*)(void*)>(raw, 0, 10)(raw) == 0);
    Check(Entry<int32_t (*)(void*)>(raw, 0, 11)(raw) == -1);
    recorder.localPlayer = 3;
    Check(Entry<int32_t (*)(void*)>(raw, 0, 11)(raw) == 3);
    Check(!Entry<bool (*)(void*)>(raw, 0, 12)(raw));
    Check(Entry<void* (*)(void*)>(raw, 0, 14)(raw) == nullptr);
    Check(Entry<void* (*)(void*, int32_t)>(raw, 0, 15)(raw, 1) == nullptr);
    const auto* players = static_cast<const uint64_t*>(Entry<void* (*)(void*)>(raw, 0, 16)(raw));
    Check(players[0] == 0 && players[1] == 0);
    const auto* view = static_cast<const std::string*>(Entry<const void* (*)(void*)>(raw, 0, 17)(raw));
    Check(view[0].empty() && view[1].empty() && view[2].empty());
    const std::string standalone[3] = {"PrisonMP", "PrisonMP", "standalone"};
    recorder.roomView = standalone;
    Check(Entry<const void* (*)(void*)>(raw, 0, 17)(raw) == standalone);
    const auto* properties = static_cast<const uint64_t*>(Entry<void* (*)(void*)>(raw, 0, 18)(raw));
    Check(properties[0] == 0 && properties[1] == 0 && properties[2] == 0);
    Entry<void (*)(void*, int32_t)>(raw, 0, 28)(raw, 55);
    Check(iface.CurrentRpc() == 55);
}

PRISONMP_TEST(game_interface_room_operations_do_nothing) {
    Recorder recorder;
    PrisonMPInterface iface(CallbacksFor(recorder));
    void* raw = Raw(iface);
    const std::string room = "room";
    Entry<void (*)(void*, const void*, bool, bool, int32_t)>(raw, 0, 29)(raw, &room, true, true, 4);
    Entry<void (*)(void*, const void*, const void*)>(raw, 0, 30)(raw, &room, &room);
    Entry<void (*)(void*, bool, bool)>(raw, 0, 31)(raw, false, false);
    Entry<void (*)(void*, const void*)>(raw, 0, 33)(raw, &room);
    Entry<void (*)(void*, const void*, void*)>(raw, 0, 4)(raw, &room, nullptr);
    Check(Noted(recorder, "room-op-ignored 29") && Noted(recorder, "room-op-ignored 30") &&
          Noted(recorder, "room-op-ignored 31") && Noted(recorder, "room-op-ignored 33"));
    Check(Noted(recorder, "worker-refused 4"));
    Check(recorder.sentIds.empty());
    Check(!iface.Attached());
}

PRISONMP_TEST(game_interface_keeps_callbacks_without_calling_them) {
    Recorder recorder;
    auto alive = std::make_shared<int>(0);
    std::weak_ptr<int> watch = alive;
    int calls = 0;
    {
        alignas(PrisonMPInterface) unsigned char buffer[prisonmp::kStockInterfaceBytes];
        auto* iface = new (buffer) PrisonMPInterface(CallbacksFor(recorder));
        void* raw = Raw(*iface);
        for (size_t slot = 19; slot <= 26; ++slot) {
            Temporary<std::function<void()>> callback([alive, &calls] { ++calls; });
            Entry<void (*)(void*, void*)>(raw, 0, slot)(raw, callback.get());
            Check(!*callback.get());
            callback.get()->~function();
        }
        alive.reset();
        Check(!watch.expired());
        for (size_t index = 0; index < prisonmp::kInterfaceCallbackSlots; ++index) {
            Check(iface->CallbackSet(index));
        }
        std::array<char, 256> large{};
        Temporary<std::function<void()>> replacement([large] { (void)large; });
        Entry<void (*)(void*, void*)>(raw, 0, 19)(raw, replacement.get());
        replacement.get()->~function();
        void* result = Entry<void* (*)(void*, uint32_t)>(raw, 0, 3)(raw, 1);
        Check(result == buffer);
    }
    Check(watch.expired());
    Check(calls == 0);
}

#endif
