#include "prisonmp/sync_check.h"

#include <iterator>

namespace prisonmp {

const char* SyncValueKeyName(uint16_t key) {
    switch (static_cast<SyncValueKey>(key)) {
    case SyncValueKey::GameSpeed:
        return "game-speed";
    case SyncValueKey::ObjectCount:
        return "object-count";
    }
    return "unknown";
}

bool SyncValuesDiverge(uint16_t key, int64_t reference, int64_t value) {
    if (static_cast<SyncValueKey>(key) != SyncValueKey::ObjectCount) {
        return reference != value;
    }
    const int64_t difference = reference > value ? reference - value : value - reference;
    const int64_t scale = reference > value ? reference : value;
    return difference > 8 && difference * 50 > scale;
}

uint32_t SyncMonitor::BeginRound(std::vector<SyncFinding>& closed) {
    CloseRound(closed);
    ++round_;
    if (round_ == 0) {
        round_ = 1;
    }
    open_ = true;
    return round_;
}

void SyncMonitor::CloseRound(std::vector<SyncFinding>& closed) {
    if (!open_) {
        return;
    }
    open_ = false;
    const auto host = pending_.find(1);
    const bool hostReported = host != pending_.end() && host->second.reported;
    for (const auto& [actor, pending] : pending_) {
        if (!pending.reported) {
            SyncFinding finding;
            finding.kind = SyncFindingKind::Missing;
            finding.probeId = round_;
            finding.actor = actor;
            finding.expectedCount = pending.expected.count;
            closed.push_back(finding);
            continue;
        }
        if (actor == 1 || !hostReported) {
            continue;
        }
        for (const auto& value : pending.values) {
            const SyncValue* reference = nullptr;
            for (const auto& hostValue : host->second.values) {
                if (hostValue.key == value.key) {
                    reference = &hostValue;
                }
            }
            if (!reference) {
                continue;
            }
            const auto streakKey = std::make_pair(actor, value.key);
            SyncFinding finding;
            finding.probeId = round_;
            finding.actor = actor;
            finding.key = value.key;
            finding.reference = reference->value;
            finding.value = value.value;
            if (!SyncValuesDiverge(value.key, reference->value, value.value)) {
                if (flagged_.erase(streakKey) != 0) {
                    finding.kind = SyncFindingKind::ValueRecovered;
                    finding.rounds = streaks_[streakKey];
                    closed.push_back(finding);
                }
                streaks_.erase(streakKey);
                continue;
            }
            const uint32_t rounds = ++streaks_[streakKey];
            if (rounds >= persistRounds_ && flagged_.insert(streakKey).second) {
                finding.kind = SyncFindingKind::ValueDiverged;
                finding.rounds = rounds;
                closed.push_back(finding);
            }
        }
    }
    pending_.clear();
}

void SyncMonitor::Expect(uint16_t actor, const StreamDigest& sent) {
    Pending pending;
    pending.expected = sent;
    pending_[actor] = pending;
}

bool SyncMonitor::OnReport(uint16_t actor, const SyncReport& report, std::vector<SyncFinding>& findings) {
    const auto it = pending_.find(actor);
    if (!open_ || report.probeId != round_ || it == pending_.end() || it->second.reported) {
        return false;
    }
    it->second.reported = true;
    it->second.values = report.values;
    if (report.gameplayCount != it->second.expected.count ||
        report.gameplayDigest != it->second.expected.digest) {
        SyncFinding finding;
        finding.kind = SyncFindingKind::StreamMismatch;
        finding.probeId = report.probeId;
        finding.actor = actor;
        finding.expectedCount = it->second.expected.count;
        finding.reportedCount = report.gameplayCount;
        findings.push_back(finding);
    }
    return true;
}

void SyncMonitor::Forget(uint16_t actor) {
    pending_.erase(actor);
    for (auto it = streaks_.begin(); it != streaks_.end();) {
        it = it->first.first == actor ? streaks_.erase(it) : std::next(it);
    }
    for (auto it = flagged_.begin(); it != flagged_.end();) {
        it = it->first == actor ? flagged_.erase(it) : std::next(it);
    }
}

}
