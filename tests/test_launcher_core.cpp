#include "launcher_core.h"

#include "prisonmp/version.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include "test_support.h"

namespace launcher = prisonmp::launcher;

PRISONMP_TEST(launcher_parses_join_uris) {
    auto target = launcher::ParseJoinUri("prisonmp://203.0.113.7:27150");
    Check(target && target->host == "203.0.113.7" && target->port == 27150);
    target = launcher::ParseJoinUri("PrisonMP://play.example.com:27151/");
    Check(target && target->host == "play.example.com" && target->port == 27151);
    for (const char* bad : {"prisonmp://", "prisonmp://host", "prisonmp://host:", "prisonmp://:27150",
                            "prisonmp://host:0", "prisonmp://host:65536", "prisonmp://host:123456",
                            "prisonmp://host:27150?password=x", "prisonmp://user@host:27150",
                            "prisonmp://host:27150/extra", "prisonmp://ho st:27150", "prisonmp://host\":27150",
                            "prisonmp://-host:27150", "prisonmp://a..b:27150", "http://host:27150",
                            "prisonmp://host:27150 --prisonmp-host", "prisonmp://[::1]:27150"}) {
        Check(!launcher::ParseJoinUri(bad));
    }
}

PRISONMP_TEST(launcher_reads_a_name_from_a_join_link) {
    const auto name = [](const std::string& parameters) {
        const auto target = launcher::ParseJoinUri("prisonmp://203.0.113.7:27150/?" + parameters);
        Check(target && target->host == "203.0.113.7" && target->port == 27150);
        Check(!target->nameRefused);
        return target->playerName;
    };
    Check(name("name=Warden") == "Warden");
    Check(name("name=Warden%20Alpha") == "Warden Alpha");
    Check(name("name=%C5%81ucja") == "\xC5\x81ucja");
    Check(name("name=%e6%97%a5%e6%9c%ac") == "\xE6\x97\xA5\xE6\x9C\xAC");
    Check(name("name=a%26name%3Db%2B+") == "a&name=b++");
    // Later links may say more than this release knows.
    Check(name("") == "" && name("theme=dark") == "" && name("v=2&name=Bob&x") == "Bob" && name("Name=Bob") == "");
    const auto plain = launcher::ParseJoinUri("prisonmp://203.0.113.7:27150");
    Check(plain && plain->playerName.empty() && !plain->nameRefused);
}

// Any web page can make a link. The worst one can do is bring a name that is
// not allowed, which counts as none.
PRISONMP_TEST(launcher_refuses_hostile_names_in_links) {
    for (const char* bad :
         {"name=", "name=%20", "name=%20Bob", "name=Bob%20", "name=Bob%0A", "name=Bob%0D%0Agame_dir%3DC:%5CWindows",
          "name=Bob%00", "name=%1B%5B31mBob", "name=%E2%80%AEBob", "name=B%E2%80%8Bob", "name=Server", "name=%5BAdmin%5D",
          "name=%D0%90dmin", "name=Bob%22%20--prisonmp-host", "name=Bob%22%20--prisonmp-connect%3D6.6.6.6:1",
          "name=..%5C..%5Cpops_api.dll", "name=%3Cscript%3E", "name=Bob%", "name=Bob%2", "name=Bob%GG", "name=%FF",
          "name=%C0%AF", "name=%ED%A0%80", "name=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "name=Bob&name=Eve",
          "name=Server&name=Bob", "name=Bob&name=Bob"}) {
        const auto target = launcher::ParseJoinUri(std::string("prisonmp://203.0.113.7:27150/?") + bad);
        Check(target && target->host == "203.0.113.7" && target->port == 27150);
        Check(target->playerName.empty() && target->nameRefused);
    }
    const auto huge = launcher::ParseJoinUri("prisonmp://203.0.113.7:27150/?name=" + std::string(100000, 'a'));
    Check(huge && huge->playerName.empty() && huge->nameRefused);
    // Not something a browser sends: no join at all.
    for (const char* bad : {"prisonmp://host:27150/?name=Bob --prisonmp-host", "prisonmp://host:27150/?name=Bob\" --uninstall",
                            "prisonmp://host:27150/?name=Bob\nx", "prisonmp://host:27150/?name=Bob#x",
                            "prisonmp://host:27150?name=Bob", "prisonmp://host:27150//?name=Bob",
                            "prisonmp://host:27150/x/?name=Bob", "prisonmp:///?name=Bob", "prisonmp://?name=Bob",
                            "prisonmp://host/?name=Bob:27150", "prisonmp://Bob@host:27150/?name=Bob"}) {
        Check(!launcher::ParseJoinUri(bad));
    }
}

