#include "prisonmp/chat.h"
#include "prisonmp/protocol.h"

#include <string>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::Chat;
using prisonmp::Presence;
using prisonmp::PresenceChange;
using prisonmp::PresencePlayer;
using prisonmp::StockRole;

Presence Roster() {
    Presence presence;
    presence.change = PresenceChange::Joined;
    presence.actorId = 2;
    presence.players = {{1, StockRole::Host, true, "Warden"}, {2, StockRole::Client, false, "Guard \xC3\xA9"}};
    return presence;
}

} // namespace

PRISONMP_TEST(chat_text_rules) {
    using prisonmp::ValidChatText;
    Check(ValidChatText("hello"));
    Check(ValidChatText("caf\xC3\xA9 \xF0\x9F\x94\x92"));
    Check(ValidChatText(std::string(prisonmp::kMaxChatBytes, 'a')));
    Check(!ValidChatText(std::string(prisonmp::kMaxChatBytes + 1, 'a')));
    Check(!ValidChatText(""));
    Check(!ValidChatText("   "));
    Check(!ValidChatText("line\nbreak"));
    Check(!ValidChatText("tab\there"));
    Check(!ValidChatText(std::string("nul\0x", 5)));
    Check(!ValidChatText("del\x7f"));
    Check(!ValidChatText("c1 \xC2\x85"));
    Check(!ValidChatText("bidi \xE2\x80\xAE"));
    Check(!ValidChatText("isolate \xE2\x81\xA6"));
    Check(!ValidChatText("sep \xE2\x80\xA8"));
    Check(!ValidChatText("overlong \xC0\xAF"));
    Check(!ValidChatText("surrogate \xED\xA0\x80"));
    Check(!ValidChatText("cut \xE2\x82"));
    Check(!ValidChatText("high \xF4\x90\x80\x80"));
}

PRISONMP_TEST(chat_player_names_are_cleaned_and_unique) {
    using prisonmp::CleanPlayerName;
    using prisonmp::DisplayPlayerName;
    Check(CleanPlayerName("  Warden   Alpha  ") == "Warden Alpha");
    Check(CleanPlayerName("evil\nname\x1b[31m") == "evilname[31m");
    Check(CleanPlayerName("\xE2\x80\xAEreversed") == "reversed");
    Check(CleanPlayerName("bad \xFF utf8") == "bad utf8");
    Check(CleanPlayerName(std::string(40, 'x')).size() == prisonmp::kMaxPlayerNameBytes);
    const std::string accents = std::string(31, 'a') + "\xC3\xA9";
    Check(CleanPlayerName(accents) == std::string(31, 'a'));
    Check(DisplayPlayerName("", 3, {}) == "Player 3");
    Check(DisplayPlayerName("\n\t", 4, {}) == "Player 4");
    Check(DisplayPlayerName("Warden", 2, {"Guard"}) == "Warden");
    Check(DisplayPlayerName("warden", 2, {"Warden"}) == "warden (2)");
    const std::string longName(32, 'w');
    const std::string unique = DisplayPlayerName(longName, 7, {longName});
    Check(unique.size() == prisonmp::kMaxPlayerNameBytes);
    Check(unique.substr(unique.size() - 4) == " (7)");
    Check(prisonmp::TruncateUtf8("ab\xC3\xA9", 3) == "ab");
}

PRISONMP_TEST(presence_roundtrip_and_rules) {
    const Presence presence = Roster();
    const auto encoded = prisonmp::EncodePresence(presence);
    Check(!encoded.empty());
    Presence decoded;
    Check(prisonmp::DecodePresence(encoded.data(), encoded.size(), decoded));
    Check(decoded.change == PresenceChange::Joined && decoded.actorId == 2 && decoded.players.size() == 2);
    Check(decoded.players[1].name == "Guard \xC3\xA9" && !decoded.players[1].ready);
    Check(decoded.players[0].role == StockRole::Host && decoded.players[0].ready);

    Presence left = Roster();
    left.change = PresenceChange::Left;
    Check(prisonmp::EncodePresence(left).empty());
    left.players.pop_back();
    left.reason = prisonmp::DisconnectReason::Timeout;
    Check(!prisonmp::EncodePresence(left).empty());

    Presence roster = Roster();
    roster.change = PresenceChange::Roster;
    Check(prisonmp::EncodePresence(roster).empty());
    roster.actorId = 0;
    Check(!prisonmp::EncodePresence(roster).empty());

    Presence bad = Roster();
    bad.reason = prisonmp::DisconnectReason::Timeout;
    Check(prisonmp::EncodePresence(bad).empty());
    bad = Roster();
    std::swap(bad.players[0], bad.players[1]);
    Check(prisonmp::EncodePresence(bad).empty());
    bad = Roster();
    bad.players[1].name = " Guard";
    Check(prisonmp::EncodePresence(bad).empty());
    bad = Roster();
    bad.players[1].role = StockRole::Unknown;
    Check(prisonmp::EncodePresence(bad).empty());
    bad = Roster();
    bad.players[1].actorId = 9;
    Check(prisonmp::EncodePresence(bad).empty());

    std::vector<uint8_t> wire = encoded;
    wire.push_back(0);
    Check(!prisonmp::DecodePresence(wire.data(), wire.size(), decoded));
    wire = encoded;
    wire[1] = 4;
    Check(!prisonmp::DecodePresence(wire.data(), wire.size(), decoded));
}

PRISONMP_TEST(chat_roundtrip_and_rules) {
    Chat chat;
    chat.text = "breakfast is late";
    const auto encoded = prisonmp::EncodeChat(chat);
    Chat decoded;
    Check(prisonmp::DecodeChat(encoded.data(), encoded.size(), decoded));
    Check(decoded.actorId == 0 && decoded.text == chat.text);
    chat.actorId = 9;
    Check(prisonmp::EncodeChat(chat).empty());
    chat.actorId = 8;
    chat.text = "two\nlines";
    Check(prisonmp::EncodeChat(chat).empty());
    std::vector<uint8_t> wire = encoded;
    wire.back() = '\n';
    Check(!prisonmp::DecodeChat(wire.data(), wire.size(), decoded));
    wire = encoded;
    wire.pop_back();
    Check(!prisonmp::DecodeChat(wire.data(), wire.size(), decoded));
}
