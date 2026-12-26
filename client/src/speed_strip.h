#pragma once

// What the strip under the game's clock shows, where the game has its speed
// buttons: in a session those buttons for players the server lets change the
// speed, the speed and the number of players for everyone else. Pure state; the network thread feeds it and the game thread draws it
// under one lock.

#include "prisonmp/protocol.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace prisonmp {

enum class SpeedStripMode : uint8_t {
    // The game's own buttons, untouched.
    Game,
    Controls,
    Status,
};

struct SpeedStripView {
    SpeedStripMode mode = SpeedStripMode::Game;
    // Status only.
    std::string text;
};

// The server's answer to a press allows the next one; without an answer it
// takes this long.
constexpr uint64_t kSpeedPressEveryMs = 1000;

class SpeedStrip {
public:
    void OnStatus(const SpeedStatus& status);
    void OnPlayers(size_t players) { players_ = players; }
    // The speed the game itself runs at, shown until the server says one.
    void OnGameSpeed(int32_t speed);
    // The permission belongs to one session.
    void OnSessionReset() { status_.reset(); }

    // inServerWorld stays true while a game joins its server again.
    SpeedStripView View(bool inSession, bool inServerWorld) const;
    // The chat command a pressed button sends, if any.
    std::optional<std::string> Press(int32_t speed, bool inSession, uint64_t nowMs);

private:
    std::optional<SpeedStatus> status_;
    size_t players_ = 0;
    int32_t gameSpeed_ = 0;
    uint64_t pressedAtMs_ = 0;
};

// Says when a game's own speed has to be put back to the room's. The
// simulator's at once: its game ends its own pauses after some events. A
// joiner's game takes its speed from the simulator's stock updates, so only a
// difference that lasts is one those updates will not end. They also stop it
// for as long as the simulator writes a save, and start it again after, so a
// joiner that stands still is left alone.
constexpr uint64_t kSpeedCorrectEveryMs = 1000;
constexpr uint64_t kJoinerSpeedPatienceMs = 5000;

class SpeedKeeper {
public:
    // A change of the speed is on its way to the game.
    void OnChange(uint64_t nowMs);
    bool Due(bool simulator, int32_t observed, int32_t expected, uint64_t nowMs);

private:
    uint64_t changedAtMs_ = 0;
    uint64_t differsSinceMs_ = 0;
};

} // namespace prisonmp