#ifdef _WIN32
// However a name looks, the game gets it as one argument.
PRISONMP_TEST(launcher_passes_a_name_as_one_argument) {
    for (const char* name : {"--uninstall", "-x --connect=6.6.6.6:1", "%PATH% & calc", "'quoted'", "a^b|c", "/s ?"}) {
        const std::string link = [&] {
            std::string encoded = "prisonmp://203.0.113.7:27150/?name=";
            char hex[4];
            for (const char* c = name; *c; ++c) {
                std::snprintf(hex, sizeof(hex), "%%%02X", static_cast<unsigned>(static_cast<unsigned char>(*c)));
                encoded += hex;
            }
            return encoded;
        }();
        const auto target = launcher::ParseJoinUri(link);
        Check(target && target->playerName == name);
        const auto arguments = launcher::GameArguments(*target, "", target->playerName);
        std::wstring commandLine = L"game.exe";
        for (const auto& argument : arguments) {
            commandLine += L" " + launcher::QuoteArgument(std::wstring(argument.begin(), argument.end()));
        }
        int count = 0;
        wchar_t** parsed = CommandLineToArgvW(commandLine.c_str(), &count);
        Check(parsed && count == static_cast<int>(arguments.size()) + 1);
        const std::wstring expected = L"--prisonmp-name=" + std::wstring(name, name + std::strlen(name));
        Check(std::count_if(parsed, parsed + count, [&](const wchar_t* one) { return expected == one; }) == 1);
        LocalFree(parsed);
    }
}
#endif

PRISONMP_TEST(launcher_reads_steam_library_folders) {
    const std::string vdf =
        "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"C:\\\\Program Files (x86)\\\\Steam\"\n"
        "\t\t\"label\"\t\t\"\"\n\t}\n\t\"1\"\n\t{\n\t\t\"path\"\t\t\"D:\\\\SteamLibrary\"\n\t}\n}\n";
    const auto paths = launcher::ParseSteamLibraryFolders(vdf);
    Check(paths.size() == 2);
    Check(paths[0].string() == "C:\\Program Files (x86)\\Steam");
    Check(paths[1].string() == "D:\\SteamLibrary");
    Check(launcher::ParseSteamLibraryFolders("\"path\" \"unterminated").empty());
}

PRISONMP_TEST(launcher_game_dir_candidates_are_ordered_and_unique) {
#ifdef _WIN32
    const auto candidates =
        launcher::CandidateGameDirs("C:\\Program Files (x86)\\Steam", {"D:\\SteamLibrary", "C:\\Program Files (x86)\\Steam"}, {'C', 'D'});
    Check(!candidates.empty());
    Check(candidates[0].string() == "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Prison Architect");
    Check(candidates[1].string() == "D:\\SteamLibrary\\steamapps\\common\\Prison Architect");
#else
    const auto candidates =
        launcher::CandidateGameDirs("/home/u/.steam/steam", {"/mnt/games/SteamLibrary", "/home/u/.steam/steam"}, {});
    Check(candidates.size() == 2);
    Check(candidates[0].string() == "/home/u/.steam/steam/steamapps/common/Prison Architect");
    Check(candidates[1].string() == "/mnt/games/SteamLibrary/steamapps/common/Prison Architect");
#endif
    for (size_t i = 0; i < candidates.size(); ++i) {
        for (size_t j = i + 1; j < candidates.size(); ++j) {
            Check(!launcher::EqualsIgnoreCase(candidates[i].generic_string(), candidates[j].generic_string()));
        }
    }
}

