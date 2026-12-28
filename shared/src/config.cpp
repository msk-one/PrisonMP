#include "prisonmp/config.h"
#include "prisonmp/dlc.h"
#include "prisonmp/protocol.h"
#include "prisonmp/server_menu.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <utility>

namespace prisonmp {
namespace {

bool IsAsciiWhitespace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

bool IsControl(char c) {
    const unsigned char value = static_cast<unsigned char>(c);
    return value < 0x20 || value == 0x7F;
}

std::string_view Trim(std::string_view value) {
    while (!value.empty() && IsAsciiWhitespace(value.front())) {
        value.remove_prefix(1);
    }
    while (!value.empty() && IsAsciiWhitespace(value.back())) {
        value.remove_suffix(1);
    }
    return value;
}

// Matches [a-z][a-z0-9_]{0,31}.
bool IsIdentifier(std::string_view value) {
    if (value.empty() || value.size() > 32) {
        return false;
    }
    if (value.front() < 'a' || value.front() > 'z') {
        return false;
    }
    for (const char c : value) {
        const bool alpha = c >= 'a' && c <= 'z';
        const bool digit = c >= '0' && c <= '9';
        if (!alpha && !digit && c != '_') {
            return false;
        }
    }
    return true;
}

bool ParseInteger(std::string_view value, long& out) {
    if (value.empty()) {
        return false;
    }
    const auto result = std::from_chars(value.data(), value.data() + value.size(), out, 10);
    return result.ec == std::errc() && result.ptr == value.data() + value.size();
}

struct PendingResourceSetting {
    std::string resource;
    std::string key;
    std::string value;
};

std::string LinePrefix(size_t lineNumber) {
    return "line " + std::to_string(lineNumber) + ": ";
}

// The connection limits: 0 (off) or least to most. The lower ends still let a
// full room of eight in from one address.
struct LimitKey {
    std::string_view key;
    long least;
    long most;
    uint32_t& (*Field)(ServerConfig& config);
};

constexpr LimitKey kLimitKeys[] = {
    {"address_pending_max", 8, 64, [](ServerConfig& c) -> uint32_t& { return c.addressLimits.pendingMax; }},
    {"address_connects_per_minute", 30, 6000,
     [](ServerConfig& c) -> uint32_t& { return c.addressLimits.connectsPerMinute; }},
    {"address_joins_per_minute", 2, 600, [](ServerConfig& c) -> uint32_t& { return c.addressLimits.joinsPerMinute; }},
    {"session_deadline_seconds", 10, 3600, [](ServerConfig& c) -> uint32_t& { return c.sessionDeadlineSeconds; }},
    {"chat_lines_per_minute", 6, 600, [](ServerConfig& c) -> uint32_t& { return c.chatLinesPerMinute; }},
    {"chat_burst", 1, 30, [](ServerConfig& c) -> uint32_t& { return c.chatBurst; }},
};

const LimitKey* FindLimitKey(std::string_view key) {
    for (const LimitKey& limit : kLimitKeys) {
        if (limit.key == key) {
            return &limit;
        }
    }
    return nullptr;
}

struct WorldOptionKey {
    std::string_view key;
    std::optional<bool> WorldOptions::* option;
};

const WorldOptionKey kWorldOptionKeys[] = {
    {"gangs", &WorldOptions::gangs},
    {"staff_needs", &WorldOptions::staffNeeds},
    {"escape_plans", &WorldOptions::escapePlans},
    {"events", &WorldOptions::events},
    {"continuous_intake", &WorldOptions::continuousIntake},
    {"fog_of_war", &WorldOptions::fogOfWar},
    {"weather", &WorldOptions::weather},
    {"unlimited_funds", &WorldOptions::unlimitedFunds},
    {"cheats", &WorldOptions::cheats},
};

const WorldOptionKey* FindWorldOptionKey(std::string_view key) {
    for (const WorldOptionKey& option : kWorldOptionKeys) {
        if (option.key == key) {
            return &option;
        }
    }
    return nullptr;
}

// Decimal, or 0x followed by hex digits, in 0-32767.
bool ParseContentMask(std::string_view value, uint32_t& out) {
    int base = 10;
    if (value.size() > 2 && value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) {
        value.remove_prefix(2);
        base = 16;
    }
    if (value.empty()) {
        return false;
    }
    uint32_t parsed = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed, base);
    if (result.ec != std::errc() || result.ptr != value.data() + value.size() || parsed > 0x7fffu) {
        return false;
    }
    out = parsed;
    return true;
}

} // namespace

