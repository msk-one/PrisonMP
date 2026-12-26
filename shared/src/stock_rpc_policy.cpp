#include "prisonmp/stock_rpc_policy.h"

#include "prisonmp/protocol.h"

#include <iterator>

namespace prisonmp {
namespace {

constexpr StockRpcLimits kLimits[] = {
#include "stock_rpc_table.inc"
};

} // namespace

StockRpcLimits StockRpcLimitsFor(uint16_t rpcId) {
    return rpcId < std::size(kLimits) ? kLimits[rpcId]
                                       : StockRpcLimits{false, 0, StockRpcSender::Simulator, "unknown"};
}

StockRpcVerdict CheckStockRpc(uint16_t rpcId, size_t payloadBytes, bool fromHost) {
    const StockRpcLimits limits = StockRpcLimitsFor(rpcId);
    if (!limits.registered) {
        return StockRpcVerdict::Unregistered;
    }
    if (payloadBytes > limits.maxPayloadBytes) {
        return StockRpcVerdict::Oversize;
    }
    if (!fromHost && limits.sender != StockRpcSender::AnyPlayer) {
        return limits.sender == StockRpcSender::SimulatorJoining ? StockRpcVerdict::Forbidden
                                                                 : StockRpcVerdict::UnexpectedRole;
    }
    return StockRpcVerdict::Allowed;
}

const char* StockRpcVerdictName(StockRpcVerdict verdict) {
    switch (verdict) {
    case StockRpcVerdict::Allowed:
        return "allowed";
    case StockRpcVerdict::Unregistered:
        return "unregistered";
    case StockRpcVerdict::Oversize:
        return "oversize";
    case StockRpcVerdict::UnexpectedRole:
        return "unexpected-role";
    case StockRpcVerdict::Forbidden:
        return "forbidden";
    }
    return "unknown";
}

StockRpcAction StockRpcActionFor(StockRpcVerdict verdict) {
    switch (verdict) {
    case StockRpcVerdict::Allowed:
        return StockRpcAction::Forward;
    case StockRpcVerdict::UnexpectedRole:
        return StockRpcAction::Drop;
    case StockRpcVerdict::Unregistered:
    case StockRpcVerdict::Oversize:
    case StockRpcVerdict::Forbidden:
        break;
    }
    return StockRpcAction::Disconnect;
}

} // namespace prisonmp
