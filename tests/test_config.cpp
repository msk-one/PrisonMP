#include "prisonmp/config.h"
#include "prisonmp/client_options.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "test_support.h"

namespace {

using prisonmp::LoadServerConfig;
using prisonmp::ParseServerConfig;
using prisonmp::ServerConfig;

const char kFullConfig[] =
    "config_version=1\n"
    "server_name=Test Server\n"
    "listen_host=0.0.0.0\n"
    "listen_port=28000\n"
    "max_players=4\n"
    "join_password=open-sesame\n"
    "host_key=k3y!\n"
    "stock_rpc_policy=enforce\n"
    "mode=standalone\n"
    "log_path=logs/server.log\n"
    "resource_root=resources\n"
    "resources=world_rules,extra_pack\n"
    "world_rules.spawn_radius=12\n";

bool FailsWith(const std::string& text, const std::string& needle) {
    ServerConfig config;
    std::string error;
    if (ParseServerConfig(text, config, error)) {
        return false;
    }
    return error.find(needle) != std::string::npos;
}

} // namespace

PRISONMP_TEST(config_accepts_standalone_defaults) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error));
    Check(config.serverName == "PrisonMP");
    Check(config.listenHost == "127.0.0.1");
    Check(config.listenPort == 27150 && config.maxPlayers == 8);
    Check(config.logPath.empty() && config.resourceRoot.empty());
    Check(config.resources.empty() && config.resourceSettings.empty());
}

PRISONMP_TEST(config_accepts_full_configuration) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig(kFullConfig, config, error));
    Check(config.serverName == "Test Server");
    Check(config.listenHost == "0.0.0.0");
    Check(config.listenPort == 28000);
    Check(config.maxPlayers == 4);
    Check(config.joinPassword == "open-sesame" && config.hostKeyIgnored);
    Check(config.logPath == "logs/server.log");
    Check(config.resourceRoot == "resources");
    Check(config.resources.size() == 2);
    Check(config.resources[0] == "world_rules" && config.resources[1] == "extra_pack");
    Check(config.resourceSettings.at("world_rules").at("spawn_radius") == "12");
}

PRISONMP_TEST(config_accepts_crlf_comments_and_blank_lines) {
    ServerConfig config;
    std::string error;
    const std::string text =
        "# server configuration\r\n"
        "\r\n"
        "   # indented comment\r\n"
        "config_version=1\r\n"
        "   \r\n"
        "listen_port = 28001\r\n";
    Check(ParseServerConfig(text, config, error));
    Check(config.listenPort == 28001);
}

PRISONMP_TEST(config_accepts_empty_resource_list) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\nresources=\n", config, error));
    Check(config.resources.empty());
}

PRISONMP_TEST(config_accepts_resource_data_path) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error));
    Check(config.resourceDataPath.empty());
    Check(ParseServerConfig("config_version=1\nresource_data=saves/kvp\n", config, error));
    Check(config.resourceDataPath == "saves/kvp");
    Check(FailsWith("config_version=1\nresource_data=\n", "resource_data"));
}

PRISONMP_TEST(config_rejects_missing_version) {
    Check(FailsWith("listen_port=27150\n", "config_version"));
}

PRISONMP_TEST(config_rejects_bad_version) {
    Check(FailsWith("config_version=2\n", "config_version"));
    Check(FailsWith("config_version=abc\n", "config_version"));
    Check(FailsWith("config_version=1.0\n", "config_version"));
}

PRISONMP_TEST(config_rejects_duplicate_key) {
    Check(FailsWith("config_version=1\nmax_players=4\nmax_players=5\n", "duplicate"));
    Check(FailsWith("config_version=1\nconfig_version=1\n", "duplicate"));
}

PRISONMP_TEST(config_rejects_malformed_line) {
    Check(FailsWith("config_version=1\nno equals sign\n", "="));
}

PRISONMP_TEST(config_rejects_empty_key) {
    Check(FailsWith("config_version=1\n=value\n", "key"));
}