bool ListensOnLoopback(const ServerConfig& config) {
    return config.listenHost == "localhost" || config.listenHost == "::1" || config.listenHost.rfind("127.", 0) == 0;
}

bool ValidatePublicServer(const ServerConfig& config, std::string& error) {
    if (ListensOnLoopback(config)) {
        return true;
    }
    if (config.joinPassword.empty() && !config.openServer) {
        error = "public listen_host requires join_password, or open_server=1 to let anyone join without one";
        return false;
    }
    if (config.stockRpcPolicy != StockRpcPolicyMode::Enforce) {
        error = "public listen_host requires stock_rpc_policy=enforce";
        return false;
    }
    return true;
}

bool ParseServerConfig(std::string_view text, ServerConfig& out, std::string& error) {
    ServerConfig config;
    std::set<std::string> seenKeys;
    std::vector<PendingResourceSetting> pendingSettings;
    bool hasVersion = false;

    size_t position = 0;
    size_t lineNumber = 0;
    while (position <= text.size()) {
        ++lineNumber;
        const size_t newline = text.find('\n', position);
        std::string_view line =
            newline == std::string_view::npos ? text.substr(position) : text.substr(position, newline - position);
        position = newline == std::string_view::npos ? text.size() + 1 : newline + 1;

        // Tolerate CRLF by stripping exactly one trailing carriage return.
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        line = Trim(line);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        for (const char c : line) {
            if (IsControl(c)) {
                error = LinePrefix(lineNumber) + "control character in line";
                return false;
            }
        }

        AceCommand ace;
        bool isAceVerb = false;
        std::string aceError;
        if (ParseAceCommand(line, ace, aceError, isAceVerb)) {
            if (config.aceCommands.size() >= kMaxAceRules + kMaxPrincipalLinks) {
                error = LinePrefix(lineNumber) + "too many permission lines";
                return false;
            }
            config.aceCommands.push_back(std::move(ace));
            continue;
        }
        if (isAceVerb) {
            error = LinePrefix(lineNumber) + aceError;
            return false;
        }

        const size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            error = LinePrefix(lineNumber) + "expected key=value";
            return false;
        }
        const std::string_view key = Trim(line.substr(0, equals));
        const std::string_view value = Trim(line.substr(equals + 1));
        if (key.empty()) {
            error = LinePrefix(lineNumber) + "empty key";
            return false;
        }
        if (!seenKeys.insert(std::string(key)).second) {
            error = LinePrefix(lineNumber) + "duplicate key '" + std::string(key) + "'";
            return false;
        }

        if (key.find('.') != std::string_view::npos) {
            const size_t dot = key.find('.');
            const std::string_view resource = key.substr(0, dot);
            const std::string_view setting = key.substr(dot + 1);
            if (!IsIdentifier(resource) || !IsIdentifier(setting)) {
                error = LinePrefix(lineNumber) + "invalid resource setting key '" + std::string(key) +
                        "' (expected selected-resource.declared-key)";
                return false;
            }
            pendingSettings.push_back(
                PendingResourceSetting{std::string(resource), std::string(setting), std::string(value)});
            continue;
        }

        if (key == "config_version") {
            long version = 0;
            if (!ParseInteger(value, version) || version != 1) {
                error = LinePrefix(lineNumber) + "unsupported config_version '" + std::string(value) +
                        "' (expected 1)";
                return false;
            }
            hasVersion = true;
        } else if (key == "server_name") {
            if (value.empty() || value.size() > 63) {
                error = LinePrefix(lineNumber) + "server_name must be 1-63 characters";
                return false;
            }
            config.serverName = std::string(value);
        } else if (key == "server_message") {
            std::string message(value);
            for (size_t at = message.find("\\n"); at != std::string::npos; at = message.find("\\n", at + 1)) {
                message.replace(at, 2, "\n");
            }
            if (!message.empty() && !ValidMenuMessage(message)) {
                error = LinePrefix(lineNumber) + "server_message must be up to " +
                        std::to_string(kMaxMenuMessageBytes) + " bytes of plain UTF-8 text on up to " +
                        std::to_string(kMaxMenuMessageLines) + " lines (\\n starts a new one)";
                return false;
            }
            config.serverMessage = std::move(message);
        } else if (key == "listen_host") {
            if (value.empty()) {
                error = LinePrefix(lineNumber) + "listen_host must not be empty";
                return false;
            }
            config.listenHost = std::string(value);
        } else if (key == "listen_port") {
            long port = 0;
            if (!ParseInteger(value, port) || port < 1 || port > 65535) {
                error = LinePrefix(lineNumber) + "listen_port must be an integer in 1-65535";
                return false;
            }
            config.listenPort = static_cast<uint16_t>(port);
        } else if (key == "max_players") {
            long players = 0;
            if (!ParseInteger(value, players) || players < 1 || players > 8) {
                error = LinePrefix(lineNumber) + "max_players must be an integer in 1-8";
                return false;
            }
            config.maxPlayers = static_cast<int>(players);
        } else if (key == "mode") {
            if (value == "stock_compat") {
                error = LinePrefix(lineNumber) +
                        "mode=stock_compat is no longer supported (use mode=standalone or remove the line)";
                return false;
            }
            if (value != "standalone") {
                error = LinePrefix(lineNumber) + "unknown mode '" + std::string(value) + "' (expected standalone)";
                return false;
            }
        } else if (key == "host_key") {
            config.hostKeyIgnored = true;
        } else if (key == "join_password") {
            const bool printable = std::all_of(value.begin(), value.end(), [](char c) {
                return static_cast<unsigned char>(c) > 0x20 && static_cast<unsigned char>(c) < 0x7f;
            });
            if (value.empty() || value.size() > kMaxJoinSecretBytes || !printable) {
                error = LinePrefix(lineNumber) + "join_password must be 1-64 printable characters without spaces";
                if (value.empty()) {
                    error += " (for a server without a password remove the line and set open_server=1)";
                }
                return false;
            }
            config.joinPassword = std::string(value);
        } else if (key == "open_server") {
            if (value != "0" && value != "1") {
                error = LinePrefix(lineNumber) + "open_server must be 0 or 1";
                return false;
            }
            config.openServer = value == "1";
        } else if (key == "stock_rpc_policy") {
            if (value == "observe") {
                config.stockRpcPolicy = StockRpcPolicyMode::Observe;
            } else if (value == "enforce") {
                config.stockRpcPolicy = StockRpcPolicyMode::Enforce;
            } else {
                error = LinePrefix(lineNumber) + "unknown stock_rpc_policy '" + std::string(value) +
                        "' (expected observe or enforce)";
                return false;
            }
        } else if (key == "public_listing") {
            if (value != "0" && value != "1") {
                error = LinePrefix(lineNumber) + "public_listing must be 0 or 1";
                return false;
            }
            config.publicListing = value == "1";
        } else if (key == "master_server") {
            const size_t colon = value.rfind(':');
            long port = 0;
            if (colon == std::string_view::npos || colon == 0 || colon + 1 >= value.size() ||
                !ParseInteger(value.substr(colon + 1), port) || port < 1 || port > 65535 ||
                value.find_first_of(" \t") != std::string_view::npos) {
                error = LinePrefix(lineNumber) + "master_server must be HOST:PORT";
                return false;
            }
            config.masterServer = std::string(value);
        } else if (const LimitKey* limit = FindLimitKey(key)) {
            long number = 0;
            if (!ParseInteger(value, number) || (number != 0 && (number < limit->least || number > limit->most))) {
                error = LinePrefix(lineNumber) + std::string(key) + " must be 0 or " + std::to_string(limit->least) +
                        "-" + std::to_string(limit->most);
                return false;
            }
            limit->Field(config) = static_cast<uint32_t>(number);
        } else if (key == "speed_control") {
            if (value != "everyone" && value != "host" && value != "server") {
                error = LinePrefix(lineNumber) + "unknown speed_control '" + std::string(value) +
                        "' (game speed is fixed at 1x; remove the line)";
                return false;
            }
            config.speedControlIgnored = true;
        } else if (key == "sync_check_seconds") {
            long seconds = 0;
            if (!ParseInteger(value, seconds) || seconds < 0 || seconds > 3600) {
                error = LinePrefix(lineNumber) + "sync_check_seconds must be an integer in 0-3600";
                return false;
            }
            config.syncCheckSeconds = static_cast<uint32_t>(seconds);
        } else if (key == "log_path") {
            config.logPath = std::string(value);
        } else if (key == "world") {
            if (value.empty() || value.size() > 1024) {
                error = LinePrefix(lineNumber) + "world must be a path of 1-1024 bytes";
                return false;
            }
            config.worldPath = std::string(value);
        } else if (key == "checkpoint_seconds") {
            long seconds = 0;
            if (!ParseInteger(value, seconds) || seconds < 0 || seconds > 86400) {
                error = LinePrefix(lineNumber) + "checkpoint_seconds must be an integer in 0-86400";
                return false;
            }
            config.checkpointSeconds = static_cast<uint32_t>(seconds);
        } else if (key == "checkpoint_path") {
            if (value.empty() || value.size() > 1024) {
                error = LinePrefix(lineNumber) + "checkpoint_path must be a path of 1-1024 bytes";
                return false;
            }
            config.checkpointPath = std::string(value);
        } else if (key == "content_mask") {
            uint32_t mask = 0;
            if (!ParseContentMask(value, mask)) {
                error = LinePrefix(lineNumber) + "content_mask must be an integer in 0-32767 (decimal or 0x hex)";
                return false;
            }
            config.contentMask = mask;
        } else if (key == "required_dlc") {
            std::string why;
            uint16_t mask = 0;
            if (!ParseDlcList(value, mask, why)) {
                error = LinePrefix(lineNumber) + "required_dlc: " + why;
                return false;
            }
            config.requiredDlc = mask;
        } else if (key == "failure_conditions") {
            if (value != "0" && value != "1") {
                error = LinePrefix(lineNumber) + "failure_conditions must be 0 or 1";
                return false;
            }
            config.failureConditions = value == "1";
        } else if (key == "update_notice") {
            if (value != "0" && value != "1") {
                error = LinePrefix(lineNumber) + "update_notice must be 0 or 1";
                return false;
            }
            config.updateNotice = value == "1";
        } else if (key == "staff_budget_limit") {
            if (value != "0" && value != "1") {
                error = LinePrefix(lineNumber) + "staff_budget_limit must be 0 or 1";
                return false;
            }
            config.staffBudgetLimit = value == "1";
        } else if (const WorldOptionKey* option = FindWorldOptionKey(key)) {
            if (value != "0" && value != "1") {
                error = LinePrefix(lineNumber) + std::string(key) + " must be 0 or 1";
                return false;
            }
            config.worldOptions.*(option->option) = value == "1";
        } else if (key == "resource_root") {
            config.resourceRoot = std::string(value);
        } else if (key == "resource_data") {
            if (value.empty() || value.size() > 1024) {
                error = LinePrefix(lineNumber) + "resource_data must be a path of 1-1024 bytes";
                return false;
            }
            config.resourceDataPath = std::string(value);
        } else if (key == "admin_web") {
            const size_t colon = value.rfind(':');
            uint32_t port = 0;
            const std::string_view portText = colon == std::string_view::npos ? std::string_view() : value.substr(colon + 1);
            const bool digits = !portText.empty() && portText.size() <= 5 &&
                                std::all_of(portText.begin(), portText.end(), [](char c) { return c >= '0' && c <= '9'; });
            if (digits) {
                port = static_cast<uint32_t>(std::stoul(std::string(portText)));
            }
            if (!value.empty() && (colon == 0 || colon == std::string_view::npos || !digits || port == 0 || port > 65535)) {
                error = LinePrefix(lineNumber) + "admin_web must be HOST:PORT, such as 127.0.0.1:40120, or empty";
                return false;
            }
            config.adminWebHost = value.empty() ? std::string() : std::string(value.substr(0, colon));
            config.adminWebPort = static_cast<uint16_t>(port);
        } else if (key == "admin_token_path") {
            if (value.empty() || value.size() > 1024) {
                error = LinePrefix(lineNumber) + "admin_token_path must be a path of 1-1024 bytes";
                return false;
            }
            config.adminTokenPath = std::string(value);
        } else if (key == "host_admin") {
            if (value != "0" && value != "1") {
                error = LinePrefix(lineNumber) + "host_admin must be 0 or 1";
                return false;
            }
            config.hostAdmin = value == "1";
        } else if (key == "identity_path" || key == "bans_path" || key == "ops_path" || key == "ip_key_path" ||
                   key == "host_key_path") {
            if (value.empty() || value.size() > 1024) {
                error = LinePrefix(lineNumber) + std::string(key) + " must be a path of 1-1024 bytes";
                return false;
            }
            (key == "identity_path" ? config.identityPath
             : key == "bans_path"   ? config.bansPath
             : key == "ops_path"    ? config.opsPath
             : key == "host_key_path" ? config.hostKeyPath
                                    : config.ipKeyPath) = std::string(value);
        } else if (key == "workshop_fetch") {
            if (value != "0" && value != "1") {
                error = LinePrefix(lineNumber) + "workshop_fetch must be 0 or 1";
                return false;
            }
            config.workshopFetch = value == "1";
        } else if (key == "workshop_mirror") {
            config.workshopMirror = std::string(value);
        } else if (key == "mod_root") {
            if (value.empty()) {
                error = LinePrefix(lineNumber) + "mod_root must not be empty";
                return false;
            }
            config.modRoot = std::string(value);
        } else if (key == "mods") {
            std::set<std::string> uniqueNames;
            size_t start = 0;
            while (start < value.size()) {
                const size_t comma = value.find(',', start);
                const std::string_view name =
                    comma == std::string_view::npos ? value.substr(start) : value.substr(start, comma - start);
                if (!IsValidModName(name)) {
                    error = LinePrefix(lineNumber) + "invalid mod folder name '" + std::string(name) + "'";
                    return false;
                }
                std::string lower(name);
                for (char& c : lower) {
                    c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
                }
                if (!uniqueNames.insert(lower).second) {
                    error = LinePrefix(lineNumber) + "duplicate mod '" + std::string(name) + "'";
                    return false;
                }
                if (config.mods.size() == kMaxMods) {
                    error = LinePrefix(lineNumber) + "more than " + std::to_string(kMaxMods) + " mods";
                    return false;
                }
                config.mods.emplace_back(name);
                if (comma == std::string_view::npos) {
                    break;
                }
                start = comma + 1;
            }
        } else if (key == "resources") {
            std::set<std::string> uniqueNames;
            size_t start = 0;
            while (start < value.size()) {
                const size_t comma = value.find(',', start);
                const std::string_view name =
                    comma == std::string_view::npos ? value.substr(start) : value.substr(start, comma - start);
                if (name.empty()) {
                    error = LinePrefix(lineNumber) + "empty resource name in resources";
                    return false;
                }
                if (!IsIdentifier(name)) {
                    error = LinePrefix(lineNumber) + "invalid resource name '" + std::string(name) +
                            "' (expected [a-z][a-z0-9_]{0,31})";
                    return false;
                }
                if (!uniqueNames.insert(std::string(name)).second) {
                    error = LinePrefix(lineNumber) + "duplicate resource name '" + std::string(name) + "'";
                    return false;
                }
                config.resources.emplace_back(name);
                if (comma == std::string_view::npos) {
                    break;
                }
                start = comma + 1;
            }
        } else {
            error = LinePrefix(lineNumber) + "unknown key '" + std::string(key) + "'";
            return false;
        }
    }

    if (!hasVersion) {
        error = "missing config_version (expected config_version=1)";
        return false;
    }
    if (config.openServer && !config.joinPassword.empty()) {
        error = "open_server=1 and join_password contradict each other: remove one of them";
        return false;
    }
    if (!ValidatePublicServer(config, error)) {
        return false;
    }
    for (const PendingResourceSetting& setting : pendingSettings) {
        const bool declared =
            std::find(config.resources.begin(), config.resources.end(), setting.resource) != config.resources.end();
        if (!declared) {
            error = "resource setting '" + setting.resource + "." + setting.key + "' targets undeclared resource '" +
                    setting.resource + "'";
            return false;
        }
        config.resourceSettings[setting.resource][setting.key] = setting.value;
    }

    out = std::move(config);
    return true;
}

bool LoadServerConfig(const std::filesystem::path& path, ServerConfig& out, std::string& error) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = "cannot open config file '" + path.string() + "'";
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (stream.bad()) {
        error = "cannot read config file '" + path.string() + "'";
        return false;
    }
    return ParseServerConfig(text, out, error);
}

} // namespace prisonmp
