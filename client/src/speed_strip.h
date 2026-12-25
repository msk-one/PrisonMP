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

} // namespace prisonmp