PRISONMP_TEST(config_rejects_unknown_key) {
    ServerConfig config;
    std::string error;
    Check(!ParseServerConfig("config_version=1\nunknown=true\n", config, error));
    Check(error.find("unknown") != std::string::npos);
}

PRISONMP_TEST(config_rejects_zero_players) {
    Check(FailsWith("config_version=1\nmax_players=0\n", "max_players"));
}

PRISONMP_TEST(config_rejects_too_many_players) {
    Check(FailsWith("config_version=1\nmax_players=9\n", "max_players"));
}

PRISONMP_TEST(config_rejects_zero_port) {
    Check(FailsWith("config_version=1\nlisten_port=0\n", "listen_port"));
}

PRISONMP_TEST(config_rejects_out_of_range_port) {
    Check(FailsWith("config_version=1\nlisten_port=65536\n", "listen_port"));
    Check(FailsWith("config_version=1\nlisten_port=-1\n", "listen_port"));
    Check(FailsWith("config_version=1\nlisten_port=999999999999999999999\n", "listen_port"));
}

PRISONMP_TEST(config_accepts_final_line_without_newline) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\nlisten_port=28002", config, error));
    Check(config.listenPort == 28002);
}

PRISONMP_TEST(config_accepts_resource_setting_before_declaration) {
    ServerConfig config;
    std::string error;
    const std::string text =
        "config_version=1\n"
        "world_rules.x=1\n"
        "resources=world_rules\n";
    Check(ParseServerConfig(text, config, error));
    Check(config.resourceSettings.at("world_rules").at("x") == "1");
}

PRISONMP_TEST(config_rejects_nonnumeric_port) {
    Check(FailsWith("config_version=1\nlisten_port=abc\n", "listen_port"));
    Check(FailsWith("config_version=1\nlisten_port=12x\n", "listen_port"));
}

PRISONMP_TEST(config_rejects_empty_server_name) {
    Check(FailsWith("config_version=1\nserver_name=\n", "server_name"));
}

PRISONMP_TEST(config_rejects_long_server_name) {
    Check(FailsWith("config_version=1\nserver_name=" + std::string(64, 'a') + "\n", "server_name"));
}

PRISONMP_TEST(config_rejects_invalid_resource_names) {
    Check(FailsWith("config_version=1\nresources=World\n", "resource"));
    Check(FailsWith("config_version=1\nresources=9lives\n", "resource"));
    Check(FailsWith("config_version=1\nresources=" + std::string(33, 'a') + "\n", "resource"));
    Check(FailsWith("config_version=1\nresources=aa,aa\n", "resource"));
}

PRISONMP_TEST(config_rejects_empty_resource_entry) {
    Check(FailsWith("config_version=1\nresources=a,,b\n", "resource"));
    Check(FailsWith("config_version=1\nresources=,\n", "resource"));
}

PRISONMP_TEST(config_rejects_unknown_resource_setting) {
    Check(FailsWith("config_version=1\nresources=world_rules\nother.key=1\n", "undeclared"));
}

PRISONMP_TEST(config_rejects_malformed_resource_setting_key) {
    Check(FailsWith("config_version=1\nresources=world_rules\nworld_rules.=1\n", "world_rules"));
    Check(FailsWith("config_version=1\nresources=world_rules\nworld_rules.a.b=1\n", "world_rules"));
}

PRISONMP_TEST(config_rejects_duplicate_resource_setting) {
    Check(FailsWith("config_version=1\nresources=world_rules\nworld_rules.x=1\nworld_rules.x=2\n", "duplicate"));
}

PRISONMP_TEST(config_rejects_control_characters) {
    Check(FailsWith(std::string("config_version=1\nserver_name=ab\x01"
                                "c\n"),
                    "control"));
}

