#include "prisonmp/player_name.h"

#include "prisonmp/chat.h"
#include "prisonmp/script_json.h"

#include "test_support.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>

using prisonmp::AllowedPlayerName;
using prisonmp::CheckPlayerName;
using prisonmp::PlayerNameProblem;

PRISONMP_TEST(player_name_rules) {
    const std::map<std::string, PlayerNameProblem> verdicts = {
        {"ok", PlayerNameProblem::None},           {"empty", PlayerNameProblem::Empty},
        {"too-long", PlayerNameProblem::TooLong},  {"character", PlayerNameProblem::Character},
        {"blanks", PlayerNameProblem::Blanks},     {"reserved", PlayerNameProblem::Reserved},
    };
    std::ifstream in(std::filesystem::path(PRISONMP_SOURCE_ROOT) / "tests" / "player_names.txt");
    std::string line;
    size_t cases = 0;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const size_t space = line.find(' ');
        const auto verdict = verdicts.find(line.substr(0, space));
        Check(verdict != verdicts.end());
        prisonmp::ScriptValue value;
        Check(prisonmp::JsonToScriptValue(line.substr(space + 1), value));
        const std::string name = value.stringValue;
        if (CheckPlayerName(name) != verdict->second) {
            throw std::runtime_error("wrong verdict for: " + line);
        }
        const std::string allowed = AllowedPlayerName(name);
        Check(verdict->second != PlayerNameProblem::None || allowed == name);
        Check(verdict->second != PlayerNameProblem::Reserved || allowed.empty());
        // Whatever the server shows passes the rules and what older games
        // check in the player list.
        Check(allowed.empty() || CheckPlayerName(allowed) == PlayerNameProblem::None);
        Check(allowed == prisonmp::CleanPlayerName(allowed));
        ++cases;
    }
    Check(cases > 100);
}

PRISONMP_TEST(player_name_refuses_malformed_utf8) {
    for (const char* bad : {"bad\xFF", "cut\xE2\x82", "overlong\xC0\xAF", "surrogate\xED\xA0\x80", "high\xF4\x90\x80\x80"}) {
        Check(CheckPlayerName(bad) == PlayerNameProblem::Character);
    }
    Check(AllowedPlayerName("bad\xFF") == "bad");
}

// The server gets names from any client, and Steam names from launchers that
// never asked. It keeps what the rules allow.
PRISONMP_TEST(player_name_server_has_the_last_word) {
    using prisonmp::DisplayPlayerName;
    Check(AllowedPlayerName("  The \"Warden\" <3 ") == "The Warden 3");
    Check(AllowedPlayerName(std::string(40, 'x')) == std::string(32, 'x'));
    Check(AllowedPlayerName(std::string(31, 'x') + " y") == std::string(31, 'x'));
    Check(DisplayPlayerName("Zero\xE2\x80\x8BWidth", 3, {}) == "ZeroWidth");
    Check(DisplayPlayerName("Ser\xE2\x80\x8Bver", 3, {}) == "Player 3");
    Check(DisplayPlayerName("\"Admin\"", 3, {}) == "Player 3");
    Check(DisplayPlayerName("Server", 3, {"Player 3"}) == "Player 3 (3)");
    Check(DisplayPlayerName("\xE3\x85\xA4", 4, {}) == "Player 4");
    // Cut to length, a longer word can turn into a reserved one.
    Check(DisplayPlayerName(std::string(26, 'x') + " administrators", 5, {}) == "Player 5");
}
