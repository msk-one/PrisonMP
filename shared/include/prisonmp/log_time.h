#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace prisonmp {

// Every line of the server log and of a game's proxy log starts with
// "ts=<time> ": UTC with milliseconds, ISO 8601, a fixed 24 characters, so
// the lines sort by time and stay key=value throughout.
constexpr size_t kLogTimeBytes = 24;

// "2026-03-01T18:04:05.123Z" for milliseconds since the Unix epoch.
std::string FormatLogTime(uint64_t unixMilliseconds);

// "ts=<now> ", from the system clock.
std::string LogLinePrefix();

// True when the line starts with a well-formed "ts=<time> " prefix.
bool HasLogLinePrefix(std::string_view line);

} // namespace prisonmp
