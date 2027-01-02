#include "launcher_core.h"

#include "prisonmp/player_name.h"
#include "prisonmp/version.h"
#include "prisonmp/version_notice.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>

namespace prisonmp::launcher {

namespace {

bool IsDigits(std::string_view text) {
    if (text.empty()) {
        return false;
    }
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

// Decodes %XX; nullopt when one is cut off or not hexadecimal.
std::optional<std::string> PercentDecode(std::string_view text) {
    const auto digit = [](char c) {
        return c >= '0' && c <= '9'   ? c - '0'
               : c >= 'a' && c <= 'f' ? c - 'a' + 10
               : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                      : -1;
    };
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '%') {
            out.push_back(text[i]);
            continue;
        }
        const int high = i + 2 < text.size() ? digit(text[i + 1]) : -1;
        const int low = i + 2 < text.size() ? digit(text[i + 2]) : -1;
        if (high < 0 || low < 0) {
            return std::nullopt;
        }
        out.push_back(static_cast<char>(high * 16 + low));
        i += 2;
    }
    return out;
}

// A browser encodes these, so a link that has one was not made by one.
bool ValidParameters(std::string_view parameters) {
    return std::all_of(parameters.begin(), parameters.end(), [](char c) {
        return static_cast<unsigned char>(c) > ' ' && c != '"' && c != '#' && c != '\x7F';
    });
}

void ReadNameParameter(std::string_view parameters, JoinTarget& target) {
    constexpr std::string_view key = "name=";
    size_t names = 0;
    while (!parameters.empty()) {
        const size_t end = parameters.find('&');
        const std::string_view parameter = parameters.substr(0, end);
        parameters = end == std::string_view::npos ? std::string_view() : parameters.substr(end + 1);
        if (parameter.substr(0, key.size()) != key) {
            continue;
        }
        ++names;
        const auto name = PercentDecode(parameter.substr(key.size()));
        if (names == 1 && name && CheckPlayerName(*name) == PlayerNameProblem::None) {
            target.playerName = *name;
        } else {
            target.playerName.clear();
            target.nameRefused = true;
        }
    }
}

bool ValidHost(std::string_view host) {
    if (host.empty() || host.size() > 253 || host.front() == '.' || host.front() == '-' || host.back() == '.' ||
        host.back() == '-') {
        return false;
    }
    for (const char c : host) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '-';
        if (!ok) {
            return false;
        }
    }
    return host.find("..") == std::string_view::npos;
}

std::string_view Trim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
        value.remove_prefix(1);
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
        value.remove_suffix(1);
    }
    return value;
}

