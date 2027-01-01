#include "test_support.h"

#include "prisonmp/repeat_filter.h"

#include <string>

// A line the game repeats a thousand times a second is written three times
// in each second, with the number left out said before the next one.
PRISONMP_TEST(repeat_filter_keeps_three_of_a_line_per_second_and_counts_the_rest) {
    prisonmp::RepeatFilter filter;
    const std::string flood = "Warning: SpriteBank::GetMarkerOffset Null Sprite\n";
    size_t written = 0;
    size_t firstNotes = 0;
    for (uint64_t ms = 0; ms < 1000; ++ms) {
        const auto verdict = filter.Offer(flood, 5000 + ms);
        written += verdict.write ? 1 : 0;
        firstNotes += verdict.firstLeftOut ? 1 : 0;
        Check(verdict.leftOut == 0);
    }
    Check(written == prisonmp::kRepeatLinesPerWindow && firstNotes == 1);
    // The next second starts with the count of what was left out.
    auto verdict = filter.Offer(flood, 6000);
    Check(verdict.write && verdict.leftOut == 1000 - prisonmp::kRepeatLinesPerWindow && !verdict.firstLeftOut);
    verdict = filter.Offer(flood, 6001);
    Check(verdict.write && verdict.leftOut == 0);
    // A line that comes now and then is never touched.
    for (uint64_t ms = 0; ms < 10000; ms += 400) {
        Check(filter.Offer("Autosaved\n", 7000 + ms).write);
    }
}

PRISONMP_TEST(repeat_filter_tells_lines_apart_and_forgets_the_oldest) {
    // Two floods at once are counted each on its own, with other lines between them.
    prisonmp::RepeatFilter two;
    size_t a = 0;
    size_t b = 0;
    for (uint64_t ms = 0; ms < 500; ++ms) {
        a += two.Offer("first\n", ms).write ? 1 : 0;
        b += two.Offer("second\n", ms).write ? 1 : 0;
        Check(two.Offer("line " + std::to_string(ms) + "\n", ms).write);
    }
    Check(a == prisonmp::kRepeatLinesPerWindow && b == prisonmp::kRepeatLinesPerWindow);
    Check(two.Offer("first\n", 1000).leftOut == 500 - prisonmp::kRepeatLinesPerWindow);
    // Only the last few different lines are remembered. One that comes back
    // after eight others is a new line: nothing is held back for long.
    prisonmp::RepeatFilter few;
    for (int i = 0; i < 5; ++i) {
        few.Offer("old\n", 10);
    }
    Check(!few.Offer("old\n", 11).write);
    for (int i = 0; i < 8; ++i) {
        Check(few.Offer("other " + std::to_string(i) + "\n", 12).write);
    }
    const auto back = few.Offer("old\n", 13);
    Check(back.write && back.leftOut == 0);
    Check(prisonmp::RepeatNote(1) == "[PrisonMP] left out 1 repeat of the next line\n");
    Check(prisonmp::RepeatNote(1096) == "[PrisonMP] left out 1096 repeats of the next line\n");
}

// The game prints some lines in pieces ("    ", "+---", "GW_Room_3 : 'Cell'\n").
// Pieces always go through, also when the same piece comes a hundred times.
PRISONMP_TEST(repeat_filter_never_cuts_a_line_printed_in_pieces) {
    prisonmp::RepeatFilter filter;
    for (int i = 0; i < 100; ++i) {
        Check(filter.Offer("    ", 50).write);
        Check(filter.Offer("+---", 50).write);
        Check(filter.Offer("GW_Room : 'Cell'\n", 50).write);
    }
    // A whole line right after them is counted as before.
    size_t written = 0;
    for (int i = 0; i < 100; ++i) {
        written += filter.Offer("Warning: same again\n", 60).write ? 1 : 0;
    }
    Check(written == prisonmp::kRepeatLinesPerWindow);
    Check(filter.Offer("", 61).write);
}
