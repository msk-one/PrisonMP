#include "prisonmp/version.h"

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
