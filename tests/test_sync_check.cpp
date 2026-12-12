#include "prisonmp/protocol.h"
#include "prisonmp/sync_check.h"

#include <cstdint>
#include <string>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::StreamDigest;
using prisonmp::SyncFinding;
using prisonmp::SyncFindingKind;
using prisonmp::SyncMonitor;
using prisonmp::SyncProbe;
using prisonmp::SyncReport;
using prisonmp::SyncValue;
using prisonmp::SyncValueKey;

constexpr uint16_t kSpeed = static_cast<uint16_t>(SyncValueKey::GameSpeed);
constexpr uint16_t kObjects = static_cast<uint16_t>(SyncValueKey::ObjectCount);

StreamDigest StreamOf(const std::vector<std::vector<uint8_t>>& messages) {
    StreamDigest stream;
    for (const auto& message : messages) {
        stream.Add(message.data(), message.size());
    }
    return stream;
}

SyncReport ReportFor(uint32_t probeId, const StreamDigest& stream, std::vector<SyncValue> values) {
    SyncReport report;
    report.probeId = probeId;
    report.gameplayCount = stream.count;
    report.gameplayDigest = stream.digest;
    report.values = std::move(values);
    return report;
}

// One round where the host reports hostSpeed and actor 2 reports speed.
std::vector<SyncFinding> Round(SyncMonitor& monitor, int64_t hostSpeed, int64_t speed) {
    std::vector<SyncFinding> findings;
    const uint32_t probe = monitor.BeginRound(findings);
    const StreamDigest stream;
    monitor.Expect(1, stream);
    monitor.Expect(2, stream);
    Check(monitor.OnReport(1, ReportFor(probe, stream, {{kSpeed, hostSpeed}}), findings));
    Check(monitor.OnReport(2, ReportFor(probe, stream, {{kSpeed, speed}}), findings));
    return findings;
}

size_t CountKind(const std::vector<SyncFinding>& findings, SyncFindingKind kind) {
    size_t count = 0;
    for (const auto& finding : findings) {
        count += finding.kind == kind ? 1 : 0;
    }
    return count;
}

} // namespace

PRISONMP_TEST(sync_probe_and_report_roundtrip) {
    SyncProbe probe;
    probe.probeId = 7;
    probe.gameplayCount = 42;
    probe.gameplayDigest = 0x1122334455667788ull;
    const auto encodedProbe = prisonmp::EncodeSyncProbe(probe);
    SyncProbe decodedProbe;
    Check(prisonmp::DecodeSyncProbe(encodedProbe.data(), encodedProbe.size(), decodedProbe));
    Check(decodedProbe.probeId == 7 && decodedProbe.gameplayCount == 42 &&
          decodedProbe.gameplayDigest == probe.gameplayDigest);

    SyncReport report;
    report.probeId = 7;
    report.gameplayCount = 41;
    report.gameplayDigest = 9;
    report.values = {{kSpeed, -1}, {kObjects, 123456}};
    report.stockError = "object id mismatch";
    const auto encoded = prisonmp::EncodeSyncReport(report);
    SyncReport decoded;
    Check(prisonmp::DecodeSyncReport(encoded.data(), encoded.size(), decoded));
    Check(decoded.probeId == 7 && decoded.gameplayCount == 41 && decoded.gameplayDigest == 9);
    Check(decoded.values.size() == 2 && decoded.values[0].value == -1 && decoded.values[1].value == 123456);
    Check(decoded.stockError == "object id mismatch");
}

PRISONMP_TEST(sync_codec_rejects_noncanonical_messages) {
    SyncProbe probe;
    Check(prisonmp::EncodeSyncProbe(probe).empty());
    SyncReport report;
    report.values = {{kObjects, 1}, {kSpeed, 1}};
    Check(prisonmp::EncodeSyncReport(report).empty());
    report.values = {{kSpeed, 1}, {kSpeed, 2}};
    Check(prisonmp::EncodeSyncReport(report).empty());
    report.values = {{0, 1}};
    Check(prisonmp::EncodeSyncReport(report).empty());
    report.values.clear();
    report.stockError.assign(prisonmp::kMaxSyncErrorBytes + 1, 'x');
    Check(prisonmp::EncodeSyncReport(report).empty());
    report.stockError = "ok";
    auto encoded = prisonmp::EncodeSyncReport(report);
    Check(!encoded.empty());
    encoded.push_back(0);
    SyncReport decoded;
    Check(!prisonmp::DecodeSyncReport(encoded.data(), encoded.size(), decoded));
}

PRISONMP_TEST(stream_digest_depends_on_order_and_content) {
    const std::vector<uint8_t> a = {1, 2, 3};
    const std::vector<uint8_t> b = {4, 5};
    const StreamDigest ab = StreamOf({a, b});
    const StreamDigest ba = StreamOf({b, a});
    const StreamDigest aOnly = StreamOf({a});
    Check(ab.count == 2 && ba.count == 2 && aOnly.count == 1);
    Check(ab.digest != ba.digest);
    Check(ab.digest != aOnly.digest);
    Check(StreamOf({a, b}).digest == ab.digest);
    Check(StreamOf({}).digest == StreamDigest{}.digest);
}

