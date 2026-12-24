#include "prisonmp/address_limits.h"

namespace prisonmp {

const char* AddressLimitName(AddressLimit limit) {
    switch (limit) {
    case AddressLimit::Pending:
        return "address_pending_max";
    case AddressLimit::Connects:
        return "address_connects_per_minute";
    case AddressLimit::Joins:
        return "address_joins_per_minute";
    }
    return "unknown";
}

bool AddressLimiter::AdmitConnect(const std::string& identifier, size_t pending, uint64_t nowMs,
                                  AddressLimit& refusedBy) {
    Address& address = Touch(identifier, nowMs);
    const double perMinute = settings_.connectsPerMinute;
    if (settings_.connectsPerMinute != 0 && !address.connects.Take(1, perMinute / 60, perMinute, nowMs)) {
        refusedBy = AddressLimit::Connects;
    } else if (settings_.pendingMax != 0 && pending >= settings_.pendingMax) {
        refusedBy = AddressLimit::Pending;
    } else {
        return true;
    }
    ++address.refused[static_cast<size_t>(refusedBy)].count;
    return false;
}

bool AddressLimiter::AdmitJoin(const std::string& identifier, uint64_t nowMs) {
    Address& address = Touch(identifier, nowMs);
    const double perMinute = settings_.joinsPerMinute;
    if (settings_.joinsPerMinute == 0 || address.joins.Take(1, perMinute / 60, perMinute * kJoinBurstMinutes, nowMs)) {
        return true;
    }
    ++address.refused[static_cast<size_t>(AddressLimit::Joins)].count;
    return false;
}

std::vector<AddressRefusals> AddressLimiter::Report(uint64_t nowMs) {
    std::vector<AddressRefusals> due;
    for (auto it = addresses_.begin(); it != addresses_.end();) {
        Address& address = it->second;
        bool waiting = false;
        for (size_t i = 0; i < address.refused.size(); ++i) {
            Refused& refused = address.refused[i];
            if (refused.count == 0) {
                continue;
            }
            if (refused.reported && nowMs < refused.reportedMs + kAddressReportMs) {
                waiting = true;
                continue;
            }
            due.push_back(AddressRefusals{it->first, static_cast<AddressLimit>(i), refused.count});
            refused.count = 0;
            refused.reported = true;
            refused.reportedMs = nowMs;
        }
        if (!waiting && nowMs >= address.lastSeenMs + kAddressForgetMs) {
            it = addresses_.erase(it);
        } else {
            ++it;
        }
    }
    return due;
}

uint32_t AddressLimiter::Maximum(AddressLimit limit) const {
    switch (limit) {
    case AddressLimit::Pending:
        return settings_.pendingMax;
    case AddressLimit::Connects:
        return settings_.connectsPerMinute;
    case AddressLimit::Joins:
        return settings_.joinsPerMinute;
    }
    return 0;
}

AddressLimiter::Address& AddressLimiter::Touch(const std::string& identifier, uint64_t nowMs) {
    Address& address = addresses_[identifier];
    address.lastSeenMs = nowMs;
    return address;
}

} // namespace prisonmp
