#include "test_support.h"

#include "menu_model.h"
#include "prisonmp/config.h"
#include "prisonmp/server_menu.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using prisonmp::MenuAction;
using prisonmp::MenuBox;
using prisonmp::MenuEntry;
using prisonmp::MenuModel;
using prisonmp::MenuPage;
using prisonmp::MenuPicture;
using prisonmp::MenuPlayer;
using prisonmp::MenuText;
using prisonmp::MenuView;
using prisonmp::PresencePlayer;
using prisonmp::ScriptInteger;
using prisonmp::ScriptString;
using prisonmp::ScriptValue;
using prisonmp::StateBagChange;
using prisonmp::StockRole;

StateBagChange Set(uint16_t bag, const char* key, ScriptValue value) {
    StateBagChange change;
    change.bag = bag;
    change.key = key;
    change.present = true;
    change.value = std::move(value);
    return change;
}

StateBagChange Gone(uint16_t bag, const char* key) {
    StateBagChange change;
    change.bag = bag;
    change.key = key;
    return change;
}

ScriptValue Yes() {
    ScriptValue value;
    value.type = prisonmp::ScriptValueType::Bool;
    value.boolValue = true;
    return value;
}

PresencePlayer Player(uint16_t actor, const char* name, bool ready = true) {
    PresencePlayer player;
    player.actorId = actor;
    player.role = actor == 1 ? StockRole::Host : StockRole::Client;
    player.ready = ready;
    player.name = name;
    return player;
}

std::vector<MenuAction> Actions(MenuPage page, const MenuView& view) {
    std::vector<MenuAction> actions;
    for (const MenuEntry& entry : prisonmp::MenuEntries(page, view)) {
        actions.push_back(entry.action);
    }
    return actions;
}

bool Has(const std::vector<MenuAction>& actions, MenuAction action) {
    return std::find(actions.begin(), actions.end(), action) != actions.end();
}

// Every character is half as wide as the text is high.
float Measure(const std::string& text, float size) {
    return static_cast<float>(text.size()) * size * 0.5f;
}

bool Shows(const MenuPicture& picture, const std::string& words) {
    return std::any_of(picture.texts.begin(), picture.texts.end(),
                       [&](const MenuText& text) { return text.text == words; });
}

MenuView Room(size_t players) {
    MenuView view;
    view.serverName = "Northbank Prison";
    view.message = "We are building a new infirmary. Keep the east yard clear for now.";
    view.connected = true;
    view.savedAgeMs = 130000;
    for (size_t i = 0; i < players; ++i) {
        view.players.push_back(MenuPlayer{"Mara Quill " + std::to_string(i), i == 0, i == 1, i != 2});
    }
    return view;
}

} // namespace

PRISONMP_TEST(server_menu_text_rules) {
    using prisonmp::ValidMenuMessage;
    using prisonmp::ValidMenuName;
    Check(ValidMenuName("Northbank Prison"));
    Check(ValidMenuName("Zak\xC5\x82" "ad"));
    Check(!ValidMenuName(""));
    Check(!ValidMenuName("   "));
    Check(!ValidMenuName("two\nlines"));
    Check(!ValidMenuName(std::string(64, 'a')));
    Check(!ValidMenuName("\xE2\x80\xAE" "desrever"));
    Check(ValidMenuMessage("one\ntwo\n\nfour\nfive\nsix"));
    Check(!ValidMenuMessage("1\n2\n3\n4\n5\n6\n7"));
    Check(!ValidMenuMessage("tab\there"));
    Check(!ValidMenuMessage("\xFF"));
    Check(ValidMenuMessage(std::string(300, 'a')) && !ValidMenuMessage(std::string(301, 'a')));
    Check(prisonmp::IsServerStateKey(prisonmp::kMenuNameKey) && !prisonmp::IsServerStateKey("motd"));
}

