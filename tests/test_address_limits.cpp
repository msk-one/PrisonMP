#include "prisonmp/address_limits.h"
#include "prisonmp/config.h"

#include "game_session.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::AddressLimit;
using prisonmp::AddressLimiter;
using prisonmp::AddressLimitSettings;

const std::string kHome = "ip:home";
const std::string kOther = "ip:other";

} // namespace

PRISONMP_TEST(token_bucket_starts_full_and_refills_to_its_burst) {
    prisonmp::TokenBucket bucket;
    for (int i = 0; i < 5; ++i) {
        Check(bucket.Take(1, 1, 5, 1000));
    }
    Check(!bucket.Take(1, 1, 5, 1000));
    Check(!bucket.Take(1, 1, 5, 1900));
    Check(bucket.Take(1, 1, 5, 2100));
    Check(!bucket.Take(1, 1, 5, 2100));
    for (int i = 0; i < 5; ++i) {
        Check(bucket.Take(1, 1, 5, 100000));
    }
    Check(!bucket.Take(1, 1, 5, 100000));
    // A clock that steps back neither refills nor underflows.
    Check(!bucket.Take(1, 1, 5, 50));
}

PRISONMP_TEST(address_limits_cap_connections_without_a_session) {
    AddressLimiter limiter{AddressLimitSettings{}};
    AddressLimit refusedBy = AddressLimit::Connects;
    for (size_t pending = 0; pending < 16; ++pending) {
        Check(limiter.AdmitConnect(kHome, pending, 1000, refusedBy));
    }
    Check(!limiter.AdmitConnect(kHome, 16, 1000, refusedBy));
    Check(refusedBy == AddressLimit::Pending);
    Check(limiter.AdmitConnect(kOther, 0, 1000, refusedBy));
    // One of the sixteen got its session or left.
    Check(limiter.AdmitConnect(kHome, 15, 1000, refusedBy));
}

PRISONMP_TEST(address_limits_rate_connects_per_address) {
    AddressLimiter limiter{AddressLimitSettings{}};
    AddressLimit refusedBy = AddressLimit::Pending;
    for (int i = 0; i < 120; ++i) {
        Check(limiter.AdmitConnect(kHome, 0, 1000, refusedBy));
    }
    Check(!limiter.AdmitConnect(kHome, 0, 1000, refusedBy));
    Check(refusedBy == AddressLimit::Connects);
    Check(limiter.AdmitConnect(kOther, 0, 1000, refusedBy));
    // Two a second come back.
    Check(limiter.AdmitConnect(kHome, 0, 2000, refusedBy));
    Check(limiter.AdmitConnect(kHome, 0, 2000, refusedBy));
    Check(!limiter.AdmitConnect(kHome, 0, 2000, refusedBy));
}

PRISONMP_TEST(address_limits_rate_joins_per_address) {
    AddressLimiter limiter{AddressLimitSettings{}};
    for (int i = 0; i < 40; ++i) {
        Check(limiter.AdmitJoin(kHome, 1000));
    }
    Check(!limiter.AdmitJoin(kHome, 1000));
    Check(limiter.AdmitJoin(kOther, 1000));
    Check(!limiter.AdmitJoin(kHome, 8000));
    Check(limiter.AdmitJoin(kHome, 8600));
    Check(!limiter.AdmitJoin(kHome, 8600));
}

PRISONMP_TEST(address_limits_zero_turns_a_limit_off) {
    AddressLimitSettings off;
    off.pendingMax = 0;
    off.connectsPerMinute = 0;
    off.joinsPerMinute = 0;
    AddressLimiter limiter{off};
    AddressLimit refusedBy = AddressLimit::Pending;
    for (size_t i = 0; i < 1000; ++i) {
        Check(limiter.AdmitConnect(kHome, i, 1000, refusedBy));
        Check(limiter.AdmitJoin(kHome, 1000));
    }
    Check(limiter.Report(1000).empty());
}

// Eight games behind one address lose the server at the same moment and come
// back on the client's own schedule, the worst case: every reclaim attempt
// reaches the server and fails, then every rejoin is refused (the room is
// still reserved) for the whole rejoin window. None of it may trip a limit.
PRISONMP_TEST(address_limits_leave_a_full_room_rejoining_alone) {
    std::vector<uint64_t> attempts;
    uint64_t at = 0;
    for (const uint64_t delay : prisonmp::kAutoReconnectDelaysMs) {
        at += delay;
        attempts.push_back(at);
    }
    size_t next = 0;
    const size_t last = std::size(prisonmp::kRejoinDelaysMs) - 1;
    while (at < prisonmp::kRejoinWindowMs) {
        at += prisonmp::kRejoinDelaysMs[(std::min)(next++, last)];
        attempts.push_back(at);
    }
    AddressLimiter limiter{AddressLimitSettings{}};
    AddressLimit refusedBy = AddressLimit::Pending;
    for (const uint64_t attempt : attempts) {
        // Each game's attempt before this one may still be closing.
        for (size_t game = 0; game < 8; ++game) {
            Check(limiter.AdmitConnect(kHome, 8 + game, 1000 + attempt, refusedBy));
        }
    }
    // A full room can join five times over in one go.
    for (int join = 0; join < 5 * 8; ++join) {
        Check(limiter.AdmitJoin(kHome, 1000));
    }
}