// The stock-compat mode is gone: an old server.conf that still asks for it
// fails with a message that says what to change, and mode=standalone keeps
// working.
PRISONMP_TEST(config_rejects_stock_compat_with_a_clear_error) {
    Check(FailsWith("config_version=1\nmode=stock_compat\n",
                    "line 2: mode=stock_compat is no longer supported (use mode=standalone or remove the line)"));
    Check(FailsWith("config_version=1\nlisten_host=127.0.0.5\nmode=stock_compat\n", "no longer supported"));
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\nmode=standalone\n", config, error));
    Check(ParseServerConfig("config_version=1\nlisten_host=127.0.0.5\n", config, error));
    Check(ParseServerConfig("config_version=1\nlisten_host=localhost\n", config, error));
}

PRISONMP_TEST(config_public_listener_requires_join_password) {
    const std::string base = "config_version=1\nlisten_host=0.0.0.0\n";
    Check(FailsWith(base, "public listen_host requires join_password"));
    Check(FailsWith(base + "host_key=abc\n", "public listen_host requires join_password"));
    Check(FailsWith("config_version=1\nlisten_host=203.0.113.7\n", "public listen_host requires join_password"));
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig(base + "join_password=abc\nstock_rpc_policy=enforce\n", config, error));
    Check(!config.hostKeyIgnored);
}

// A public server without a password has to be meant: open_server=1 says so. A
// forgotten or blank password never opens one.
PRISONMP_TEST(config_open_server_is_an_explicit_choice) {
    const std::string base = "config_version=1\nlisten_host=0.0.0.0\n";
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig(base + "open_server=1\n", config, error));
    Check(config.openServer && config.joinPassword.empty());
    Check(config.stockRpcPolicy == prisonmp::StockRpcPolicyMode::Enforce && config.addressLimits.pendingMax == 16);
    Check(ParseServerConfig(base + "join_password=abc\n", config, error) && !config.openServer);
    Check(ParseServerConfig(base + "open_server=0\njoin_password=abc\n", config, error) && !config.openServer);
    Check(ParseServerConfig("config_version=1\nopen_server=1\n", config, error) && config.openServer);

    Check(FailsWith(base, "open_server=1 to let anyone join"));
    Check(FailsWith(base + "open_server=0\n", "public listen_host requires join_password"));
    Check(FailsWith(base + "join_password=\n", "remove the line and set open_server=1"));
    Check(FailsWith(base + "join_password=\nopen_server=1\n", "join_password must be 1-64"));
    Check(FailsWith(base + "open_server=1\njoin_password=abc\n", "contradict"));
    Check(FailsWith(base + "open_server=yes\n", "open_server must be 0 or 1"));
    Check(FailsWith(base + "open_server=1\nstock_rpc_policy=observe\n", "requires stock_rpc_policy=enforce"));
}

// The command line can turn a loopback config into a public one.
PRISONMP_TEST(config_public_rules_hold_for_a_changed_listen_host) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error));
    Check(prisonmp::ValidatePublicServer(config, error));
    config.listenHost = "0.0.0.0";
    Check(!prisonmp::ValidatePublicServer(config, error));
    config.openServer = true;
    Check(prisonmp::ValidatePublicServer(config, error));
    config.stockRpcPolicy = prisonmp::StockRpcPolicyMode::Observe;
    Check(!prisonmp::ValidatePublicServer(config, error));
}

