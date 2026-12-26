#include "chat_model.h"
#include "game_session.h"

#include "prisonmp/chat.h"

#include <string>

#include "test_support.h"

namespace {

using prisonmp::Chat;
using prisonmp::ChatLineKind;
using prisonmp::ChatModel;
using prisonmp::Presence;
using prisonmp::PresenceChange;
using prisonmp::StockRole;

Presence Make(PresenceChange change, uint16_t actor, std::vector<prisonmp::PresencePlayer> players) {
    Presence presence;
    presence.change = change;
    presence.actorId = actor;
    presence.players = std::move(players);
    return presence;
}

} // namespace

PRISONMP_TEST(chat_notices_do_not_take_keyboard_focus) {
    ChatModel model;
    model.SetSelfActor(2);
    model.OnPresence(Make(PresenceChange::Joined, 2, {}), 1);
    model.OnNotice("Welcome", 2);
    Chat chat;
    chat.text = "hello";
    model.OnChat(chat, 3);
    model.Scroll(1);
    Check(!model.InputOpen());
}

PRISONMP_TEST(chat_history_stays_put_on_arrival_and_returns_to_live_on_close) {
    ChatModel model;
    for (size_t i = 0; i < prisonmp::kChatHistoryLines; ++i) {
        model.OnNotice(std::to_string(i), i);
    }
    model.OpenInput();
    model.Type("draft");
    model.Scroll(3);
    const auto first = model.Visible(100000).front().text;
    model.OnNotice("new", 100000);
    Check(model.Visible(100000).front().text == first && model.Input() == "draft");
    model.Scroll(100);
    Check(model.Visible(100000).front().text == "1");
    model.Scroll(-100);
    Check(model.Visible(100000).back().text == "new");
    model.Scroll(1);
    model.CancelInput();
    Check(model.Visible(100000).size() == 1 && model.Visible(100000).back().text == "new");
}

PRISONMP_TEST(chat_model_presence_notices_and_names) {
    ChatModel model;
    model.SetSelfActor(2);
    model.OnPresence(Make(PresenceChange::Joined, 2, {{1, StockRole::Host, true, "Warden"}, {2, StockRole::Client, false, "Guard"}}), 1000);
    auto lines = model.Visible(1000);
    Check(lines.size() == 1 && lines[0].kind == ChatLineKind::Notice && lines[0].text == "Press Enter to chat");
    Check(model.Players().size() == 2 && model.NameFor(1) == "Warden" && model.NameFor(0) == "Server");
    Check(model.NameFor(5) == "Player 5");

    model.OnPresence(Make(PresenceChange::Joined, 3, {{1, StockRole::Host, true, "Warden"}, {2, StockRole::Client, false, "Guard"}, {3, StockRole::Client, false, "Cook"}}), 2000);
    model.OnPresence(Make(PresenceChange::Ready, 3, {{1, StockRole::Host, true, "Warden"}, {2, StockRole::Client, false, "Guard"}, {3, StockRole::Client, true, "Cook"}}), 3000);
    Presence left = Make(PresenceChange::Left, 3, {{1, StockRole::Host, true, "Warden"}, {2, StockRole::Client, false, "Guard"}});
    left.reason = prisonmp::DisconnectReason::Timeout;
    model.OnPresence(left, 4000);
    model.OnPresence(Make(PresenceChange::Ready, 2, {{1, StockRole::Host, true, "Warden"}, {2, StockRole::Client, true, "Guard"}}), 4500);
    lines = model.Visible(4500);
    Check(lines.size() == 4);
    Check(lines[1].text == "Cook joined" && lines[2].text == "Cook is in the prison" && lines[3].text == "Cook lost connection");

    Chat chat;
    chat.actorId = 3;
    chat.text = "late line";
    model.OnChat(chat, 5000);
    lines = model.Visible(5000);
    Check(lines.back().kind == ChatLineKind::Chat && lines.back().speaker == "Cook");
    chat.actorId = 0;
    chat.text = "restart in 5";
    model.OnChat(chat, 5100);
    Check(model.Visible(5100).back().kind == ChatLineKind::Server);
    chat.text = "bad\nline";
    const uint64_t revision = model.Revision();
    model.OnChat(chat, 5200);
    Check(model.Revision() == revision);

    model.OnSessionEnded(6000);
    Check(model.Players().empty() && model.Visible(6000).back().text == "Disconnected from the server");
    model.OnSessionEnded(6100);
    Check(model.Visible(6100).back().atMs == 6000);
}

