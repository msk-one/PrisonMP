#include "launcher_app.h"

#include "launcher_core.h"
#include "prisonmp/crypto.h"
#include "prisonmp/mod_sync.h"
#include "prisonmp/player_name.h"
#include "prisonmp/protocol.h"
#include "prisonmp/version.h"
#include "prisonmp/version_notice.h"
#include "server_query_client.h"

#include <chrono>
#include <enet/enet.h>

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <sstream>

namespace fs = std::filesystem;

namespace prisonmp::launcher {

namespace {

#ifdef _WIN32
constexpr const char* kChangeName = "change-name.bat";
#else
constexpr const char* kChangeName = "./prisonmp-launcher --name";
#endif

// The server list. The mark tells it that this PrisonMP takes a player name in
// a join link.
constexpr const char* kServerListUrl = "https://hub.prison.mp/#names";

// Said when the proxy that belongs next to the launcher is not there.
const char kNoProxyText[] = "PrisonMP is not complete on this PC: the file proxy\\pops_api.dll next to the "
                            "launcher is missing. Run the installer again and it is back. If this happened after an "
                            "update, please send us a report with Collect logs in the Start menu.";

std::string PackageKindOf(const fs::path& bundledProxy) {
    const fs::path dir = bundledProxy.parent_path();
    return bundledProxy.empty() ? std::string() : DetectPackage(dir.filename() == "proxy" ? dir.parent_path() : dir);
}

class Log {
public:
    explicit Log(const fs::path& dir) {
        std::error_code error;
        fs::create_directories(dir / "logs", error);
        out_.open(dir / "logs" / "launcher.log", std::ios::app);
    }

