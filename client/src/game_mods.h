#pragma once

// Mod sync inside the game proxy (Windows only). The mod scan is hooked from
// DllMain, before any game code runs. On a PrisonMP launch the scan waits
// for the server's mod set to reach the content cache, the set is placed
// under the game's mods folder, and the game's in-memory "Mods" preference
// is pointed at the server's list for the scan only, so preferences.txt
// keeps the player's own list. The network thread feeds the delivery and
// sends the result once the scan ran.

#include "prisonmp/protocol.h"

#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

namespace prisonmp::game_mods {

using LogFn = void (*)(const char* line);
using SendFn = std::function<void(const std::vector<uint8_t>& encoded)>;

// From DllMain: checks the scan and CloseMap bytes at their pinned
// addresses and hooks the scan. Returns false when the bytes differ (mod
// sync then stays off and nothing is reported).
bool InstallEarly();
// Once the launch options are parsed: whether this game joins a PrisonMP
// server. The scan waits for this.
void SetLaunchMode(bool multiplayer);
// Whether InstallEarly hooked the scan.
bool Hooked();
// Whether InstallEarly hooked this pinned signature (its bytes were checked
// before the hook; its prologue is now MinHook's jump).
bool HookedEarly(std::string_view name);
// The proxy stopped before it could connect: the scan goes on at once.
void Abandon(const char* reason);
// The server will never send its mods: a scan that still waits for them goes
// on with the player's own.
void StopWaiting(const char* reason);
// Log lines written before this are kept and flushed here.
void SetLogger(LogFn log);

// Network thread.
void OnTransportConnected();
void OnManifestChunk(const ModManifestChunk& chunk, const SendFn& send);
void OnFileChunk(const ModFileChunk& chunk, const SendFn& send);
// Sends the scan result once it is known and the hello was accepted.
void Poll(bool helloAccepted, const SendFn& send);

// Switches between the server's set and the player's own mods happen just
// before the game closes a map to build the next one: the game's rescan and
// its data reload, minus the step that saves and reloads the map (the map is
// closed right after instead). The data reload needs a loaded map.
// A server world session started: the set stays until the world is left.
void OnSessionAccepted();
// Game thread, as the game starts to join or host on a server: a delivered
// set the game does not run is armed and reported; it goes in as the
// server's world arrives (NetworkMapLoad, hooked here).
void BeforeJoin();
// Game thread, from the stock Leave once a server world is left.
void OnWorldLeft();
// Game thread, as CloseMap starts (not at shutdown): the next map is built
// right after. sessionWorld: the map is the joined server world, so this
// close leaves it. The player's own mods come back here.
void BeforeMapClose(bool sessionWorld);

// Game thread: whether the game has a map loaded (the app's map pointer).
bool MapLoaded();
// The game runs the server's mod set, or is about to switch to it. The mods
// folder is not the player's then.
bool ServerSetInPlace();
// Game thread: the game's own mods reload is rebuilding the map right now.
bool InGameReload();

// Process exit: puts the player's own mod folders back.
void RestoreOnExit();

} // namespace prisonmp::game_mods