PRISONMP_TEST(chat_model_lines_fade_unless_input_is_open) {
    ChatModel model;
    Chat chat;
    chat.actorId = 1;
    for (int i = 0; i < 12; ++i) {
        chat.text = "line " + std::to_string(i);
        model.OnChat(chat, 1000 + static_cast<uint64_t>(i));
    }
    auto lines = model.Visible(1011);
    Check(lines.size() == prisonmp::kChatVisibleLines && lines.front().text == "line 4" && lines.back().text == "line 11");
    Check(model.Visible(1000 + prisonmp::kChatLineVisibleMs + 20).empty());
    model.OpenInput();
    Check(model.Visible(1000 + prisonmp::kChatLineVisibleMs + 20).size() == prisonmp::kChatVisibleLines);
    for (int i = 0; i < 60; ++i) {
        model.OnChat(chat, 2000);
    }
    Check(model.Visible(2000).size() == prisonmp::kChatVisibleLines);
}

PRISONMP_TEST(chat_model_input_editing) {
    ChatModel model;
    model.Type("ignored");
    Check(model.Input().empty());
    model.OpenInput();
    model.Type("  hi\x07 caf\xC3\xA9\xE2\x80\xAE");
    Check(model.Input() == "  hi caf\xC3\xA9");
    model.Backspace();
    Check(model.Input() == "  hi caf");
    model.Type(" ");
    const auto sent = model.Submit();
    Check(sent && *sent == "hi caf");
    Check(!model.InputOpen() && model.Input().empty());

    model.OpenInput();
    model.Type("   ");
    Check(!model.Submit());
    model.OpenInput();
    model.Type(std::string(prisonmp::kMaxChatBytes + 20, 'z'));
    Check(model.Input().size() == prisonmp::kMaxChatBytes);
    model.Type("\xC3\xA9");
    Check(model.Input().size() == prisonmp::kMaxChatBytes);
    model.CancelInput();
    Check(!model.InputOpen() && model.Input().empty());
    model.Backspace();
    Check(!model.Submit());
}

PRISONMP_TEST(chat_input_is_edited_at_the_caret) {
    prisonmp::ChatModel model;
    model.OpenInput();
    model.Type("helo");
    Check(model.Caret() == 4);
    model.MoveCaret(-1);
    model.Type("l");
    Check(model.Input() == "hello" && model.Caret() == 4);
    model.CaretHome();
    model.Type("oh ");
    Check(model.Input() == "oh hello" && model.Caret() == 3);
    model.Delete();
    Check(model.Input() == "oh ello");
    model.Backspace();
    Check(model.Input() == "ohello" && model.Caret() == 2);
    model.CaretEnd();
    model.Backspace();
    Check(model.Input() == "ohell");
    model.Delete(); // nothing after the caret
    model.MoveCaret(99);
    Check(model.Input() == "ohell" && model.Caret() == 5);
    model.MoveCaret(-99);
    model.Backspace(); // nothing before the caret
    Check(model.Input() == "ohell" && model.Caret() == 0);

    // The caret moves by characters, never into the middle of one.
    model.CancelInput();
    model.OpenInput();
    model.Type("z\xC5\x82o\xE2\x82\xAC"); // z, l with stroke, o, euro sign
    Check(model.Caret() == 7);
    model.MoveCaret(-1);
    Check(model.Caret() == 4);
    model.Backspace();
    Check(model.Input() == "z\xC5\x82\xE2\x82\xAC" && model.Caret() == 3);
    model.MoveCaret(-1);
    Check(model.Caret() == 1);
    model.Delete();
    Check(model.Input() == "z\xE2\x82\xAC" && model.Caret() == 1);

    // A new line starts with the caret at its beginning.
    auto sent = model.Submit();
    Check(sent && *sent == "z\xE2\x82\xAC");
    model.OpenInput();
    Check(model.Input().empty() && model.Caret() == 0);
}

PRISONMP_TEST(proxy_player_name_option) {
    prisonmp::StandaloneOptions options;
    std::string error;
    Check(prisonmp::ParseStandaloneOptions({"--prisonmp-connect=127.0.0.1:27150", "--prisonmp-name=  Big\nBoss  "}, options, error));
    Check(options.playerName == "BigBoss");
    Check(prisonmp::ParseStandaloneOptions({"--prisonmp-connect=127.0.0.1:27150"}, options, error) && options.playerName.empty());
    Check(!prisonmp::ParseStandaloneOptions({"--prisonmp-connect=127.0.0.1:27150", "--prisonmp-name=a", "--prisonmp-name=b"}, options, error));
    std::vector<std::string> args;
    Check(prisonmp::ProxyIniArguments("mode=connect\nserver=10.0.0.2:27150\nname=Warden Alpha\n", args, error));
    Check(args.size() == 2 && args[1] == "--prisonmp-name=Warden Alpha");
    Check(prisonmp::ParseStandaloneOptions(args, options, error) && options.playerName == "Warden Alpha");
}
