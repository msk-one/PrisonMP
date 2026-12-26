#pragma once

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

// The game shows eight chat lines while nobody types: these and the page note.
constexpr size_t kHelpCommandsPerPage = 7;

// "help PAGE LOCAL". A game lists the commands its own resources registered,
// which the server does not know, and adds how many those are to the line the
// player typed. They come first, and the server's fill the pages after them.
struct HelpRequest {
    size_t page = 1;
    size_t local = 0;
};
HelpRequest ParseHelpRequest(std::string_view line);

// The server's lines for one page: its commands on it, then the page when
// there are several. entries are the lines of the commands this player may
// use. A page that is not there gives the last one.
std::vector<std::string> HelpLines(const std::vector<std::string>& entries, const HelpRequest& request);
// The game's own lines for that page.
std::vector<std::string> LocalHelpLines(const std::vector<std::string>& entries, size_t page);
// "/name arguments: description", cut to what a chat line holds.
std::string HelpEntry(std::string_view name, std::string_view arguments, std::string_view description);

} // namespace prisonmp
