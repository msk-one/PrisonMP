#include "prisonmp/log_time.h"

#include <fstream>
#include <iterator>
#include <string>

#include "test_support.h"

namespace {

using prisonmp::FormatLogTime;
using prisonmp::HasLogLinePrefix;
using prisonmp::LogLinePrefix;

std::string ReadSource(const std::string& relativePath) {
    std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/" + relativePath, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

PRISONMP_TEST(log_time_is_utc_iso_8601_with_milliseconds) {
    Check(FormatLogTime(0) == "1970-01-01T00:00:00.000Z");
    Check(FormatLogTime(1) == "1970-01-01T00:00:00.001Z");
    Check(FormatLogTime(86399999) == "1970-01-01T23:59:59.999Z");
    Check(FormatLogTime(946684800000) == "2000-01-01T00:00:00.000Z");
    Check(FormatLogTime(951782400000) == "2000-02-29T00:00:00.000Z");
    Check(FormatLogTime(1709251199999) == "2024-02-29T23:59:59.999Z");
    Check(FormatLogTime(1709251200000) == "2024-03-01T00:00:00.000Z");
    Check(FormatLogTime(1772388245345) == "2026-03-01T18:04:05.345Z");
    Check(FormatLogTime(4102444799999) == "2099-12-31T23:59:59.999Z");
    Check(FormatLogTime(1772388245345).size() == prisonmp::kLogTimeBytes);
}

PRISONMP_TEST(log_line_prefix_keeps_lines_key_value_and_sortable) {
    const std::string first = LogLinePrefix();
    const std::string second = LogLinePrefix();
    Check(first.size() == 3 + prisonmp::kLogTimeBytes + 1);
    Check(HasLogLinePrefix(first) && HasLogLinePrefix(second));
    Check(HasLogLinePrefix(first + "event=server-listen host=127.0.0.1 port=27150"));
    Check(first <= second);
    Check(first.compare(0, 5, "ts=20") == 0);
    for (const char* bad : {"", "event=server-listen", "ts=2026-03-01T18:04:05.345Z", "ts=2026-03-01 18:04:05.345Z x",
                            "ts=2026-03-01T18:04:05Z event=x", " ts=2026-03-01T18:04:05.345Z event=x",
                            "ts=2026-03-01T18:04:05.345+ event=x"}) {
        Check(!HasLogLinePrefix(bad));
    }
}

// The server writes one line to its window, the admin panel and log_path;
// the proxy stamps a line when it is logged, not when its writer thread gets
// to it.
PRISONMP_TEST(server_and_proxy_logs_stamp_every_line) {
    const std::string server = ReadSource("server/src/server.cpp");
    const size_t logf = server.find("void Server::Logf(const char* format, ...) {");
    const size_t logfEnd = server.find("\n}\n", logf);
    Check(logf != std::string::npos && logfEnd != std::string::npos);
    const std::string body = server.substr(logf, logfEnd - logf);
    Check(body.find("std::string line = LogLinePrefix();") != std::string::npos);
    Check(body.find("std::cout << line") != std::string::npos);
    Check(body.find("logRing_.emplace_back(++logSeq_, line)") != std::string::npos);
    Check(body.find("logFile_ << line") != std::string::npos);

    const std::string proxy = ReadSource("client/src/game_proxy.cpp");
    const size_t post = proxy.find("    void Postf(const char* format, ...) {");
    const size_t postEnd = proxy.find("\n    }\n", post);
    Check(post != std::string::npos && postEnd != std::string::npos);
    Check(proxy.substr(post, postEnd - post).find("lines_.emplace(prisonmp::LogLinePrefix() + buffer)") !=
          std::string::npos);
    const size_t run = proxy.find("    void Run() {");
    const size_t runEnd = proxy.find("\n    }\n", run);
    Check(run != std::string::npos && runEnd != std::string::npos);
    Check(proxy.substr(run, runEnd - run).find("LogLinePrefix") == std::string::npos);

    // The admin panel colors a line by its first key, after the time.
    Check(ReadSource("server/src/admin_page.cpp").find("/^(ts=\\S+ )?error=|console-error|failed/") !=
          std::string::npos);
}
