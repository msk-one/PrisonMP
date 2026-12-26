#pragma once

#include <cstddef>
#include <cstdint>

namespace prisonmp {

// Per-RPC limits from docs/rpc-catalog.md (tools/gen_rpc_policy.py). Payload
// bounds are inferred from argument types; who sends an RPC comes from the
// check in front of each send in the game's code. Callers choose whether to
// log or enforce them. Unregistered ids are never valid.
enum class StockRpcSender : uint8_t {
    AnyPlayer = 0,
    // World updates: a game sends them only while it simulates.
    Simulator = 1,
    // The simulating game's side of a join: the save transfer and refusals.
    SimulatorJoining = 2,
};

enum class StockRpcVerdict : uint8_t {
    Allowed = 0,
    Unregistered = 1,
    Oversize = 2,
    UnexpectedRole = 3,
    // From a player who does not simulate this could replace the world of a
    // joining player or throw one out.
    Forbidden = 4,
};

enum class StockRpcAction : uint8_t {
    Forward = 0,
    Drop = 1,
    Disconnect = 2,
};

struct StockRpcLimits {
    bool registered;
    uint32_t maxPayloadBytes;
    StockRpcSender sender;
    const char* name;
};

StockRpcLimits StockRpcLimitsFor(uint16_t rpcId);
StockRpcVerdict CheckStockRpc(uint16_t rpcId, size_t payloadBytes, bool fromHost);
const char* StockRpcVerdictName(StockRpcVerdict verdict);
// What an enforcing server does with a message.
StockRpcAction StockRpcActionFor(StockRpcVerdict verdict);

} // namespace prisonmp
