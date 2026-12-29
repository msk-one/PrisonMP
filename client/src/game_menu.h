#pragma once

#include "menu_model.h"

#include <cstdint>
#include <functional>

// The server menu in the game's own folder. Escape opens the game's main menu
// over the running prison; in a server's prison its entries, its title and its
// left page are replaced, and the game goes on drawing, scaling and clicking
// them. Everything runs on the game thread.
namespace prisonmp::game_menu {

using LogFn = void (*)(const char* line);

struct Actions {
    // True while the prison on screen is a server's.
    std::function<bool()> inServerPrison;
    std::function<MenuView()> view;
    std::function<void()> requestCheckpoint;
    // Opens the list of public servers in the player's browser.
    std::function<void()> openServerList;
};

struct Addresses {
    // The signatures MainMenuBuild, MainMenuCreate, MainMenuClick,
    // MainMenuDraw and WindowRemoveButton.
    uint8_t* build = nullptr;
    uint8_t* create = nullptr;
    uint8_t* click = nullptr;
    uint8_t* draw = nullptr;
    uint8_t* removeElement = nullptr;
};

// Checks the calls every other address comes from and creates the hooks (the
// caller enables them). False leaves the game's own menu.
bool Install(uint8_t* module, const Addresses& addresses, Actions actions, LogFn log);
// The main menu was just constructed and not laid out yet. True when its
// entries are the server menu's now.
bool OnBuilt(void* menu);
// Each frame: builds the page again when its entries changed under it.
void OnFrame();
// Any page of the folder is open over a server's prison.
bool Open();

} // namespace prisonmp::game_menu