PRISONMP_TEST(address_limits_sum_up_refusals_and_forget_idle_addresses) {
    AddressLimiter limiter{AddressLimitSettings{}};
    AddressLimit refusedBy = AddressLimit::Pending;
    Check(!limiter.AdmitConnect(kHome, 16, 1000, refusedBy));
    Check(!limiter.AdmitConnect(kHome, 16, 1000, refusedBy));
    Check(!limiter.AdmitConnect(kOther, 16, 1000, refusedBy));
    const auto first = limiter.Report(1500);
    Check(first.size() == 2);
    Check(first[0].identifier == kHome && first[0].limit == AddressLimit::Pending && first[0].refused == 2);
    Check(first[1].identifier == kOther && first[1].refused == 1);
    Check(limiter.Report(1500).empty());

    Check(!limiter.AdmitConnect(kHome, 16, 2000, refusedBy));
    Check(!limiter.AdmitConnect(kHome, 16, 3000, refusedBy));
    Check(!limiter.AdmitConnect(kHome, 16, 4000, refusedBy));
    Check(limiter.Report(5000).empty());
    const auto second = limiter.Report(11500);
    Check(second.size() == 1 && second[0].identifier == kHome && second[0].refused == 3);

    Check(limiter.Tracked() == 2);
    limiter.Report(4000 + prisonmp::kAddressForgetMs);
    Check(limiter.Tracked() == 0);
}

PRISONMP_TEST(address_limit_names_match_the_config_keys) {
    Check(std::string(prisonmp::AddressLimitName(AddressLimit::Pending)) == "address_pending_max");
    Check(std::string(prisonmp::AddressLimitName(AddressLimit::Connects)) == "address_connects_per_minute");
    Check(std::string(prisonmp::AddressLimitName(AddressLimit::Joins)) == "address_joins_per_minute");
    AddressLimiter limiter{AddressLimitSettings{}};
    Check(limiter.Maximum(AddressLimit::Pending) == 16);
    Check(limiter.Maximum(AddressLimit::Connects) == 120);
    Check(limiter.Maximum(AddressLimit::Joins) == 8);
}

PRISONMP_TEST(config_address_limits) {
    prisonmp::ServerConfig config;
    std::string error;
    const std::string head = "config_version=1\n";
    Check(prisonmp::ParseServerConfig(head, config, error));
    Check(config.addressLimits.pendingMax == 16);
    Check(config.addressLimits.connectsPerMinute == 120);
    Check(config.addressLimits.joinsPerMinute == 8);
    Check(config.sessionDeadlineSeconds == 120);
    Check(prisonmp::ParseServerConfig(head + "address_pending_max=8\naddress_connects_per_minute=30\n"
                                             "address_joins_per_minute=2\nsession_deadline_seconds=10\n",
                                      config, error));
    Check(config.addressLimits.pendingMax == 8);
    Check(config.addressLimits.connectsPerMinute == 30);
    Check(config.addressLimits.joinsPerMinute == 2);
    Check(config.sessionDeadlineSeconds == 10);
    Check(prisonmp::ParseServerConfig(head + "address_pending_max=0\naddress_connects_per_minute=0\n"
                                             "address_joins_per_minute=0\nsession_deadline_seconds=0\n",
                                      config, error));
    Check(config.addressLimits.pendingMax == 0 && config.addressLimits.connectsPerMinute == 0);
    Check(config.addressLimits.joinsPerMinute == 0 && config.sessionDeadlineSeconds == 0);
    // Values that would shut out eight games behind one address are refused.
    for (const std::string line :
         {"address_pending_max=7", "address_pending_max=65", "address_pending_max=x", "address_connects_per_minute=29",
          "address_connects_per_minute=6001", "address_joins_per_minute=1", "address_joins_per_minute=601",
          "session_deadline_seconds=9", "session_deadline_seconds=3601", "session_deadline_seconds=-1"}) {
        const std::string key = line.substr(0, line.find('='));
        Check(!prisonmp::ParseServerConfig(head + line + "\n", config, error));
        Check(error.find(key + " must be 0 or ") != std::string::npos);
    }
}
