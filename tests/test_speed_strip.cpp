#include "test_support.h"

#include "speed_strip.h"

namespace {

using prisonmp::SpeedStrip;
using prisonmp::SpeedStripMode;

} // namespace

// Outside a session, and in a prison of the player's own after one, the
// clock's speed buttons are the game's again.
PRISONMP_TEST(speed_strip_leaves_the_players_own_prison_alone) {
    SpeedStrip strip;
    Check(strip.View(false, false).mode == SpeedStripMode::Game);
    strip.OnStatus({2, true});
    strip.OnPlayers(3);
    Check(strip.View(false, false).mode == SpeedStripMode::Game);
    Check(!strip.Press(1, false, 5000).has_value());
}

PRISONMP_TEST(speed_strip_shows_players_the_speed_and_the_room) {
    SpeedStrip strip;
    strip.OnPlayers(1);
    strip.OnStatus({1, false});
    Check(strip.View(true, true).mode == SpeedStripMode::Status);
    Check(strip.View(true, true).text == "1x - 1 player");
    strip.OnPlayers(8);
    strip.OnStatus({2, false});
    Check(strip.View(true, true).text == "2x - 8 players");
    Check(!strip.Press(1, true, 5000).has_value());
}

PRISONMP_TEST(speed_strip_gives_allowed_players_the_buttons) {
    SpeedStrip strip;
    strip.OnStatus({1, true});
    Check(strip.View(true, true).mode == SpeedStripMode::Controls);
    // Taken away and given back without a rejoin.
    strip.OnStatus({1, false});
    Check(strip.View(true, true).mode == SpeedStripMode::Status);
    strip.OnStatus({1, true});
    Check(strip.View(true, true).mode == SpeedStripMode::Controls);
    // While the game joins again nothing it sends would count.
    Check(strip.View(false, true).mode == SpeedStripMode::Status);
    Check(!strip.Press(2, false, 5000).has_value());
    // A new session starts without the old one's permission.
    strip.OnSessionReset();
    Check(strip.View(true, true).mode == SpeedStripMode::Status);
}

// A press is the /speed command. The current speed and a burst of presses
// send nothing, so nobody runs into the chat rate limit with the mouse.
PRISONMP_TEST(speed_strip_press_sends_the_speed_command) {
    SpeedStrip strip;
    strip.OnStatus({1, true});
    Check(!strip.Press(1, true, 5000).has_value());
    Check(!strip.Press(-1, true, 5000).has_value());
    Check(!strip.Press(10, true, 5000).has_value());
    Check(strip.Press(2, true, 5000) == std::optional<std::string>("/speed 2"));
    Check(!strip.Press(2, true, 5400).has_value());
    Check(strip.Press(2, true, 6000) == std::optional<std::string>("/speed 2"));
    strip.OnStatus({2, true});
    Check(!strip.Press(2, true, 9000).has_value());
    // The answer came, so the next press does not have to wait.
    Check(strip.Press(0, true, 9000) == std::optional<std::string>("/speed 0"));
    strip.OnStatus({0, true});
    Check(!strip.Press(0, true, 9100).has_value());
    Check(strip.Press(prisonmp::kFastestSpeed, true, 9100) ==
          std::optional<std::string>("/speed " + std::to_string(prisonmp::kFastestSpeed)));
}

PRISONMP_TEST(speed_strip_says_when_the_room_is_paused) {
    SpeedStrip strip;
    strip.OnPlayers(3);
    strip.OnStatus({0, false});
    Check(strip.View(true, true).text == "Paused - 3 players");
    // The simulator's own speed never shows over what the server says.
    strip.OnGameSpeed(1);
    Check(strip.View(true, true).text == "Paused - 3 players");
    strip.OnStatus({prisonmp::kFastestSpeed, false});
    Check(strip.View(true, true).text == std::to_string(prisonmp::kFastestSpeed) + "x - 3 players");
}

// A 0.2.0 server says nothing about the speed: the strip shows what the game
// itself runs at. A join holds the simulator at 0 for a moment.
PRISONMP_TEST(speed_strip_works_with_a_server_that_sends_no_status) {
    SpeedStrip strip;
    strip.OnPlayers(2);
    Check(strip.View(true, true).mode == SpeedStripMode::Status);
    Check(strip.View(true, true).text == "2 players");
    strip.OnGameSpeed(2);
    Check(strip.View(true, true).text == "2x - 2 players");
    strip.OnGameSpeed(0);
    Check(strip.View(true, true).text == "2x - 2 players");
    strip.OnStatus({1, false});
    strip.OnGameSpeed(2);
    Check(strip.View(true, true).text == "1x - 2 players");
}
