#pragma once

// What a player reads when their PrisonMP and the server's do not match.

#include <cstdint>
#include <string>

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

// "PrisonMP 0.2.0", or as much as is known about a side that named no release.
std::string VersionName(const VersionSide& side);
// True when the server is the newer one, so the player has to update.
bool ServerIsNewer(const VersionSide& server, const VersionSide& player);
// The whole message with the download link. Fits a Disconnect and a chat line
// whatever the releases are.
std::string VersionMismatchText(const VersionSide& server, const VersionSide& player, const char* link);

}
