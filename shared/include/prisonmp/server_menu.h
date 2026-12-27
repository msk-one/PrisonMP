#pragma once

// The server menu: the page Escape opens in a server's prison. The server
// fills it through state bag keys of its own, so a game or a server that does
// not know them plays on without them.

#include <cstddef>
#include <string>
#include <string_view>

namespace prisonmp {

constexpr size_t kMaxMenuNameBytes = 63;
constexpr size_t kMaxMenuMessageBytes = 300;
constexpr size_t kMaxMenuMessageLines = 6;

// State bag keys with this prefix are the server's: scripts cannot write
// them, and a game does not hand them to its resources.
constexpr std::string_view kServerStatePrefix = "prisonmp:";
// The global bag: the name and message to show (strings) and when the server
// last saved the prison (an integer in its own milliseconds, the clock of
// HelloAccepted::serverTimeMs).
constexpr const char* kMenuNameKey = "prisonmp:menu.name";
constexpr const char* kMenuMessageKey = "prisonmp:menu.message";
constexpr const char* kMenuSavedKey = "prisonmp:menu.saved";
// A player's bag, true or absent: the player is an admin, and may ask for a
// checkpoint. The server checks the right again when they do.
constexpr const char* kMenuAdminKey = "prisonmp:menu.admin";
constexpr const char* kMenuCheckpointKey = "prisonmp:menu.checkpoint";

// The access object that makes a player an admin on this page.
constexpr const char* kMenuAdminObject = "command";

bool IsServerStateKey(std::string_view key);
// 1 to kMaxMenuNameBytes bytes on one line, under the rules of chat text.
bool ValidMenuName(std::string_view text);
// 1 to kMaxMenuMessageBytes bytes on up to kMaxMenuMessageLines lines.
bool ValidMenuMessage(std::string_view text);

} // namespace prisonmp