PRISONMP_TEST(server_message_in_the_config) {
    prisonmp::ServerConfig config;
    std::string error;
    Check(prisonmp::ParseServerConfig("config_version=1\nserver_message=Hello there\\nMind the east yard\n", config, error));
    Check(config.serverMessage == "Hello there\nMind the east yard");
    Check(prisonmp::ParseServerConfig("config_version=1\nserver_message=\n", config, error));
    Check(config.serverMessage.empty());
    Check(!prisonmp::ParseServerConfig("config_version=1\nserver_message=" + std::string(301, 'x') + "\n", config, error));
    Check(error.find("server_message") != std::string::npos);
}

PRISONMP_TEST(menu_model_takes_what_the_server_says) {
    MenuModel model;
    // The server's clock is 5 s old, this PC's 100 s.
    model.OnHello("PrisonMP", 5000, 100000);
    const std::vector<PresencePlayer> players = {Player(1, "Mara"), Player(2, "Rowan"), Player(3, "Kai", false)};
    MenuView view = model.View(players, 2, true, 100000);
    Check(view.serverName == "PrisonMP" && view.message.empty() && !view.savedAgeMs && !view.mayCheckpoint);
    Check(view.players.size() == 3 && view.players[1].self && !view.players[0].self && !view.players[2].ready);

    Check(model.OnStateChange(Set(0, prisonmp::kMenuNameKey, ScriptString("Northbank Prison"))));
    Check(model.OnStateChange(Set(0, prisonmp::kMenuMessageKey, ScriptString("Welcome"))));
    // Saved before the server's clock began.
    Check(model.OnStateChange(Set(0, prisonmp::kMenuSavedKey, ScriptInteger(-55000))));
    // The simulating player has no right by that alone; the second one may be the admin.
    Check(model.OnStateChange(Set(2, prisonmp::kMenuAdminKey, Yes())));
    Check(model.OnStateChange(Set(2, prisonmp::kMenuCheckpointKey, Yes())));
    Check(model.OnStateChange(Set(0, "prisonmp:something.newer", ScriptString("x"))));
    Check(!model.OnStateChange(Set(0, "motd", ScriptString("a resource's"))));
    view = model.View(players, 2, true, 100000);
    Check(view.serverName == "Northbank Prison" && view.message == "Welcome" && view.mayCheckpoint);
    Check(view.savedAgeMs && *view.savedAgeMs == 60000);
    Check(!view.players[0].admin && view.players[1].admin);
    Check(!model.View(players, 1, true, 100000).mayCheckpoint);

    Check(model.OnStateChange(Gone(2, prisonmp::kMenuAdminKey)));
    Check(model.OnStateChange(Gone(0, prisonmp::kMenuNameKey)));
    view = model.View(players, 2, true, 100000);
    Check(!view.players[1].admin && view.mayCheckpoint && view.serverName == "PrisonMP");
    // A player's bag cleared: resources hear of that too.
    Check(!model.OnStateChange(Gone(2, "")));
    Check(!model.View(players, 2, true, 100000).mayCheckpoint);

    Check(model.OnStateChange(Set(1, prisonmp::kMenuAdminKey, Yes())));
    model.OnSessionStarted();
    Check(!model.View(players, 1, true, 100000).players[0].admin);

    // Text the rules refuse never reaches the page.
    Check(model.OnStateChange(Set(0, prisonmp::kMenuMessageKey, ScriptString("bad\ttab"))));
    Check(model.View(players, 1, true, 100000).message.empty());

    // Without a session the page has no players and no rights, whatever is left.
    Check(model.OnStateChange(Set(1, prisonmp::kMenuCheckpointKey, Yes())));
    view = model.View(players, 1, false, 100000);
    Check(view.players.empty() && !view.mayCheckpoint && !view.connected);
}

