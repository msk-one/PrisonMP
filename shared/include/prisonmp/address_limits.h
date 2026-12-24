#pragma once

#include "prisonmp/token_bucket.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace prisonmp {

// What one address may do on a server. Players who hold a session are never
// counted, and eight games behind one address stay far below every default.
struct AddressLimitSettings {
    // Connections from one address that hold no session, at one time.
    uint32_t pendingMax = 16;
    // Connection attempts; one minute's worth may come at once.
    uint32_t connectsPerMinute = 120;
    // Joins (resources, mod files and the world are sent for each); five
    // minutes' worth may come at once.
    uint32_t joinsPerMinute = 8;
};

constexpr uint32_t kJoinBurstMinutes = 5;
// Refusals are summed up in one report per address and limit this often.
constexpr uint64_t kAddressReportMs = 10000;
// An address unseen for this long is forgotten; every budget is full again
// by then.
constexpr uint64_t kAddressForgetMs = kJoinBurstMinutes * 60 * 1000;

enum class AddressLimit : uint8_t { Pending, Connects, Joins };
constexpr size_t kAddressLimitCount = 3;
const char* AddressLimitName(AddressLimit limit);

struct AddressRefusals {
    std::string identifier;
    AddressLimit limit = AddressLimit::Pending;
    uint32_t refused = 0;
};

// Budgets by ip: identifier, so no raw address is kept here. A limit set to
// 0 is off.
class AddressLimiter {
public:
    explicit AddressLimiter(AddressLimitSettings settings) : settings_(settings) {}

    // A finished handshake from an address that already has pending other
    // connections without a session. False sets refusedBy.
    bool AdmitConnect(const std::string& identifier, size_t pending, uint64_t nowMs, AddressLimit& refusedBy);
    bool AdmitJoin(const std::string& identifier, uint64_t nowMs);
    // The refusals to log now.
    std::vector<AddressRefusals> Report(uint64_t nowMs);
    uint32_t Maximum(AddressLimit limit) const;
    size_t Tracked() const { return addresses_.size(); }

private:
    struct Refused {
        uint32_t count = 0;
        uint64_t reportedMs = 0;
        bool reported = false;
    };
    struct Address {
        TokenBucket connects;
        TokenBucket joins;
        uint64_t lastSeenMs = 0;
        std::array<Refused, kAddressLimitCount> refused;
    };

    Address& Touch(const std::string& identifier, uint64_t nowMs);

    AddressLimitSettings settings_;
    std::map<std::string, Address> addresses_;
};

} // namespace prisonmp
