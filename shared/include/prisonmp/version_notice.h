#pragma once

// What a player reads when their PrisonMP and the server's do not match.

#include <cstdint>
#include <string>
#include <string_view>

namespace prisonmp {

// Where the newest release is. The short one is for places where a player has
// to type it.
constexpr const char* kDownloadUrl = "https://github.com/msk-one/PrisonMP/releases/latest";
constexpr const char* kDownloadShort = "hub.prison.mp/download";

struct VersionSide {
    uint16_t protocolVersion = 0;
    uint32_t buildId = 0;
    // Empty when that side did not say it.
    std::string release;
};

// True when release a is newer than b, by their first three numbers
// ("0.10.0" over "0.9.9"). Text that is no release is never newer.
bool NewerRelease(std::string_view a, std::string_view b);
// What a server says in the chat, once, to a player whose PrisonMP is older
// than its own but plays with it all the same.
std::string OlderReleaseNotice(std::string_view player, std::string_view server, const char* link);

// "PrisonMP 0.2.0", or as much as is known about a side that named no release.
std::string VersionName(const VersionSide& side);
// True when the server is the newer one, so the player has to update.
bool ServerIsNewer(const VersionSide& server, const VersionSide& player);
// The whole message with the download link. Fits a Disconnect and a chat line
// whatever the releases are.
std::string VersionMismatchText(const VersionSide& server, const VersionSide& player, const char* link);

}
