#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// What a player's own message to the prison asks for, as the names a server
// owner writes rules about: play.staff, play.build.objects, play.policy ...
// Only a player whose game does not run the prison sends these; the game that
// runs it acts by itself and sends nothing to check.
namespace prisonmp {

// The root every one of the names starts with.
constexpr const char* kPlayRoot = "play";

// The objects a stock message needs: none for what no rule limits (sounds,
// the join, requests for data), one for a named action, and one for each kind
// of order in a building message. A building message that cannot be read
// needs play itself, the right to everything.
std::vector<std::string> PlayObjectsFor(uint16_t rpcId, const std::vector<uint8_t>& payload);

// A refusal in a player's words: "hire staff" for play.staff.hire.
std::string PlayObjectText(std::string_view object);

} // namespace prisonmp
