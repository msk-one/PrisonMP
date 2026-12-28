#include "connection_notice.h"
#include "test_support.h"

#include <string>
#include <vector>

using prisonmp::ConnectionPanel;
using prisonmp::ConnectionState;
using prisonmp::ConnectionStatus;
using prisonmp::DisconnectReason;
using prisonmp::UiPanel;

namespace {

std::string AllText(const UiPanel& panel) {
    std::string text = panel.title;
    for (const std::string& line : panel.lines) {
        text += " " + line;
    }
    return text;
}

bool Says(const UiPanel& panel, const std::string& words) {
    return AllText(panel).find(words) != std::string::npos;
}

} // namespace

PRISONMP_TEST(connection_notice_kick_says_why_and_offers_both_ways) {
    const UiPanel panel = ConnectionPanel({ConnectionState::Stopped, DisconnectReason::Kicked, true},
                                          "kicked: stop digging");
    Check(panel.title == "You were removed from the server");
    Check(Says(panel, "Reason: stop digging"));
    Check(!Says(panel, "join"));
    Check(panel.buttons.size() == 2);
    Check(panel.buttons[0].id == prisonmp::kRejoinButton && panel.buttons[1].id == prisonmp::kQuitButton);
}

PRISONMP_TEST(connection_notice_ban_offers_no_rejoin) {
    const UiPanel panel = ConnectionPanel({ConnectionState::Stopped, DisconnectReason::Banned, false}, "banned: ");
    Check(Says(panel, "No reason was given."));
    Check(panel.buttons.size() == 1 && panel.buttons[0].id == prisonmp::kQuitButton);
}

PRISONMP_TEST(connection_notice_rate_limit_says_what_happened) {
    const UiPanel panel = ConnectionPanel({ConnectionState::Stopped, DisconnectReason::RateLimited, true},
                                          "stock event rate limit");
    Check(panel.title == "The server cut your game off");
    Check(Says(panel, "Your game sent it more at once than it takes."));
    Check(!Says(panel, "rate"));
    Check(panel.buttons.size() == 2 && panel.buttons[0].id == prisonmp::kRejoinButton);
}

PRISONMP_TEST(connection_notice_missing_dlc_shows_the_servers_words) {
    const std::string words = "This server needs DLC your game does not have: Gangs. Add it to your game on Steam, "
                              "or pick another server.";
    const UiPanel panel = ConnectionPanel({ConnectionState::Stopped, DisconnectReason::MissingDlc, false}, words);
    Check(panel.title == "This server needs DLC your game does not have");
    Check(Says(panel, "Gangs"));
    Check(Says(panel, "pick another server"));
    Check(panel.buttons.size() == 1 && panel.buttons[0].id == prisonmp::kQuitButton);
    Check(prisonmp::JoinFailureMessage(DisconnectReason::MissingDlc, words) == words);
    Check(prisonmp::JoinFailureMessage(DisconnectReason::MissingDlc, "") ==
          "This server needs DLC your game does not have.");
}

PRISONMP_TEST(connection_notice_restart_says_not_to_close_the_game) {
    const UiPanel panel =
        ConnectionPanel({ConnectionState::Reconnecting, DisconnectReason::ServerShutdown, false}, "server shutdown");
    Check(panel.title == "The server is restarting or has stopped");
    Check(Says(panel, "No need to close it."));
    Check(Says(panel, "15 minutes"));
    Check(panel.buttons.size() == 1 && panel.buttons[0].id == prisonmp::kQuitButton);
}

PRISONMP_TEST(connection_notice_hides_the_protocol_words) {
    const UiPanel panel = ConnectionPanel({ConnectionState::Stopped, DisconnectReason::PermissionDenied, true},
                                          "stock rpc not allowed for joiners");
    Check(!Says(panel, "rpc"));
    Check(!Says(panel, "permission-denied"));
}

PRISONMP_TEST(connection_notice_join_failure_is_a_sentence) {
    using prisonmp::JoinFailureMessage;
    Check(JoinFailureMessage(DisconnectReason::AuthFailed, "session failed") ==
          "The server refused the password. Press Join again to retry.");
    Check(JoinFailureMessage(DisconnectReason::Banned, "banned: griefing") ==
          "You are banned from this server. Reason: griefing");
    Check(JoinFailureMessage(DisconnectReason::Kicked, "kicked: ") ==
          "You were removed from the server. No reason was given.");
    Check(JoinFailureMessage(DisconnectReason::ProtocolMismatch, "update to join") == "update to join");
    Check(JoinFailureMessage(DisconnectReason::ServerFull, "") == "The server is full.");
}

PRISONMP_TEST(connection_notice_wraps_long_reasons) {
    const std::vector<std::string> lines = prisonmp::WrapText("one two three four five", 9, 6);
    Check(lines.size() == 3);
    Check(lines[0] == "one two" && lines[1] == "three" && lines[2] == "four five");

    const std::vector<std::string> cut = prisonmp::WrapText(std::string(500, 'a'), 60, 6);
    Check(cut.size() == 6);
    Check(cut.back().size() == 60 && cut.back().substr(57) == "...");

    // Never inside a UTF-8 character.
    const std::vector<std::string> accented = prisonmp::WrapText("\xC5\x82\xC5\x82\xC5\x82", 3, 6);
    Check(accented.size() == 3 && accented[0] == "\xC5\x82");
}