PRISONMP_TEST(sync_monitor_flags_stream_mismatch_at_once) {
    SyncMonitor monitor;
    std::vector<SyncFinding> findings;
    const uint32_t probe = monitor.BeginRound(findings);
    const StreamDigest sent = StreamOf({{1}, {2}});
    monitor.Expect(1, sent);
    monitor.Expect(2, sent);
    Check(monitor.OnReport(1, ReportFor(probe, sent, {}), findings));
    Check(findings.empty());
    const StreamDigest shortStream = StreamOf({{1}});
    Check(monitor.OnReport(2, ReportFor(probe, shortStream, {}), findings));
    Check(findings.size() == 1);
    Check(findings[0].kind == SyncFindingKind::StreamMismatch && findings[0].actor == 2);
    Check(findings[0].expectedCount == 2 && findings[0].reportedCount == 1);
    // Same count, different content.
    SyncMonitor second;
    findings.clear();
    const uint32_t next = second.BeginRound(findings);
    second.Expect(2, sent);
    Check(second.OnReport(2, ReportFor(next, StreamOf({{1}, {3}}), {}), findings));
    Check(CountKind(findings, SyncFindingKind::StreamMismatch) == 1);
}

PRISONMP_TEST(sync_monitor_rejects_stale_duplicate_and_unknown_reports) {
    SyncMonitor monitor;
    std::vector<SyncFinding> findings;
    const uint32_t probe = monitor.BeginRound(findings);
    const StreamDigest stream;
    monitor.Expect(2, stream);
    Check(!monitor.OnReport(3, ReportFor(probe, stream, {}), findings));
    Check(!monitor.OnReport(2, ReportFor(probe + 1, stream, {}), findings));
    Check(monitor.OnReport(2, ReportFor(probe, stream, {}), findings));
    Check(!monitor.OnReport(2, ReportFor(probe, stream, {}), findings));
    monitor.BeginRound(findings);
    Check(!monitor.OnReport(2, ReportFor(probe, stream, {}), findings));
    Check(findings.empty());
}

PRISONMP_TEST(sync_monitor_reports_missing_answers_at_round_close) {
    SyncMonitor monitor;
    std::vector<SyncFinding> findings;
    const uint32_t probe = monitor.BeginRound(findings);
    const StreamDigest stream;
    monitor.Expect(1, stream);
    monitor.Expect(2, stream);
    Check(monitor.OnReport(1, ReportFor(probe, stream, {}), findings));
    monitor.CloseRound(findings);
    Check(findings.size() == 1);
    Check(findings[0].kind == SyncFindingKind::Missing && findings[0].actor == 2 && findings[0].probeId == probe);
    findings.clear();
    monitor.CloseRound(findings);
    Check(findings.empty());
}

PRISONMP_TEST(sync_monitor_flags_values_only_after_persistent_divergence) {
    SyncMonitor monitor(3);
    Check(CountKind(Round(monitor, 1, 2), SyncFindingKind::ValueDiverged) == 0);
    Check(CountKind(Round(monitor, 1, 2), SyncFindingKind::ValueDiverged) == 0);
    // A single matching round resets the streak.
    Check(Round(monitor, 1, 1).empty());
    Check(Round(monitor, 1, 2).empty());
    Check(Round(monitor, 1, 2).empty());
    Check(Round(monitor, 1, 2).empty());
    // The third straight divergent round is judged when the next round opens.
    std::vector<SyncFinding> findings = Round(monitor, 1, 2);
    Check(CountKind(findings, SyncFindingKind::ValueDiverged) == 1);
    for (const auto& finding : findings) {
        if (finding.kind == SyncFindingKind::ValueDiverged) {
            Check(finding.actor == 2 && finding.key == kSpeed && finding.reference == 1 && finding.value == 2 &&
                  finding.rounds == 3);
        }
    }
    // Flagged once, not every round.
    Check(CountKind(Round(monitor, 1, 2), SyncFindingKind::ValueDiverged) == 0);
    Check(CountKind(Round(monitor, 1, 1), SyncFindingKind::ValueDiverged) == 0);
    findings = Round(monitor, 1, 1);
    Check(CountKind(findings, SyncFindingKind::ValueRecovered) == 1);
    Check(Round(monitor, 1, 1).empty());
}

PRISONMP_TEST(sync_monitor_needs_the_host_as_reference) {
    SyncMonitor monitor(1);
    std::vector<SyncFinding> findings;
    for (int round = 0; round < 3; ++round) {
        const uint32_t probe = monitor.BeginRound(findings);
        const StreamDigest stream;
        monitor.Expect(2, stream);
        monitor.Expect(3, stream);
        Check(monitor.OnReport(2, ReportFor(probe, stream, {{kSpeed, 1}}), findings));
        Check(monitor.OnReport(3, ReportFor(probe, stream, {{kSpeed, 2}}), findings));
    }
    monitor.CloseRound(findings);
    Check(findings.empty());
}

PRISONMP_TEST(sync_monitor_forget_clears_a_departed_actor) {
    SyncMonitor monitor(2);
    Round(monitor, 1, 2);
    Round(monitor, 1, 2);
    monitor.Forget(2);
    std::vector<SyncFinding> findings = Round(monitor, 1, 2);
    Check(CountKind(findings, SyncFindingKind::ValueDiverged) == 0);
    Check(CountKind(findings, SyncFindingKind::Missing) == 0);
}

PRISONMP_TEST(sync_object_count_tolerates_sampling_skew) {
    Check(!prisonmp::SyncValuesDiverge(kObjects, 1000, 1008));
    Check(!prisonmp::SyncValuesDiverge(kObjects, 10000, 10150));
    Check(prisonmp::SyncValuesDiverge(kObjects, 10000, 10250));
    Check(prisonmp::SyncValuesDiverge(kObjects, 100, 120));
    Check(!prisonmp::SyncValuesDiverge(kObjects, 0, 8));
    Check(prisonmp::SyncValuesDiverge(kSpeed, 1, 2));
    Check(!prisonmp::SyncValuesDiverge(kSpeed, 0, 0));
    Check(std::string(prisonmp::SyncValueKeyName(kSpeed)) == "game-speed");
    Check(std::string(prisonmp::SyncValueKeyName(kObjects)) == "object-count");
}
