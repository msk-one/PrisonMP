#include "launcher_app.h"
#include "launcher_core.h"
#include "prisonmp/protocol.h"
#include "prisonmp/server_query.h"
#include "prisonmp/version.h"
#include "prisonmp/version_notice.h"

#include "test_support.h"

#include <enet/enet.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

class RecordingPlatform : public prisonmp::launcher::Platform {
public:
    explicit RecordingPlatform(fs::path base) : base_(std::move(base)) {}
    void ShowError(const std::string& message) override { errors.push_back(message); }
    void ShowInfo(const std::string& message) override { infos.push_back(message); }
    void OfferDownload(const std::string& message, const std::string& url) override {
        offers.push_back(message);
        offeredUrl = url;
    }
    bool PromptPassword(const std::string&, std::string&) override { return false; }
    bool PromptName(const std::string& message, std::string& name) override {
        namePrompts.push_back(message);
        shownNames.push_back(name);
        if (typedNames.empty()) {
            return false;
        }
        name = typedNames.front();
        typedNames.erase(typedNames.begin());
        return true;
    }
    bool AskYesNo(const std::string& question) override {
        questions.push_back(question);
        return answer;
    }
    fs::path PromptGameDir() override { return {}; }
    std::vector<fs::path> GameDirCandidates() override { return {}; }
    std::vector<fs::path> SteamLoginUserFiles() override { return {base_ / "loginusers.vdf"}; }
    bool GameRunning() override { return running; }
    CloseGameResult OfferToCloseGame(const std::string& message) override {
        closeOffers.push_back(message);
        return closeResult;
    }
    bool LaunchGame(const fs::path&, const std::vector<std::string>&, std::string&) override {
        ++launches;
        return false;
    }
    bool RegisterProtocol() override {
        ++changes;
        return true;
    }
    void UnregisterProtocol() override { ++changes; }
    fs::path DataDir() override { return base_; }
    fs::path BundledProxy() override { return bundled; }
    bool SupportedGame(const fs::path&) override { return true; }
    prisonmp::launcher::OtherLauncher LinkOwner() override { return other; }
    bool StartLauncher(const fs::path& launcher) override {
        if (startsOther) {
            started.push_back(launcher);
        }
        return startsOther;
    }
    void OpenUrl(const std::string& url) override { opened.push_back(url); }

    prisonmp::launcher::OtherLauncher other;
    bool startsOther = false;
    std::vector<fs::path> started;
    std::vector<std::string> opened;
    fs::path bundled;
    int changes = 0;
    bool running = false;
    CloseGameResult closeResult = CloseGameResult::Unavailable;
    std::vector<std::string> closeOffers;
    int launches = 0;

    std::vector<std::string> errors;
    std::vector<std::string> infos;
    std::vector<std::string> offers;
    std::string offeredUrl;
    std::vector<std::string> questions;
    bool answer = true;
    std::vector<std::string> namePrompts;
    std::vector<std::string> shownNames;
    std::vector<std::string> typedNames;

private:
    fs::path base_;
};

// Answers server queries on a free loopback port until it goes away.
class FakeServer {
public:
    using Answer = std::function<std::vector<uint8_t>(const uint8_t* data, size_t size)>;

    explicit FakeServer(Answer answer) : answer_(std::move(answer)) {
        Check(enet_initialize() == 0);
        socket_ = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
        ENetAddress address{};
        Check(enet_address_set_host(&address, "127.0.0.1") == 0);
        Check(socket_ != ENET_SOCKET_NULL && enet_socket_bind(socket_, &address) == 0);
        Check(enet_socket_get_address(socket_, &address) == 0);
        port = address.port;
        thread_ = std::thread([this] { Run(); });
    }

    ~FakeServer() {
        stop_ = true;
        thread_.join();
        enet_socket_destroy(socket_);
        enet_deinitialize();
    }

    uint16_t port = 0;

private:
    void Run() {
        while (!stop_) {
            enet_uint32 condition = ENET_SOCKET_WAIT_RECEIVE;
            if (enet_socket_wait(socket_, &condition, 20) != 0 || !(condition & ENET_SOCKET_WAIT_RECEIVE)) {
                continue;
            }
            uint8_t data[512];
            ENetBuffer in;
            in.data = data;
            in.dataLength = sizeof(data);
            ENetAddress from{};
            const int received = enet_socket_receive(socket_, &from, &in, 1);
            std::vector<uint8_t> reply =
                received > 0 ? answer_(data, static_cast<size_t>(received)) : std::vector<uint8_t>();
            if (!reply.empty()) {
                ENetBuffer out;
                out.data = reply.data();
                out.dataLength = reply.size();
                enet_socket_send(socket_, &from, &out, 1);
            }
        }
    }

