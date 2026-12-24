#include "test_support.h"

#ifdef _WIN32

#include <process.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <system_error>

// collect-logs.bat makes a zip players attach to public issues. These run the
// package's script on a made-up player's PC and read the zip back.

namespace {

namespace fs = std::filesystem;

const std::string kIdentityKey(64, 'a');
const std::string kAdminToken(64, 'b');
const std::string kIpKey(64, 'c');
// How the lines of the launcher's log and of a game's log start.
const std::string kStamp = "2026-03-01 18:04:05 ";
const std::string kTs = "ts=2026-03-01T18:04:05.123Z ";

void Write(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    out.flush();
    Check(out.good());
}

std::string Read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct PlayerPc {
    fs::path base;
    fs::path package;
    fs::path logs;
    fs::path game;
    fs::path desktop;

    explicit PlayerPc(const std::string& name)
        : base(fs::temp_directory_path() / ("prisonmp-collect-" + name + "-" + std::to_string(_getpid()))),
          package(base / "PrisonMP"),
          logs(base / "local" / "PrisonMP" / "logs"),
          game(base / "steamapps" / "common" / "Prison Architect"),
          desktop(base / "desktop") {
        std::error_code error;
        fs::remove_all(base, error);
        fs::create_directories(desktop);
        fs::create_directories(package / "scripts");
        const fs::path scripts = fs::path(PRISONMP_SOURCE_ROOT) / "package" / "windows" / "scripts";
        for (const char* script : {"common.ps1", "collect-logs.ps1"}) {
            fs::copy_file(scripts / script, package / "scripts" / script);
        }
    }

    ~PlayerPc() {
        std::error_code error;
        fs::remove_all(base, error);
    }

    // Runs the script and returns the zip's files by name.
    std::map<std::string, std::string> Collect() const {
        const std::wstring command =
            L"powershell -NoProfile -ExecutionPolicy Bypass -Command \"$ErrorActionPreference = 'Stop'; $env:LOCALAPPDATA = '" +
            (base / "local").wstring() + L"'; $env:USERPROFILE = 'C:\\Users\\Jan Kowalski'; & '" +
            (package / "scripts" / "collect-logs.ps1").wstring() + L"' -GameDir '" + game.wstring() +
            L"' -OutputDir '" + desktop.wstring() + L"' 6>$null; Expand-Archive -Path '" +
            (desktop / "PrisonMP-logs-*.zip").wstring() + L"' -DestinationPath '" + (base / "unpacked").wstring() +
            L"'\"";
        Check(_wsystem(command.c_str()) == 0);
        std::map<std::string, std::string> files;
        for (const auto& entry : fs::recursive_directory_iterator(base / "unpacked")) {
            if (entry.is_regular_file()) {
                files[entry.path().filename().string()] = Read(entry.path());
            }
        }
        return files;
    }
};

bool Has(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

} // namespace

PRISONMP_TEST(collect_logs_zip_holds_no_secrets_and_no_personal_data) {
    PlayerPc pc("clean");
    Write(pc.base / "local" / "PrisonMP" / "identity.key", kIdentityKey + "\n");
    Write(pc.package / "admin.token", kAdminToken + "\n");
    Write(pc.package / "ip.key", kIpKey + "\n");
    Write(pc.package / "logs" / "server.log", "event=chat actor=2 recipients=3 text=meet me at the canteen\n");
    Write(pc.package / "server.conf", "config_version=1\nlisten_host=0.0.0.0\nlisten_port=27150\n"
                                      "join_password=hunter-seven\nhost_key=oldkey99\nworld=C:\\Users\\Jan Kowalski\\my.prison\n"
                                      "warden_tablet.secret=tablet-word\nresources=quiet_shift\n");
    Write(pc.game / "prisonmp.ini", "mode=connect\nserver=play.kowalski.example:27150\npassword=friend-pass\nname=Jan K\n");
    Write(pc.game / "Prison Architect64.exe", "another build");
    Write(pc.game / "pops_api.dll", "proxy");
    Write(pc.package / "proxy" / "pops_api.dll", "proxy");
    Write(pc.package / "version.txt", "9.8.7 (abc1234)\n");
    Write(pc.logs / "launcher.log",
          kStamp + "event=launcher-start version=9.8.7 protocol=13\r\n"
          + kStamp + "event=join-start server=203.0.113.7:27150 dry-run=0\r\n"
          + kStamp + "event=launcher-error message=The server play.kowalski.example:27150 did not answer. no reply from "
          "play.kowalski.example:27150\r\n"
          + kStamp + "event=launcher-error message=The server kowalski-pc:27150 did not answer. cannot resolve kowalski-pc\r\n"
          + kStamp + "event=launcher-error message=The server Jan K's prison is full.\r\n"
          + kStamp + "event=mods-restored path=C:\\Users\\Jan Kowalski\\AppData\\Local\\Introversion\\Prison Architect\\mods\r\n");
    Write(pc.logs / "prisonmp-41.log",
          kTs + "event=trace-start pid=41 version=9.8.7\r\n"
          + kTs + "event=modes mode=3 endpoint=203.0.113.7:27150\r\n"
          + kTs + "event=enet-connect-request host=play.kowalski.example port=27150 mode=3\r\n"
          + kTs + "event=enet-resolve-failed host=play.kowalski.example\r\n"
          + kTs + "event=nui path=D:\\x5cUsers\\x5cOther Name\\x5cAppData\r\n"
          + kTs + "event=resource-log resource=hello side=client message=Welcome Jan K\r\n"
          "and Jan K again\r\n\r\nJan K wrote this too\r\n"
          + kTs + "event=nui-console 1 https://hello/index.html:7 Jan K opened the page\r\n"
          + kTs + "event=resource-client-failed resource=hello reason=client/main.lua:3: unknown player Jan K\r\n"
          "stack traceback: Jan K\r\n"
          + kTs + "event=prisonmp-custom-rpc sender=2 tid=7 value=hello from Jan K\r\n"
          + kTs + "event=enet-server-disconnect reason=19 message=kicked: Jan K asked for it\r\n"
          + kTs + "event=enet-server-disconnect reason=20 message=banned: Jan K asked for it\r\n"
          + kTs + "event=enet-server-disconnect reason=5 message=no session within 120 seconds\r\n"
          + kTs + "event=made-up steam=76561197960287930 lan=192.168.1.20 loop=127.0.0.1\r\n"
          + kTs + "event=made-up value=friend-pass\r\n" + kTs +
              "event=made-up value=hunter-seven\r\n" + kTs + "event=made-up value=" + kAdminToken +
              "\r\n" + kTs + "event=made-up value=" + kIdentityKey + "\r\n" + kTs + "event=session-ready actor=2\r\n");
    Write(pc.logs / "nui-host-42.log", "[42:1:WARNING] started\n");
    Write(pc.logs / "notes.txt", "my own notes\n");
    Write(pc.logs / "prisonmp-41.dmp", "memory\n");

    const std::map<std::string, std::string> files = pc.Collect();
    Check(files.size() == 4);
    Check(files.count("info.txt") == 1 && files.count("launcher.log") == 1 && files.count("prisonmp-41.log") == 1 &&
          files.count("nui-host-42.log") == 1);
    for (const auto& file : files) {
        for (const std::string& leak :
             {kIdentityKey, kAdminToken, kIpKey, std::string("hunter-seven"), std::string("oldkey99"),
              std::string("friend-pass"), std::string("tablet-word"), std::string("Kowalski"), std::string("kowalski"),
              std::string("Jan K"), std::string("Other Name"), std::string("203.0.113.7"), std::string("192.168.1.20"),
              std::string("76561197960287930"), std::string("canteen")}) {
            if (Has(file.second, leak)) {
                throw std::runtime_error(file.first + " holds '" + leak + "':\n" + file.second);
            }
        }
    }

    // What helps is still there, and one address reads the same everywhere.
    const std::string& game = files.at("prisonmp-41.log");
    Check(Has(game, "event=trace-start pid=41 version=9.8.7") && Has(game, "event=session-ready actor=2"));
    Check(Has(game, "resource=hello side=client message=<text>\r\n" + kTs + "event=nui-console 1 <text>\r\n" + kTs +
                        "event=resource-client-failed resource=hello reason=<text>\r\n"));
    Check(Has(game, "reason=19 message=<text>") && Has(game, "reason=20 message=<text>") &&
          Has(game, "reason=5 message=no session within 120 seconds"));
    Check(Has(game, "loop=127.0.0.1") && Has(game, "lan=<local-address-"));
    Check(Has(game, "event=enet-resolve-failed host=<server-name-"));
    const std::string& launcher = files.at("launcher.log");
    const size_t at = launcher.find("server=<address-");
    Check(at != std::string::npos);
    const std::string standIn = launcher.substr(at + 7, launcher.find('>', at) - at - 6);
    Check(Has(game, "endpoint=" + standIn + ":27150"));
    Check(Has(launcher, "The server <server-name-") && Has(launcher, "did not answer"));
    Check(Has(launcher, "path=%USERPROFILE%\\AppData\\Local\\Introversion"));

    const std::string& info = files.at("info.txt");
    Check(Has(info, "PrisonMP: 9.8.7 (abc1234)") && Has(info, "Windows: "));
    Check(Has(info, "Prison Architect64.exe: NOT the supported build"));
    Check(Has(info, "pops_api.dll: PrisonMP, from this folder"));
    Check(Has(info, "pops_api_original.dll: missing"));
    Check(Has(info, "password set") && Has(info, "join_password set") && Has(info, "world set"));
    Check(Has(info, "resources=quiet_shift"));
    Check(Has(info, "Lines left out because they held a password or key: 4"));
}

PRISONMP_TEST(collect_logs_takes_the_newest_sessions_and_trims_big_logs) {
    PlayerPc pc("newest");
    std::string big = kTs + "event=first\n" + kTs + "event=resource-log resource=hello side=client message=a long list\n";
    while (big.size() < 11u * 1024 * 1024) {
        big += "Jan K is on this list, which goes on for longer than the part that is left out\n";
    }
    big += kTs + "event=last\n";
    const auto now = fs::file_time_type::clock::now();
    for (int i = 1; i <= 8; ++i) {
        const fs::path log = pc.logs / ("prisonmp-" + std::to_string(i) + ".log");
        Write(log, i == 1 ? big : kTs + "event=trace-start pid=" + std::to_string(i) + "\n");
        fs::last_write_time(log, now - std::chrono::hours(i));
    }

    const std::map<std::string, std::string> files = pc.Collect();
    Check(files.size() == 6);
    for (int i = 1; i <= 5; ++i) {
        Check(files.count("prisonmp-" + std::to_string(i) + ".log") == 1);
    }
    const std::string& trimmed = files.at("prisonmp-1.log");
    Check(trimmed.size() < 9u * 1024 * 1024 + 100);
    Check(trimmed.rfind(kTs + "event=first\n", 0) == 0 && Has(trimmed, "\n" + kTs + "event=last\n"));
    Check(Has(trimmed, " MB left out here]"));
    // The end starts in the middle of a text that a script printed.
    Check(!Has(trimmed, "Jan K"));
}

// No game, no logs, no server: the report still says so.
PRISONMP_TEST(collect_logs_works_on_a_pc_where_nothing_ran) {
    PlayerPc pc("empty");
    const std::map<std::string, std::string> files = pc.Collect();
    Check(files.size() == 1);
    const std::string& info = files.at("info.txt");
    Check(Has(info, "Prison Architect64.exe: missing"));
    Check(Has(info, "Logs: none found"));
    Check(Has(info, "server.conf: none in this folder"));
}

#endif
