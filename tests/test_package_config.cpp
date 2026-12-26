#include "test_support.h"

#ifdef _WIN32

#include "game_session.h"
#include "prisonmp/config.h"

#include <process.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

// What install.bat and start-server.bat write, read back by the server and the
// game that have to accept it.

namespace {

namespace fs = std::filesystem;

std::string Read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Package {
    fs::path root;

    explicit Package(const std::wstring& name)
        : root(fs::temp_directory_path() / (L"prisonmp-package-" + name + L"-" + std::to_wstring(_getpid()))) {
        std::error_code error;
        fs::remove_all(root, error);
        fs::create_directories(root / "scripts");
        fs::copy_file(fs::path(PRISONMP_SOURCE_ROOT) / "package" / "windows" / "scripts" / "common.ps1",
                      root / "scripts" / "common.ps1");
    }

    ~Package() {
        std::error_code error;
        fs::remove_all(root, error);
    }

    // Runs commands after common.ps1 and returns what they print.
    std::string Run(const std::wstring& commands) const {
        const fs::path out = root / "output.txt";
        const std::wstring command = L"powershell -NoProfile -ExecutionPolicy Bypass -Command \"$ErrorActionPreference = 'Stop'; . '" +
                                     (root / "scripts" / "common.ps1").wstring() + L"'; " + commands + L"\" > \"" + out.wstring() +
                                     L"\"";
        Check(_wsystem(command.c_str()) == 0);
        return Read(out);
    }
};

prisonmp::StandaloneOptions ReadIni(const std::string& ini) {
    std::vector<std::string> arguments;
    std::string error;
    prisonmp::StandaloneOptions options;
    Check(prisonmp::ProxyIniArguments(ini, arguments, error));
    Check(prisonmp::ParseStandaloneOptions(arguments, options, error));
    return options;
}

} // namespace

PRISONMP_TEST(package_server_conf_has_a_password_by_default) {
    const Package package(L"password");
    const std::string text = package.Run(L"Initialize-ServerConfig; Get-JoinPasswordText");
    prisonmp::ServerConfig config;
    std::string error;
    Check(prisonmp::LoadServerConfig(package.root / "server.conf", config, error));
    Check(config.listenHost == "0.0.0.0" && !config.worldPath.empty());
    Check(config.joinPassword.size() == 16 && !config.openServer);
    Check(text.find("Join password: " + config.joinPassword) == 0);
    // It is written once: asking for an open server later changes nothing.
    const std::string before = Read(package.root / "server.conf");
    package.Run(L"Initialize-ServerConfig -Open");
    Check(Read(package.root / "server.conf") == before);
    Check(ReadIni(package.Run(L"Get-ConnectIni '127.0.0.1:27150' (Get-ServerConfigValue 'join_password')")).joinPassword ==
          config.joinPassword);
}

// The server reads a file name from server.conf in the PC's code page, so a full
// path through a folder named after its user may not reach it.
PRISONMP_TEST(package_server_conf_works_in_a_folder_with_any_name) {
    const Package package(L"Zo\u00eb \u65e5\u672c");
    package.Run(L"Initialize-ServerConfig");
    prisonmp::ServerConfig config;
    std::string error;
    Check(prisonmp::LoadServerConfig(package.root / "server.conf", config, error));
    Check(config.worldPath == "worlds\\default.prison" && config.resourceRoot == "resources");
    Check(config.logPath == "logs\\server.log" && config.identityPath == "server.identity");
    Check(config.bansPath == "bans.txt" && config.adminTokenPath == "admin.token");
    Check(fs::is_directory(package.root / "logs"));
}

PRISONMP_TEST(package_install_uses_the_name_the_player_picked) {
    const Package package(L"name");
    std::ofstream(package.root / "launcher.ini", std::ios::binary) << "# PrisonMP launcher settings\ngame_dir=C:\\x\nname=Zo\xC3\xAB = 1\n";
    package.Run(L"Write-ProxyIni '" + (package.root / "prisonmp.ini").wstring() +
                L"' @('mode=connect', 'server=203.0.113.7:27150', ('name=' + (Get-PlayerName '" +
                (package.root / "launcher.ini").wstring() + L"')))");
    Check(ReadIni(Read(package.root / "prisonmp.ini")).playerName == "Zo\xC3\xAB = 1");
}

PRISONMP_TEST(package_server_conf_can_be_open) {
    const Package package(L"open");
    const std::string text = package.Run(L"Initialize-ServerConfig -Open; Get-JoinPasswordText");
    prisonmp::ServerConfig config;
    std::string error;
    Check(prisonmp::LoadServerConfig(package.root / "server.conf", config, error));
    Check(config.listenHost == "0.0.0.0" && !config.worldPath.empty());
    Check(config.openServer && config.joinPassword.empty());
    Check(text.find("No join password: anyone can join.") == 0);
    const std::string ini = package.Run(L"Get-ConnectIni ' 203.0.113.7:27150 ' (Get-ServerConfigValue 'join_password')");
    Check(ini.find("password") == std::string::npos);
    const prisonmp::StandaloneOptions options = ReadIni(ini);
    Check(options.mode == prisonmp::StandaloneMode::Connect && options.host == "203.0.113.7" && options.joinPassword.empty());
}

#endif