    Answer answer_;
    ENetSocket socket_ = ENET_SOCKET_NULL;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

prisonmp::ServerInfo Info(uint16_t protocol, const std::string& release) {
    prisonmp::ServerInfo info;
    info.protocolVersion = protocol;
    info.buildId = prisonmp::kBuildId;
    info.maxPlayers = 8;
    info.name = "Yard";
    info.release = release;
    return info;
}

std::vector<uint8_t> AnswerStatus(prisonmp::ServerInfo info, const uint8_t* data, size_t size) {
    if (!prisonmp::DecodeServerStatusQuery(data, size, info.challenge, info.token)) {
        return {};
    }
    return prisonmp::EncodeServerStatus(info);
}

std::vector<uint8_t> AnswerFirstFormat(prisonmp::ServerInfo info, const uint8_t* data, size_t size) {
    uint32_t challenge = 0;
    if (!prisonmp::DecodeServerQuery(data, size, challenge)) {
        return {};
    }
    info.challenge = challenge;
    return prisonmp::EncodeServerInfo(info);
}

int Join(RecordingPlatform& platform, const FakeServer& server) {
    return prisonmp::launcher::RunLauncher(platform, {"prisonmp://127.0.0.1:" + std::to_string(server.port)});
}

} // namespace

PRISONMP_TEST(launcher_offers_the_download_when_the_server_is_newer) {
    const fs::path base = fs::temp_directory_path() / "prisonmp-launcher-newer";
    RecordingPlatform platform(base);
    FakeServer server([](const uint8_t* data, size_t size) {
        return AnswerStatus(Info(prisonmp::kProtocolVersion + 1, "9.9.9"), data, size);
    });
    Check(Join(platform, server) == 1);
    Check(platform.errors.empty() && platform.offers.size() == 1);
    Check(platform.offers[0].find("This server runs PrisonMP 9.9.9") == 0);
    Check(platform.offers[0].find(prisonmp::kDownloadUrl) != std::string::npos);
    Check(platform.offeredUrl == prisonmp::kDownloadUrl);
    std::error_code ec;
    fs::remove_all(base, ec);
}

// A 0.1.x server does not answer the second query format, only the first.
PRISONMP_TEST(launcher_names_an_older_server_and_what_to_do) {
    const fs::path base = fs::temp_directory_path() / "prisonmp-launcher-older";
    RecordingPlatform platform(base);
    FakeServer server([](const uint8_t* data, size_t size) { return AnswerFirstFormat(Info(13, ""), data, size); });
    Check(Join(platform, server) == 1);
    Check(platform.offers.empty() && platform.errors.size() == 1);
    Check(platform.errors[0].find("This server runs PrisonMP 0.1.x") == 0);
    Check(platform.errors[0].find("Its owner has to update it") != std::string::npos);
    Check(platform.errors[0].find(prisonmp::kDownloadUrl) != std::string::npos);
    std::error_code ec;
    fs::remove_all(base, ec);
}

