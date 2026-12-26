#include "command_help.h"

#include "prisonmp/chat.h"

#include <algorithm>

namespace prisonmp {

const std::vector<BuiltInCommand>& BuiltInCommands() {
    static const std::vector<BuiltInCommand> commands = {
        {"speed", "1|2", "set the game speed for everyone"},
        {"say", "TEXT", "say something as the server"},
        {"kick", "ACTOR [REASON]", "remove a player"},
        {"ban", "ACTOR|IDENTIFIER [REASON]", "remove a player for good"},
        {"unban", "IDENTIFIER", "lift a ban"},
        {"op", "PLAYER", "make a player an admin"},
        {"deop", "PLAYER", "take a player's admin rights away"},
        {"checkpoint", "", "save the world now"},
        {"start", "NAME", "start a resource"},
        {"stop", "NAME", "stop a resource"},
        {"restart", "NAME", "restart a resource"},
    };
    return commands;
}

const BuiltInCommand* FindBuiltInCommand(std::string_view verb) {
    for (const BuiltInCommand& command : BuiltInCommands()) {
        if (verb == command.verb) {
            return &command;
        }
    }
    return nullptr;
}

std::string HelpEntry(std::string_view name, std::string_view arguments, std::string_view description) {
    std::string line = "/" + std::string(name);
    if (!arguments.empty()) {
        line += " " + std::string(arguments);
    }
    if (!description.empty()) {
        line += ": " + std::string(description);
    }
    return TruncateUtf8(line, kMaxChatBytes);
}

size_t HelpPage(std::string_view line) {
    const size_t space = line.find(' ');
    const std::string_view word = space == std::string_view::npos ? std::string_view() : line.substr(space + 1);
    if (word.empty() || word.size() > 3 ||
        !std::all_of(word.begin(), word.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return 1;
    }
    size_t page = 0;
    for (const char c : word) {
        page = page * 10 + static_cast<size_t>(c - '0');
    }
    return (std::max<size_t>)(page, 1);
}

std::vector<std::string> HelpLines(const std::vector<std::string>& entries, size_t page) {
    if (entries.empty()) {
        return {"The server has no commands for you."};
    }
    const size_t pages = (entries.size() + kHelpCommandsPerPage - 1) / kHelpCommandsPerPage;
    page = std::clamp<size_t>(page, 1, pages);
    const size_t first = (page - 1) * kHelpCommandsPerPage;
    const size_t last = (std::min)(first + kHelpCommandsPerPage, entries.size());
    std::vector<std::string> lines(entries.begin() + static_cast<std::ptrdiff_t>(first),
                                   entries.begin() + static_cast<std::ptrdiff_t>(last));
    if (pages > 1) {
        std::string note = "Page " + std::to_string(page) + " of " + std::to_string(pages) + ".";
        if (page < pages) {
            note += " /help " + std::to_string(page + 1) + " shows more.";
        }
        lines.push_back(note);
    }
    return lines;
}

} // namespace prisonmp
