#include "prisonmp/repeat_filter.h"

namespace prisonmp {

RepeatFilter::Verdict RepeatFilter::Offer(std::string_view line, uint64_t nowMs) {
    Verdict verdict;
    // The game also prints a line in pieces. Only a whole line, said in one
    // call at the start of a line, is ever left out: a piece always goes
    // through, so no line in the log is cut in half.
    const bool whole = !midLine_ && !line.empty() && line.back() == '\n';
    midLine_ = line.empty() ? midLine_ : line.back() != '\n';
    if (!whole) {
        verdict.write = true;
        return verdict;
    }
    Entry* oldest = &entries_[0];
    for (Entry& entry : entries_) {
        if (entry.used && entry.text == line) {
            entry.lastSeenMs = nowMs;
            if (nowMs - entry.windowStartMs >= kRepeatWindowMs) {
                verdict.write = true;
                verdict.leftOut = entry.leftOut;
                entry.windowStartMs = nowMs;
                entry.written = 1;
                entry.leftOut = 0;
            } else if (entry.written < kRepeatLinesPerWindow) {
                ++entry.written;
                verdict.write = true;
            } else {
                ++entry.leftOut;
                verdict.firstLeftOut = !entry.noted;
                entry.noted = true;
            }
            return verdict;
        }
        if (!entry.used || (oldest->used && entry.lastSeenMs < oldest->lastSeenMs)) {
            oldest = &entry;
        }
    }
    oldest->text.assign(line);
    oldest->windowStartMs = nowMs;
    oldest->lastSeenMs = nowMs;
    oldest->written = 1;
    oldest->leftOut = 0;
    oldest->noted = false;
    oldest->used = true;
    verdict.write = true;
    return verdict;
}

std::string RepeatNote(size_t leftOut) {
    return "[PrisonMP] left out " + std::to_string(leftOut) + (leftOut == 1 ? " repeat" : " repeats") +
           " of the next line\n";
}

} // namespace prisonmp