// The same version gets past the check, to the search for the game.
PRISONMP_TEST(launcher_accepts_a_server_of_its_own_version) {
    const fs::path base = fs::temp_directory_path() / "prisonmp-launcher-same";
    RecordingPlatform platform(base);
    FakeServer server([](const uint8_t* data, size_t size) {
        return AnswerStatus(Info(prisonmp::kProtocolVersion, prisonmp::kVersion), data, size);
    });
    Check(Join(platform, server) == 1);
    Check(platform.offers.empty() && platform.errors.empty());
    std::ifstream in(base / "logs" / "launcher.log");
    const std::string log((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Check(log.find(std::string("release=") + prisonmp::kVersion + " rtt-ms=") != std::string::npos);
    Check(log.find("event=join-cancelled reason=no-game-dir") != std::string::npos);
    in.close();
    std::error_code ec;
    fs::remove_all(base, ec);
}

// --dry-run reports what a run would do and leaves the game folder, the links
// and the launcher's settings alone.
PRISONMP_TEST(launcher_dry_run_changes_nothing) {
    const fs::path base = fs::temp_directory_path() / "prisonmp-launcher-dry-run";
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path game = base / "game";
    fs::create_directories(game);
    fs::create_directories(base / "package" / "proxy");
    fs::create_directories(base / "package" / "prisonmp_nui");
    const auto write = [](const fs::path& path, const char* text) { std::ofstream(path, std::ios::binary) << text; };
    const auto read = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    write(game / "Prison Architect64.exe", "game");
    write(game / "pops_api.dll", "other");
    write(game / "prisonmp.ini", "mode=off\n");
    write(base / "package" / "proxy" / "pops_api.dll", "proxy");
    write(base / "package" / "prisonmp_nui" / "prisonmp_nui.exe", "host");

    RecordingPlatform platform(base / "data");
    platform.bundled = base / "package" / "proxy" / "pops_api.dll";
    FakeServer server([](const uint8_t* data, size_t size) {
        return AnswerStatus(Info(prisonmp::kProtocolVersion, prisonmp::kVersion), data, size);
    });
    const std::string link = "prisonmp://127.0.0.1:" + std::to_string(server.port);
    // The DLL here is neither the stock one nor backed up, which a real run
    // refuses, so the dry run fails as well.
    Check(prisonmp::launcher::RunLauncher(platform, {"--dry-run", "--game-dir", game.u8string(), link}) == 1);
    for (const std::vector<std::string>& args :
         {std::vector<std::string>{"--dry-run"}, std::vector<std::string>{"--dry-run", "--register"},
          std::vector<std::string>{"--dry-run", "--unregister"},
          std::vector<std::string>{"--dry-run", "--uninstall", "--game-dir", game.u8string()}}) {
        Check(prisonmp::launcher::RunLauncher(platform, args) == 0);
    }
    Check(read(game / "pops_api.dll") == "other" && fs::exists(game / "prisonmp.ini"));
    Check(!fs::exists(game / "pops_api_original.dll"));
    Check(platform.changes == 0 && platform.errors.empty());
    Check(!fs::exists(base / "data" / "nui") && !fs::exists(base / "data" / "launcher.ini"));
    const std::string log = read(base / "data" / "logs" / "launcher.log");
    Check(log.find("event=dry-run would=start-game proxy=unknown-dll") != std::string::npos);
    Check(log.find("event=dry-run would=register") != std::string::npos);
    Check(log.find("event=dry-run would=uninstall") != std::string::npos);
    fs::remove_all(base, ec);
}

PRISONMP_TEST(launcher_compares_releases) {
    using prisonmp::launcher::NewerRelease;
    Check(NewerRelease("0.2.1", "0.2.0") && NewerRelease("0.10.0", "0.9.9") && NewerRelease("1.0", "0.99.99"));
    Check(!NewerRelease("0.2.0", "0.2.0") && !NewerRelease("0.2.0", "0.2.1") && !NewerRelease("", "0.2.1"));
    Check(!NewerRelease("x", "0.2.1") && !NewerRelease("99999999999999999999.0.0", "0.2.1"));
}

// An old copy that somebody starts must not get the join links back.
PRISONMP_TEST(launcher_leaves_the_links_of_a_newer_copy_alone) {
    const fs::path base = fs::temp_directory_path() / "prisonmp-launcher-links";
    std::error_code ec;
    fs::remove_all(base, ec);
    RecordingPlatform platform(base);

    platform.other = {"C:/other/PrisonMP Launcher.exe", "999.0.0"};
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(prisonmp::launcher::RunLauncher(platform, {"--register", "--quiet"}) == 0);
    Check(platform.changes == 0 && platform.infos.size() == 1);
    Check(platform.infos[0].find("PrisonMP 999.0.0") != std::string::npos);
    // Where it can, the old copy starts the newer one instead of only naming
    // it: that one asks about updates and opens the server list. Not when
    // an installer or a script runs the old copy quietly.
    platform.startsOther = true;
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.started.size() == 1 && platform.started[0] == fs::path("C:/other/PrisonMP Launcher.exe"));
    Check(platform.infos.size() == 1 && platform.opened.empty() && platform.changes == 0);
    Check(prisonmp::launcher::RunLauncher(platform, {"--register", "--quiet"}) == 0);
    Check(platform.started.size() == 1);
    platform.startsOther = false;

    // An older one, or one that did not say what it is, gives way.
    for (const char* release : {"0.0.1", "", prisonmp::kVersion}) {
        platform.changes = 0;
        platform.other.release = release;
        Check(prisonmp::launcher::RunLauncher(platform, {"--register", "--quiet"}) == 0);
        Check(platform.changes == 1);
    }

    // Taking this copy out does not break another one's links.
    platform.changes = 0;
    Check(prisonmp::launcher::RunLauncher(platform, {"--unregister"}) == 0);
    Check(prisonmp::launcher::RunLauncher(platform, {"--uninstall", "--quiet"}) == 0);
    Check(platform.changes == 0);
    platform.other = {};
    Check(prisonmp::launcher::RunLauncher(platform, {"--unregister"}) == 0);
    Check(platform.changes == 1);
    fs::remove_all(base, ec);
}

// What the PrisonMP entry on the desktop and in the Start menu does.
PRISONMP_TEST(launcher_from_the_installer_opens_the_server_list) {
    const fs::path base = fs::temp_directory_path() / "prisonmp-launcher-open";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "app" / "proxy");
    std::ofstream(base / "app" / "version.txt") << prisonmp::kVersion;
    std::ofstream(base / "app" / "proxy" / "pops_api.dll") << "proxy";
    RecordingPlatform platform(base / "data");
    platform.bundled = base / "app" / "proxy" / "pops_api.dll";

    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.opened.empty() && platform.infos.size() == 1 && platform.changes == 1);

    std::ofstream(base / "app" / "unins000.exe") << "x";
    Check(prisonmp::launcher::RunLauncher(platform, {"--register", "--quiet"}) == 0);
    Check(platform.opened.empty());
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.opened == std::vector<std::string>{"https://hub.prison.mp/#names"});
    Check(platform.infos.size() == 1 && platform.changes == 3 && platform.errors.empty());
    fs::remove_all(base, ec);
}

