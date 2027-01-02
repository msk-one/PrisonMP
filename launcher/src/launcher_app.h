#pragma once

// The launcher's flow, shared by the Windows and Linux front ends. A platform
// supplies dialogs, game detection, process start and link registration; the
// flow itself (argument handling, server check, game check, proxy install)
// lives here once.

#include <filesystem>
#include <string>
#include <vector>

namespace prisonmp::launcher {

struct OtherLauncher {
    std::filesystem::path path;
    // Empty when that copy is from before 0.2.1.
    std::string release;
};

class Platform {
public:
    virtual ~Platform() = default;
    // Messages are UTF-8. Dry runs never show dialogs.
    virtual void ShowError(const std::string& message) = 0;
    virtual void ShowInfo(const std::string& message) = 0;
    // Shows message and offers to open url, the download page.
    virtual void OfferDownload(const std::string& message, const std::string& url) = 0;
    virtual bool PromptPassword(const std::string& serverName, std::string& password) = 0;
    // Shows message and a field with name in it to edit. False when the player
    // closes the window.
    virtual bool PromptName(const std::string& message, std::string& name) = 0;
    virtual bool AskYesNo(const std::string& question) = 0;
    virtual std::filesystem::path PromptGameDir() = 0;
    // Folders that may hold the game, best first (Steam libraries and common
    // install roots); the saved folder is tried before these.
    virtual std::vector<std::filesystem::path> GameDirCandidates() = 0;
    // Steam's config/loginusers.vdf files, best first, for the name of a player
    // who has not picked one.
    virtual std::vector<std::filesystem::path> SteamLoginUserFiles() = 0;
    virtual bool GameRunning() = 0;
    enum class CloseGameResult { Unavailable, Declined, Closed, StillRunning };
    // Asks the player, then closes the running game as its close button does.
    virtual CloseGameResult OfferToCloseGame(const std::string&) { return CloseGameResult::Unavailable; }
    virtual bool LaunchGame(const std::filesystem::path& gameDir, const std::vector<std::string>& arguments,
                            std::string& error) = 0;
    virtual bool RegisterProtocol() = 0;
    virtual void UnregisterProtocol() = 0;
    // The other copy of the launcher that prisonmp:// links start, if there is
    // one and its file still exists.
    virtual OtherLauncher LinkOwner() { return {}; }
    // Starts that copy the way its Start menu entry does, and returns.
    virtual bool StartLauncher(const std::filesystem::path&) { return false; }
    virtual void OpenUrl(const std::string&) {}
    // Looking for a newer release and installing it. Where an address
    // leads: its Location answer, read without following it; empty when it
    // gives none within a few seconds.
    virtual std::string RedirectOf(const std::string&) { return {}; }
    // A small text file by its address.
    virtual bool FetchText(const std::string&, uint64_t, std::string&) { return false; }
    // Downloads a file with a window that shows how far it is and can be
    // cancelled. sha256 gets the lowercase hash of what arrived. An empty
    // error with false means the player cancelled.
    virtual bool Download(const std::string&, const std::string&, const std::filesystem::path&, uint64_t,
                          std::string&, std::string& error) {
        error = "this launcher cannot download";
        return false;
    }
    // Starts the installer and returns; the launcher then ends so that its
    // own files can be replaced. The installer starts the new launcher when
    // it is done. carryOn is the join link the player came with, or empty
    // for the server list: the new launcher goes on with it.
    virtual bool StartInstaller(const std::filesystem::path&, const std::string& carryOn) {
        (void)carryOn;
        return false;
    }
    // Days since 1970 by the player's clock.
    virtual uint64_t Today();
    // Another place than the project's to look for releases (tests).
    virtual std::string UpdateBase() { return {}; }
    // Settings and logs live here.
    virtual std::filesystem::path DataDir() = 0;
    virtual std::filesystem::path BundledProxy() = 0;
    // True for the Prison Architect build PrisonMP supports. Tests, which have
    // no game, answer for themselves.
    virtual bool SupportedGame(const std::filesystem::path& exe);
    // The game's mods folder in the player's profile; empty when unknown.
    virtual std::filesystem::path GameModsDir() { return {}; }
};

// args are the command-line arguments after the program name, UTF-8.
// Returns the process exit code.
int RunLauncher(Platform& platform, const std::vector<std::string>& args);

// Exposed for tests: install or update the proxy in gameDir from bundled.
// Returns an empty string on success, else the message for the player.
std::string EnsureProxy(const std::filesystem::path& gameDir, const std::filesystem::path& bundled);
// Puts the stock DLL back when a stock backup exists.
std::string RestoreStock(const std::filesystem::path& gameDir);
// Takes out a server's mods a game left in modsDir (a game killed while it ran
// them) and moves the player's own same-named mods back. Returns an empty
// string on success, else the message for the player.
std::string RestorePlayerMods(const std::filesystem::path& modsDir);
// Copies the NUI host (the prisonmp_nui folder from the -nui.zip, unpacked
// beside the launcher) to target, where the proxy looks for it, when the copy
// there differs. Returns "installed", "up-to-date", "earlier" (only target
// has it), "absent" or "failed"; error is set when it failed.
std::string EnsureNui(const std::filesystem::path& bundled, const std::filesystem::path& target, std::string& error);

}
