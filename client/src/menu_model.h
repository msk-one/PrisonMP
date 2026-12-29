#pragma once

// What the server menu shows and where: the entries of the right page and the
// texts of the left one. Pure state and layout; game_menu.cpp puts it into the
// game's own folder.

#include "prisonmp/protocol.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

// A checkpoint takes about a second, or waits for a join to end. Without a
// new save after this long the menu says so.
constexpr uint64_t kMenuSaveWaitMs = 60000;
constexpr uint64_t kMenuSaveAnswerMs = 10000;

struct MenuPlayer {
    std::string name;
    bool self = false;
    bool admin = false;
    bool ready = false;
};

struct MenuView {
    std::string serverName;
    std::string message;
    std::vector<MenuPlayer> players;
    // False while the game sits in the server's prison without a session.
    bool connected = false;
    bool mayCheckpoint = false;
    // What Save checkpoint shows on its right, empty most of the time.
    std::string saveNote;
    // Nothing when the server has not saved yet or does not say.
    std::optional<uint64_t> savedAgeMs;
};

// Fed by the network thread, read by the game thread, under the caller's lock.
class MenuModel {
public:
    void OnHello(std::string serverName, uint64_t serverTimeMs, uint64_t nowMs);
    // A new session: the rights of the last one are gone, the server sends
    // them again once the game is ready.
    void OnSessionStarted();
    // True when the change is the server's own and no resource should see it.
    bool OnStateChange(const StateBagChange& change);
    // Whether a click on Save checkpoint goes out now, or one is under way.
    bool AskForCheckpoint(uint64_t nowMs);
    MenuView View(const std::vector<PresencePlayer>& players, uint16_t self, bool connected, uint64_t nowMs) const;

private:
    std::string helloName_;
    int64_t clockOffsetMs_ = 0;
    std::string name_;
    std::string message_;
    std::optional<int64_t> savedAtMs_;
    std::set<uint16_t> admins_;
    std::set<uint16_t> mayCheckpoint_;
    std::optional<uint64_t> askedMs_;
    std::optional<int64_t> savedWhenAsked_;
};

enum class MenuPage : uint8_t { Main, Disconnect };

enum class MenuAction : uint8_t {
    Blank,
    Heading,
    Text,
    // The rest can be clicked.
    Back,
    Options,
    Checkpoint,
    Disconnect,
    // The list of public servers, in the browser. Join there closes this
    // game and starts it into the other server.
    Servers,
    Load,
    New,
    Exit,
};

struct MenuEntry {
    MenuAction action = MenuAction::Blank;
    std::string label;
    std::string value;
};

const char* MenuTitle(MenuPage page);
// The line under the title, empty for none.
const char* MenuSubtitle(MenuPage page);
std::vector<MenuEntry> MenuEntries(MenuPage page, const MenuView& view);
// "just now", "2 min ago".
std::string SavedText(const std::optional<uint64_t>& ageMs);

enum class MenuAlign : uint8_t { Left, Center, Right };
enum class MenuInk : uint8_t { Black, Brown, Green };

struct MenuBox {
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;
};

// Text is centered in its box's height and made smaller when it is wider.
struct MenuText {
    MenuBox box;
    float size = 0;
    MenuAlign align = MenuAlign::Left;
    MenuInk ink = MenuInk::Black;
    std::string text;
};

struct MenuPicture {
    std::vector<MenuText> texts;
    // Dashed lines across the page: x, y and width count.
    std::vector<MenuBox> rules;
    // The frames of Admin stamps.
    std::vector<MenuBox> stamps;
    std::vector<MenuBox> bullets;
};

using MenuMeasure = std::function<float(const std::string& text, float size)>;

// Words of text on lines no wider than width. A longer word is cut between
// characters. At most maxLines lines; the last one ends in "..." when text
// was left over.
std::vector<std::string> WrapMenuText(const std::string& text, float width, float size, size_t maxLines,
                                      const MenuMeasure& measure);
// The left page in pixels from the top left of a folder of this size.
MenuPicture LayoutMenuPage(const MenuView& view, float folderWidth, float folderHeight, const MenuMeasure& measure);

} // namespace prisonmp