// An update that did not finish, or an antivirus, can leave the launcher
// without its proxy. It says so and offers the installer, and says nothing
// about being ready.
PRISONMP_TEST(launcher_without_its_proxy_offers_the_installer) {
    const fs::path base = fs::temp_directory_path() / "prisonmp-launcher-no-proxy";
    std::error_code ec;
    fs::remove_all(base, ec);
    RecordingPlatform platform(base);

    Check(prisonmp::launcher::RunLauncher(platform, {}) == 1);
    Check(platform.infos.empty() && platform.errors.empty() && platform.offers.size() == 1);
    Check(platform.offers[0].find("proxy\\pops_api.dll") != std::string::npos);
    Check(platform.offeredUrl.find("/releases/latest") != std::string::npos);
    // The installer's quiet call still sets up the links and asks nothing.
    Check(prisonmp::launcher::RunLauncher(platform, {"--register", "--quiet"}) == 0);
    Check(platform.offers.size() == 1);
    fs::remove_all(base, ec);
}

PRISONMP_TEST(launcher_tells_installer_and_zip_apart) {
    const fs::path base = fs::temp_directory_path() / "prisonmp-launcher-package";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    Check(prisonmp::launcher::DetectPackage(base).empty());
    std::ofstream(base / "version.txt") << "0.2.0";
    Check(prisonmp::launcher::DetectPackage(base) == "zip");
    std::ofstream(base / "unins000.exe") << "x";
    Check(prisonmp::launcher::DetectPackage(base) == "installer");
    fs::remove_all(base, ec);
}

