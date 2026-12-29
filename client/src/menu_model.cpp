#include "menu_model.h"

#include "prisonmp/chat.h"
#include "prisonmp/server_menu.h"

#include <algorithm>
#include <utility>

namespace prisonmp {

namespace {

// The game lays its folder out on 1000 by 650.
constexpr float kFolderWidth = 1000.0f;
constexpr float kFolderHeight = 650.0f;
constexpr float kPageLeft = 0.105f;
constexpr float kPageRight = 0.443f;
constexpr float kPageTop = 0.072f;
constexpr float kFooterTop = 0.888f;

constexpr float kNameSize = 42.0f;
constexpr float kLongNameSize = 34.0f;
constexpr float kHeadingSize = 21.0f;
constexpr float kMessageSize = 18.0f;
constexpr float kMaxRowHeight = 32.0f;
constexpr float kMinRowHeight = 21.0f;
constexpr float kLineSpacing = 1.25f;
constexpr float kRuleSpace = 12.0f;
constexpr float kStampWidth = 62.0f;

std::string TrimEnd(std::string text) {
    while (!text.empty() && text.back() == ' ') {
        text.pop_back();
    }
    return text;
}

} // namespace

void MenuModel::OnHello(std::string serverName, uint64_t serverTimeMs, uint64_t nowMs) {
    helloName_ = std::move(serverName);
    clockOffsetMs_ = static_cast<int64_t>(nowMs) - static_cast<int64_t>(serverTimeMs);
    // Another server, or this one after a restart: it says the rest again.
    name_.clear();
    message_.clear();
    savedAtMs_.reset();
    askedMs_.reset();
    OnSessionStarted();
}

void MenuModel::OnSessionStarted() {
    admins_.clear();
    mayCheckpoint_.clear();
}

bool MenuModel::OnStateChange(const StateBagChange& change) {
    if (change.key.empty()) {
        if (change.bag != 0) {
            admins_.erase(change.bag);
            mayCheckpoint_.erase(change.bag);
        }
        return false;
    }
    if (!IsServerStateKey(change.key)) {
        return false;
    }
    if (change.bag != 0) {
        const bool allowed = change.present && change.value.type == ScriptValueType::Bool && change.value.boolValue;
        std::set<uint16_t>* players = change.key == kMenuAdminKey        ? &admins_
                                      : change.key == kMenuCheckpointKey ? &mayCheckpoint_
                                                                         : nullptr;
        if (players != nullptr && allowed) {
            players->insert(change.bag);
        } else if (players != nullptr) {
            players->erase(change.bag);
        }
        return true;
    }
    const std::string text =
        change.present && change.value.type == ScriptValueType::String ? change.value.stringValue : std::string();
    if (change.key == kMenuNameKey) {
        name_ = ValidMenuName(text) ? text : std::string();
    } else if (change.key == kMenuMessageKey) {
        message_ = ValidMenuMessage(text) ? text : std::string();
    } else if (change.key == kMenuSavedKey) {
        savedAtMs_.reset();
        if (change.present && change.value.type == ScriptValueType::Integer) {
            savedAtMs_ = change.value.integerValue;
        }
    }
    return true;
}

bool MenuModel::AskForCheckpoint(uint64_t nowMs) {
    if (askedMs_ && savedAtMs_ == savedWhenAsked_ && nowMs < *askedMs_ + kMenuSaveAnswerMs) {
        return false;
    }
    askedMs_ = nowMs;
    savedWhenAsked_ = savedAtMs_;
    return true;
}

MenuView MenuModel::View(const std::vector<PresencePlayer>& players, uint16_t self, bool connected,
                         uint64_t nowMs) const {
    MenuView view;
    view.serverName = name_.empty() ? helloName_ : name_;
    view.message = message_;
    view.connected = connected;
    if (savedAtMs_) {
        const int64_t age = static_cast<int64_t>(nowMs) - (*savedAtMs_ + clockOffsetMs_);
        view.savedAgeMs = static_cast<uint64_t>((std::max)(age, int64_t{0}));
    }
    if (!connected) {
        return view;
    }
    view.mayCheckpoint = mayCheckpoint_.count(self) != 0;
    for (const PresencePlayer& player : players) {
        view.players.push_back(MenuPlayer{player.name, player.actorId == self, admins_.count(player.actorId) != 0,
                                          player.ready});
    }
    if (askedMs_) {
        const uint64_t since = nowMs - *askedMs_;
        if (savedAtMs_ != savedWhenAsked_) {
            view.saveNote = view.savedAgeMs && *view.savedAgeMs < kMenuSaveAnswerMs ? "Saved" : "";
        } else if (since < kMenuSaveWaitMs) {
            view.saveNote = "Requested";
        } else if (since < kMenuSaveWaitMs + kMenuSaveAnswerMs) {
            view.saveNote = "Not confirmed";
        }
    }
    return view;
}

const char* MenuTitle(MenuPage page) {
    return page == MenuPage::Disconnect ? "Disconnect?" : "Server Menu";
}

const char* MenuSubtitle(MenuPage page) {
    return page == MenuPage::Disconnect ? "" : "This menu does not pause the prison.";
}

std::vector<MenuEntry> MenuEntries(MenuPage page, const MenuView& view) {
    if (page == MenuPage::Disconnect) {
        std::vector<MenuEntry> entries = {{MenuAction::Heading, "Leave " + view.serverName, ""}};
        if (!view.connected) {
            entries.push_back({MenuAction::Text, "You are not connected right now.", ""});
        } else if (view.players.size() > 1) {
            entries.push_back({MenuAction::Text, "The other players can keep building.", ""});
        } else {
            entries.push_back({MenuAction::Text, "The prison stays on the server.", ""});
        }
        entries.push_back({MenuAction::Text, "You do not take a copy with you.", ""});
        entries.push_back({});
        entries.push_back({MenuAction::Heading, "Switch to another server", ""});
        entries.push_back({MenuAction::Servers, "Server list...", "browser"});
        entries.push_back({});
        entries.push_back({MenuAction::Heading, "Switch to single player", ""});
        entries.push_back({MenuAction::Load, "Load a prison...", ""});
        entries.push_back({MenuAction::New, "Create a prison...", ""});
        if (view.connected) {
            entries.push_back({MenuAction::Text, "You stay connected until you confirm.", ""});
        }
        entries.push_back({});
        entries.push_back({MenuAction::Back, view.connected ? "Stay on server" : "Back to prison", "Esc"});
        entries.push_back({MenuAction::Exit, "Exit Game", ""});
        return entries;
    }
    std::vector<MenuEntry> entries = {{MenuAction::Back, "Back to prison", "Esc"},
                                      {MenuAction::Options, "Options", ""}};
    if (view.mayCheckpoint) {
        entries.push_back({});
        entries.push_back({MenuAction::Heading, "Administration", ""});
        entries.push_back({MenuAction::Checkpoint, "Save checkpoint", view.saveNote});
    }
    entries.push_back({});
    entries.push_back({MenuAction::Servers, "Other servers...", "browser"});
    entries.push_back({MenuAction::Disconnect, "Disconnect...", ""});
    entries.push_back({MenuAction::Exit, "Exit Game", ""});
    return entries;
}

std::string SavedText(const std::optional<uint64_t>& ageMs) {
    if (!ageMs) {
        return "not yet";
    }
    const uint64_t minutes = *ageMs / 60000;
    if (minutes == 0) {
        return "just now";
    }
    if (minutes < 60) {
        return std::to_string(minutes) + " min ago";
    }
    const uint64_t hours = minutes / 60;
    if (hours < 48) {
        return std::to_string(hours) + " h ago";
    }
    return std::to_string(hours / 24) + " days ago";
}

std::vector<std::string> WrapMenuText(const std::string& text, float width, float size, size_t maxLines,
                                      const MenuMeasure& measure) {
    std::vector<std::string> lines;
    std::string line;
    const auto flush = [&] {
        lines.push_back(TrimEnd(std::move(line)));
        line.clear();
    };
    size_t at = 0;
    while (at < text.size()) {
        if (text[at] == '\n') {
            flush();
            ++at;
            continue;
        }
        if (text[at] == ' ') {
            if (!line.empty()) {
                line += ' ';
            }
            ++at;
            continue;
        }
        const size_t end = (std::min)(text.find_first_of(" \n", at), text.size());
        const std::string word = text.substr(at, end - at);
        at = end;
        if (measure(line + word, size) <= width) {
            line += word;
            continue;
        }
        if (!line.empty()) {
            flush();
        }
        for (size_t i = 0; i < word.size();) {
            uint32_t codePoint = 0;
            const size_t length = (std::max)(DecodeUtf8(word, i, codePoint), size_t{1});
            const std::string character = word.substr(i, length);
            if (!line.empty() && measure(line + character, size) > width) {
                flush();
            }
            line += character;
            i += length;
        }
    }
    if (!line.empty()) {
        flush();
    }
    if (lines.size() > maxLines) {
        lines.resize(maxLines);
        if (maxLines != 0) {
            std::string& last = lines.back();
            while (!last.empty() && measure(last + "...", size) > width) {
                last = TruncateUtf8(last, last.size() - 1);
            }
            last = TrimEnd(std::move(last)) + "...";
        }
    }
    return lines;
}

MenuPicture LayoutMenuPage(const MenuView& view, float folderWidth, float folderHeight, const MenuMeasure& measure) {
    MenuPicture picture;
    const float unit = (std::min)(folderWidth / kFolderWidth, folderHeight / kFolderHeight);
    const float left = folderWidth * kPageLeft;
    const float width = folderWidth * (kPageRight - kPageLeft);
    const float footer = folderHeight * kFooterTop;
    float y = folderHeight * kPageTop;
    const auto text = [&](float size, float height, MenuAlign align, MenuInk ink, std::string words) {
        picture.texts.push_back(MenuText{MenuBox{left, y, width, height}, size, align, ink, std::move(words)});
    };
    const auto rule = [&] {
        y += kRuleSpace * unit * 0.5f;
        picture.rules.push_back(MenuBox{left, y, width, 0});
        y += kRuleSpace * unit * 0.5f;
    };

    std::vector<std::string> name = WrapMenuText(view.serverName, width, kNameSize * unit, 2, measure);
    float nameSize = kNameSize * unit;
    if (name.size() > 1) {
        nameSize = kLongNameSize * unit;
        name = WrapMenuText(view.serverName, width, nameSize, 2, measure);
    }
    for (std::string& line : name) {
        text(nameSize, nameSize * 1.1f, MenuAlign::Left, MenuInk::Brown, std::move(line));
        y += nameSize * 1.1f;
    }
    rule();

    const float heading = kHeadingSize * unit;
    const float headingHeight = heading * kLineSpacing;
    const size_t rows = (std::max)(view.players.size(), size_t{1});
    if (!view.message.empty()) {
        const float size = kMessageSize * unit;
        const float line = size * kLineSpacing;
        const float reserved = headingHeight * 2 + kRuleSpace * unit * 2 + static_cast<float>(rows) * kMinRowHeight * unit;
        const float room = (footer - y - reserved) / line;
        const size_t lines = std::clamp(static_cast<size_t>((std::max)(room, 1.0f)), size_t{1}, kMaxMenuMessageLines);
        text(heading, headingHeight, MenuAlign::Left, MenuInk::Brown, "Message from the owner");
        y += headingHeight;
        for (std::string& words : WrapMenuText(view.message, width, size, lines, measure)) {
            text(size, line, MenuAlign::Left, MenuInk::Black, std::move(words));
            y += line;
        }
        rule();
    }

    text(heading, headingHeight, MenuAlign::Left, MenuInk::Brown, "Players");
    if (!view.connected) {
        text(heading, headingHeight, MenuAlign::Right, MenuInk::Brown, "not connected");
        return picture;
    }
    text(heading * 0.85f, headingHeight, MenuAlign::Right, MenuInk::Brown,
         std::to_string(view.players.size()) + " online");
    y += headingHeight;

    const float row = (std::min)((footer - y - kRuleSpace * unit * 0.5f) / static_cast<float>(rows), kMaxRowHeight * unit);
    const float size = row * 0.66f;
    const float indent = row * 0.7f;
    const float stampWidth = kStampWidth * unit;
    for (const MenuPlayer& player : view.players) {
        const float dot = row * 0.24f;
        picture.bullets.push_back(MenuBox{left + row * 0.1f, y + (row - dot) * 0.5f, dot, dot});
        const std::string you = " (you)";
        const float tail = player.admin || !player.ready ? stampWidth + row * 0.3f : 0.0f;
        const float youWidth = player.self ? measure(you, size) : 0.0f;
        const float nameWidth = width - indent - tail - youWidth;
        const float shown = (std::min)(measure(player.name, size), nameWidth);
        picture.texts.push_back(MenuText{MenuBox{left + indent, y, nameWidth, row}, size, MenuAlign::Left,
                                         MenuInk::Black, player.name});
        if (player.self) {
            picture.texts.push_back(MenuText{MenuBox{left + indent + shown, y, youWidth, row}, size, MenuAlign::Left,
                                             MenuInk::Brown, you});
        }
        const MenuBox stamp{left + width - stampWidth, y + row * 0.14f, stampWidth, row * 0.72f};
        if (!player.ready) {
            picture.texts.push_back(MenuText{stamp, size * 0.85f, MenuAlign::Right, MenuInk::Brown, "joining"});
        } else if (player.admin) {
            picture.stamps.push_back(stamp);
            picture.texts.push_back(MenuText{stamp, size * 0.8f, MenuAlign::Center, MenuInk::Green, "ADMIN"});
        }
        y += row;
    }

    y = footer;
    rule();
    text(heading * 0.9f, headingHeight, MenuAlign::Left, MenuInk::Brown, "Last server save");
    text(heading * 0.9f, headingHeight, MenuAlign::Right, MenuInk::Black, SavedText(view.savedAgeMs));
    return picture;
}

} // namespace prisonmp
