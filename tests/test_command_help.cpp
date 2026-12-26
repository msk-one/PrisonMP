#include "test_support.h"

#include "prisonmp/chat.h"
#include "prisonmp/command_help.h"

#include <string>
#include <vector>

namespace {

using prisonmp::HelpEntry;
using prisonmp::HelpLines;
using prisonmp::HelpRequest;
using prisonmp::LocalHelpLines;
using prisonmp::ParseHelpRequest;

std::vector<std::string> Entries(const std::string& prefix, size_t count) {
    std::vector<std::string> out;
    for (size_t i = 1; i <= count; ++i) {
        out.push_back(prefix + std::to_string(i));
    }
    return out;
}

} // namespace

PRISONMP_TEST(help_answers_in_pages_the_chat_can_show) {
    Check((HelpLines({}, {1, 0}) == std::vector<std::string>{"The server has no commands for you."}));
    Check(HelpLines({}, {1, 2}).empty());
    Check((HelpLines({"/visits"}, {1, 0}) == std::vector<std::string>{"/visits"}));
    Check(HelpLines(Entries("/s", 7), {2, 0}).size() == 7);
    const std::vector<std::string> many = Entries("/s", 16);
    const std::vector<std::string> first = HelpLines(many, {1, 0});
    Check(first.size() == 8 && first.front() == "/s1" && first.back() == "Page 1 of 3. /help 2 shows more.");
    Check((HelpLines(many, {3, 0}) == std::vector<std::string>{"/s15", "/s16", "Page 3 of 3."}));
    Check(HelpLines(many, {99, 0}) == HelpLines(many, {3, 0}));
}

// However many commands the game and the server have, the pages show each of
// them once and never more lines than the chat does.
PRISONMP_TEST(help_shares_its_pages_between_the_game_and_the_server) {
    for (size_t local = 0; local <= 16; ++local) {
        for (size_t server = 0; server <= 16; ++server) {
            const std::vector<std::string> own = Entries("/c", local);
            const std::vector<std::string> theirs = Entries("/s", server);
            const bool several = local + server > prisonmp::kHelpCommandsPerPage;
            std::vector<std::string> shown;
            bool more = local + server > 0;
            for (size_t page = 1; more; ++page) {
                const std::vector<std::string> mine = LocalHelpLines(own, page);
                std::vector<std::string> answer = HelpLines(theirs, {page, local});
                Check(mine.size() + answer.size() <= 8);
                more = several && answer.back().find(" shows more.") != std::string::npos;
                if (several) {
                    answer.pop_back();
                }
                shown.insert(shown.end(), mine.begin(), mine.end());
                shown.insert(shown.end(), answer.begin(), answer.end());
            }
            std::vector<std::string> all = own;
            all.insert(all.end(), theirs.begin(), theirs.end());
            Check(shown == all);
        }
    }
}

PRISONMP_TEST(help_reads_its_page_and_cuts_long_lines) {
    const auto reads = [](const char* line, size_t page, size_t local) {
        const HelpRequest request = ParseHelpRequest(line);
        return request.page == page && request.local == local;
    };
    Check(reads("help", 1, 0) && reads("help 2", 2, 0) && reads("help 0", 1, 0) && reads("/help 3 4", 3, 4));
    Check(reads("help me", 1, 0) && reads("help me 4", 1, 0) && reads("help -1", 1, 0) && reads("help 2 x", 2, 0));
    Check(reads("help 99999999999999999999", 1, 0) && reads("help 2 9999", 2, 0));
    Check(HelpEntry("speed", "1|2", "faster") == "/speed 1|2: faster");
    Check(HelpEntry("visits", "", "") == "/visits");
    Check(HelpEntry("x", "", std::string(300, 'a')).size() == prisonmp::kMaxChatBytes);
    for (const prisonmp::BuiltInCommand& command : prisonmp::BuiltInCommands()) {
        Check(prisonmp::ValidChatText(HelpEntry(command.verb, command.arguments, command.description)));
        Check(prisonmp::FindBuiltInCommand(command.verb) == &command);
    }
    Check(prisonmp::FindBuiltInCommand("warp") == nullptr);
}
