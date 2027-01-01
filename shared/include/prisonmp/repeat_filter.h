#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// The game writes every line of its debug log by opening the file, writing
// the line and closing the file again, on the thread that said it. A warning
// the game repeats for every object in every frame then costs a good part
// of each frame: on one big prison a quarter of it went into a thousand
// identical lines a second. This keeps the first few of a line in each
// second and counts the rest, so the log still says what happened and how
// often, and the frame is not spent on the file.
namespace prisonmp {

constexpr uint64_t kRepeatWindowMs = 1000;
constexpr uint32_t kRepeatLinesPerWindow = 3;

class RepeatFilter {
public:
    struct Verdict {
        // Write the line now.
        bool write = false;
        // With write: this many of the same line were left out since the
        // last one written. Say so before the line.
        size_t leftOut = 0;
        // This line is being left out for the first time: worth one note in
        // PrisonMP's own log.
        bool firstLeftOut = false;
    };

    // A text said at nowMs (any steady clock). Lines are told apart by
    // their whole text; the last few different ones are remembered. A text
    // that is only a piece of a line is always written.
    Verdict Offer(std::string_view line, uint64_t nowMs);

private:
    struct Entry {
        std::string text;
        uint64_t windowStartMs = 0;
        uint64_t lastSeenMs = 0;
        uint32_t written = 0;
        size_t leftOut = 0;
        bool noted = false;
        bool used = false;
    };
    std::array<Entry, 8> entries_;
    // The last text did not end its line.
    bool midLine_ = false;
};

// "[PrisonMP] left out 1096 repeats of the next line\n"
std::string RepeatNote(size_t leftOut);

} // namespace prisonmp
