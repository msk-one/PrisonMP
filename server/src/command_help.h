#pragma once

#include "prisonmp/lua_runtime.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

// A command the server itself runs for players in the game's chat. Each needs
// command.<verb>.
struct BuiltInCommand {
    const char* verb;
    const char* arguments;
    const char* description;
};

const std::vector<BuiltInCommand>& BuiltInCommands();
const BuiltInCommand* FindBuiltInCommand(std::string_view verb);

// The game shows eight chat lines while nobody types: these, the page note and
// a line or two for commands of the player's own game.
constexpr size_t kHelpCommandsPerPage = 5;

// The chat lines /help answers with: one per command, then the page. entries
// are the lines of the commands this player may use. A page that is not there
// gives the nearest one.
std::vector<std::string> HelpLines(const std::vector<std::string>& entries, size_t page);
// "/name arguments: description", cut to what a chat line holds.
std::string HelpEntry(std::string_view name, std::string_view arguments, std::string_view description);
// The page of a "help" or "help N" line, 1 for anything else.
size_t HelpPage(std::string_view line);

} // namespace prisonmp
