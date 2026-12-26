#pragma once

#include <cstdint>

// The game's research (its Bureaucracy tree): one list for the whole prison,
// saved in the world's "Research" section and sent to the other games by the
// simulating one. Game thread only, and changes only on the simulating game.
namespace prisonmp::game_research {

using LogFn = void (*)(const char* line);

struct Item {
    char name[64] = {};
    // 0 to 1; 1 is researched.
    float progress = 0;
    // Ordered, for an administrator to work on.
    bool queued = false;
    // The item that has to be researched first, 0 for none.
    int32_t required = 0;
    // Shown in this prison's research window.
    bool offered = false;
};

// advance is the ResearchAdvance signature's address. Checks the instruction
// bytes the layout comes from; false leaves research unavailable.
bool Install(uint8_t* module, uint8_t* advance, LogFn log);
// Items count from 1; false past the last one or when unavailable.
bool Read(int32_t index, Item& out);
// Finishes one item the way an administrator does: the game's own unlock,
// alerts and sound. Its required item is the caller's business. True when the
// item is researched afterwards.
bool Complete(int32_t index);

} // namespace prisonmp::game_research
