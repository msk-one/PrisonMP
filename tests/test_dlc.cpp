#include "test_support.h"

#include "prisonmp/dlc.h"
#include "prisonmp/protocol.h"
#include "prisonmp/version_notice.h"

#include <set>
#include <string>

using prisonmp::DlcKeys;
using prisonmp::KnownDlcMask;
using prisonmp::ParseDlcList;

PRISONMP_TEST(dlc_table_is_the_games_own_numbers) {
    // The game's numbers for the content Steam sells or gives away; 0, 2, 3
    // and 6 are content of the game itself.
    Check(KnownDlcMask() == 0x7FB2);
    std::set<std::string> keys;
    std::set<uint32_t> apps;
    for (const prisonmp::DlcInfo& dlc : prisonmp::KnownDlc()) {
        Check(dlc.bit < 15);
        Check(keys.insert(dlc.key).second && apps.insert(dlc.steamApp).second);
    }
    Check(keys.size() == 11);
    Check((prisonmp::kDlcKnownBit & KnownDlcMask()) == 0);
}

PRISONMP_TEST(dlc_list_reads_names_and_names_what_is_wrong) {
    uint16_t mask = 0x7FFF;
    std::string error;
    Check(ParseDlcList("", mask, error) && mask == 0);
    Check(ParseDlcList("none", mask, error) && mask == 0);
    Check(ParseDlcList("island-bound", mask, error) && mask == (1u << 5));
    Check(ParseDlcList(" Gangs , island_bound,psych-ward ", mask, error) &&
          mask == ((1u << 10) | (1u << 5) | (1u << 1)));
    Check(DlcKeys(mask) == "psych-ward,island-bound,gangs");
    Check(prisonmp::DlcKeyList(mask).size() == 3);
    Check(DlcKeys(0) == "none");
    // Every name reads back.
    Check(ParseDlcList(DlcKeys(KnownDlcMask()), mask, error) && mask == KnownDlcMask());

    mask = 7;
    Check(!ParseDlcList("gangs,islandbound", mask, error) && mask == 7);
    Check(error.find("unknown DLC \"islandbound\"") != std::string::npos);
    Check(error.find("island-bound") != std::string::npos && error.find("jungle") != std::string::npos);
    Check(!ParseDlcList("gangs,", mask, error) && error.find("an empty DLC name") != std::string::npos);
}

PRISONMP_TEST(dlc_refusals_name_the_dlc_and_fit_a_disconnect) {
    const uint16_t islandAndGangs = (1u << 5) | (1u << 10);
    Check(prisonmp::DlcTitles(islandAndGangs) == "Island Bound and Gangs");
    Check(prisonmp::DlcTitles(1u << 12) == "Undead");
    Check(prisonmp::DlcTitles(KnownDlcMask()) ==
          "Psych Ward: Warden's Edition, Cleared For Transfer, Island Bound, Going Green and 7 more");
    // Only what is missing, whatever else the game has.
    Check(prisonmp::MissingDlcText(islandAndGangs, (1u << 5) | (1u << 1)) ==
          "This server needs DLC your game does not have: Gangs. Add it to your game on Steam, or pick another "
          "server.");
    Check(prisonmp::UnknownDlcText(islandAndGangs).find("the DLC Island Bound and Gangs, and your game could not") !=
          std::string::npos);
    const std::string old = prisonmp::OldGameDlcText(islandAndGangs, "0.3.0", prisonmp::kDownloadShort);
    Check(old == "This server needs the DLC Island Bound and Gangs. PrisonMP 0.3.0 cannot tell a server which DLC you "
                 "have. Get the newest at hub.prison.mp/download.");
    // The longest any of them gets.
    const std::string release(prisonmp::kMaxReleaseBytes, '9');
    Check(prisonmp::MissingDlcText(KnownDlcMask(), 0).size() <= prisonmp::kMaxDisconnectMessageBytes);
    Check(prisonmp::UnknownDlcText(KnownDlcMask()).size() <= prisonmp::kMaxDisconnectMessageBytes);
    Check(prisonmp::OldGameDlcText(KnownDlcMask(), release, prisonmp::kDownloadShort).size() <=
          prisonmp::kMaxDisconnectMessageBytes);
}