// A game left open after a failed join: the launcher asks before it closes it,
// and only for a server that would take the player.
PRISONMP_TEST(launcher_closes_a_running_game_only_when_asked) {
    const fs::path base = fs::temp_directory_path() / "prisonmp-launcher-running";
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path game = base / "game";
    fs::create_directories(game);
    std::ofstream(game / prisonmp::launcher::kGameExeName) << "exe";
    FakeServer server([](const uint8_t* data, size_t size) {
        return AnswerStatus(Info(prisonmp::kProtocolVersion, prisonmp::kVersion), data, size);
    });
    const std::vector<std::string> args = {"--game-dir", game.u8string(),
                                           "prisonmp://127.0.0.1:" + std::to_string(server.port)};
    using Result = prisonmp::launcher::Platform::CloseGameResult;

    RecordingPlatform declined(base);
    declined.running = true;
    declined.closeResult = Result::Declined;
    Check(prisonmp::launcher::RunLauncher(declined, args) == 1);
    Check(declined.closeOffers.size() == 1 && declined.closeOffers[0].find("join Yard?") != std::string::npos);
    Check(declined.errors.empty() && declined.launches == 0);

    RecordingPlatform stuck(base);
    stuck.running = true;
    stuck.closeResult = Result::StillRunning;
    Check(prisonmp::launcher::RunLauncher(stuck, args) == 1);
    Check(stuck.errors.size() == 1 && stuck.errors[0].find("already running") != std::string::npos);
    Check(stuck.launches == 0);
    fs::remove_all(base, ec);
}

namespace {

// A folder with a game in it, a Steam account named Corp Laptop and a server
// to join, up to the point where the launcher would install the proxy.
class NameFixture {
public:
    explicit NameFixture(const char* name)
        : base(fs::temp_directory_path() / (std::string("prisonmp-launcher-") + name)), platform(base / "data"),
          server([](const uint8_t* data, size_t size) {
              return AnswerStatus(Info(prisonmp::kProtocolVersion, prisonmp::kVersion), data, size);
          }) {
        std::error_code ec;
        fs::remove_all(base, ec);
        fs::create_directories(base / "game");
        fs::create_directories(base / "data");
        std::ofstream(base / "game" / "Prison Architect64.exe") << "game";
        std::ofstream(base / "data" / "loginusers.vdf")
            << "\"users\" { \"76561190000000001\" { \"PersonaName\" \"Corp Laptop\" \"MostRecent\" \"1\" } }";
    }
    ~NameFixture() {
        std::error_code ec;
        fs::remove_all(base, ec);
    }

    void Join(const std::string& parameters, const std::vector<std::string>& options = {}) {
        std::vector<std::string> args = options;
        args.insert(args.end(), {"--game-dir", (base / "game").u8string(),
                                 "prisonmp://127.0.0.1:" + std::to_string(server.port) + parameters});
        prisonmp::launcher::RunLauncher(platform, args);
    }