// server.conf.example is public and becomes a working config with either line.
PRISONMP_TEST(config_example_starts_with_a_password_or_open) {
    std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/server.conf.example", std::ios::binary);
    const std::string example((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Check(FailsWith(example, "public listen_host requires join_password"));
    const auto with = [&example](const std::string& line, const std::string& value) {
        std::string text = example;
        const size_t at = text.find("\n# " + line + "\n");
        Check(at != std::string::npos);
        return text.replace(at + 1, line.size() + 2, line + value);
    };
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig(with("join_password=", "abc"), config, error) && config.joinPassword == "abc");
    Check(ParseServerConfig(with("open_server=1", ""), config, error) && config.openServer);
}

// A server.conf from before still has a host key: it starts, whatever the
// value is, and the key is reported as ignored.
PRISONMP_TEST(config_host_key_is_ignored) {
    for (const std::string& value : {std::string("k7mwhq2n9xbd4rtz"), std::string(), std::string("has space"), std::string(65, 'k')}) {
        ServerConfig config;
        std::string error;
        Check(ParseServerConfig("config_version=1\nlisten_host=0.0.0.0\njoin_password=abc\nhost_key=" + value + "\n", config,
                                error));
        Check(config.hostKeyIgnored && config.joinPassword == "abc");
    }
}

PRISONMP_TEST(config_knows_loopback_addresses) {
    ServerConfig config;
    for (const char* host : {"127.0.0.1", "127.0.0.5", "localhost", "::1"}) {
        config.listenHost = host;
        Check(ListensOnLoopback(config));
    }
    for (const char* host : {"0.0.0.0", "192.168.1.20", "203.0.113.7", "play.example.org"}) {
        config.listenHost = host;
        Check(!ListensOnLoopback(config));
    }
}

PRISONMP_TEST(config_stock_rpc_policy_defaults_to_enforce_and_public_requires_enforce) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error));
    Check(config.stockRpcPolicy == prisonmp::StockRpcPolicyMode::Enforce);
    Check(ParseServerConfig("config_version=1\nstock_rpc_policy=observe\n", config, error));
    Check(config.stockRpcPolicy == prisonmp::StockRpcPolicyMode::Observe);
    Check(FailsWith("config_version=1\nstock_rpc_policy=strict\n", "unknown stock_rpc_policy"));
    Check(FailsWith("config_version=1\nlisten_host=0.0.0.0\njoin_password=abc\nhost_key=def\nstock_rpc_policy=observe\n",
                    "public listen_host requires stock_rpc_policy=enforce"));
    Check(ParseServerConfig("config_version=1\nlisten_host=0.0.0.0\njoin_password=abc\nhost_key=def\n", config, error));
}

PRISONMP_TEST(config_sync_check_seconds_defaults_and_bounds) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error));
    Check(config.syncCheckSeconds == 15);
    Check(ParseServerConfig("config_version=1\nsync_check_seconds=0\n", config, error));
    Check(config.syncCheckSeconds == 0);
    Check(ParseServerConfig("config_version=1\nsync_check_seconds=3600\n", config, error));
    Check(config.syncCheckSeconds == 3600);
    Check(FailsWith("config_version=1\nsync_check_seconds=3601\n", "sync_check_seconds must be"));
    Check(FailsWith("config_version=1\nsync_check_seconds=fast\n", "sync_check_seconds must be"));
}

// Game speed is fixed at 1x; the old key still parses so existing configs
// start, and is reported as ignored.
PRISONMP_TEST(config_speed_control_is_ignored) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error));
    Check(!config.speedControlIgnored);
    for (const char* value : {"host", "everyone", "server"}) {
        ServerConfig legacy;
        Check(ParseServerConfig(std::string("config_version=1\nspeed_control=") + value + "\n", legacy, error));
        Check(legacy.speedControlIgnored);
    }
    Check(FailsWith("config_version=1\nspeed_control=admins\n", "unknown speed_control"));
}

PRISONMP_TEST(config_public_listing_and_master_server) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error));
    Check(!config.publicListing && config.masterServer == "hub.prison.mp:27160");
    Check(ParseServerConfig("config_version=1\npublic_listing=1\nmaster_server=127.0.0.1:27163\n", config, error));
    Check(config.publicListing && config.masterServer == "127.0.0.1:27163");
    Check(FailsWith("config_version=1\npublic_listing=yes\n", "public_listing must be 0 or 1"));
    Check(FailsWith("config_version=1\nmaster_server=hub.prison.mp\n", "master_server must be HOST:PORT"));
    Check(FailsWith("config_version=1\nmaster_server=hub.prison.mp:0\n", "master_server must be HOST:PORT"));
}

PRISONMP_TEST(config_failure_conditions_default_off) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error));
    Check(!config.failureConditions);
    Check(ParseServerConfig("config_version=1\nfailure_conditions=1\n", config, error));
    Check(config.failureConditions);
    Check(ParseServerConfig("config_version=1\nfailure_conditions=0\n", config, error));
    Check(!config.failureConditions);
    Check(FailsWith("config_version=1\nfailure_conditions=on\n", "failure_conditions must be 0 or 1"));
}

