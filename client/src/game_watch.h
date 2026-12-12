#pragma once

#include "prisonmp/script_value.h"

#include <string>
#include <vector>

// The simulator's incident watcher: new misconduct report entries and the
// world's death count, read from the world's misconduct system on the game
// thread (the fields its save writer uses).
namespace prisonmp::game_watch {

struct GameEvent {
    std::string name;
    std::vector<ScriptValue> values;
};

// Game thread, every frame: scans every kScanFrames frames while active;
// inactive (not the simulator, no world) drops the baseline.
void OnFrame(bool active);
// Network thread: events found since the last call.
std::vector<GameEvent> Drain();

} // namespace prisonmp::game_watch
