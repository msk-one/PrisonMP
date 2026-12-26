#pragma once

// The names players pick: one set of rules for the launcher, which refuses a
// bad name before the game starts, and for the server, which has the last
// word. The hub page checks the same rules; tests/player_names.txt pins them.

#include <cstdint>
#include <string>
#include <string_view>

namespace prisonmp {

enum class PlayerNameProblem : uint8_t {
    None,
    Empty,     // no letter or number in it
    TooLong,   // more than kMaxPlayerNameBytes of UTF-8
    Character, // malformed UTF-8, control or invisible characters, " \ < >
    Blanks,    // blanks at an end, or more than one in a row
    Reserved,  // reads as the server or an admin
};

PlayerNameProblem CheckPlayerName(std::string_view name);

// What to tell the player, one sentence.
const char* PlayerNameProblemText(PlayerNameProblem problem);

// What the rules leave of any name: refused characters removed, blanks tidied
// up, cut to length. Empty when nothing is left or it reads as the server or
// an admin. A name CheckPlayerName accepts comes back unchanged.
std::string AllowedPlayerName(std::string_view requested);

} // namespace prisonmp
