#include "prisonmp/dlc.h"

namespace prisonmp {
namespace {

std::string_view Trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

std::string Lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        } else if (c == '_' || c == ' ') {
            c = '-';
        }
    }
    return out;
}

} // namespace

const std::vector<DlcInfo>& KnownDlc() {
    // The numbers and app ids are the game's own table (build 10630057).
    static const std::vector<DlcInfo> kDlc = {
        {1, 1143650, "psych-ward", "Psych Ward: Warden's Edition", false},
        {4, 1244780, "cleared-for-transfer", "Cleared For Transfer", true},
        {5, 1244781, "island-bound", "Island Bound", false},
        {7, 1493470, "going-green", "Going Green", false},
        {8, 1601350, "second-chances", "Second Chances", false},
        {9, 1760030, "perfect-storm", "Perfect Storm", false},
        {10, 1948120, "gangs", "Gangs", false},
        {11, 2085570, "free-for-life", "Free For Life", true},
        {12, 2154010, "undead", "Undead", false},
        {13, 2184800, "future-tech", "Future Tech Pack", false},
        {14, 2237250, "jungle", "Jungle Pack", false},
    };
    return kDlc;
}

uint16_t KnownDlcMask() {
    uint16_t mask = 0;
    for (const DlcInfo& dlc : KnownDlc()) {
        mask = static_cast<uint16_t>(mask | (1u << dlc.bit));
    }
    return mask;
}

bool ParseDlcList(std::string_view value, uint16_t& mask, std::string& error) {
    uint16_t parsed = 0;
    value = Trim(value);
    if (value.empty() || Lower(value) == "none") {
        mask = 0;
        return true;
    }
    while (true) {
        const size_t comma = value.find(',');
        const std::string key = Lower(Trim(value.substr(0, comma)));
        bool found = false;
        for (const DlcInfo& dlc : KnownDlc()) {
            if (key == dlc.key) {
                parsed = static_cast<uint16_t>(parsed | (1u << dlc.bit));
                found = true;
                break;
            }
        }
        if (!found) {
            error = key.empty() ? "an empty DLC name" : "unknown DLC \"" + key + "\"";
            error += "; the names are " + DlcKeys(KnownDlcMask());
            return false;
        }
        if (comma == std::string_view::npos) {
            break;
        }
        value.remove_prefix(comma + 1);
    }
    mask = parsed;
    return true;
}

std::vector<std::string> DlcKeyList(uint16_t mask) {
    std::vector<std::string> keys;
    for (const DlcInfo& dlc : KnownDlc()) {
        if ((mask & (1u << dlc.bit)) != 0) {
            keys.emplace_back(dlc.key);
        }
    }
    return keys;
}

std::string DlcKeys(uint16_t mask) {
    std::string out;
    for (const std::string& key : DlcKeyList(mask)) {
        out += out.empty() ? key : "," + key;
    }
    return out.empty() ? "none" : out;
}

std::string DlcTitles(uint16_t mask) {
    // A refusal has to fit a Disconnect, so a long list ends in a count.
    constexpr size_t kMostTitles = 4;
    std::vector<std::string> titles;
    for (const DlcInfo& dlc : KnownDlc()) {
        if ((mask & (1u << dlc.bit)) != 0) {
            titles.emplace_back(dlc.title);
        }
    }
    if (titles.size() > kMostTitles) {
        const size_t more = titles.size() - kMostTitles;
        titles.resize(kMostTitles);
        titles.push_back(std::to_string(more) + " more");
    }
    std::string out;
    for (size_t i = 0; i < titles.size(); ++i) {
        if (i != 0) {
            out += i + 1 == titles.size() ? " and " : ", ";
        }
        out += titles[i];
    }
    return out;
}

std::string MissingDlcText(uint16_t required, uint16_t have) {
    const uint16_t missing = static_cast<uint16_t>(required & ~have & KnownDlcMask());
    return "This server needs DLC your game does not have: " + DlcTitles(missing) +
           ". Add it to your game on Steam, or pick another server.";
}

std::string UnknownDlcText(uint16_t required) {
    return "This server needs the DLC " + DlcTitles(required) +
           ", and your game could not ask Steam which DLC it has. Start Steam, then start the game again.";
}

std::string OldGameDlcText(uint16_t required, std::string_view release, const char* link) {
    return "This server needs the DLC " + DlcTitles(required) + ". PrisonMP " + std::string(release) +
           " cannot tell a server which DLC you have. Get the newest at " + link + ".";
}

} // namespace prisonmp
