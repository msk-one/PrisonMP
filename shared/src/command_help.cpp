#include "prisonmp/command_help.h"

#include "prisonmp/chat.h"

#include <algorithm>

namespace prisonmp {

const std::vector<BuiltInCommand>& BuiltInCommands() {
    static const std::vector<BuiltInCommand> commands = {
        {"speed", "0|1|2|3", "set the game speed for everyone, 0 pauses"},
        {"say", "TEXT", "say something as the server"},
        {"kick", "ACTOR [REASON]", "remove a player"},
        {"ban", "ACTOR|IDENTIFIER [REASON]", "remove a player for good"},
        {"unban", "IDENTIFIER", "lift a ban"},
        {"op", "PLAYER", "make a player an admin"},
        {"deop", "PLAYER", "take a player's admin rights away"},
        {"checkpoint", "", "save the world now"},
        {"world", "reset|list|load NAME|map NAME",
         "start the prison over, or change to another prison of the server: load as it was saved, map as a new prison"},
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

namespace {

// The number of 1 to 3 digits at the start of text, which then starts after
// it; 0 and an empty text for anything else.
size_t TakeNumber(std::string_view& text) {
    const size_t space = text.find(' ');
    const std::string_view word = text.substr(0, space);
    text = space == std::string_view::npos ? std::string_view() : text.substr(space + 1);
    if (word.empty() || word.size() > 3 ||
        !std::all_of(word.begin(), word.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        text = {};
        return 0;
    }
    size_t number = 0;
    for (const char c : word) {
        number = number * 10 + static_cast<size_t>(c - '0');
    }
    return number;
}

} // namespace

HelpRequest ParseHelpRequest(std::string_view line) {
    const size_t space = line.find(' ');
    std::string_view rest = space == std::string_view::npos ? std::string_view() : line.substr(space + 1);
    HelpRequest request;
    request.page = (std::max<size_t>)(TakeNumber(rest), 1);
    request.local = TakeNumber(rest);
    return request;
}

std::vector<std::string> LocalHelpLines(const std::vector<std::string>& entries, size_t page) {
    const size_t first = (std::min)((page - 1) * kHelpCommandsPerPage, entries.size());
    const size_t last = (std::min)(first + kHelpCommandsPerPage, entries.size());
    return std::vector<std::string>(entries.begin() + static_cast<std::ptrdiff_t>(first),
                                    entries.begin() + static_cast<std::ptrdiff_t>(last));
}

std::vector<std::string> HelpLines(const std::vector<std::string>& entries, const HelpRequest& request) {
    const size_t total = request.local + entries.size();
    if (total == 0) {
        return {"The server has no commands for you."};
    }
    const size_t pages = (total + kHelpCommandsPerPage - 1) / kHelpCommandsPerPage;
    const size_t page = std::clamp<size_t>(request.page, 1, pages);
    std::vector<std::string> lines;
    for (size_t i = (page - 1) * kHelpCommandsPerPage; i < total && i < page * kHelpCommandsPerPage; ++i) {
        if (i >= request.local) {
            lines.push_back(entries[i - request.local]);
        }
    }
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
