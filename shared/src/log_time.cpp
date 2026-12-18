#include "prisonmp/log_time.h"

#include <chrono>
#include <cstdio>
#include <string_view>

namespace prisonmp {

std::string FormatLogTime(uint64_t unixMilliseconds) {
    // Days since 1970-01-01 to a civil date (proleptic Gregorian calendar).
    const uint64_t days = unixMilliseconds / 86400000;
    const uint64_t inDay = unixMilliseconds % 86400000;
    const uint64_t shifted = days + 719468;
    const uint64_t era = shifted / 146097;
    const uint64_t dayOfEra = shifted % 146097;
    const uint64_t yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
    const uint64_t dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const uint64_t monthIndex = (5 * dayOfYear + 2) / 153;
    const uint64_t day = dayOfYear - (153 * monthIndex + 2) / 5 + 1;
    const uint64_t month = monthIndex < 10 ? monthIndex + 3 : monthIndex - 9;
    const uint64_t year = yearOfEra + era * 400 + (month <= 2 ? 1 : 0);
    char text[40];
    std::snprintf(text, sizeof(text), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", static_cast<unsigned>(year % 10000),
                  static_cast<unsigned>(month), static_cast<unsigned>(day), static_cast<unsigned>(inDay / 3600000),
                  static_cast<unsigned>(inDay / 60000 % 60), static_cast<unsigned>(inDay / 1000 % 60),
                  static_cast<unsigned>(inDay % 1000));
    return text;
}

std::string LogLinePrefix() {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch());
    return "ts=" + FormatLogTime(now.count() > 0 ? static_cast<uint64_t>(now.count()) : 0) + " ";
}

bool HasLogLinePrefix(std::string_view line) {
    constexpr std::string_view shape = "ts=dddd-dd-ddTdd:dd:dd.dddZ ";
    if (line.size() < shape.size()) {
        return false;
    }
    for (size_t i = 0; i < shape.size(); ++i) {
        const bool matches = shape[i] == 'd' ? line[i] >= '0' && line[i] <= '9' : line[i] == shape[i];
        if (!matches) {
            return false;
        }
    }
    return true;
}

} // namespace prisonmp