// The first value of key, which ends with its =, or empty.
std::string SettingsValue(std::string_view text, std::string_view key) {
    while (!text.empty()) {
        const size_t newline = text.find('\n');
        const std::string_view line = Trim(text.substr(0, newline));
        text = newline == std::string_view::npos ? std::string_view() : text.substr(newline + 1);
        if (line.substr(0, key.size()) == key && line.size() > key.size()) {
            return std::string(line.substr(key.size()));
        }
    }
    return {};
}

}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::optional<JoinTarget> ParseJoinUri(std::string_view uri) {
    constexpr std::string_view scheme = "prisonmp://";
    if (uri.size() <= scheme.size() || !EqualsIgnoreCase(uri.substr(0, scheme.size()), scheme)) {
        return std::nullopt;
    }
    std::string_view rest = uri.substr(scheme.size());
    std::string_view parameters;
    if (const size_t query = rest.find("/?"); query != std::string_view::npos) {
        parameters = rest.substr(query + 2);
        rest = rest.substr(0, query);
        if (!ValidParameters(parameters)) {
            return std::nullopt;
        }
    } else if (!rest.empty() && rest.back() == '/') {
        rest.remove_suffix(1);
    }
    const size_t colon = rest.rfind(':');
    if (colon == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view host = rest.substr(0, colon);
    const std::string_view portText = rest.substr(colon + 1);
    if (!ValidHost(host) || !IsDigits(portText) || portText.size() > 5) {
        return std::nullopt;
    }
    const unsigned long port = std::stoul(std::string(portText));
    if (port < 1 || port > 65535) {
        return std::nullopt;
    }
    JoinTarget target{std::string(host), static_cast<uint16_t>(port)};
    ReadNameParameter(parameters, target);
    return target;
}

std::vector<std::filesystem::path> ParseSteamLibraryFolders(std::string_view vdf) {
    std::vector<std::filesystem::path> paths;
    size_t at = 0;
    while ((at = vdf.find("\"path\"", at)) != std::string_view::npos) {
        at += 6;
        const size_t open = vdf.find('"', at);
        if (open == std::string_view::npos) {
            break;
        }
        std::string value;
        size_t i = open + 1;
        bool closed = false;
        for (; i < vdf.size(); ++i) {
            if (vdf[i] == '\\' && i + 1 < vdf.size()) {
                value.push_back(vdf[++i]);
            } else if (vdf[i] == '"') {
                closed = true;
                break;
            } else if (vdf[i] == '\n') {
                break;
            } else {
                value.push_back(vdf[i]);
            }
        }
        if (closed && !value.empty()) {
            paths.emplace_back(value);
        }
        at = i;
    }
    return paths;
}

std::vector<std::filesystem::path> CandidateGameDirs(const std::filesystem::path& steamPath,
                                                     const std::vector<std::filesystem::path>& libraries,
                                                     const std::vector<char>& driveLetters) {
    std::vector<std::filesystem::path> roots;
    if (!steamPath.empty()) {
        roots.push_back(steamPath);
    }
    roots.insert(roots.end(), libraries.begin(), libraries.end());
    for (const char drive : driveLetters) {
        const std::string root = std::string(1, drive) + ":\\";
        for (const char* folder : {"Program Files (x86)\\Steam", "Program Files\\Steam", "SteamLibrary", "Steam",
                                   "Games\\Steam", "Games\\SteamLibrary"}) {
            roots.emplace_back(root + folder);
        }
    }
    std::vector<std::filesystem::path> candidates;
    for (const auto& root : roots) {
        const auto candidate = root / "steamapps" / "common" / "Prison Architect";
        bool seen = false;
        for (const auto& existing : candidates) {
            if (EqualsIgnoreCase(existing.generic_string(), candidate.generic_string())) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            candidates.push_back(candidate);
        }
    }
    return candidates;
}

ProxyAction PlanProxyInstall(const std::string& installedHash, const std::string& backupHash,
                             const std::string& bundledHash) {
    if (backupHash.empty()) {
        return installedHash == kStockPopsSha256 ? ProxyAction::Install : ProxyAction::UnknownDll;
    }
    if (backupHash != kStockPopsSha256) {
        return ProxyAction::UnknownDll;
    }
    return installedHash == bundledHash ? ProxyAction::UpToDate : ProxyAction::Update;
}

std::vector<std::string> GameArguments(const JoinTarget& target, const std::string& password,
                                       const std::string& playerName, const std::string& steamId,
                                       const std::string& package) {
    std::vector<std::string> arguments = {"--launched-from-launcher",
                                          "--prisonmp-connect=" + target.host + ":" + std::to_string(target.port)};
    if (!password.empty()) {
        arguments.push_back("--prisonmp-password=" + password);
    }
    if (!playerName.empty()) {
        arguments.push_back("--prisonmp-name=" + playerName);
    }
    if (!steamId.empty()) {
        arguments.push_back("--prisonmp-steamid=" + steamId);
    }
    arguments.push_back(std::string("--prisonmp-launcher=") + kVersion);
    if (!package.empty()) {
        arguments.push_back("--prisonmp-package=" + package);
    }
    return arguments;
}

std::string DetectPackage(const std::filesystem::path& dir) {
    std::error_code error;
    if (std::filesystem::exists(dir / "unins000.exe", error)) {
        return "installer";
    }
    return std::filesystem::exists(dir / "version.txt", error) ? "zip" : "";
}

bool NewerRelease(std::string_view a, std::string_view b) {
    return prisonmp::NewerRelease(a, b);
}

std::string ReleaseFromLatestLocation(std::string_view location) {
    constexpr std::string_view kTag = "/releases/tag/v";
    const size_t at = location.rfind(kTag);
    if (at == std::string_view::npos) {
        return {};
    }
    std::string_view release = location.substr(at + kTag.size());
    release = release.substr(0, release.find_first_of("?#/ \r\n"));
    // Numbers and dots only: it goes into a file name and an address.
    if (release.empty() || release.size() > 20 || release.find_first_not_of("0123456789.") != std::string_view::npos ||
        !NewerRelease(release, "0.0.0")) {
        return {};
    }
    return std::string(release);
}

std::string ReleaseFileUrl(std::string_view base, std::string_view release, std::string_view file) {
    return std::string(base) + "/releases/download/v" + std::string(release) + "/" + std::string(file);
}

std::string InstallerFileName(std::string_view release) {
    return "PrisonMP-Setup-v" + std::string(release) + ".exe";
}

std::string ChecksumFor(std::string_view sums, std::string_view file) {
    while (!sums.empty()) {
        const size_t end = sums.find('\n');
        std::string_view line = sums.substr(0, end);
        sums = end == std::string_view::npos ? std::string_view() : sums.substr(end + 1);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.remove_suffix(1);
        }
        // "HASH  NAME", or "HASH *NAME" for a file read as binary.
        if (line.size() < 66 || line.substr(0, 64).find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos ||
            line[64] != ' ') {
            continue;
        }
        std::string_view name = line.substr(65);
        if (!name.empty() && (name.front() == ' ' || name.front() == '*')) {
            name.remove_prefix(1);
        }
        if (name == file) {
            std::string hash(line.substr(0, 64));
            std::transform(hash.begin(), hash.end(), hash.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return hash;
        }
    }
    return {};
}

std::string WriteUpdateLater(std::string_view release, uint64_t day) {
    return std::string(release) + " " + std::to_string(day) + "\n";
}

bool UpdatePutOffToday(std::string_view remembered, std::string_view release, uint64_t day) {
    return remembered == std::string(release) + " " + std::to_string(day) + "\n";
}

std::string CarryOnLink(std::string_view link) {
    if (link.empty() || link.size() > 300 || !ParseJoinUri(link)) {
        return {};
    }
    for (const char c : link) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!plain && std::string_view(":/?=&%._~-").find(c) == std::string_view::npos) {
            return {};
        }
    }
    return std::string(link);
}

