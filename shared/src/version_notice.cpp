#include "prisonmp/version_notice.h"

#include <utility>

namespace prisonmp {

namespace {

// Every release up to 0.1.2 speaks this protocol or an older one and names no
// release.
constexpr uint16_t kLastUnnamedProtocol = 13;

}

std::string VersionName(const VersionSide& side) {
    if (!side.release.empty()) {
        return "PrisonMP " + side.release;
    }
    return side.protocolVersion <= kLastUnnamedProtocol
               ? std::string("PrisonMP 0.1.x")
               : "another PrisonMP version (protocol " + std::to_string(side.protocolVersion) + ")";
}

bool ServerIsNewer(const VersionSide& server, const VersionSide& player) {
    return std::pair(server.protocolVersion, server.buildId) > std::pair(player.protocolVersion, player.buildId);
}

std::string VersionMismatchText(const VersionSide& server, const VersionSide& player, const char* link) {
    const std::string versions = "This server runs " + VersionName(server) + ", you have " + VersionName(player) + ". ";
    return versions + (ServerIsNewer(server, player)
                           ? "Update to join: "
                           : "Its owner has to update it. Pick another server, or if it is yours: ") +
           link;
}

}
