#include "prisonmp/version.h"

#include "prisonmp/chat.h"
#include "prisonmp/protocol.h"
#include "prisonmp/version_notice.h"

#include <fstream>
#include <iterator>
#include <string>

#include "test_support.h"

namespace {

std::string ReadSource(const std::string& relativePath) {
    std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/" + relativePath, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

PRISONMP_TEST(version_mismatch_text_says_who_updates_and_where) {
    using prisonmp::VersionMismatchText;
    const prisonmp::VersionSide mine{14, 10630057, "0.2.0"};
    Check(VersionMismatchText({15, 10630057, "0.3.0"}, mine, prisonmp::kDownloadShort) ==
          "This server runs PrisonMP 0.3.0, you have PrisonMP 0.2.0. Update to join: hub.prison.mp/download");
    Check(VersionMismatchText({13, 10630057, ""}, mine, prisonmp::kDownloadShort) ==
          "This server runs PrisonMP 0.1.x, you have PrisonMP 0.2.0. Its owner has to update it. "
          "Pick another server, or if it is yours: hub.prison.mp/download");
    // What a 0.1.2 game shows in its chat area.
    Check(VersionMismatchText(mine, {13, 10630057, ""}, prisonmp::kDownloadShort) ==
          "This server runs PrisonMP 0.2.0, you have PrisonMP 0.1.x. Update to join: hub.prison.mp/download");
    // The same protocol for a newer game build.
    Check(prisonmp::ServerIsNewer({14, 20000000, "0.2.5"}, mine));
    Check(!prisonmp::ServerIsNewer(mine, mine));

    const std::string longest(prisonmp::kMaxReleaseBytes, '9');
    for (const prisonmp::VersionSide& server : {prisonmp::VersionSide{13, 1, longest}, prisonmp::VersionSide{65535, 1, longest},
                                               prisonmp::VersionSide{65535, 1, ""}}) {
        const std::string text = VersionMismatchText(server, {14, 1, longest}, prisonmp::kDownloadShort);
        Check(prisonmp::ValidChatText(text) && text.size() <= prisonmp::kMaxDisconnectMessageBytes);
    }
}

PRISONMP_TEST(version_has_a_changelog_section_release_notes_and_the_readme_status) {
    const std::string version = prisonmp::kVersion;
    Check(ReadSource("CHANGELOG.md").find("\n## " + version) != std::string::npos);
    Check(ReadSource("README.md").find("Status: " + version + ",") != std::string::npos);
    const std::string notes = ReadSource("docs/releases/v" + version + ".md");
    Check(notes.find("PrisonMP-Setup-v" + version + ".exe") != std::string::npos);
    Check(notes.find("PrisonMP-v" + version + "-windows-x64.zip") != std::string::npos);
    Check(notes.find("PrisonMP-v" + version + "-windows-x64-nui.zip") != std::string::npos);
    Check(notes.find("/blob/v" + version + "/docs/hosting.md") != std::string::npos);
}
