#pragma once

#include "prisonmp/protocol.h"

#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace prisonmp {

const char* SyncValueKeyName(uint16_t key);

// True when two sampled values disagree beyond what sampling the same world a
// few frames apart explains. Game speed must match exactly; object counts get
// a small absolute and relative margin.
bool SyncValuesDiverge(uint16_t key, int64_t reference, int64_t value);

enum class SyncFindingKind : uint8_t {
    StreamMismatch = 1,
    Missing = 2,
    ValueDiverged = 3,
    ValueRecovered = 4,
};

struct SyncFinding {
    SyncFindingKind kind = SyncFindingKind::Missing;
    uint32_t probeId = 0;
    uint16_t actor = 0;
    uint16_t key = 0;
    int64_t reference = 0;
    int64_t value = 0;
    uint32_t rounds = 0;
    uint64_t expectedCount = 0;
    uint64_t reportedCount = 0;
};

// Server-side desync detector. Each round probes every ready client: the
// gameplay stream check is exact and immediate, while sampled game values are
// compared against the host (actor 1) at round close and only flagged after
// they diverge for persistRounds consecutive rounds, so the few frames
// between clients sampling the same world never raise an alarm.
class SyncMonitor {
public:
    explicit SyncMonitor(uint32_t persistRounds = 3) : persistRounds_(persistRounds) {}

    // Closes the open round (findings appended to closed) and opens the next.
    uint32_t BeginRound(std::vector<SyncFinding>& closed);
    // Closes the open round without opening another (snapshot transfers).
    void CloseRound(std::vector<SyncFinding>& closed);
    void Expect(uint16_t actor, const StreamDigest& sent);
    // False for a report that answers no open probe of this actor.
    bool OnReport(uint16_t actor, const SyncReport& report, std::vector<SyncFinding>& findings);
    void Forget(uint16_t actor);
    uint32_t Round() const { return round_; }

private:
    struct Pending {
        StreamDigest expected;
        bool reported = false;
        std::vector<SyncValue> values;
    };

    uint32_t persistRounds_;
    uint32_t round_ = 0;
    bool open_ = false;
    std::map<uint16_t, Pending> pending_;
    std::map<std::pair<uint16_t, uint16_t>, uint32_t> streaks_;
    std::set<std::pair<uint16_t, uint16_t>> flagged_;
};

}