PRISONMP_TEST(config_staff_budget_limit_default_on) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error) && config.staffBudgetLimit);
    Check(ParseServerConfig("config_version=1\nstaff_budget_limit=0\n", config, error) && !config.staffBudgetLimit);
    Check(ParseServerConfig("config_version=1\nstaff_budget_limit=1\n", config, error) && config.staffBudgetLimit);
    Check(FailsWith("config_version=1\nstaff_budget_limit=off\n", "staff_budget_limit must be 0 or 1"));
}

PRISONMP_TEST(config_host_admin_is_asked_for) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error) && !config.hostAdmin && config.hostKeyPath.empty());
    Check(ParseServerConfig("config_version=1\nhost_admin=1\nhost_key_path=keys/me.key\n", config, error) &&
          config.hostAdmin && config.hostKeyPath == "keys/me.key");
    Check(FailsWith("config_version=1\nhost_admin=yes\n", "host_admin must be 0 or 1"));
    Check(FailsWith("config_version=1\nhost_key_path=\n", "host_key_path must be a path of 1-1024 bytes"));
}

PRISONMP_TEST(config_update_notice_default_on) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error) && config.updateNotice);
    Check(ParseServerConfig("config_version=1\nupdate_notice=0\n", config, error) && !config.updateNotice);
    Check(FailsWith("config_version=1\nupdate_notice=no\n", "update_notice must be 0 or 1"));
}

PRISONMP_TEST(config_chat_limit_keys) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error) && config.chatLinesPerMinute == 60 &&
          config.chatBurst == 5);
    Check(ParseServerConfig("config_version=1\nchat_lines_per_minute=20\nchat_burst=3\n", config, error) &&
          config.chatLinesPerMinute == 20 && config.chatBurst == 3);
    Check(ParseServerConfig("config_version=1\nchat_lines_per_minute=0\n", config, error) &&
          config.chatLinesPerMinute == 0);
    Check(FailsWith("config_version=1\nchat_lines_per_minute=5\n", "chat_lines_per_minute must be 0 or 6-600"));
    Check(FailsWith("config_version=1\nchat_burst=31\n", "chat_burst must be 0 or 1-30"));
}

PRISONMP_TEST(config_required_dlc_reads_names) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error) && config.requiredDlc == 0);
    Check(ParseServerConfig("config_version=1\nrequired_dlc=island-bound,gangs\n", config, error) &&
          config.requiredDlc == ((1u << 5) | (1u << 10)));
    Check(ParseServerConfig("config_version=1\nrequired_dlc=none\n", config, error) && config.requiredDlc == 0);
    Check(ParseServerConfig("config_version=1\nrequired_dlc=\n", config, error) && config.requiredDlc == 0);
    Check(FailsWith("config_version=1\nrequired_dlc=island\n", "required_dlc: unknown DLC \"island\"; the names are "
                                                                "psych-ward,cleared-for-transfer,island-bound"));
}

PRISONMP_TEST(config_world_options_keep_the_world_unless_set) {
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig("config_version=1\n", config, error));
    Check(!config.worldOptions.gangs && !config.worldOptions.staffNeeds && !config.worldOptions.escapePlans &&
          !config.worldOptions.events && !config.worldOptions.continuousIntake && !config.worldOptions.fogOfWar &&
          !config.worldOptions.weather && !config.worldOptions.unlimitedFunds && !config.worldOptions.cheats);
    Check(ParseServerConfig("config_version=1\ngangs=1\nstaff_needs=0\nescape_plans=1\nevents=0\n"
                            "continuous_intake=1\nfog_of_war=0\nweather=1\nunlimited_funds=0\ncheats=1\n",
                            config, error));
    Check(config.worldOptions.gangs == true && config.worldOptions.staffNeeds == false);
    Check(config.worldOptions.escapePlans == true && config.worldOptions.events == false);
    Check(config.worldOptions.continuousIntake == true && config.worldOptions.fogOfWar == false);
    Check(config.worldOptions.weather == true && config.worldOptions.unlimitedFunds == false);
    Check(config.worldOptions.cheats == true);
    Check(FailsWith("config_version=1\ngangs=on\n", "gangs must be 0 or 1"));
    Check(FailsWith("config_version=1\nweather=\n", "weather must be 0 or 1"));
}

