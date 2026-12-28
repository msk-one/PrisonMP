#include "prisonmp/version_notice.h"

#include <array>
#include <utility>

namespace prisonmp {

namespace {

// Every release up to 0.1.2 speaks this protocol or an older one and names no
// release.
constexpr uint16_t kLastUnnamedProtocol = 13;

}

bool NewerRelease(std::string_view a, std::string_view b) {
    const auto parse = [](std::string_view text) {
        std::array<int, 3> parts{};
        for (int& part : parts) {
            const size_t dot = text.find('.');
            const std::string_view digits = text.substr(0, dot);
            if (digits.empty() || digits.size() > 6 || digits.find_first_not_of("0123456789") != std::string_view::npos) {
                break;
            }
            part = std::stoi(std::string(digits));
            text = dot == std::string_view::npos ? std::string_view() : text.substr(dot + 1);
        }
        return parts;
    };
    return parse(a) > parse(b);
}

std::string OlderReleaseNotice(std::string_view player, std::string_view server, const char* link) {
    return "PrisonMP " + std::string(server) + " is out and has fixes your " + std::string(player) +
           " lacks. Get it at " + link + " when you are done here.";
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
