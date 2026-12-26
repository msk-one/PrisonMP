#include "test_support.h"

#include "command_help.h"

#include "prisonmp/chat.h"

#include <string>
#include <vector>

namespace {

using prisonmp::HelpEntry;
using prisonmp::HelpLines;
using prisonmp::HelpPage;

} // namespace

PRISONMP_TEST(help_answers_in_pages_the_chat_can_show) {
    Check((HelpLines({}, 1) == std::vector<std::string>{"The server has no commands for you."}));
    Check((HelpLines({"/visits"}, 1) == std::vector<std::string>{"/visits"}));
    std::vector<std::string> many;
    for (int i = 1; i <= 13; ++i) {
        many.push_back("/c" + std::to_string(i));
    }
    const std::vector<std::string> first = HelpLines(many, 1);
    Check(first.size() == 6 && first.front() == "/c1" && first.back() == "Page 1 of 3. /help 2 shows more.");
    Check((HelpLines(many, 3) == std::vector<std::string>{"/c11", "/c12", "/c13", "Page 3 of 3."}));
    Check(HelpLines(many, 99) == HelpLines(many, 3));
    Check(HelpLines(std::vector<std::string>(many.begin(), many.begin() + 5), 2).size() == 5);
}

PRISONMP_TEST(help_reads_its_page_and_cuts_long_lines) {
    Check(HelpPage("help") == 1 && HelpPage("help 2") == 2 && HelpPage("help 0") == 1);
    Check(HelpPage("help me") == 1 && HelpPage("help -1") == 1 && HelpPage("help 99999999999999999999") == 1);
    Check(HelpEntry("speed", "1|2", "faster") == "/speed 1|2: faster");
    Check(HelpEntry("visits", "", "") == "/visits");
    Check(HelpEntry("x", "", std::string(300, 'a')).size() == prisonmp::kMaxChatBytes);
    for (const prisonmp::BuiltInCommand& command : prisonmp::BuiltInCommands()) {
        Check(prisonmp::ValidChatText(HelpEntry(command.verb, command.arguments, command.description)));
        Check(prisonmp::FindBuiltInCommand(command.verb) == &command);
    }
    Check(prisonmp::FindBuiltInCommand("warp") == nullptr);
}
