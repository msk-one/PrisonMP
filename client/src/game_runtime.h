#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace prisonmp {

enum class StandaloneMode : uint8_t {
    None = 0,
    StockCompat = 1,
    Host = 2,
    Connect = 3,
};

// Standard-layout stock room callback result. Layout validated against the
// pinned executable: the start/join room callbacks read status at +0 and the
// message string at +8, and sizeof must be exactly 40.
struct StockRoomResult {
    int32_t status = 0;
    int32_t reserved = 0;
    std::string message;
};
static_assert(sizeof(StockRoomResult) == 40, "StockRoomResult layout drifted");

struct AssignedIdentity {
    uint16_t actorId = 0;
    uint64_t sessionId = 0;
    uint64_t reconnectToken = 0;
};

// Game-thread session runtime. Owns the captured manager/receive-interface
// pointers, the explicit standalone mode, the server-assigned identity, and
// the control-payload submit path. Client-side only: no game pointer here is
// ever exposed to the shared library or Lua.
class GameRuntime {
public:
    using SubmitFn = std::function<void(const std::vector<uint8_t>& bytes)>;

    void Configure(StandaloneMode mode, bool reconnectTest, SubmitFn submit) {
        mode_ = mode;
        reconnectTest_ = reconnectTest;
        submit_ = std::move(submit);
    }

    StandaloneMode Mode() const { return mode_; }
    bool ReconnectTestEnabled() const { return reconnectTest_; }
    bool StandaloneSessionEnabled() const { return mode_ == StandaloneMode::Host || mode_ == StandaloneMode::Connect; }

    void SetManager(void* manager) { manager_.store(manager); }
    void* Manager() const { return manager_.load(); }
    void SetReceiveInterface(void* receiveInterface) { receiveInterface_.store(receiveInterface); }
    void* ReceiveInterface() const { return receiveInterface_.load(); }

    // Identity access is copy-out and mutex-guarded: the ENet worker and the
    // game thread both touch it. Locks are held only for the struct copy,
    // never while invoking stock game functions.
    AssignedIdentity Identity() const {
        std::lock_guard<std::mutex> lock(identityMutex_);
        return identity_;
    }
    void SetIdentity(const AssignedIdentity& identity) {
        std::lock_guard<std::mutex> lock(identityMutex_);
        identity_ = identity;
    }
    // Full release: normal abandonment drops the reconnect token too.
    void ClearIdentity() {
        std::lock_guard<std::mutex> lock(identityMutex_);
        identity_ = AssignedIdentity{};
    }
    // Session loss while the reconnect test is armed keeps only the token.
    void ReleaseSessionKeepToken() {
        std::lock_guard<std::mutex> lock(identityMutex_);
        identity_.actorId = 0;
        identity_.sessionId = 0;
    }

    // Binary control payloads are dispatched as stock custom RPC 144 from
    // sender 0 through the receive dispatcher; they are never logged here.
    void SubmitGameControl(const std::vector<uint8_t>& bytes) {
        if (!submit_ || bytes.empty()) {
            return;
        }
        submit_(bytes);
    }

private:
    mutable std::mutex identityMutex_;
    AssignedIdentity identity_;
    std::atomic<void*> manager_ = nullptr;
    std::atomic<void*> receiveInterface_ = nullptr;
    StandaloneMode mode_ = StandaloneMode::None;
    bool reconnectTest_ = false;
    SubmitFn submit_;
};

} // namespace prisonmp