PRISONMP_TEST(menu_checkpoint_says_what_happened) {
    MenuModel model;
    model.OnHello("PrisonMP", 0, 0);
    const auto note = [&](uint64_t now) { return model.View({}, 1, true, now).saveNote; };
    Check(note(1000).empty());
    Check(model.AskForCheckpoint(1000));
    Check(!model.AskForCheckpoint(2000));
    Check(note(2000) == "Requested");
    Check(model.OnStateChange(Set(0, prisonmp::kMenuSavedKey, ScriptInteger(3000))));
    Check(note(4000) == "Saved");
    Check(note(20000).empty());
    // A second one can go out as soon as the first is saved.
    Check(model.AskForCheckpoint(21000));
    Check(note(21000 + prisonmp::kMenuSaveWaitMs - 1) == "Requested");
    Check(note(21000 + prisonmp::kMenuSaveWaitMs) == "Not confirmed");
    Check(note(21000 + prisonmp::kMenuSaveWaitMs + prisonmp::kMenuSaveAnswerMs).empty());
    Check(model.AskForCheckpoint(21000 + prisonmp::kMenuSaveAnswerMs));
}

PRISONMP_TEST(menu_entries_by_page_and_right) {
    MenuView view = Room(2);
    std::vector<MenuAction> actions = Actions(MenuPage::Main, view);
    Check(actions.front() == MenuAction::Back && actions.back() == MenuAction::Exit);
    Check(Has(actions, MenuAction::Options) && Has(actions, MenuAction::Disconnect));
    // The way to another server is on both pages.
    Check(Has(actions, MenuAction::Servers) && Has(Actions(MenuPage::Disconnect, view), MenuAction::Servers));
    Check(!Has(actions, MenuAction::Checkpoint) && !Has(actions, MenuAction::Heading));
    // Loading or creating a prison leaves the server, so only the Disconnect page has them.
    Check(!Has(actions, MenuAction::Load) && !Has(actions, MenuAction::New));

    view.mayCheckpoint = true;
    view.saveNote = "Requested";
    Check(Has(Actions(MenuPage::Main, view), MenuAction::Checkpoint));
    for (const MenuEntry& entry : prisonmp::MenuEntries(MenuPage::Main, view)) {
        Check(entry.action != MenuAction::Checkpoint || entry.value == "Requested");
    }

    for (const bool connected : {true, false}) {
        view.connected = connected;
        actions = Actions(MenuPage::Disconnect, view);
        for (const MenuAction action : {MenuAction::Load, MenuAction::New, MenuAction::Back, MenuAction::Exit}) {
            Check(Has(actions, action));
        }
        Check(!Has(actions, MenuAction::Checkpoint) && !Has(actions, MenuAction::Disconnect));
    }
}

PRISONMP_TEST(menu_saved_text) {
    using prisonmp::SavedText;
    Check(SavedText(std::nullopt) == "not yet");
    Check(SavedText(uint64_t{59999}) == "just now");
    Check(SavedText(uint64_t{130000}) == "2 min ago");
    Check(SavedText(uint64_t{3600000}) == "1 h ago");
    Check(SavedText(uint64_t{3} * 86400000) == "3 days ago");
}

PRISONMP_TEST(menu_text_wraps_between_words_and_characters) {
    using prisonmp::WrapMenuText;
    // 10 characters a line.
    const auto wrap = [](const std::string& text, size_t lines) { return WrapMenuText(text, 50, 10, lines, Measure); };
    Check(wrap("one two three", 5) == std::vector<std::string>({"one two", "three"}));
    Check(wrap("one\n\ntwo", 5) == std::vector<std::string>({"one", "", "two"}));
    Check(wrap("abcdefghijklmno", 5) == std::vector<std::string>({"abcdefghij", "klmno"}));
    Check(wrap("one two three four five six", 2) == std::vector<std::string>({"one two", "three f..."}));
    for (const std::string& line : wrap("\xC5\x82\xC5\x82\xC5\x82\xC5\x82\xC5\x82\xC5\x82\xC5\x82", 9)) {
        Check(line.size() % 2 == 0);
    }
    Check(wrap("", 5).empty());
}