bool IsLoopbackUpdateBase(std::string_view base) {
    constexpr std::string_view kLoopback = "http://127.0.0.1:";
    if (base.substr(0, kLoopback.size()) != kLoopback) {
        return false;
    }
    const std::string_view rest = base.substr(kLoopback.size());
    const size_t slash = rest.find('/');
    const std::string_view port = rest.substr(0, slash);
    return IsDigits(port) && port.size() <= 5 && rest.find_first_of(" \r\n\"<>") == std::string_view::npos;
}

SteamAccount ParseSteamAccount(std::string_view vdf) {
    // Tokens are quoted strings (with backslash escapes) and braces; the
    // users block holds one block per account of key/value pairs.
    std::vector<std::string> tokens;
    for (size_t i = 0; i < vdf.size(); ++i) {
        const char c = vdf[i];
        if (c == '{' || c == '}') {
            tokens.emplace_back(1, c);
        } else if (c == '"') {
            std::string value = "\"";
            for (++i; i < vdf.size() && vdf[i] != '"'; ++i) {
                if (vdf[i] == '\\' && i + 1 < vdf.size()) {
                    ++i;
                }
                value.push_back(vdf[i]);
            }
            tokens.push_back(std::move(value));
        }
    }
    SteamAccount first;
    int depth = 0;
    std::string accountId;
    std::map<std::string, std::string> account;
    const auto finishAccount = [&]() -> SteamAccount {
        const auto name = account.find("PersonaName");
        const auto recent = account.find("MostRecent");
        SteamAccount chosen;
        if (name != account.end() && !name->second.empty()) {
            SteamAccount found;
            found.name = name->second;
            const bool numeric = !accountId.empty() && accountId.size() <= 20 && accountId[0] != '0' &&
                                 std::all_of(accountId.begin(), accountId.end(),
                                             [](char c) { return c >= '0' && c <= '9'; });
            found.steamId = numeric ? accountId : std::string();
            if (recent != account.end() && recent->second == "1") {
                chosen = found;
            } else if (first.name.empty()) {
                first = found;
            }
        }
        account.clear();
        return chosen;
    };
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i] == "{") {
            ++depth;
            if (depth == 2) {
                accountId = i > 0 && tokens[i - 1].front() == '"' ? tokens[i - 1].substr(1) : std::string();
            }
        } else if (tokens[i] == "}") {
            if (depth == 2) {
                if (SteamAccount chosen = finishAccount(); !chosen.name.empty()) {
                    return chosen;
                }
            }
            --depth;
        } else if (depth == 2 && i + 1 < tokens.size() && tokens[i + 1].front() == '"') {
            account[tokens[i].substr(1)] = tokens[i + 1].substr(1);
            ++i;
        }
    }
    return first;
}

std::string ParseSteamPersonaName(std::string_view vdf) {
    return ParseSteamAccount(vdf).name;
}

std::wstring QuoteArgument(const std::wstring& argument) {
    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return argument;
    }
    std::wstring quoted = L"\"";
    size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
        } else {
            quoted.append(backslashes, L'\\');
        }
        backslashes = 0;
        quoted.push_back(c);
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

std::optional<std::filesystem::path> ReadSettingsGameDir(std::string_view text) {
    const std::string value = SettingsValue(text, "game_dir=");
    return value.empty() ? std::nullopt : std::optional(std::filesystem::u8path(value));
}

std::string ReadSettingsPlayerName(std::string_view text) {
    std::string name = SettingsValue(text, "name=");
    return CheckPlayerName(name) == PlayerNameProblem::None ? name : std::string();
}

std::string WriteSettings(const std::filesystem::path& gameDir, const std::string& playerName) {
    std::string text = "# PrisonMP launcher settings\n";
    if (!gameDir.empty()) {
        text += "game_dir=" + gameDir.u8string() + "\n";
    }
    if (!playerName.empty()) {
        text += "name=" + playerName + "\n";
    }
    return text;
}

}