PRISONMP_TEST(config_rejects_bad_join_secrets) {
    Check(FailsWith("config_version=1\njoin_password=has space\n", "join_password must be 1-64"));
    Check(FailsWith("config_version=1\njoin_password=\n", "join_password must be 1-64"));
    Check(FailsWith("config_version=1\njoin_password=" + std::string(65, 'k') + "\n", "join_password must be 1-64"));
}

PRISONMP_TEST(config_rejects_bad_mode) {
    Check(FailsWith("config_version=1\nmode=lan\n", "mode"));
    Check(FailsWith("config_version=1\nmode=stockcompat\n", "unknown mode 'stockcompat' (expected standalone)"));
}

PRISONMP_TEST(config_accepts_boundary_values) {
    const std::string text = std::string("config_version=1\n") +
                             "server_name=" + std::string(63, 'n') + "\n" +
                             "listen_port=65535\n" +
                             "max_players=8\n" +
                             "resources=" + std::string(32, 'r') + "\n";
    ServerConfig config;
    std::string error;
    Check(ParseServerConfig(text, config, error));
    Check(config.serverName.size() == 63);
    Check(config.listenPort == 65535);
    Check(config.maxPlayers == 8);
    Check(config.resources.size() == 1);
    Check(config.resources[0].size() == 32);
}

PRISONMP_TEST(config_loads_from_file) {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "prisonmp_task2_test.conf";
    {
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream << "config_version=1\r\nserver_name=File Server\r\n";
    }
    ServerConfig config;
    std::string error;
    Check(LoadServerConfig(path, config, error));
    Check(config.serverName == "File Server");
    Check(config.listenPort == 27150);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    (void)ec;
}

PRISONMP_TEST(config_rejects_missing_file) {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "prisonmp_task2_missing.conf";
    std::error_code ec;
    std::filesystem::remove(path, ec);
    ServerConfig config;
    std::string error;
    Check(!LoadServerConfig(path, config, error));
    Check(!error.empty());
}

namespace {

bool EndpointFails(const std::string& value) {
    std::string host;
    uint16_t port = 0;
    return !prisonmp::ParseClientEndpoint(value, host, port);
}

} // namespace

PRISONMP_TEST(endpoint_accepts_ipv4_host_port) {
    std::string host;
    uint16_t port = 0;
    Check(prisonmp::ParseClientEndpoint("127.0.0.1:27150", host, port));
    Check(host == "127.0.0.1");
    Check(port == 27150);
}

PRISONMP_TEST(endpoint_accepts_hostname) {
    std::string host;
    uint16_t port = 0;
    Check(prisonmp::ParseClientEndpoint("example.org:1", host, port));
    Check(host == "example.org");
    Check(port == 1);
}

PRISONMP_TEST(endpoint_rejects_empty_value) {
    Check(EndpointFails(""));
}

PRISONMP_TEST(endpoint_rejects_empty_host) {
    Check(EndpointFails(":27150"));
}

PRISONMP_TEST(endpoint_rejects_missing_colon) {
    Check(EndpointFails("127.0.0.1"));
}

PRISONMP_TEST(endpoint_rejects_empty_port) {
    Check(EndpointFails("127.0.0.1:"));
}

PRISONMP_TEST(endpoint_rejects_nonnumeric_port) {
    Check(EndpointFails("127.0.0.1:abc"));
}

PRISONMP_TEST(endpoint_rejects_zero_port) {
    Check(EndpointFails("127.0.0.1:0"));
}

PRISONMP_TEST(endpoint_rejects_out_of_range_port) {
    Check(EndpointFails("127.0.0.1:65536"));
}

PRISONMP_TEST(endpoint_rejects_trailing_characters) {
    Check(EndpointFails("127.0.0.1:27150x"));
}