    std::string Settings() const {
        std::ifstream in(base / "data" / "launcher.ini", std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    std::string SavedName() const { return prisonmp::launcher::ReadSettingsPlayerName(Settings()); }

    fs::path base;
    RecordingPlatform platform;
    FakeServer server;
};

} // namespace

PRISONMP_TEST(launcher_remembers_a_name_from_a_link) {
    NameFixture run("name-link");
    run.Join("");
    Check(run.platform.questions.empty() && run.SavedName().empty());
    run.Join("/?name=Warden%20Alpha");
    Check(run.platform.questions.size() == 1 && run.SavedName() == "Warden Alpha");
    Check(run.platform.questions[0].find("Play as Warden Alpha?") == 0);
    Check(run.platform.questions[0].find("Corp Laptop") != std::string::npos);
    Check(prisonmp::launcher::ReadSettingsGameDir(run.Settings()) == run.base / "game");
    // The same name again, or none, asks nothing and changes nothing.
    run.Join("/?name=Warden%20Alpha");
    run.Join("");
    Check(run.platform.questions.size() == 1 && run.SavedName() == "Warden Alpha");
    run.Join("/?name=Bravo");
    Check(run.platform.questions.size() == 2 && run.SavedName() == "Bravo");
    Check(run.platform.questions[1].find("No keeps your name: Warden Alpha") != std::string::npos);
}

PRISONMP_TEST(launcher_link_cannot_rename_a_player_who_says_no) {
    NameFixture run("name-no");
    run.Join("/?name=Warden");
    run.platform.answer = false;
    run.Join("/?name=Rude");
    Check(run.platform.questions.size() == 2 && run.SavedName() == "Warden");
    run.platform.answer = true;
    // Nobody can be asked without windows, and a dry run changes nothing.
    run.Join("/?name=Rude", {"--quiet"});
    run.Join("/?name=Rude", {"--dry-run"});
    // A name that is not allowed is not worth a question. The join goes on.
    run.Join("/?name=Server");
    Check(run.platform.questions.size() == 2 && run.SavedName() == "Warden");
    std::ifstream in(run.base / "data" / "logs" / "launcher.log");
    const std::string log((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Check(log.find("event=link-name-refused") != std::string::npos);
}

// The link arrives as "%1", so a quote in it ends the argument.
PRISONMP_TEST(launcher_ignores_options_behind_a_link) {
    NameFixture run("name-options");
    const std::string link = "prisonmp://127.0.0.1:" + std::to_string(run.server.port) + "/?name=Bob";
    for (const std::vector<std::string>& args :
         {std::vector<std::string>{link, "--uninstall"}, std::vector<std::string>{link, "--unregister"},
          std::vector<std::string>{link, "--game-dir", (run.base / "game").u8string()},
          std::vector<std::string>{link, "--name"}, std::vector<std::string>{link, "--game-running"},
          std::vector<std::string>{link, "--quiet"}, std::vector<std::string>{link, link}}) {
        Check(prisonmp::launcher::RunLauncher(run.platform, args) == 1);
    }
    Check(run.platform.changes == 0 && run.platform.questions.empty() && run.platform.namePrompts.empty());
    Check(run.Settings().empty());
}

PRISONMP_TEST(launcher_changes_the_name_without_a_link) {
    NameFixture run("name-window");
    const auto change = [&run](std::vector<std::string> typed) {
        run.platform.namePrompts.clear();
        run.platform.shownNames.clear();
        run.platform.typedNames = std::move(typed);
        return prisonmp::launcher::RunLauncher(run.platform, {"--name"});
    };
    Check(change({"  Zo\xC3\xAB  "}) == 0 && run.SavedName() == "Zo\xC3\xAB");
    Check(run.platform.namePrompts[0].find("Corp Laptop") != std::string::npos);
    // A name that is not allowed comes back with the reason.
    Check(change({"Server", "Bravo"}) == 0 && run.SavedName() == "Bravo");
    Check(run.platform.shownNames[0] == "Zo\xC3\xAB" && run.platform.shownNames[1] == "Server");
    Check(run.platform.namePrompts[1].find("reads like the server") != std::string::npos);
    // Closing the window keeps the name, an empty one goes back to Steam's.
    Check(change({}) == 0 && run.SavedName() == "Bravo");
    Check(change({" "}) == 0 && run.SavedName().empty());
}

namespace {

// A launcher that finds a release behind the project's "latest" address.
class UpdatingPlatform : public RecordingPlatform {
public:
    using RecordingPlatform::RecordingPlatform;
    std::string RedirectOf(const std::string& url) override {
        asked.push_back(url);
        return location;
    }
    bool FetchText(const std::string& url, uint64_t, std::string& text) override {
        asked.push_back(url);
        text = sums;
        return !sums.empty();
    }
    bool Download(const std::string&, const std::string& url, const fs::path& path, uint64_t, std::string& sha256,
                  std::string& error) override {
        asked.push_back(url);
        if (cancelled) {
            error.clear();
            return false;
        }
        std::ofstream(path, std::ios::binary) << "installer";
        sha256 = downloadedHash;
        return true;
    }
    bool StartInstaller(const fs::path& path, const std::string& carryOn) override {
        started.push_back(path);
        carriedOn.push_back(carryOn);
        return true;
    }
    uint64_t Today() override { return day; }

    std::string location;
    std::string sums;
    std::string downloadedHash = std::string(64, 'a');
    bool cancelled = false;
    uint64_t day = 20000;
    std::vector<std::string> asked;
    std::vector<fs::path> started;
    std::vector<std::string> carriedOn;
};

// An installed copy: the uninstaller next to the launcher says so.
fs::path InstalledCopy(const char* name) {
    const fs::path base = fs::temp_directory_path() / name;
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "app" / "proxy");
    std::ofstream(base / "app" / "version.txt") << prisonmp::kVersion;
    std::ofstream(base / "app" / "proxy" / "pops_api.dll") << "proxy";
    std::ofstream(base / "app" / "unins000.exe") << "x";
    return base;
}

} // namespace

PRISONMP_TEST(launcher_reads_a_release_and_its_checksum) {
    using namespace prisonmp::launcher;
    Check(ReleaseFromLatestLocation("https://github.com/msk-one/PrisonMP/releases/tag/v0.3.2") == "0.3.2");
    Check(ReleaseFromLatestLocation("https://github.com/msk-one/PrisonMP/releases/tag/v1.10.0?x=1") == "1.10.0");
    for (const char* bad : {"", "https://github.com/msk-one/PrisonMP/releases", "https://x/releases/tag/v",
                            "https://x/releases/tag/v0.3.2-rc1", "https://x/releases/tag/v../../evil",
                            "https://x/releases/tag/latest"}) {
        Check(ReleaseFromLatestLocation(bad).empty());
    }
    Check(ReleaseFileUrl(kProjectUrl, "0.3.2", InstallerFileName("0.3.2")) ==
          "https://github.com/msk-one/PrisonMP/releases/download/v0.3.2/PrisonMP-Setup-v0.3.2.exe");
    const std::string sums = std::string(64, 'A') + "  PrisonMP-Setup-v0.3.2.exe\n" + std::string(64, 'b') +
                             " *PrisonMP-v0.3.2-windows-x64.zip\r\nshort  other\n";
    Check(ChecksumFor(sums, "PrisonMP-Setup-v0.3.2.exe") == std::string(64, 'a'));
    Check(ChecksumFor(sums, "PrisonMP-v0.3.2-windows-x64.zip") == std::string(64, 'b'));
    Check(ChecksumFor(sums, "other").empty() && ChecksumFor(sums, "Setup-v0.3.2.exe").empty());
    Check(UpdatePutOffToday(WriteUpdateLater("0.3.2", 7), "0.3.2", 7));
    Check(!UpdatePutOffToday(WriteUpdateLater("0.3.2", 7), "0.3.2", 8));
    Check(!UpdatePutOffToday(WriteUpdateLater("0.3.2", 7), "0.3.3", 7) && !UpdatePutOffToday("", "0.3.2", 7));
    Check(IsLoopbackUpdateBase("http://127.0.0.1:8123/p") && IsLoopbackUpdateBase("http://127.0.0.1:80"));
    for (const char* bad : {"http://example.com:80", "https://127.0.0.1:80", "http://127.0.0.1", "http://127.0.0.1:x",
                            "http://127.0.0.1.evil.com:80"}) {
        Check(!IsLoopbackUpdateBase(bad));
    }
}

// The entry on the desktop: a newer release is offered before the list opens.
PRISONMP_TEST(launcher_offers_a_newer_release_and_installs_it) {
    const fs::path base = InstalledCopy("prisonmp-launcher-update");
    UpdatingPlatform platform(base / "data");
    platform.bundled = base / "app" / "proxy" / "pops_api.dll";
    const std::string file = "PrisonMP-Setup-v99.0.0.exe";

    // Nothing newer, or no answer: the list opens as always. The installer
    // an earlier update left behind goes once this is the newest release.
    fs::create_directories(base / "data" / "update");
    std::ofstream(base / "data" / "update" / "PrisonMP-Setup-v0.0.1.exe") << "old";
    platform.location.clear();
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(fs::exists(base / "data" / "update" / "PrisonMP-Setup-v0.0.1.exe") && platform.opened.size() == 1);
    platform.opened.clear();
    platform.asked.clear();
    platform.location = std::string("https://github.com/msk-one/PrisonMP/releases/tag/v") + prisonmp::kVersion;
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(!fs::exists(base / "data" / "update"));
    Check(platform.questions.empty() && platform.opened.size() == 1);
    Check(platform.asked.size() == 1 && platform.asked[0] == "https://github.com/msk-one/PrisonMP/releases/latest");
    platform.location.clear();
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.questions.empty() && platform.opened.size() == 2);

    // A newer one, and the player says later: asked once that day.
    platform.location = "https://github.com/msk-one/PrisonMP/releases/tag/v99.0.0";
    platform.answer = false;
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.questions.size() == 1 && platform.opened.size() == 3 && platform.started.empty());
    Check(platform.questions[0].find("PrisonMP 99.0.0 is out. You have " + std::string(prisonmp::kVersion)) == 0);
    Check(platform.questions[0].find("and then opens the server list.") != std::string::npos);
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.questions.size() == 1 && platform.opened.size() == 4);
    platform.day += 1;

