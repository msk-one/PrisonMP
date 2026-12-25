#include "launcher_core.h"

#include "prisonmp/version.h"

#include <string>
#include <vector>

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
    const auto text = launcher::WriteSettingsGameDir("D:\\Games\\Prison Architect");
    const auto dir = launcher::ReadSettingsGameDir(text);
    Check(dir && dir->string() == "D:\\Games\\Prison Architect");
    Check(!launcher::ReadSettingsGameDir("# nothing\ngame_dir=\n"));
}
