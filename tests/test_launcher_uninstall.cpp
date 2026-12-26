#include "launcher_app.h"
#include "prisonmp/mod_sync.h"

#include "test_support.h"

#ifdef _WIN32
#include <process.h>
#define PRISONMP_GETPID _getpid
#else
#include <unistd.h>
#define PRISONMP_GETPID getpid
#endif

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

class FakePlatform : public prisonmp::launcher::Platform {
public:
    explicit FakePlatform(fs::path base) : base_(std::move(base)) {}
    void ShowError(const std::string&) override { ++dialogs; }
    void ShowInfo(const std::string&) override { ++dialogs; }
    void OfferDownload(const std::string&, const std::string&) override { ++dialogs; }
    bool PromptPassword(const std::string&, std::string&) override { return false; }
    bool PromptName(const std::string&, std::string&) override { return false; }
    bool AskYesNo(const std::string&) override { return false; }
    fs::path PromptGameDir() override { return {}; }
    std::vector<fs::path> GameDirCandidates() override { return {base_ / "game"}; }
    std::vector<fs::path> SteamLoginUserFiles() override { return {}; }
    bool GameRunning() override { return running; }
    bool LaunchGame(const fs::path&, const std::vector<std::string>&, std::string&) override { return false; }
    bool RegisterProtocol() override { return true; }
    void UnregisterProtocol() override {}
    fs::path DataDir() override { return base_ / "data"; }
    fs::path BundledProxy() override { return {}; }
    fs::path GameModsDir() override { return base_ / "profile" / "mods"; }

    bool running = false;
    int dialogs = 0;

private:
    fs::path base_;
};

void Write(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    Check(out.good());
}

std::string Read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// What a game killed while it ran a server's set leaves: the server's copy
// (marked) under the player's folder name, the player's own set aside.
void LeaveKilledGameMods(const fs::path& mods) {
    Write(mods / "LabMarker" / "manifest.txt", "Name LabMarker server");
    Write(mods / "LabMarker" / prisonmp::kModMarkerFile, "00");
    Write(fs::path(mods.string() + prisonmp::kModOwnSuffix) / "LabMarker" / "manifest.txt", "Name LabMarker mine");
    Write(mods / "Other" / "manifest.txt", "Name Other");
}

} // namespace

// Uninstalling after a crash puts the player's own mods back.
PRISONMP_TEST(launcher_uninstall_restores_player_mods_left_by_a_killed_game) {
    const fs::path base = fs::temp_directory_path() / ("prisonmp-uninstall-" + std::to_string(PRISONMP_GETPID()));
    std::error_code ec;
    fs::remove_all(base, ec);
    Write(base / "game" / "Prison Architect64.exe", "");
    FakePlatform platform(base);
    const fs::path mods = platform.GameModsDir();
    LeaveKilledGameMods(mods);

    // With the game still running nothing is moved under it.
    platform.running = true;
    Check(prisonmp::launcher::RunLauncher(platform, {"--uninstall", "--quiet"}) == 0);
    Check(Read(mods / "LabMarker" / "manifest.txt") == "Name LabMarker server");

    platform.running = false;
    Check(prisonmp::launcher::RunLauncher(platform, {"--uninstall", "--quiet"}) == 0);
    Check(Read(mods / "LabMarker" / "manifest.txt") == "Name LabMarker mine");
    Check(!fs::exists(mods / "LabMarker" / prisonmp::kModMarkerFile));
    Check(!fs::exists(fs::path(mods.string() + prisonmp::kModOwnSuffix)));
    Check(Read(mods / "Other" / "manifest.txt") == "Name Other");
    const std::string log = Read(base / "data" / "logs" / "launcher.log");
    Check(log.find("event=mods-restore-skipped reason=game-running") != std::string::npos);
    Check(log.find("event=mods-restored path=") != std::string::npos);
    // Nothing to do the second time, and no profile is fine too.
    Check(prisonmp::launcher::RestorePlayerMods(mods).empty());
    Check(prisonmp::launcher::RestorePlayerMods({}).empty());
    fs::remove_all(base, ec);
}