    // Yes, but what arrives is not what the release names: nothing is started.
    platform.answer = true;
    platform.sums = std::string(64, 'b') + "  " + file + "\n";
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.questions.size() == 2 && platform.started.empty() && platform.offers.size() == 1);
    Check(platform.offers[0].find("does not match the release's checksum") != std::string::npos);
    Check(platform.opened.size() == 5 && !fs::exists(base / "data" / "update" / file));

    // Cancelled while it downloads: no word, the list opens.
    platform.cancelled = true;
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.started.empty() && platform.offers.size() == 1 && platform.opened.size() == 6);
    platform.cancelled = false;

    // Yes, and it matches: the installer starts and the launcher ends there.
    platform.sums = std::string(64, 'a') + "  " + file + "\n";
    platform.asked.clear();
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.started.size() == 1 && platform.started[0] == base / "data" / "update" / file);
    // Opened from the desktop: the new launcher has nothing to carry on with but the list.
    Check(platform.carriedOn.size() == 1 && platform.carriedOn[0].empty());
    Check(platform.opened.size() == 6 && platform.offers.size() == 1);
    Check(platform.asked.size() == 3 &&
          platform.asked[1] == "https://github.com/msk-one/PrisonMP/releases/download/v99.0.0/SHA256SUMS" &&
          platform.asked[2] == "https://github.com/msk-one/PrisonMP/releases/download/v99.0.0/" + file);

    // No checksum list: nothing is downloaded.
    platform.sums.clear();
    platform.started.clear();
    Check(prisonmp::launcher::RunLauncher(platform, {}) == 0);
    Check(platform.started.empty() && platform.offers.size() == 2);
    Check(platform.offers[1].find("the release's checksums could not be read") != std::string::npos);
    std::error_code ec;
    fs::remove_all(base, ec);
}

