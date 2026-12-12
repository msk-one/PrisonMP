#include "netem.h"

#include <cstdlib>
#include <utility>

namespace prisonmp::netem {

ImpairmentModel::ImpairmentModel(ImpairmentConfig config)
    : config_(std::move(config)), rng_(config_.seed) {}

bool ImpairmentModel::InBlackhole(uint32_t session, uint64_t nowMs, uint64_t sessionStartMs,
                                  uint64_t relayStartMs) const {
    for (const Blackhole& hole : config_.blackholes) {
        if (hole.session != 0 && hole.session != session) {
            continue;
        }
        const uint64_t base = hole.session == 0 ? relayStartMs : sessionStartMs;
        if (nowMs >= base + hole.startMs && nowMs < base + hole.startMs + hole.durationMs) {
            return true;
        }
    }
    return false;
}

Verdict ImpairmentModel::Decide(Direction direction, uint32_t session, uint64_t nowMs,
                                uint64_t sessionStartMs, uint64_t relayStartMs) {
    Verdict verdict;
    const double loss =
        direction == Direction::Up ? config_.upLossPercent : config_.downLossPercent;
    const double roll = std::uniform_real_distribution<double>(0.0, 100.0)(rng_);
    int64_t delay = config_.delayMs;
    if (config_.jitterMs != 0) {
        delay += std::uniform_int_distribution<int64_t>(-static_cast<int64_t>(config_.jitterMs),
                                                        config_.jitterMs)(rng_);
    }
    verdict.releaseMs = nowMs + static_cast<uint64_t>(delay < 0 ? 0 : delay);
    verdict.drop = InBlackhole(session, nowMs, sessionStartMs, relayStartMs) || roll < loss;
    return verdict;
}

bool ParseBlackhole(const std::string& text, Blackhole& out) {
    const size_t first = text.find(':');
    const size_t second = first == std::string::npos ? std::string::npos : text.find(':', first + 1);
    if (second == std::string::npos) {
        return false;
    }
    char* end = nullptr;
    const std::string session = text.substr(0, first);
    const std::string start = text.substr(first + 1, second - first - 1);
    const std::string duration = text.substr(second + 1);
    if (session.empty() || start.empty() || duration.empty()) {
        return false;
    }
    Blackhole parsed;
    parsed.session = static_cast<uint32_t>(std::strtoul(session.c_str(), &end, 10));
    if (*end != '\0') {
        return false;
    }
    parsed.startMs = std::strtoull(start.c_str(), &end, 10);
    if (*end != '\0') {
        return false;
    }
    parsed.durationMs = std::strtoull(duration.c_str(), &end, 10);
    if (*end != '\0' || parsed.durationMs == 0) {
        return false;
    }
    out = parsed;
    return true;
}

} // namespace prisonmp::netem
