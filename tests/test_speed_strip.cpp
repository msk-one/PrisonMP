#include "test_support.h"

#include "speed_strip.h"

namespace {

using prisonmp::SpeedKeeper;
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

// The simulator's game lifts its own pauses, so it is put back at once, but
// not before a change that is still on its way has arrived.
PRISONMP_TEST(speed_keeper_puts_the_simulator_back_at_once) {
    SpeedKeeper keeper;
    keeper.OnChange(10000);
    Check(!keeper.Due(true, 1, 0, 10500));
    Check(!keeper.Due(true, 0, 0, 10600));
    Check(keeper.Due(true, 1, 0, 11000));
    keeper.OnChange(11000);
    Check(!keeper.Due(true, 1, 0, 11999));
    Check(keeper.Due(true, 1, 0, 12000));
}

// Seen live: the simulator stood still for 1.4 s to write a checkpoint at 3x,
// its joiners with it, and a joiner that was put back to 3x ran ahead alone.
PRISONMP_TEST(speed_keeper_lets_joiners_stop_with_the_simulator) {
    SpeedKeeper keeper;
    keeper.OnChange(10000);
    Check(!keeper.Due(false, 0, 3, 20000));
    Check(!keeper.Due(false, 0, 3, 21400));
    // However long a big prison takes to save.
    Check(!keeper.Due(false, 0, 3, 28000));
    Check(!keeper.Due(false, 3, 3, 28500));
    // A difference that nothing ends is put right after a while.
    Check(!keeper.Due(false, 1, 0, 30000));
    Check(!keeper.Due(false, 1, 0, 34999));
    Check(keeper.Due(false, 1, 0, 35000));
}
