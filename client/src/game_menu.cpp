#include "game_menu.h"

#include "prisonmp/chat.h"

#include <windows.h>

#include <MinHook.h>

#include <algorithm>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace prisonmp::game_menu {

namespace {

// The folder (Prison Architect64.exe cc460fc4) is one window over a stack of
// page numbers, newest first. BuildPage (0x235420) makes the window of
// a page in place of the one that shows: its constructor lists the entries, its
// Create (0x24E9E0) reads the layout and makes a row element for each. A click
// goes to 0x24EDA0, which finds the entry by the row and acts on its name, and
// every element of every frame to 0x24FA60. The game itself builds a page again
// from inside a click (Back, 0x235CE0), so that is safe here too.
constexpr int32_t kMainPage = 1;

struct CallSite {
    uint32_t at;
    uint8_t opcode;
    uint32_t target;
};
constexpr CallSite kOperatorNew{0x24D4B4, 0xE8, 0x8DF294};
constexpr CallSite kEntryConstruct{0x24D628, 0xE8, 0x2363A0};
constexpr CallSite kDeleteEntries{0x233504, 0xE8, 0x2362F0};
constexpr CallSite kAssignText{0x250468, 0xE8, 0x0F5140};
constexpr CallSite kDrawText{0x2501E7, 0xE8, 0x13E050};
constexpr CallSite kDrawTextRight{0x2507E6, 0xE8, 0x13E150};
constexpr CallSite kFillRect{0x250718, 0xE8, 0x13E5D0};
constexpr CallSite kMeasureText{0x13E09C, 0xE8, 0x13DF60};
constexpr CallSite kRowIndex{0x24EE0E, 0xE8, 0x0FF9B0};
constexpr CallSite kBuildPage{0x235E21, 0xE8, 0x235420};
constexpr CallSite kPageBack{0x234E7F, 0xE9, 0x235CE0};
// cmp [rip + page count], edi; mov rax, [rip + pages]; mov rbx, [rip + renderer].
constexpr uint32_t kPageCountCompare = 0x235E10;
constexpr uint32_t kPagesLoad = 0x235E18;
constexpr uint32_t kRendererLoad = 0x13E05A;
constexpr uint8_t kPageCountBytes[] = {0x39, 0x3D};
constexpr uint8_t kPagesBytes[] = {0x48, 0x8B, 0x05};
constexpr uint8_t kRendererBytes[] = {0x48, 0x8B, 0x1D};

constexpr size_t kWindowX = 0x0C;
constexpr size_t kWindowY = 0x10;
constexpr size_t kWindowWidth = 0x14;
constexpr size_t kWindowHeight = 0x18;
constexpr size_t kWindowTitle = 0x60;
constexpr size_t kWindowEntries = 0xC0;
constexpr size_t kElementType = 0x10;
constexpr size_t kElementWidth = 0x20;
constexpr size_t kElementHeight = 0x24;
constexpr size_t kElementName = 0x70;
constexpr int32_t kRowElement = 10;
constexpr size_t kEntryBytes = 0xC8;
constexpr size_t kEntryValue = 0x40;
constexpr int32_t kClickEvent = 3;

// The elements of the left page and the line under the right one. "motd" stays:
// the whole left page is drawn when its turn comes.
constexpr const char* kLeftElements[] = {"Language",     "motdTitle",   "motdSubtitle",  "motdNext",
                                         "motdPrevious", "motdDivider", "Version",       "Website",
                                         "DataUsage",    "OtherGames",  "ViewChangelog", "Twitter"};

// 0xAABBGGRR.
constexpr uint32_t kBlack = 0xFF141414;
constexpr uint32_t kBrown = 0xFF003264;
constexpr uint32_t kGreen = 0xFF4E7A2C;
constexpr uint32_t kRule = 0x64000000;

struct GameString {
    union {
        char text[16];
        const char* pointer;
    };
    uint64_t size;
    uint64_t capacity;
};
static_assert(sizeof(GameString) == 32);

// The game's text: 4 bytes a character, up to 3 of them inside.
struct GameText {
    union {
        uint32_t text[4];
        const uint32_t* pointer;
    };
    uint64_t size;
    uint64_t capacity;
};
static_assert(sizeof(GameText) == 32);

struct EntryList {
    void** items;
    int32_t capacity;
    int32_t count;
};
static_assert(sizeof(EntryList) == 16);

struct Drawn {
    uint8_t* element;
    float x;
    float y;
    bool hovered;
};

struct Event {
    int32_t type;
    int32_t button;
    uint8_t unknown[0x58];
    uint8_t* element;
};
static_assert(offsetof(Event, element) == 0x60);

using CreateFn = void(__fastcall*)(void* window);
using ClickFn = void(__fastcall*)(void* window, const Event* event);
using DrawFn = void(__fastcall*)(void* window, const Drawn* drawn);
using RemoveElementFn = bool(__fastcall*)(void* window, const GameString* name);
using OperatorNewFn = void*(__cdecl*)(size_t);
using EntryConstructFn = void*(__fastcall*)(void* entry, const GameString* name, const GameText* label,
                                            const GameText* value, const GameString* image,
                                            const GameText* description, bool locked, void* toggle, bool fixed);
using DeleteEntriesFn = void(__fastcall*)(EntryList* list);
using AssignTextFn = void*(__fastcall*)(void* to, const GameText* from, uint64_t start, uint64_t count);
using DrawTextFn = void(__fastcall*)(void* unused, float x, float y, float width, float height, const uint32_t* color,
                                     float size, bool centered, const GameText* text);
using DrawTextRightFn = void(__fastcall*)(void* unused, float x, float y, float width, float height,
                                          const uint32_t* color, float size, const GameText* text);
using FillRectFn = void(__fastcall*)(void* unused, float x, float y, float width, float height, const uint32_t* color);
using MeasureTextFn = float(__fastcall*)(void* renderer, const GameText* text, float size);
using RowIndexFn = int32_t(__fastcall*)(void* element);
using BuildPageFn = void(__fastcall*)(int32_t page);
using PageBackFn = void(__fastcall*)();

struct Game {
    CreateFn create = nullptr;
    ClickFn click = nullptr;
    DrawFn draw = nullptr;
    RemoveElementFn removeElement = nullptr;
    OperatorNewFn operatorNew = nullptr;
    EntryConstructFn entryConstruct = nullptr;
    DeleteEntriesFn deleteEntries = nullptr;
    AssignTextFn assignText = nullptr;
    DrawTextFn drawText = nullptr;
    DrawTextRightFn drawTextRight = nullptr;
    FillRectFn fillRect = nullptr;
    MeasureTextFn measureText = nullptr;
    RowIndexFn rowIndex = nullptr;
    BuildPageFn buildPage = nullptr;
    PageBackFn pageBack = nullptr;
    void* const* renderer = nullptr;
    const int32_t* const* pages = nullptr;
    const int32_t* pageCount = nullptr;
};

Game g_game;
Actions g_actions;
LogFn g_log = nullptr;
bool g_installed = false;
// The window the server menu was put into, and what is on it.
void* g_window = nullptr;
MenuPage g_page = MenuPage::Main;
MenuPage g_nextPage = MenuPage::Main;
std::vector<MenuEntry> g_entries;
bool g_placeLogged = false;

void Logf(const char* format, ...) {
    if (g_log == nullptr) {
        return;
    }
    char line[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g_log(line);
}

template <typename T>
T Field(const void* base, size_t offset) {
    T value{};
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

// Up to 15 characters.
GameString Name(const char* text) {
    GameString name{};
    name.size = std::strlen(text);
    name.capacity = sizeof(name.text) - 1;
    std::memcpy(name.text, text, static_cast<size_t>(name.size));
    return name;
}

// A game text over characters of ours, for a call that only reads it.
class Text {
public:
    explicit Text(std::string_view utf8) {
        for (size_t at = 0; at < utf8.size();) {
            uint32_t codePoint = 0;
            const size_t length = DecodeUtf8(utf8, at, codePoint);
            characters_.push_back(length == 0 ? '?' : codePoint);
            at += (std::max)(length, size_t{1});
        }
        text_.size = characters_.size();
        if (characters_.size() < 4) {
            text_.capacity = 3;
            std::copy(characters_.begin(), characters_.end(), text_.text);
        } else {
            text_.capacity = characters_.size();
            characters_.push_back(0);
            text_.pointer = characters_.data();
        }
    }
    Text(const Text&) = delete;
    Text& operator=(const Text&) = delete;
    const GameText* get() const { return &text_; }

private:
    std::vector<uint32_t> characters_;
    GameText text_{};
};

std::string_view ElementName(const uint8_t* element) {
    const uint8_t* name = element + kElementName;
    const char* text = Field<uint64_t>(name, 0x18) >= 16 ? Field<const char*>(name, 0) : reinterpret_cast<const char*>(name);
    return std::string_view(text, static_cast<size_t>(Field<uint64_t>(name, 0x10)));
}

// The names the game acts on itself, and ours, which it does not know.
const char* EntryName(MenuAction action) {
    switch (action) {
    case MenuAction::Options:
        return "Options";
    case MenuAction::Load:
        return "Load";
    case MenuAction::New:
        return "New";
    case MenuAction::Exit:
        return "Exit";
    case MenuAction::Back:
        return "MpBack";
    case MenuAction::Checkpoint:
        return "MpCheckpoint";
    case MenuAction::Disconnect:
        return "MpDisconnect";
    case MenuAction::Servers:
        return "MpServers";
    default:
        return "";
    }
}

float Measure(const std::string& text, float size) {
    return (std::max)(g_game.measureText(*g_game.renderer, Text(text).get(), size), 0.0f);
}

uint32_t Color(MenuInk ink) {
    return ink == MenuInk::Brown ? kBrown : ink == MenuInk::Green ? kGreen : kBlack;
}

void Fill(float x, float y, float width, float height, uint32_t color) {
    g_game.fillRect(nullptr, x, y, width, height, &color);
}

void DrawMenuText(const MenuText& text, float x, float y) {
    const uint32_t color = Color(text.ink);
    const Text words(text.text);
    if (text.align == MenuAlign::Right) {
        g_game.drawTextRight(nullptr, x + text.box.x, y + text.box.y, text.box.width, text.box.height, &color, text.size,
                             words.get());
    } else {
        g_game.drawText(nullptr, x + text.box.x, y + text.box.y, text.box.width, text.box.height, &color, text.size,
                        text.align == MenuAlign::Center, words.get());
    }
}

void DrawLeftPage(void* window) {
    const float x = Field<float>(window, kWindowX);
    const float y = Field<float>(window, kWindowY);
    const float height = Field<float>(window, kWindowHeight);
    const float width = Field<float>(window, kWindowWidth);
    const float unit = height / 650.0f;
    if (!std::exchange(g_placeLogged, true)) {
        Logf("event=server-menu-shown x=%.0f y=%.0f width=%.0f height=%.0f", x, y, width, height);
    }
    const MenuPicture picture = LayoutMenuPage(g_actions.view(), width, height, Measure);
    const float line = (std::max)(1.0f, unit);
    for (const MenuBox& rule : picture.rules) {
        for (float at = 0; at < rule.width; at += 9 * unit) {
            Fill(x + rule.x + at, y + rule.y, (std::min)(5 * unit, rule.width - at), line, kRule);
        }
    }
    for (const MenuBox& bullet : picture.bullets) {
        Fill(x + bullet.x, y + bullet.y, bullet.width, bullet.height, kBlack);
    }
    const float frame = (std::max)(1.0f, 1.5f * unit);
    for (const MenuBox& stamp : picture.stamps) {
        const float left = x + stamp.x;
        const float top = y + stamp.y;
        Fill(left, top, stamp.width, frame, kGreen);
        Fill(left, top + stamp.height - frame, stamp.width, frame, kGreen);
        Fill(left, top + frame, frame, stamp.height - 2 * frame, kGreen);
        Fill(left + stamp.width - frame, top + frame, frame, stamp.height - 2 * frame, kGreen);
    }
    for (const MenuText& text : picture.texts) {
        DrawMenuText(text, x, y);
    }
}

const MenuEntry* EntryOf(uint8_t* element) {
    if (Field<int32_t>(element, kElementType) != kRowElement) {
        return nullptr;
    }
    const int32_t index = g_game.rowIndex(element);
    return index >= 0 && static_cast<size_t>(index) < g_entries.size() ? &g_entries[static_cast<size_t>(index)]
                                                                       : nullptr;
}

void __fastcall CreateHook(void* window) {
    g_game.create(window);
    if (window != g_window) {
        return;
    }
    for (const char* element : kLeftElements) {
        const GameString name = Name(element);
        g_game.removeElement(window, &name);
    }
    g_game.assignText(static_cast<uint8_t*>(window) + kWindowTitle, Text(MenuTitle(g_page)).get(), 0, ~uint64_t{0});
}

void __fastcall ClickHook(void* window, const Event* event) {
    MenuAction action = MenuAction::Blank;
    if (window == g_window && event != nullptr && event->type == kClickEvent && event->button == 0 &&
        event->element != nullptr) {
        if (const MenuEntry* entry = EntryOf(event->element)) {
            action = entry->action;
            if (*EntryName(action) != '\0') {
                Logf("event=server-menu-click entry=%s", EntryName(action));
            }
        }
    }
    // The game acts on its own names; for ours this only marks the row.
    g_game.click(window, event);
    switch (action) {
    case MenuAction::Back:
        g_game.pageBack();
        break;
    case MenuAction::Disconnect:
        g_nextPage = MenuPage::Disconnect;
        g_game.buildPage(kMainPage);
        break;
    case MenuAction::Checkpoint:
        g_actions.requestCheckpoint();
        break;
    case MenuAction::Servers:
        g_actions.openServerList();
        break;
    default:
        break;
    }
}

void __fastcall DrawHook(void* window, const Drawn* drawn) {
    if (window != g_window || drawn == nullptr || drawn->element == nullptr) {
        g_game.draw(window, drawn);
        return;
    }
    const std::string_view name = ElementName(drawn->element);
    if (name == "motd") {
        DrawLeftPage(window);
        return;
    }
    g_game.draw(window, drawn);
    const float width = Field<float>(drawn->element, kElementWidth);
    const float height = Field<float>(drawn->element, kElementHeight);
    if (name == "Title") {
        const float line = Field<float>(window, kWindowHeight) * 0.037f;
        DrawMenuText(MenuText{MenuBox{0, height, width, line}, line * 0.8f, MenuAlign::Center, MenuInk::Brown,
                              MenuSubtitle(g_page)},
                     drawn->x, drawn->y);
        return;
    }
    const MenuEntry* entry = EntryOf(drawn->element);
    if (entry != nullptr && (entry->action == MenuAction::Heading || entry->action == MenuAction::Text)) {
        const bool heading = entry->action == MenuAction::Heading;
        DrawMenuText(MenuText{MenuBox{width * 0.03f, 0, width * 0.94f, height}, height * (heading ? 0.8f : 0.72f),
                              MenuAlign::Left, heading ? MenuInk::Brown : MenuInk::Black, entry->label},
                     drawn->x, drawn->y);
    }
}

bool ServerMenuShows() {
    return g_window != nullptr && *g_game.pageCount > 0 && *g_game.pages != nullptr && **g_game.pages == kMainPage;
}

uint8_t* Relative(uint8_t* instruction, size_t opcodeBytes) {
    int32_t displacement = 0;
    std::memcpy(&displacement, instruction + opcodeBytes, sizeof(displacement));
    return instruction + opcodeBytes + sizeof(displacement) + displacement;
}

template <typename T>
bool Resolve(uint8_t* module, const CallSite& site, T& out) {
    uint8_t* call = module + site.at;
    if (*call != site.opcode || Relative(call, 1) != module + site.target) {
        return false;
    }
    out = reinterpret_cast<T>(module + site.target);
    return true;
}

template <size_t N, typename T>
bool ResolveData(uint8_t* instruction, const uint8_t (&bytes)[N], T& out) {
    if (std::memcmp(instruction, bytes, N) != 0) {
        return false;
    }
    out = reinterpret_cast<T>(Relative(instruction, N));
    return true;
}

template <typename T>
bool Hook(uint8_t* target, T hook, T& original) {
    return target != nullptr && MH_CreateHook(target, reinterpret_cast<void*>(hook), reinterpret_cast<void**>(&original)) == MH_OK;
}

} // namespace

bool Install(uint8_t* module, const Addresses& addresses, Actions actions, LogFn log) {
    g_log = log;
    g_actions = std::move(actions);
    // Every step is tried and named, so a game that refuses one says which.
    uint32_t failed = 0;
    uint32_t bit = 1;
    const auto step = [&failed, &bit](bool good) {
        if (!good) {
            failed |= bit;
        }
        bit <<= 1;
    };
    step(module != nullptr && addresses.build == module + 0x24BEE0);
    step(addresses.removeElement != nullptr);
    if (module != nullptr) {
        step(Resolve(module, kOperatorNew, g_game.operatorNew));
        step(Resolve(module, kEntryConstruct, g_game.entryConstruct));
        step(Resolve(module, kDeleteEntries, g_game.deleteEntries));
        step(Resolve(module, kAssignText, g_game.assignText));
        step(Resolve(module, kDrawText, g_game.drawText));
        step(Resolve(module, kDrawTextRight, g_game.drawTextRight));
        step(Resolve(module, kFillRect, g_game.fillRect));
        step(Resolve(module, kMeasureText, g_game.measureText));
        step(Resolve(module, kRowIndex, g_game.rowIndex));
        step(Resolve(module, kBuildPage, g_game.buildPage));
        step(Resolve(module, kPageBack, g_game.pageBack));
        step(ResolveData(module + kPageCountCompare, kPageCountBytes, g_game.pageCount));
        step(ResolveData(module + kPagesLoad, kPagesBytes, g_game.pages));
        step(ResolveData(module + kRendererLoad, kRendererBytes, g_game.renderer));
    }
    g_game.removeElement = reinterpret_cast<RemoveElementFn>(addresses.removeElement);
    bool ok = failed == 0;
    if (ok) {
        step(Hook(addresses.create, &CreateHook, g_game.create));
        step(Hook(addresses.click, &ClickHook, g_game.click));
        step(Hook(addresses.draw, &DrawHook, g_game.draw));
        ok = failed == 0;
    }
    if (!ok) {
        Logf("event=server-menu-steps failed=0x%05x", failed);
    }
    g_installed = ok;
    Logf("event=server-menu-installed ok=%d", ok ? 1 : 0);
    return ok;
}

bool OnBuilt(void* menu) {
    if (!g_installed || !g_actions.inServerPrison()) {
        g_window = nullptr;
        return false;
    }
    const bool rebuilt = ServerMenuShows() && menu != nullptr && g_window != menu;
    g_page = std::exchange(g_nextPage, MenuPage::Main);
    g_entries = MenuEntries(g_page, g_actions.view());
    EntryList list{};
    list.count = static_cast<int32_t>(g_entries.size());
    list.capacity = list.count;
    list.items = static_cast<void**>(g_game.operatorNew(g_entries.size() * sizeof(void*)));
    const GameString noImage = Name("");
    const Text nothing("");
    for (size_t i = 0; i < g_entries.size(); ++i) {
        const GameString name = Name(EntryName(g_entries[i].action));
        list.items[i] = g_game.entryConstruct(g_game.operatorNew(kEntryBytes), &name, Text(g_entries[i].label).get(),
                                              Text(g_entries[i].value).get(), &noImage, nothing.get(), false, nullptr,
                                              false);
    }
    auto* own = reinterpret_cast<EntryList*>(static_cast<uint8_t*>(menu) + kWindowEntries);
    g_game.deleteEntries(own);
    *own = list;
    g_window = menu;
    g_placeLogged = false;
    Logf("event=server-menu page=%s entries=%zu%s", g_page == MenuPage::Main ? "main" : "disconnect", g_entries.size(),
         rebuilt ? " again=1" : "");
    return true;
}

void OnFrame() {
    if (!g_installed || !ServerMenuShows()) {
        return;
    }
    if (!g_actions.inServerPrison()) {
        g_window = nullptr;
        g_game.buildPage(kMainPage);
        return;
    }
    const std::vector<MenuEntry> entries = MenuEntries(g_page, g_actions.view());
    bool same = entries.size() == g_entries.size();
    for (size_t i = 0; same && i < entries.size(); ++i) {
        same = entries[i].action == g_entries[i].action && entries[i].label == g_entries[i].label &&
               entries[i].value == g_entries[i].value;
    }
    if (!same) {
        g_nextPage = g_page;
        g_game.buildPage(kMainPage);
    }
}

bool Open() {
    return g_installed && *g_game.pageCount > 0 && g_actions.inServerPrison();
}

} // namespace prisonmp::game_menu