    void operator()(const char* format, ...) {
        if (!out_.is_open()) {
            return;
        }
        char line[1024];
        va_list args;
        va_start(args, format);
        std::vsnprintf(line, sizeof(line), format, args);
        va_end(args);
        for (char* c = line; *c; ++c) {
            *c = *c == '\n' || *c == '\r' ? ' ' : *c;
        }
        const std::time_t now = std::time(nullptr);
        std::tm local{};
#ifdef _WIN32
        localtime_s(&local, &now);
#else
        localtime_r(&now, &local);
#endif
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S ", &local);
        out_ << stamp << line << '\n';
        out_.flush();
    }

private:
    std::ofstream out_;
};

// The -nui.zip unpacks a prisonmp_nui folder into the package root, the
// folder that holds the launcher and proxy/.
fs::path BundledNui(const fs::path& bundledProxy) {
    fs::path root = bundledProxy.parent_path();
    if (root.filename() == "proxy") {
        root = root.parent_path();
    }
    return root / "prisonmp_nui";
}

std::string FileSha256(const fs::path& path) {
    std::error_code error;
    if (!fs::is_regular_file(path, error)) {
        return {};
    }
    std::ifstream in(path, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return Sha256Hex(bytes.data(), bytes.size());
}

bool HasGameExe(const fs::path& dir) {
    std::error_code error;
    return !dir.empty() && fs::is_regular_file(dir / kGameExeName, error);
}

const char* ProxyActionName(ProxyAction action) {
    switch (action) {
    case ProxyAction::UpToDate:
        return "up-to-date";
    case ProxyAction::Install:
        return "install";
    case ProxyAction::Update:
        return "update";
    case ProxyAction::UnknownDll:
        break;
    }
    return "unknown-dll";
}

struct Session {
    Platform& platform;
    Log log;
    bool dryRun = false;
    // No windows: the caller reads the exit code and the log.
    bool quiet = false;

    int Fail(const std::string& message) {
        log("event=launcher-error message=%s", message.c_str());
        if (!dryRun && !quiet) {
            platform.ShowError(message);
        }
        return 1;
    }

    // Without its proxy the launcher can do nothing: say what happened and
    // offer the installer, which puts the file back.
    int FailNoProxy() {
        log("event=launcher-error message=%s", kNoProxyText);
        if (!dryRun && !quiet) {
            platform.OfferDownload(kNoProxyText, kDownloadUrl);
        }
        return 1;
    }

    // The server and this launcher are not the same version.
    int FailVersion(const ServerInfo& info) {
        const VersionSide server{info.protocolVersion, info.buildId, info.release};
        const VersionSide player{kProtocolVersion, kBuildId, kVersion};
        const std::string message = VersionMismatchText(server, player, kDownloadUrl);
        log("event=launcher-error message=%s", message.c_str());
        if (!dryRun && !quiet) {
            if (ServerIsNewer(server, player)) {
                platform.OfferDownload(message, kDownloadUrl);
            } else {
                platform.ShowError(message);
            }
        }
        return 1;
    }

    fs::path SettingsPath() { return platform.DataDir() / "launcher.ini"; }

    // Looks for a newer release and offers it. True when its installer was
    // started: the launcher ends then, so its files can be replaced, and the
    // installer starts the new launcher, which goes on with joinLink or,
    // without one, opens the server list. Whatever goes wrong on the way, the
    // player carries on with the version they have.
    bool OfferUpdate(const std::string& joinLink = {}) {
        if (dryRun || quiet) {
            return false;
        }
        std::string package = PackageKindOf(platform.BundledProxy());
        std::string base = kProjectUrl;
        if (const std::string other = platform.UpdateBase(); IsLoopbackUpdateBase(other)) {
            // A build that is no package is tried as an installed copy.
            base = other;
            if (package.empty()) {
                package = "installer";
            }
        }
        if (package.empty()) {
            return false;
        }
        const std::string release = ReleaseFromLatestLocation(platform.RedirectOf(base + "/releases/latest"));
        if (release.empty() || !NewerRelease(release, kVersion)) {
            log("event=update-check newest=%s", release.empty() ? "unknown" : release.c_str());
            if (!release.empty()) {
                // The installer of the update that made this version.
                std::error_code gone;
                fs::remove_all(platform.DataDir() / "update", gone);
            }
            return false;
        }
        const fs::path later = platform.DataDir() / "update-later.txt";
        std::string remembered;
        {
            std::ifstream in(later, std::ios::binary);
            remembered.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        if (UpdatePutOffToday(remembered, release, platform.Today())) {
            log("event=update-check newest=%s asked=today", release.c_str());
            return false;
        }
        const auto putOff = [&] {
            std::ofstream out(later, std::ios::binary | std::ios::trunc);
            out << WriteUpdateLater(release, platform.Today());
        };
        const std::string head = "PrisonMP " + release + " is out. You have " + kVersion + ".\n\n";
        const std::string page = base + "/releases/latest";
        if (package != "installer") {
            log("event=update-offered newest=%s how=page", release.c_str());
            platform.OfferDownload(head + "Get the new zip from the download page and unpack it over this folder.", page);
            putOff();
            return false;
        }
        const std::string carryOn = CarryOnLink(joinLink);
        if (!platform.AskYesNo(head + "Update now? It downloads and installs the new version, which takes about a "
                                      "minute, and then " +
                               (carryOn.empty() ? "opens the server list." : "joins the server you picked.") +
                               "\n\nNo keeps the version you have and asks again tomorrow.")) {
            log("event=update-offered newest=%s answer=later", release.c_str());
            putOff();
            return false;
        }
        const std::string file = InstallerFileName(release);
        const fs::path target = platform.DataDir() / "update" / file;
        std::error_code ignored;
        fs::create_directories(target.parent_path(), ignored);
        std::string sums;
        std::string hash;
        std::string error;
        std::string wanted;
        if (!platform.FetchText(ReleaseFileUrl(base, release, "SHA256SUMS"), 64 * 1024, sums) ||
            (wanted = ChecksumFor(sums, file)).empty()) {
            error = "the release's checksums could not be read";
        } else if (!platform.Download("Downloading PrisonMP " + release, ReleaseFileUrl(base, release, file), target,
                                      1024ull * 1024 * 1024, hash, error)) {
            if (error.empty()) {
                log("event=update-cancelled newest=%s", release.c_str());
                fs::remove(target, ignored);
                return false;
            }
        } else if (hash != wanted) {
            error = "the download does not match the release's checksum";
        } else if (!platform.StartInstaller(target, carryOn)) {
            error = "the installer did not start";
        }
        if (!error.empty()) {
            log("event=update-failed newest=%s error=%s", release.c_str(), error.c_str());
            fs::remove(target, ignored);
            platform.OfferDownload("The update could not be installed: " + error + ". You can get PrisonMP " + release +
                                       " from the download page, or carry on with the version you have.",
                                   page);
            return false;
        }
        log("event=update-started newest=%s file=%s", release.c_str(), target.u8string().c_str());
        return true;
    }

    // Links that another copy opens are not this one's to remove.
    void UnregisterLinks() {
        if (const OtherLauncher other = platform.LinkOwner(); !other.path.empty()) {
            log("event=links-kept path=%s", other.path.u8string().c_str());
            return;
        }
        platform.UnregisterProtocol();
        log("event=protocol-unregistered");
    }

    SteamAccount PlayerAccount() {
        for (const auto& file : platform.SteamLoginUserFiles()) {
            std::ifstream in(file);
            if (!in) {
                continue;
            }
            std::stringstream text;
            text << in.rdbuf();
            if (SteamAccount account = ParseSteamAccount(text.str()); !account.name.empty()) {
                return account;
            }
        }
        return {};
    }

    std::string SettingsText() {
        std::ifstream settings(SettingsPath());
        return std::string((std::istreambuf_iterator<char>(settings)), std::istreambuf_iterator<char>());
    }

    bool SaveSettings(const fs::path& dir, const std::string& name) {
        std::error_code error;
        fs::create_directories(platform.DataDir(), error);
        std::ofstream settings(SettingsPath(), std::ios::trunc);
        settings << WriteSettings(dir, name);
        settings.close();
        return settings.good();
    }

    void SaveGameDir(const fs::path& dir) { SaveSettings(dir, SavedName()); }

    std::string SavedName() { return ReadSettingsPlayerName(SettingsText()); }

    bool SaveName(const std::string& name) {
        const bool saved = SaveSettings(ReadSettingsGameDir(SettingsText()).value_or(fs::path()), name);
        log("event=name-saved picked=%d ok=%d", name.empty() ? 0 : 1, saved ? 1 : 0);
        return saved;
    }

    // The name to play as: the one the player picked, else their Steam name.
    // A link can bring another one. It only counts once the player says yes,
    // because anyone can make a link.
    std::string PlayerName(const JoinTarget& target, const std::string& steamName) {
        const std::string saved = SavedName();
        if (target.nameRefused) {
            log("event=link-name-refused");
        }
        if (!target.playerName.empty() && target.playerName != saved) {
            const std::string current = saved.empty() ? steamName : saved;
            const bool accepted =
                !quiet && platform.AskYesNo("Play as " + target.playerName + "?\n\nEveryone on a server sees this name. "
                                            "PrisonMP remembers it for the next time." +
                                            (current.empty() ? "" : "\n\nNo keeps your name: " + current));
            log("event=link-name accepted=%d", accepted ? 1 : 0);
            if (accepted) {
                SaveName(target.playerName);
                return target.playerName;
            }
        }
        return saved.empty() ? steamName : saved;
    }

    int ChangeName() {
        const std::string steamName = PlayerAccount().name;
        const std::string prompt = "Your name in the game. Everyone on a server sees it.\n" +
                                   (steamName.empty() ? "Leave it empty to play without one."
                                                      : "Leave it empty to use your Steam name, " + steamName + ".");
        std::string name = SavedName();
        std::string problem;
        for (;;) {
            if (!platform.PromptName(prompt + (problem.empty() ? "" : "\n\n" + problem), name)) {
                return 0;
            }
            const size_t first = name.find_first_not_of(' ');
            name = first == std::string::npos ? "" : name.substr(first, name.find_last_not_of(' ') - first + 1);
            const PlayerNameProblem check = name.empty() ? PlayerNameProblem::None : CheckPlayerName(name);
            if (check == PlayerNameProblem::None) {
                return SaveName(name) ? 0 : Fail("Could not save your name in " + SettingsPath().u8string() + ".");
            }
            problem = PlayerNameProblemText(check);
        }
    }

    fs::path DetectGameDir() {
        const auto saved = ReadSettingsGameDir(SettingsText());
        if (saved && HasGameExe(*saved)) {
            return *saved;
        }
        for (const auto& candidate : platform.GameDirCandidates()) {
            if (HasGameExe(candidate)) {
                return candidate;
            }
        }
        return {};
    }

    int Join(const JoinTarget& target, fs::path gameDir, const std::string& link = {}) {
        log("event=join-start server=%s:%u dry-run=%d", target.host.c_str(), target.port, dryRun ? 1 : 0);
        if (OfferUpdate(link)) {
            return 0;
        }
        const std::string address = target.host + ":" + std::to_string(target.port);
        ServerInfo info;
        uint32_t rtt = 0;
        std::string error;
        if (!QueryServerInfo(target.host, target.port, 3000, info, rtt, error)) {
            return Fail("The server " + address + " did not answer. " + error);
        }
        log("event=server-info players=%u max=%u password=%u protocol=%u build=%u release=%s rtt-ms=%u", info.players,
            info.maxPlayers, (info.flags & kServerInfoPassword) ? 1u : 0u, info.protocolVersion, info.buildId,
            info.release.empty() ? "unknown" : info.release.c_str(), rtt);
        if (info.protocolVersion != kProtocolVersion || info.buildId != kBuildId) {
            return FailVersion(info);
        }
        if (info.players >= info.maxPlayers) {
            return Fail("The server " + info.name + " is full.");
        }
        if (gameDir.empty()) {
            gameDir = DetectGameDir();
        }
        if (gameDir.empty() && !dryRun) {
            gameDir = platform.PromptGameDir();
        }
        if (gameDir.empty()) {
            log("event=join-cancelled reason=no-game-dir");
            return 1;
        }
        if (!HasGameExe(gameDir)) {
            return Fail("Prison Architect64.exe is not in " + gameDir.u8string() + ".");
        }
        if (!platform.SupportedGame(gameDir / kGameExeName)) {
            return Fail("This Prison Architect build is not the one PrisonMP supports. Update the game and "
                        "PrisonMP to their latest versions. On Linux, run the Windows version through Proton.");
        }
        log("event=game-dir path=%s", gameDir.u8string().c_str());
        // Only now, so that nobody closes a game for a server that would not
        // have taken them.
        if (!dryRun && platform.GameRunning()) {
            const auto result = quiet ? Platform::CloseGameResult::Unavailable
                                      : platform.OfferToCloseGame(
                                            "Prison Architect is already running.\n\nClose it and join " + info.name +
                                            "? Anything not saved in it is lost.");
            if (result == Platform::CloseGameResult::Declined) {
                log("event=join-cancelled reason=game-running");
                return 1;
            }
            if (result != Platform::CloseGameResult::Closed) {
                return Fail("Prison Architect is already running. Close it, then press Join again.");
            }
            log("event=game-closed");
        }
        if (dryRun) {
            const ProxyAction action =
                PlanProxyInstall(FileSha256(gameDir / "pops_api.dll"), FileSha256(gameDir / "pops_api_original.dll"),
                                 FileSha256(platform.BundledProxy()));
            log("event=dry-run would=start-game proxy=%s", ProxyActionName(action));
            return action == ProxyAction::UnknownDll ? 1 : 0;
        }
        SaveGameDir(gameDir);
        const SteamAccount account = PlayerAccount();
        const std::string name = PlayerName(target, account.name);
        std::string password;
        if ((info.flags & kServerInfoPassword) && !platform.PromptPassword(info.name, password)) {
            log("event=join-cancelled reason=password");
            return 1;
        }
        const fs::path bundled = platform.BundledProxy();
        if (bundled.empty()) {
            return FailNoProxy();
        }
        if (const std::string problem = EnsureProxy(gameDir, bundled); !problem.empty()) {
            return Fail(problem);
        }
        log("event=proxy-ready hash=%.8s", FileSha256(gameDir / "pops_api.dll").c_str());
        std::string nuiError;
        const std::string nui = EnsureNui(BundledNui(bundled), platform.DataDir() / "nui", nuiError);
        log("event=nui state=%s error=%s", nui.c_str(), nuiError.empty() ? "none" : nuiError.c_str());
        log("event=player-name found=%d picked=%d steam-id=%d", name.empty() ? 0 : 1, SavedName().empty() ? 0 : 1,
            account.steamId.empty() ? 0 : 1);
        const std::string package = PackageKindOf(bundled);
        auto arguments = GameArguments(target, password, name, account.steamId, package);
        std::fill(password.begin(), password.end(), '\0');
        const bool started = platform.LaunchGame(gameDir, arguments, error);
        for (auto& argument : arguments) {
            std::fill(argument.begin(), argument.end(), '\0');
        }
        if (!started) {
            return Fail("Could not start Prison Architect. " + error);
        }
        log("event=game-launched");
        return 0;
    }
};

}

uint64_t Platform::Today() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::hours>(std::chrono::system_clock::now().time_since_epoch()).count() / 24);
}

bool Platform::SupportedGame(const fs::path& exe) {
    return EqualsIgnoreCase(FileSha256(exe), kExpectedGameSha256);
}

std::string EnsureProxy(const fs::path& gameDir, const fs::path& bundled) {
    const fs::path installed = gameDir / "pops_api.dll";
    const fs::path backup = gameDir / "pops_api_original.dll";
    const std::string bundledHash = FileSha256(bundled);
    if (bundledHash.empty()) {
        return kNoProxyText;
    }
    std::error_code error;
    switch (PlanProxyInstall(FileSha256(installed), FileSha256(backup), bundledHash)) {
    case ProxyAction::UpToDate:
        return {};
    case ProxyAction::UnknownDll:
        return "pops_api.dll in the game folder is not the stock file and there is no backup of it. Verify the "
               "game files in Steam, then join again.";
    case ProxyAction::Install:
        if (!fs::copy_file(installed, backup, fs::copy_options::none, error)) {
            return "Could not back up the stock pops_api.dll: " + error.message();
        }
        [[fallthrough]];
    case ProxyAction::Update:
        if (!fs::copy_file(bundled, installed, fs::copy_options::overwrite_existing, error)) {
            return "Could not install the PrisonMP proxy: " + error.message();
        }
        return {};
    }
    return "Unexpected proxy state.";
}

std::string EnsureNui(const fs::path& bundled, const fs::path& target, std::string& error) {
    std::error_code ec;
    const fs::path exe = "prisonmp_nui.exe";
    if (!fs::is_regular_file(bundled / exe, ec)) {
        return fs::is_regular_file(target / exe, ec) ? "earlier" : "absent";
    }
    const auto libcefSize = [&ec](const fs::path& dir) {
        const auto size = fs::file_size(dir / "libcef.dll", ec);
        return ec ? static_cast<std::uintmax_t>(0) : size;
    };
    if (FileSha256(bundled / exe) == FileSha256(target / exe) && libcefSize(bundled) == libcefSize(target)) {
        return "up-to-date";
    }
    fs::remove_all(target, ec);
    if (!ec) {
        fs::create_directories(target, ec);
    }
    if (!ec) {
        fs::copy(bundled, target, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    }
    if (ec) {
        error = ec.message();
        fs::remove_all(target, ec);
        return "failed";
    }
    return "installed";
}

std::string RestoreStock(const fs::path& gameDir) {
    const fs::path backup = gameDir / "pops_api_original.dll";
    if (FileSha256(backup) != kStockPopsSha256) {
        return {};
    }
    std::error_code error;
    if (!fs::copy_file(backup, gameDir / "pops_api.dll", fs::copy_options::overwrite_existing, error) ||
        !fs::remove(backup, error)) {
        return "Could not restore the stock pops_api.dll: " + error.message();
    }
    return {};
}

std::string RestorePlayerMods(const fs::path& modsDir) {
    std::string error;
    if (!modsDir.empty() && !RestoreModFolders(modsDir, error)) {
        return "Could not put your own mods back in " + modsDir.u8string() + ": " + error;
    }
    return {};
}

int RunLauncher(Platform& platform, const std::vector<std::string>& args) {
    Session session{platform, Log(platform.DataDir())};
    session.log("event=launcher-start version=%s protocol=%u", kVersion, static_cast<unsigned>(kProtocolVersion));
    for (const auto& arg : args) {
        session.dryRun = session.dryRun || arg == "--dry-run";
        session.quiet = session.quiet || arg == "--quiet";
    }
    fs::path gameDir;
    std::string uri;
    bool registerOnly = args.empty();
    bool unregister = false;
    bool uninstall = false;
    bool changeName = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (!uri.empty()) {
            // A link comes last. Whatever follows it was in the link, behind a
            // quote that ended the argument.
            return session.Fail("That join link is not valid.");
        } else if (args[i] == "--dry-run" || args[i] == "--quiet") {
            continue;
        } else if (args[i] == "--game-running") {
            return platform.GameRunning() ? 2 : 0;
        } else if (args[i] == "--register") {
            registerOnly = true;
        } else if (args[i] == "--unregister") {
            unregister = true;
        } else if (args[i] == "--uninstall") {
            uninstall = true;
        } else if (args[i] == "--name") {
            changeName = true;
        } else if (args[i] == "--game-dir" && i + 1 < args.size()) {
            gameDir = fs::u8path(args[++i]);
        } else if (args[i].rfind("prisonmp:", 0) == 0) {
            uri = args[i];
        } else {
            return session.Fail("Unknown launcher argument.");
        }
    }
    if (!gameDir.empty()) {
        if (!HasGameExe(gameDir)) {
            return session.Fail("Prison Architect64.exe is not in " + gameDir.u8string() + ".");
        }
        if (!session.dryRun) {
            session.SaveGameDir(gameDir);
        }
    }
    if (session.dryRun && uri.empty()) {
        session.log("event=dry-run would=%s", uninstall    ? "uninstall"
                                                 : unregister ? "unregister"
                                                 : changeName ? "change-name"
                                                              : "register");
        return 0;
    }
    if (uninstall) {
        session.UnregisterLinks();
        const fs::path dir = gameDir.empty() ? session.DetectGameDir() : gameDir;
        if (!dir.empty()) {
            if (const std::string problem = RestoreStock(dir); !problem.empty()) {
                return session.Fail(problem);
            }
            session.log("event=stock-restored path=%s", dir.u8string().c_str());
            std::error_code error;
            if (!fs::remove(dir / "prisonmp.ini", error) && error) {
                return session.Fail("Could not remove prisonmp.ini from the game folder: " + error.message());
            }
        }
        if (platform.GameRunning()) {
            session.log("event=mods-restore-skipped reason=game-running");
        } else {
            if (const std::string problem = RestorePlayerMods(platform.GameModsDir()); !problem.empty()) {
                return session.Fail(problem);
            }
            session.log("event=mods-restored path=%s", platform.GameModsDir().u8string().c_str());
        }
        for (const char* folder : {"nui", "nui-cache", "nui-files"}) {
            std::error_code error;
            fs::remove_all(platform.DataDir() / folder, error);
        }
        session.log("event=nui-removed");
        if (!session.quiet) {
            platform.ShowInfo("PrisonMP is removed: the stock game files are back and prisonmp:// links are off.");
        }
        return 0;
    }
    if (unregister) {
        session.UnregisterLinks();
        return 0;
    }
    if (changeName) {
        return session.ChangeName();
    }
    if (!uri.empty()) {
        const auto target = ParseJoinUri(uri);
        if (!target) {
            return session.Fail("That join link is not a valid prisonmp://HOST:PORT address.");
        }
        if (enet_initialize() != 0) {
            return session.Fail("Network startup failed.");
        }
        const int status = session.Join(*target, gameDir, uri);
        enet_deinitialize();
        return status;
    }
    if (registerOnly) {
        // The desktop and Start menu entries of the installer start it like this.
        const bool openList = args.empty() && PackageKindOf(platform.BundledProxy()) == "installer";
        if (const OtherLauncher other = platform.LinkOwner(); NewerRelease(other.release, kVersion)) {
            session.log("event=links-kept release=%s path=%s", other.release.c_str(), other.path.u8string().c_str());
            // Somebody started an old copy by hand. The newer one goes on
            // from here: it looks for an update and opens the server list.
            // An old copy that only said "a newer one is here" and stopped
            // left its player without either.
            if (!session.quiet && platform.StartLauncher(other.path)) {
                session.log("event=newer-launcher-started release=%s", other.release.c_str());
                return 0;
            }
            if (openList) {
                platform.OpenUrl(kServerListUrl);
            } else if (!session.quiet) {
                platform.ShowInfo("This is an older PrisonMP, " + std::string(kVersion) + ". PrisonMP " + other.release +
                                  " is on this PC too and opens the join links:\n\n" + other.path.u8string());
            }
            return 0;
        }
        const bool ok = platform.RegisterProtocol();
        session.log("event=protocol-registered ok=%d", ok ? 1 : 0);
        if (!ok) {
            return session.Fail("Could not register prisonmp:// links for this user.");
        }
        const fs::path bundled = platform.BundledProxy();
        if (bundled.empty() && !session.quiet) {
            // "Ready" would be wrong, and so would a word about HTML pages.
            return session.FailNoProxy();
        }
        std::string nuiError;
        const std::string nui =
            bundled.empty() ? "absent" : EnsureNui(BundledNui(bundled), platform.DataDir() / "nui", nuiError);
        session.log("event=nui state=%s error=%s", nui.c_str(), nuiError.empty() ? "none" : nuiError.c_str());
        const bool nuiOn = nui == "installed" || nui == "up-to-date" || nui == "earlier";
        if (openList && session.OfferUpdate()) {
            return 0;
        }
        if (openList) {
            session.log("event=server-list-opened");
            platform.OpenUrl(kServerListUrl);
        } else if (!session.quiet) {
            const std::string picked = session.SavedName();
            const std::string name = picked.empty() ? session.PlayerAccount().name : picked;
            platform.ShowInfo(std::string("PrisonMP ") + kVersion + " is ready. Pick a server on hub.prison.mp and press Join.\n\n" +
                              (name.empty() ? "" : "Your name in the game: " + name + (picked.empty() ? " (from Steam)" : "") +
                                                       ". Pick another one on hub.prison.mp or with " + kChangeName + ".\n\n") +
                              (nuiOn             ? std::string("HTML pages (NUI) are on.")
                               : nui == "failed" ? "HTML pages (NUI) could not be set up (" + nuiError +
                                                       "). Close Prison Architect and run the launcher again."
                                                 : std::string("HTML pages (NUI) are off. Servers that use them need "
                                                               "the PrisonMP NUI download: unpack its prisonmp_nui "
                                                               "folder next to this launcher, then run the launcher "
                                                               "again.")));
        }
    }
    return 0;
}

}