// The update found on the way into a server: the installer gets the link, and
// the launcher it starts afterwards joins that server.
PRISONMP_TEST(launcher_update_carries_the_join_link_on) {
    using prisonmp::launcher::CarryOnLink;
    Check(CarryOnLink("prisonmp://203.0.113.7:27150") == "prisonmp://203.0.113.7:27150");
    Check(CarryOnLink("prisonmp://play.example.org:27150/?name=Mara%20K") == "prisonmp://play.example.org:27150/?name=Mara%20K");
    for (const char* bad : {"", "prisonmp://203.0.113.7", "https://example.org", "prisonmp://203.0.113.7:27150/?name=a b",
                            "prisonmp://203.0.113.7:27150/?name=\"x\"", "prisonmp://203.0.113.7:27150/?name=a'b"}) {
        Check(CarryOnLink(bad).empty());
    }
    Check(CarryOnLink("prisonmp://203.0.113.7:27150/?name=" + std::string(300, 'a')).empty());

    const fs::path base = InstalledCopy("prisonmp-launcher-update-join");
    UpdatingPlatform platform(base / "data");
    platform.bundled = base / "app" / "proxy" / "pops_api.dll";
    platform.location = "https://github.com/msk-one/PrisonMP/releases/tag/v99.0.0";
    platform.sums = std::string(64, 'a') + "  PrisonMP-Setup-v99.0.0.exe\n";
    platform.answer = true;
    const std::string link = "prisonmp://127.0.0.1:27150/?name=Mara";
    Check(prisonmp::launcher::RunLauncher(platform, {link}) == 0);
    Check(platform.questions.size() == 1 &&
          platform.questions[0].find("and then joins the server you picked.") != std::string::npos);
    Check(platform.started.size() == 1 && platform.carriedOn.size() == 1 && platform.carriedOn[0] == link);
    std::error_code ec;
    fs::remove_all(base, ec);
}

// Quiet runs and dry runs, as the installer and the tests make them, do not look.
PRISONMP_TEST(launcher_does_not_look_for_releases_when_quiet) {
    const fs::path base = InstalledCopy("prisonmp-launcher-update-quiet");
    UpdatingPlatform platform(base / "data");
    platform.bundled = base / "app" / "proxy" / "pops_api.dll";
    platform.location = "https://github.com/msk-one/PrisonMP/releases/tag/v99.0.0";
    Check(prisonmp::launcher::RunLauncher(platform, {"--register", "--quiet"}) == 0);
    Check(platform.asked.empty() && platform.questions.empty());
    std::error_code ec;
    fs::remove_all(base, ec);
}
