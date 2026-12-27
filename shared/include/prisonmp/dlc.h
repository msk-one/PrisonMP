#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The game's DLC as a server owner names them in server.conf and as a game
// reports them when it connects. A bit is the game's own number for that
// content, the same number as in a prison's content mask.
namespace prisonmp {

struct DlcInfo {
    uint8_t bit;
    // Steam's app id of the DLC, which the game asks Steam about.
    uint32_t steamApp;
    // The name in server.conf and in the server list's data.
    const char* key;
    // The name a player reads.
    const char* title;
    // Costs nothing on Steam, but a player still has to add it there.
    bool free;
};

const std::vector<DlcInfo>& KnownDlc();

// Every bit of KnownDlc().
uint16_t KnownDlcMask();

// A comma separated list of keys, "none" or nothing for no DLC. An unknown
// key is an error that names the keys there are.
bool ParseDlcList(std::string_view value, uint16_t& mask, std::string& error);

// "island-bound,gangs" for a log line or the server list's data, "none" for 0.
std::string DlcKeys(uint16_t mask);

// The keys one by one, in the game's order.
std::vector<std::string> DlcKeyList(uint16_t mask);

// "Island Bound and Gangs" for a player.
std::string DlcTitles(uint16_t mask);

// What a refused player reads. `have` is what the game reported.
std::string MissingDlcText(uint16_t required, uint16_t have);
// The game is a PrisonMP that reports DLC, and could not ask Steam.
std::string UnknownDlcText(uint16_t required);
// The game is an older PrisonMP, which reports no DLC at all.
std::string OldGameDlcText(uint16_t required, std::string_view release, const char* link);

// On the wire a mask comes with this bit when the sender knows it; the game
// has no content with that number.
constexpr uint16_t kDlcKnownBit = 0x8000;

} // namespace prisonmp