// The Windows installer asks before it touches anything, uninstalls without the
// launcher's own dialogs and shows its own.
PRISONMP_TEST(launcher_quiet_uninstall_for_the_installer) {
    const fs::path base = fs::temp_directory_path() / ("prisonmp-uninstall-quiet-" + std::to_string(PRISONMP_GETPID()));
    std::error_code ec;
    fs::remove_all(base, ec);
    Write(base / "game" / "Prison Architect64.exe", "");
    Write(base / "game" / "prisonmp.ini", "mode=connect\n");
    Write(base / "data" / "identity.key", "key");
    Write(base / "data" / "nui" / "prisonmp_nui.exe", "host");
    FakePlatform platform(base);

    platform.running = true;
    Check(prisonmp::launcher::RunLauncher(platform, {"--game-running"}) == 2);
    Check(fs::exists(base / "game" / "prisonmp.ini") && fs::exists(base / "data" / "nui" / "prisonmp_nui.exe"));
    platform.running = false;
    Check(prisonmp::launcher::RunLauncher(platform, {"--game-running"}) == 0);
    Check(fs::exists(base / "game" / "prisonmp.ini"));

    Check(prisonmp::launcher::RunLauncher(platform, {"--uninstall", "--quiet"}) == 0);
    Check(!fs::exists(base / "game" / "prisonmp.ini"));
    Check(!fs::exists(base / "data" / "nui"));
    Check(Read(base / "data" / "identity.key") == "key");
    Check(platform.dialogs == 0);

    Check(prisonmp::launcher::RunLauncher(platform, {"--quiet", "--no-such-option"}) == 1);
    Check(prisonmp::launcher::RunLauncher(platform, {"--register", "--quiet"}) == 0);
    Check(platform.dialogs == 0);
    // Without --quiet a player who runs the launcher still sees the result.
    Check(prisonmp::launcher::RunLauncher(platform, {"--uninstall"}) == 0);
    Check(platform.dialogs == 1);
    fs::remove_all(base, ec);
}

#ifdef _WIN32
// uninstall.bat does the same through the package scripts.
PRISONMP_TEST(package_uninstall_script_restores_player_mods) {
    const fs::path base = fs::temp_directory_path() / ("prisonmp-uninstall-ps-" + std::to_string(PRISONMP_GETPID()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path mods = base / "profile" / "mods";
    LeaveKilledGameMods(mods);
    Write(fs::path(mods.string() + prisonmp::kModOwnSuffix) / "Other" / "manifest.txt", "Name Other mine");
    const fs::path common = fs::path(PRISONMP_SOURCE_ROOT) / "package" / "windows" / "scripts" / "common.ps1";
    const std::wstring command = L"powershell -NoProfile -ExecutionPolicy Bypass -Command \". '" + common.wstring() +
                                 L"'; Restore-PlayerMods '" + mods.wstring() + L"' 3>$null\"";
    Check(_wsystem(command.c_str()) == 0);
    Check(Read(mods / "LabMarker" / "manifest.txt") == "Name LabMarker mine");
    Check(!fs::exists(mods / "LabMarker" / prisonmp::kModMarkerFile));
    // A player folder that came back under the same name since stays put,
    // and the set-aside copy is kept.
    Check(Read(mods / "Other" / "manifest.txt") == "Name Other");
    Check(Read(fs::path(mods.string() + prisonmp::kModOwnSuffix) / "Other" / "manifest.txt") == "Name Other mine");
    Check(!fs::exists(fs::path(mods.string() + prisonmp::kModOwnSuffix) / "LabMarker"));
    fs::remove_all(base, ec);
}
#endif

// The proxy itself puts them back at the next start of any game with the
// proxy installed: the first mod scan restores before anything else.
PRISONMP_TEST(proxy_restores_player_mods_at_its_first_scan) {
    std::ifstream in(fs::path(PRISONMP_SOURCE_ROOT) / "client" / "src" / "game_mods.cpp", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t hook = source.find("uint64_t __fastcall ModScanHook(void* modSystem) {");
    const size_t rescan = source.find("if (g_shared.scanned) {", hook);
    const size_t restore = source.find("if (!RestoreModFolders(g_modsDir, error)) {", source.find("\n    }\n", rescan));
    const size_t mode = source.find("if (!g_shared.multiplayer) {", hook);
    Check(hook != std::string::npos && rescan != std::string::npos && restore != std::string::npos &&
          mode != std::string::npos && restore < mode);
}
