#include "netem.h"

#include <cstdint>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::netem::Blackhole;
using prisonmp::netem::Direction;
using prisonmp::netem::ImpairmentConfig;
using prisonmp::netem::ImpairmentModel;
using prisonmp::netem::ParseBlackhole;

} // namespace

PRISONMP_TEST(netem_clean_link_passes_everything_immediately) {
    ImpairmentModel model(ImpairmentConfig{});
    for (uint64_t now = 0; now < 1000; ++now) {
        const auto verdict = model.Decide(Direction::Up, 1, now, 0, 0);
        Check(!verdict.drop);
        Check(verdict.releaseMs == now);
    }
}

PRISONMP_TEST(netem_delay_and_jitter_stay_in_range_and_reorder) {
    ImpairmentConfig config;
    config.delayMs = 80;
    config.jitterMs = 20;
    ImpairmentModel model(config);
    uint64_t lowest = UINT64_MAX;
    uint64_t highest = 0;
    bool reordered = false;
    uint64_t previousRelease = 0;
    for (uint64_t now = 1000; now < 6000; ++now) {
        const auto verdict = model.Decide(Direction::Down, 1, now, 0, 0);
        const uint64_t delay = verdict.releaseMs - now;
        lowest = delay < lowest ? delay : lowest;
        highest = delay > highest ? delay : highest;
        reordered = reordered || verdict.releaseMs < previousRelease;
        previousRelease = verdict.releaseMs;
    }
    Check(lowest == 60);
    Check(highest == 100);
    Check(reordered);
}

PRISONMP_TEST(netem_loss_rate_matches_configuration_per_direction) {
    ImpairmentConfig config;
    config.upLossPercent = 2.0;
    config.downLossPercent = 10.0;
    ImpairmentModel model(config);
    uint32_t upDrops = 0;
    uint32_t downDrops = 0;
    constexpr uint32_t kSamples = 200000;
    for (uint32_t i = 0; i < kSamples; ++i) {
        upDrops += model.Decide(Direction::Up, 1, i, 0, 0).drop ? 1 : 0;
        downDrops += model.Decide(Direction::Down, 1, i, 0, 0).drop ? 1 : 0;
    }
    Check(upDrops > kSamples * 0.018 && upDrops < kSamples * 0.022);
    Check(downDrops > kSamples * 0.095 && downDrops < kSamples * 0.105);
}

PRISONMP_TEST(netem_same_seed_same_verdicts) {
    ImpairmentConfig config;
    config.delayMs = 50;
    config.jitterMs = 30;
    config.upLossPercent = 5.0;
    config.downLossPercent = 5.0;
    config.seed = 1234;
    ImpairmentModel first(config);
    ImpairmentModel second(config);
    for (uint64_t now = 0; now < 5000; ++now) {
        const auto a = first.Decide(Direction::Up, 1, now, 0, 0);
        const auto b = second.Decide(Direction::Up, 1, now, 0, 0);
        Check(a.drop == b.drop && a.releaseMs == b.releaseMs);
    }
}

PRISONMP_TEST(netem_blackholes_are_per_session_or_global) {
    ImpairmentConfig config;
    config.blackholes = {Blackhole{2, 1000, 500}, Blackhole{0, 10000, 100}};
    ImpairmentModel model(config);
    // Session 2 started at 5000: its window is [6000, 6500).
    Check(!model.Decide(Direction::Up, 2, 5999, 5000, 0).drop);
    Check(model.Decide(Direction::Up, 2, 6000, 5000, 0).drop);
    Check(model.Decide(Direction::Down, 2, 6499, 5000, 0).drop);
    Check(!model.Decide(Direction::Down, 2, 6500, 5000, 0).drop);
    Check(!model.Decide(Direction::Up, 1, 6200, 0, 0).drop);
    // The global window [10000, 10100) from relay start hits every session.
    Check(model.Decide(Direction::Up, 1, 10050, 0, 0).drop);
    Check(model.Decide(Direction::Up, 3, 10050, 9000, 0).drop);
    Check(!model.Decide(Direction::Up, 3, 10100, 9000, 0).drop);
}

PRISONMP_TEST(netem_parse_blackhole) {
    Blackhole hole;
    Check(ParseBlackhole("2:3000:20000", hole));
    Check(hole.session == 2 && hole.startMs == 3000 && hole.durationMs == 20000);
    Check(ParseBlackhole("0:0:1", hole));
    Check(!ParseBlackhole("2:3000", hole));
    Check(!ParseBlackhole("2:3000:0", hole));
    Check(!ParseBlackhole("x:1:2", hole));
    Check(!ParseBlackhole("1::2", hole));
}