PRISONMP_TEST(launcher_plans_proxy_install) {
    const std::string stock = launcher::kStockPopsSha256;
    const std::string proxy(64, 'a');
    const std::string older(64, 'b');
    Check(launcher::PlanProxyInstall(stock, "", proxy) == launcher::ProxyAction::Install);
    Check(launcher::PlanProxyInstall(proxy, stock, proxy) == launcher::ProxyAction::UpToDate);
    Check(launcher::PlanProxyInstall(older, stock, proxy) == launcher::ProxyAction::Update);
    Check(launcher::PlanProxyInstall(older, "", proxy) == launcher::ProxyAction::UnknownDll);
    Check(launcher::PlanProxyInstall("", "", proxy) == launcher::ProxyAction::UnknownDll);
    Check(launcher::PlanProxyInstall(proxy, older, proxy) == launcher::ProxyAction::UnknownDll);
}

PRISONMP_TEST(launcher_game_arguments_and_quoting) {
    const launcher::JoinTarget target{"203.0.113.7", 27150};
    const std::string release = std::string("--prisonmp-launcher=") + prisonmp::kVersion;
    auto args = launcher::GameArguments(target, "");
    Check(args.size() == 3 && args[0] == "--launched-from-launcher" && args[1] == "--prisonmp-connect=203.0.113.7:27150" &&
          args[2] == release);
    args = launcher::GameArguments(target, "pw");
    Check(args.size() == 4 && args[2] == "--prisonmp-password=pw" && args[3] == release);
    args = launcher::GameArguments(target, "", "Warden Alpha");
    Check(args.size() == 4 && args[2] == "--prisonmp-name=Warden Alpha" && args[3] == release);
    args = launcher::GameArguments(target, "", "", "", "installer");
    Check(args.size() == 4 && args[2] == release && args[3] == "--prisonmp-package=installer");
    Check(launcher::QuoteArgument(L"plain") == L"plain");
    Check(launcher::QuoteArgument(L"C:\\Program Files\\x.exe") == L"\"C:\\Program Files\\x.exe\"");
    Check(launcher::QuoteArgument(L"a\"b") == L"\"a\\\"b\"");
    Check(launcher::QuoteArgument(L"tail\\ x\\") == L"\"tail\\ x\\\\\"");
    Check(launcher::QuoteArgument(L"") == L"\"\"");
}

PRISONMP_TEST(launcher_reads_steam_persona_name) {
    const std::string vdf =
        "\"users\"\n{\n\t\"76561190000000001\"\n\t{\n\t\t\"AccountName\"\t\t\"old\"\n"
        "\t\t\"PersonaName\"\t\t\"Old Account\"\n\t\t\"MostRecent\"\t\t\"0\"\n\t}\n"
        "\t\"76561190000000002\"\n\t{\n\t\t\"AccountName\"\t\t\"main\"\n"
        "\t\t\"PersonaName\"\t\t\"The \\\"Warden\\\"\"\n\t\t\"MostRecent\"\t\t\"1\"\n\t}\n}\n";
    Check(launcher::ParseSteamPersonaName(vdf) == "The \"Warden\"");
    std::string noRecent = vdf;
    noRecent.replace(noRecent.find("\"MostRecent\"\t\t\"1\""), 17, "\"MostRecent\"\t\t\"0\"");
    Check(launcher::ParseSteamPersonaName(noRecent) == "Old Account");
    Check(launcher::ParseSteamPersonaName("").empty());
    Check(launcher::ParseSteamPersonaName("\"users\" { \"1\" { \"PersonaName\" ").empty());
}

PRISONMP_TEST(launcher_settings_roundtrip) {
    const auto text = launcher::WriteSettings("D:\\Games\\Prison Architect", "");
    const auto dir = launcher::ReadSettingsGameDir(text);
    Check(dir && dir->string() == "D:\\Games\\Prison Architect");
    Check(launcher::ReadSettingsPlayerName(text).empty());
    Check(!launcher::ReadSettingsGameDir("# nothing\ngame_dir=\n"));
    const auto both = launcher::WriteSettings("D:\\Games", "Zo\xC3\xAB = #1");
    Check(launcher::ReadSettingsGameDir(both)->string() == "D:\\Games");
    Check(launcher::ReadSettingsPlayerName(both) == "Zo\xC3\xAB = #1");
    Check(!launcher::ReadSettingsGameDir(launcher::WriteSettings("", "Bob")));
    // Someone edited the file by hand.
    Check(launcher::ReadSettingsPlayerName("name=Server\n").empty());
}
