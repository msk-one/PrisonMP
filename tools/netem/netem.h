#pragma once

#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace prisonmp::netem {

enum class Direction : uint8_t { Up, Down };

// Drops every packet of one relay session (1-based, in order of first
// packet) or of all sessions (0) for a window, timed from that session's
// first packet, or from relay start for 0.
struct Blackhole {
    uint32_t session = 0;
    uint64_t startMs = 0;
    uint64_t durationMs = 0;
};

struct ImpairmentConfig {
    uint32_t delayMs = 0;
    uint32_t jitterMs = 0;
    double upLossPercent = 0.0;
    double downLossPercent = 0.0;
    uint32_t seed = 1;
    std::vector<Blackhole> blackholes;
};

struct Verdict {
    bool drop = false;
    uint64_t releaseMs = 0;
};

// Seeded per-packet decisions: blackhole windows first, then independent
// loss per direction, then delay plus uniform jitter in [-jitter, +jitter]
// (so packets can reorder, as UDP allows). Same seed, same inputs, same
// verdicts.
class ImpairmentModel {
public:
    explicit ImpairmentModel(ImpairmentConfig config);
    Verdict Decide(Direction direction, uint32_t session, uint64_t nowMs, uint64_t sessionStartMs,
                   uint64_t relayStartMs);
    bool InBlackhole(uint32_t session, uint64_t nowMs, uint64_t sessionStartMs,
                     uint64_t relayStartMs) const;

private:
    ImpairmentConfig config_;
    std::mt19937 rng_;
};

// "SESSION:START_MS:DURATION_MS", for example "2:3000:20000".
bool ParseBlackhole(const std::string& text, Blackhole& out);

} // namespace prisonmp::netem
