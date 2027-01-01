#pragma once

// Launcher logic without Win32 UI, shared by prisonmp_launcher.exe and the
// unit tests. Everything here treats its input as untrusted: the join URI
// comes from any web page.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp::launcher {

constexpr const char* kStockPopsSha256 = "62c36635244f50e983be91b313a21f3dd51a406e5cb8e9d5782c76957265ab1b";
constexpr const char* kGameExeName = "Prison Architect64.exe";
constexpr const char* kSteamAppId = "233450";

struct JoinTarget {
    std::string host;
    uint16_t port = 0;
    // The name the link asks for, one CheckPlayerName accepts, else empty.
    std::string playerName = {};
    // The link had a name that is not allowed. It still joins.
    bool nameRefused = false;
};

// prisonmp://HOST:PORT with an optional trailing slash, or with parameters:
// prisonmp://HOST:PORT/?name=NAME, percent-encoded UTF-8. HOST is an IPv4
// address or a DNS name (letters, digits, dots, dashes); nothing else is
// accepted, so a page cannot smuggle extra game arguments through the URI.
// Parameters other than name are ignored, so links can grow without breaking
// this release.
std::optional<JoinTarget> ParseJoinUri(std::string_view uri);

// "path" values from Steam's libraryfolders.vdf, unescaped.
std::vector<std::filesystem::path> ParseSteamLibraryFolders(std::string_view vdf);

// Where to look for the game, in order: each Steam library, then common
// install roots on every fixed drive letter given.
std::vector<std::filesystem::path> CandidateGameDirs(const std::filesystem::path& steamPath,
                                                     const std::vector<std::filesystem::path>& libraries,
                                                     const std::vector<char>& driveLetters);

enum class ProxyAction {
    UpToDate,      // the installed proxy is the bundled one
    Install,       // stock DLL present: back it up, then copy the proxy
    Update,        // backup present, another build installed: replace it
    UnknownDll,    // neither stock nor backed up: refuse, verify game files
};

// Hashes are lowercase hex; empty means the file is missing.
ProxyAction PlanProxyInstall(const std::string& installedHash, const std::string& backupHash,
                             const std::string& bundledHash);

// Game arguments for a join. The password, the player name, the SteamID64 and
// the package kind (installer or zip) are passed only when non-empty. The
// launcher's own release always goes along, so the server knows it.
std::vector<std::string> GameArguments(const JoinTarget& target, const std::string& password,
                                       const std::string& playerName = {}, const std::string& steamId = {},
                                       const std::string& package = {});

// "installer" or "zip" by what lies next to the launcher in dir: Inno Setup's
// uninstaller, or only the package's version.txt. Empty for a developer build.
std::string DetectPackage(const std::filesystem::path& dir);

// True when release a, like 0.2.1, is newer than b. What is no release is older
// than any.
bool NewerRelease(std::string_view a, std::string_view b);

// Looking for a newer release. The project's "releases/latest" address
// answers with the address of the newest release, which ends in its tag.
constexpr const char* kProjectUrl = "https://github.com/msk-one/PrisonMP";
// "0.3.2" out of ".../releases/tag/v0.3.2"; empty for any other address.
std::string ReleaseFromLatestLocation(std::string_view location);
// The address of one file of a release: BASE/releases/download/vX/FILE.
std::string ReleaseFileUrl(std::string_view base, std::string_view release, std::string_view file);
std::string InstallerFileName(std::string_view release);
// The SHA-256 a release's SHA256SUMS names for file, lowercase; empty when
// the file is not in it.
std::string ChecksumFor(std::string_view sums, std::string_view file);
// What the launcher remembers about an update the player put off: the
// release and the day. True when that release was put off on that day.
std::string WriteUpdateLater(std::string_view release, uint64_t day);
bool UpdatePutOffToday(std::string_view remembered, std::string_view release, uint64_t day);
// Another place than kProjectUrl to ask, for tests: only this PC is taken.
bool IsLoopbackUpdateBase(std::string_view base);

// The join link as it may be handed to the installer of an update, which
// gives it to the new launcher: unchanged when ParseJoinUri takes it and it
// is made of nothing but letters, digits and : / ? = & % . _ ~ -, else empty.
// An empty answer means the new launcher opens the server list instead.
std::string CarryOnLink(std::string_view link);

struct SteamAccount {
    std::string name;
    // SteamID64 digits, empty when the account's key is not one.
    std::string steamId;
};

// The Steam account from config/loginusers.vdf: the one marked MostRecent,
// else the first one with a name. Empty when none is found.
SteamAccount ParseSteamAccount(std::string_view loginUsersVdf);
std::string ParseSteamPersonaName(std::string_view loginUsersVdf);

// Quotes one argument for a Windows command line (CommandLineToArgvW rules).
std::wstring QuoteArgument(const std::wstring& argument);

// Launcher settings file: key=value lines, game_dir and the name the player
// picked. A name that CheckPlayerName refuses reads as none.
std::optional<std::filesystem::path> ReadSettingsGameDir(std::string_view text);
std::string ReadSettingsPlayerName(std::string_view text);
std::string WriteSettings(const std::filesystem::path& gameDir, const std::string& playerName);

bool EqualsIgnoreCase(std::string_view a, std::string_view b);

}
