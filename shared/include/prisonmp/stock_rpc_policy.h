#pragma once

#include <cstddef>
#include <cstdint>

namespace prisonmp {

// Per-RPC limits from docs/rpc-catalog.md (tools/gen_rpc_policy.py). Payload
// bounds and joiner rules are inferred from argument types and live traces,
// not from the game's codec, so callers choose whether to log or reject them.
// Unregistered ids are never valid.
enum class StockRpcVerdict : uint8_t {
    Allowed = 0,
    Unregistered = 1,
    Oversize = 2,
    UnexpectedRole = 3,
};

struct StockRpcLimits {
    bool registered;
    uint32_t maxPayloadBytes;
    bool joinerMaySend;
};

StockRpcLimits StockRpcLimitsFor(uint16_t rpcId);
StockRpcVerdict CheckStockRpc(uint16_t rpcId, size_t payloadBytes, bool fromHost);
const char* StockRpcVerdictName(StockRpcVerdict verdict);

} // namespace prisonmp