PRISONMP_TEST(menu_page_stays_inside_its_paper) {
    struct Size {
        float width;
        float height;
    };
    for (const Size size : {Size{960, 624}, Size{1000, 650}, Size{1476, 960}, Size{2160, 1404}, Size{700, 650}}) {
        for (size_t players = 1; players <= 8; ++players) {
            MenuView view = Room(players);
            view.serverName = players % 2 == 0 ? "Northbank Prison" : std::string(63, 'W');
            view.message = players % 3 == 0 ? "" : std::string(150, 'w') + " " + std::string(149, 'm');
            for (MenuPlayer& player : view.players) {
                player.name = std::string(32, 'M');
            }
            const MenuPicture picture = prisonmp::LayoutMenuPage(view, size.width, size.height, Measure);
            const float left = size.width * 0.1f;
            const float right = size.width * 0.45f;
            for (const MenuText& text : picture.texts) {
                Check(text.box.width > 0 && text.box.height > 0 && text.size > 0);
                Check(text.box.x >= left && text.box.x + text.box.width <= right);
                Check(text.box.y >= size.height * 0.06f && text.box.y + text.box.height <= size.height * 0.96f);
            }
            float last = 0;
            for (const MenuBox& bullet : picture.bullets) {
                Check(bullet.y > last && bullet.y + bullet.height < size.height * 0.89f);
                last = bullet.y;
            }
            Check(picture.bullets.size() == players);
            Check(picture.stamps.size() == (players > 1 ? 1u : 0u));
            Check(Shows(picture, std::to_string(players) + " online"));
            Check(Shows(picture, "Last server save") && Shows(picture, "2 min ago"));
            Check(Shows(picture, "Message from the owner") == !view.message.empty());
        }
    }
}

PRISONMP_TEST(menu_page_without_a_session) {
    MenuView view = Room(0);
    view.connected = false;
    const MenuPicture picture = prisonmp::LayoutMenuPage(view, 1000, 650, Measure);
    Check(Shows(picture, "not connected") && !Shows(picture, "0 online") && !Shows(picture, "Last server save"));
}

// The game hooks need the game, so the wiring is pinned in the source: the
// server's own state keys never reach a resource, a plain game keeps its
// menu, and pages and panels do not cover the open folder.
PRISONMP_TEST(server_menu_wiring) {
    std::ifstream in(std::filesystem::path(PRISONMP_SOURCE_ROOT) / "client" / "src" / "game_proxy.cpp", std::ios::binary);
    const std::string proxy((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t build = proxy.find("void* __fastcall MainMenuBuildHook(void* menu)");
    const size_t plain = proxy.find("!g_runtime.StandaloneSessionEnabled()", build);
    const size_t own = proxy.find("game_menu::OnBuilt(menu)", build);
    const size_t filter = proxy.find("kOnlineMenuEntries", build);
    Check(build != std::string::npos && plain < own && own < filter && filter != std::string::npos);
    Check(proxy.find("if (!own) {\n                g_resourceHost.OnStateChange(change);") != std::string::npos);
    Check(proxy.find("nui::SetHidden(folderOpen)") != std::string::npos);
    // A kicked game whose link came back is not on the server.
    const size_t actions = proxy.find("game_menu::Actions ServerMenuActions() {");
    const size_t connected = proxy.find("const bool connected = ", actions);
    Check(actions != std::string::npos && connected != std::string::npos &&
          proxy.substr(connected, 200).find("g_adapter->Phase() == prisonmp::SessionPhase::Joined;") != std::string::npos);
    Check(proxy.find("UiOverlay::SetHidden(folderOpen)") != std::string::npos);
    Check(proxy.find("g_runtime.StandaloneSessionEnabled() && ServerPrisonLoaded()") != std::string::npos);
}
