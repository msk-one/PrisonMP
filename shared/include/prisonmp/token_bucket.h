#pragma once

#include <algorithm>
#include <cstdint>

namespace prisonmp {

// Refills at a fixed rate up to a burst; starts full.
struct TokenBucket {
    double tokens = 0;
    uint64_t lastMs = 0;
    bool started = false;

    bool Take(double cost, double ratePerSecond, double burst, uint64_t now) {
        if (!started) {
            started = true;
            tokens = burst;
        } else if (now > lastMs) {
            tokens = (std::min)(burst, tokens + ratePerSecond * static_cast<double>(now - lastMs) / 1000.0);
        }
        lastMs = now;
        if (tokens < cost) {
            return false;
        }
        tokens -= cost;
        return true;
    }
};

} // namespace prisonmp
