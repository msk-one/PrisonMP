#include "test_support.h"

#include "game_session.h"
#include "launcher_core.h"
#include "operator_console.h"
#include "resource_manager.h"

#include "prisonmp/access_control.h"
#include "prisonmp/config.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define PRISONMP_GETPID _getpid
#else
#include <unistd.h>
#define PRISONMP_GETPID getpid
#endif

// Admin and permissions: identity proofs, ACE rules, the ban list, their
// config and console grammar, the launcher's SteamID, and the script API.

namespace {

using prisonmp::AccessControl;
using prisonmp::AceCommand;
using prisonmp::BanList;
using prisonmp::OperatorCommand;
using prisonmp::OperatorCommandKind;
using prisonmp::ResourceHostActions;
using prisonmp::ResourceManager;
using prisonmp::ResourcePackage;
using prisonmp::ScriptValue;
using prisonmp::ScriptValueType;

namespace fs = std::filesystem;
namespace launcher = prisonmp::launcher;

const std::string kAdmin = "license:" + std::string(40, 'a');
const std::string kPlayer = "license:" + std::string(40, 'b');
const std::string kSteam = "steam:76561197960287930";

fs::path TempPath(const std::string& name) {
    const fs::path path =
        fs::temp_directory_path() / ("prisonmp-access-" + name + "-" + std::to_string(PRISONMP_GETPID()));
    std::error_code ec;
    fs::remove_all(path, ec);
    return path;
}

bool Apply(AccessControl& access, const std::string& line) {
    AceCommand command;
    std::string error;
    bool isAceVerb = false;
    return prisonmp::ParseAceCommand(line, command, error, isAceVerb) && access.Apply(command, error);
}

std::string Field(const ScriptValue& table, const std::string& key) {
    for (size_t i = 0; i < table.tableKeys.size(); ++i) {
        if (table.tableKeys[i].stringValue == key) {
            const ScriptValue& value = table.tableValues[i];
            return value.type == ScriptValueType::Integer ? std::to_string(value.integerValue) : value.stringValue;
        }
    }
    return {};
}

} // namespace

PRISONMP_TEST(identity_proofs_are_per_server_and_stable) {
    prisonmp::IdentityKey key{};
    key.fill(7);
    prisonmp::Sha256Digest serverA{};
    serverA.fill(1);
    prisonmp::Sha256Digest serverB{};
    serverB.fill(2);
    const auto proofA = prisonmp::IdentityProof(key, serverA);
    Check(proofA == prisonmp::IdentityProof(key, serverA));
    Check(proofA != prisonmp::IdentityProof(key, serverB));
    const std::string license = prisonmp::LicenseIdentifier(proofA);
    Check(prisonmp::ValidIdentifier(license) && license.size() == 8 + 40);
    Check(license != prisonmp::LicenseIdentifier(prisonmp::IdentityProof(key, serverB)));
    Check(prisonmp::LicenseIdentifier(prisonmp::Sha256Digest{}).empty());
    Check(prisonmp::SteamIdentifier(0).empty());
    Check(prisonmp::SteamIdentifier(76561197960287930ull) == kSteam);
    Check(prisonmp::ValidIdentifier(kSteam));
    Check(!prisonmp::ValidIdentifier("license:ABC"));
    Check(!prisonmp::ValidIdentifier("steam:0123"));
    Check(!prisonmp::ValidIdentifier("ip:127.0.0.1"));

    const fs::path dir = TempPath("secret");
    std::array<uint8_t, 32> first{};
    std::array<uint8_t, 32> again{};
    std::string error;
    Check(prisonmp::LoadOrCreateSecret(dir / "identity.key", first, error));
    Check(prisonmp::LoadOrCreateSecret(dir / "identity.key", again, error));
    Check(first == again);
    std::ofstream(dir / "bad.key") << "not hex\n";
    Check(!prisonmp::LoadOrCreateSecret(dir / "bad.key", again, error));
    // The server works out who the player with a key file is, as that
    // player's game proves it; a missing file is made, a broken one is not.
    prisonmp::Sha256Digest server{};
    server[0] = 7;
    Check(prisonmp::LicenseOfKeyFile(dir / "identity.key", server, error) ==
          prisonmp::LicenseIdentifier(prisonmp::IdentityProof(first, server)));
    const std::string made = prisonmp::LicenseOfKeyFile(dir / "new.key", server, error);
    Check(prisonmp::ValidLicense(made) && fs::exists(dir / "new.key"));
    Check(prisonmp::LicenseOfKeyFile(dir / "new.key", server, error) == made);
    Check(prisonmp::LicenseOfKeyFile(dir / "bad.key", server, error).empty());
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// RFC 4231, test cases 1, 2 and 6 (a key longer than a block).
PRISONMP_TEST(hmac_sha256_matches_the_standard) {
    const auto hmac = [](const std::string& key, const std::string& data) {
        return prisonmp::DigestHex(prisonmp::HmacSha256(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                                                        reinterpret_cast<const uint8_t*>(data.data()), data.size()));
    };
    Check(hmac(std::string(20, '\x0b'), "Hi There") ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    Check(hmac("Jefe", "what do ya want for nothing?") ==
          "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    Check(hmac(std::string(131, '\xaa'), "Test Using Larger Than Block-Size Key - Hash Key First") ==
          "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
}

PRISONMP_TEST(join_proof_depends_on_password_server_and_challenge) {
    prisonmp::Sha256Digest server{};
    server.fill(1);
    prisonmp::Sha256Digest challenge{};
    challenge.fill(2);
    const auto proof = prisonmp::JoinProof("letmein", server, challenge);
    Check(prisonmp::SameDigest(proof, prisonmp::JoinProof("letmein", server, challenge)));
    Check(!prisonmp::SameDigest(proof, prisonmp::JoinProof("letmeim", server, challenge)));
    prisonmp::Sha256Digest other = challenge;
    other[31] ^= 1;
    Check(!prisonmp::SameDigest(proof, prisonmp::JoinProof("letmein", server, other)));
    Check(!prisonmp::SameDigest(proof, prisonmp::JoinProof("letmein", other, challenge)));
    Check(prisonmp::IsZeroDigest(prisonmp::JoinProof("", server, challenge)));
}

// Servers started at the same moment in one folder share its secret files.
PRISONMP_TEST(secret_created_by_several_servers_at_once_is_the_same_for_all) {
    const fs::path dir = TempPath("secret-race");
    for (int round = 0; round < 50; ++round) {
        const fs::path path = dir / (std::to_string(round) + ".key");
        std::array<std::array<uint8_t, 32>, 8> secrets{};
        std::array<std::string, 8> errors;
        std::atomic<bool> go{false};
        std::vector<std::thread> servers;
        for (size_t i = 0; i < secrets.size(); ++i) {
            servers.emplace_back([&, i] {
                while (!go) {
                }
                prisonmp::LoadOrCreateSecret(path, secrets[i], errors[i]);
            });
        }
        go = true;
        for (std::thread& server : servers) {
            server.join();
        }
        for (size_t i = 0; i < secrets.size(); ++i) {
            Check(errors[i].empty());
            Check(secrets[i] == secrets[0]);
        }
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

PRISONMP_TEST(ip_identifiers_hide_the_address_under_the_server_key) {
    std::array<uint8_t, 32> key{};
    key[0] = 7;
    std::array<uint8_t, 32> otherKey{};
    otherKey[0] = 8;
    const std::string ip = prisonmp::IpIdentifier(key, "203.0.113.7");
    Check(prisonmp::ValidIdentifier(ip) && ip.size() == 3 + 40 && ip.rfind("ip:", 0) == 0);
    Check(ip.find("203.0.113.7") == std::string::npos);
    Check(prisonmp::IpIdentifier(key, "203.0.113.7") == ip);
    Check(prisonmp::IpIdentifier(key, "203.0.113.8") != ip);
    Check(prisonmp::IpIdentifier(otherKey, "203.0.113.7") != ip);
    Check(prisonmp::IpIdentifier(key, "").empty());
    Check(!prisonmp::ValidIdentifier("ip:" + std::string(39, 'a')));
    Check(!prisonmp::ValidIdentifier("ip:" + std::string(40, 'A')));
    OperatorCommand command;
    std::string error;
    Check(prisonmp::ParseOperatorCommand("unban " + ip, command, error));
    Check(command.kind == OperatorCommandKind::Unban && command.text == ip);
    prisonmp::ServerConfig config;
    Check(prisonmp::ParseServerConfig("config_version=1\n", config, error) && config.ipKeyPath == "ip.key");
    Check(prisonmp::ParseServerConfig("config_version=1\nip_key_path=data/ip.key\n", config, error));
    Check(config.ipKeyPath == "data/ip.key" && config.opsPath.empty());
    Check(prisonmp::ParseServerConfig("config_version=1\nops_path=data/ops.txt\n", config, error));
    Check(config.opsPath == "data/ops.txt");
}

PRISONMP_TEST(ace_rules_follow_groups_and_the_most_specific_object) {
    AccessControl access;
    Check(Apply(access, "add_ace group.admin command allow"));
    Check(Apply(access, "add_ace group.admin command.quit deny"));
    Check(Apply(access, "add_ace group.mod command.kick allow"));
    Check(Apply(access, "add_principal group.admin group.mod"));
    Check(Apply(access, "add_principal identifier." + kAdmin + " group.admin"));
    Check(Apply(access, "add_ace builtin.everyone command.help allow"));
    Check(Apply(access, "add_ace identifier." + kSteam + " command.kick deny"));

    Check(access.IsAllowed({kAdmin}, "command.ban"));
    Check(access.IsAllowed({kAdmin}, "command.kick"));
    Check(!access.IsAllowed({kAdmin}, "command.quit"));
    Check(!access.IsAllowed({kAdmin, kSteam}, "command.kick"));
    Check(!access.IsAllowed({kPlayer}, "command.kick"));
    Check(access.IsAllowed({kPlayer}, "command.help"));
    Check(access.IsAllowed({}, "command.help"));
    Check(!access.IsAllowed({kAdmin}, "weather"));
    Check(!access.IsAllowed({kAdmin}, "command..kick"));

    Check(Apply(access, "remove_principal identifier." + kAdmin + " group.admin"));
    Check(!access.IsAllowed({kAdmin}, "command.ban"));
    Check(!Apply(access, "remove_ace group.nobody command"));
    Check(access.Describe().size() == 6);

    AceCommand command;
    std::string error;
    bool isAceVerb = false;
    Check(!prisonmp::ParseAceCommand("add_ace group.admin command maybe", command, error, isAceVerb) && isAceVerb);
    Check(!prisonmp::ParseAceCommand("add_ace player.1 command allow", command, error, isAceVerb) && isAceVerb);
    Check(!prisonmp::ParseAceCommand("add_principal group.a identifier." + kAdmin, command, error, isAceVerb));
    Check(!prisonmp::ParseAceCommand("add_principal group.a group.a", command, error, isAceVerb));
    Check(!prisonmp::ParseAceCommand("players", command, error, isAceVerb) && !isAceVerb);
}

PRISONMP_TEST(ban_list_persists_through_its_file) {
    const fs::path dir = TempPath("bans");
    const fs::path file = dir / "bans.txt";
    std::string error;
    {
        BanList bans;
        Check(bans.Load(file, error));
        Check(bans.Entries().empty());
        Check(bans.Add(kPlayer, 1700000000, "griefing the yard", error));
        Check(bans.Add(kSteam, 1700000000, "griefing the yard", error));
        Check(!bans.Add("license:zz", 1, "x", error));
        Check(!bans.Add(kAdmin, 1, std::string(201, 'x'), error));
        Check(bans.Save(error));
        Check(!fs::exists(dir / "bans.txt.tmp"));
    }
    BanList bans;
    Check(bans.Load(file, error));
    Check(bans.Entries().size() == 2);
    std::string which;
    const prisonmp::BanEntry* entry = bans.Find({kAdmin, kSteam}, &which);
    Check(entry != nullptr && which == kSteam && entry->reason == "griefing the yard" &&
          entry->unixSeconds == 1700000000);
    Check(bans.Find({kAdmin}) == nullptr);
    Check(bans.Remove(kSteam) && !bans.Remove(kSteam));
    std::ofstream(dir / "broken.txt") << "license:nothex 12 reason\n";
    BanList broken;
    Check(!broken.Load(dir / "broken.txt", error) && error.find(":1:") != std::string::npos);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

PRISONMP_TEST(op_list_makes_admins_and_persists) {
    const fs::path dir = TempPath("ops");
    const fs::path file = dir / "ops.txt";
    std::string error;
    {
        prisonmp::OpList ops;
        Check(ops.Load(file, error) && ops.Entries().empty());
        Check(ops.Add(kPlayer, 1700000000, "Warden Alpha", error));
        Check(!ops.Add(kSteam, 1700000000, "claimed", error));
        Check(!ops.Remove(kAdmin, error));
        Check(ops.Entries().size() == 1);
    }
    prisonmp::OpList ops;
    Check(ops.Load(file, error));
    const prisonmp::BanEntry* entry = ops.Find(kPlayer);
    Check(entry != nullptr && entry->reason == "Warden Alpha" && entry->unixSeconds == 1700000000);
    Check(ops.Remove(kPlayer, error) && ops.Find(kPlayer) == nullptr);
    prisonmp::OpList emptied;
    Check(emptied.Load(file, error) && emptied.Entries().empty());

    // Rights are never read from a claimed identifier.
    std::ofstream(dir / "steam.txt") << kSteam << " 1700000000 claimed\n";
    prisonmp::OpList claimed;
    Check(!claimed.Load(dir / "steam.txt", error));
    // A list that cannot be written keeps what it had.
    fs::create_directories(dir / "blocked.txt" / "inside");
    prisonmp::OpList blocked;
    std::string ignored;
    blocked.Load(dir / "blocked.txt", ignored);
    Check(!blocked.Add(kPlayer, 1, "x", error) && blocked.Entries().empty());
    std::error_code ec;
    fs::remove_all(dir, ec);
}

PRISONMP_TEST(op_grants_the_rights_of_the_admin_group) {
    AccessControl access;
    Check(!access.GroupAllowsAnything(prisonmp::kAdminGroup) && !access.GroupHasRules(prisonmp::kAdminGroup));
    Check(Apply(access, "add_ace group.other command allow"));
    Check(!access.GroupHasRules(prisonmp::kAdminGroup));
    // A deny alone allows nothing, and is a rule its owner wrote.
    Check(Apply(access, "add_ace group.admin command.quit deny"));
    Check(!access.GroupAllowsAnything(prisonmp::kAdminGroup) && access.GroupHasRules(prisonmp::kAdminGroup));
    Check(Apply(access, "add_principal group.admin group.mod"));
    Check(Apply(access, "add_ace group.mod command allow"));
    Check(access.GroupAllowsAnything(prisonmp::kAdminGroup));

    access.Grant(kPlayer);
    Check(access.IsAllowed({kPlayer}, "command.op") && !access.IsAllowed({kPlayer}, "command.quit"));
    Check(!access.IsAllowed({kAdmin}, "command.op"));
    Check(!access.HasLink("identifier." + kPlayer, prisonmp::kAdminGroup));
    access.Revoke(kPlayer);
    Check(!access.IsAllowed({kPlayer}, "command.op"));

    Check(Apply(access, "add_principal identifier." + kAdmin + " group.admin"));
    Check(access.HasLink("identifier." + kAdmin, prisonmp::kAdminGroup));
    access.Revoke(kAdmin);
    Check(access.IsAllowed({kAdmin}, "command.op"));
}

PRISONMP_TEST(console_parses_op_and_deop) {
    OperatorCommand command;
    std::string error;
    // "restart" alone is the server's own; with a name it is a resource's.
    Check(prisonmp::ParseOperatorCommand("restart", command, error) &&
          command.kind == prisonmp::OperatorCommandKind::RestartServer);
    Check(prisonmp::ParseOperatorCommand("restart quiet_shift", command, error) &&
          command.kind == prisonmp::OperatorCommandKind::Restart && command.resource == "quiet_shift");
    Check(prisonmp::kServerRestartExitCode == 75);
    Check(prisonmp::ParseOperatorCommand("op 2", command, error));
    Check(command.kind == OperatorCommandKind::Op && command.text == "2");
    Check(prisonmp::ParseOperatorCommand("deop Warden Alpha (2)", command, error));
    Check(command.kind == OperatorCommandKind::Deop && command.text == "Warden Alpha (2)");
    Check(prisonmp::ParseOperatorCommand("op " + kPlayer, command, error) && command.text == kPlayer);
    for (const char* bad : {"op", "deop", "op  ", "op 0", "op 9", "op 12"}) {
        Check(!prisonmp::ParseOperatorCommand(bad, command, error));
        Check(error.find("needs a player number 1-8") != std::string::npos);
    }
    Check(!prisonmp::ParseOperatorCommand("op " + std::string(33, 'x'), command, error));
    Check(!prisonmp::ParseOperatorCommand("operator 2", command, error) && error.find("unknown command") == 0);
}

PRISONMP_TEST(config_reads_permission_lines_and_admin_paths) {
    prisonmp::ServerConfig config;
    std::string error;
    Check(prisonmp::ParseServerConfig("config_version=1\n"
                                      "add_ace group.admin command allow\n"
                                      "add_principal identifier." + kAdmin + " group.admin\n"
                                      "identity_path=data/server.identity\n"
                                      "bans_path=data/bans.txt\n",
                                      config, error));
    Check(config.aceCommands.size() == 2);
    Check(config.aceCommands[1].kind == AceCommand::Kind::AddPrincipal);
    Check(config.identityPath == "data/server.identity" && config.bansPath == "data/bans.txt");
    Check(prisonmp::ParseServerConfig("config_version=1\n", config, error));
    Check(config.identityPath == "server.identity" && config.bansPath == "bans.txt" && config.aceCommands.empty());
    Check(!prisonmp::ParseServerConfig("config_version=1\nadd_ace group.admin\n", config, error));
    Check(error.find("line 2") != std::string::npos || error.find(":2") != std::string::npos ||
          error.find("2") != std::string::npos);
}

PRISONMP_TEST(console_parses_admin_commands) {
    OperatorCommand command;
    std::string error;
    Check(prisonmp::ParseOperatorCommand("kick 3", command, error));
    Check(command.kind == OperatorCommandKind::Kick && command.actor == 3 && command.text == "kicked by the operator");
    Check(prisonmp::ParseOperatorCommand("ban 2 spawning riots", command, error));
    Check(command.kind == OperatorCommandKind::Ban && command.actor == 2 && command.text == "spawning riots");
    Check(command.identifier.empty());
    Check(prisonmp::ParseOperatorCommand("ban " + kSteam, command, error));
    Check(command.kind == OperatorCommandKind::Ban && command.actor == 0 && command.identifier == kSteam &&
          command.text == "banned by the operator");
    Check(prisonmp::ParseOperatorCommand("ban ip:" + std::string(40, 'a') + " flooding", command, error));
    Check(command.identifier == "ip:" + std::string(40, 'a') && command.text == "flooding");
    Check(!prisonmp::ParseOperatorCommand("ban ip:127.0.0.1", command, error));
    Check(!prisonmp::ParseOperatorCommand("kick " + kSteam, command, error));
    Check(!prisonmp::ParseOperatorCommand("kick 9", command, error));
    Check(!prisonmp::ParseOperatorCommand("kick x", command, error));
    Check(prisonmp::ParseOperatorCommand("unban " + kSteam, command, error));
    Check(command.kind == OperatorCommandKind::Unban && command.text == kSteam);
    Check(!prisonmp::ParseOperatorCommand("unban bob", command, error));
    Check(prisonmp::ParseOperatorCommand("bans", command, error) && command.kind == OperatorCommandKind::Bans);
    Check(prisonmp::ParseOperatorCommand("aces", command, error) && command.kind == OperatorCommandKind::Aces);
    Check(prisonmp::ParseOperatorCommand("add_ace group.admin command allow", command, error));
    Check(command.kind == OperatorCommandKind::Ace && command.ace.allow);
    Check(!prisonmp::ParseOperatorCommand("add_ace group.admin", command, error));
    Check(prisonmp::ParseOperatorCommand("speed 2", command, error));
    Check(command.kind == OperatorCommandKind::Speed && command.speed == 2);
    Check(prisonmp::ParseOperatorCommand(" speed 1 ", command, error) && command.speed == 1);
    for (const int32_t speed : prisonmp::kRoomSpeeds) {
        Check(prisonmp::ParseOperatorCommand("speed " + std::to_string(speed), command, error) && command.speed == speed);
    }
    Check(!prisonmp::ParseOperatorCommand("speed 9", command, error) && error == "speed needs 0 (paused), 1, 2 or " +
                                                                                     std::to_string(prisonmp::kFastestSpeed));
    Check(!prisonmp::ParseOperatorCommand("speed", command, error));
    Check(!prisonmp::ParseOperatorCommand("speed 10", command, error));
    Check(!prisonmp::ParseOperatorCommand("speed -1", command, error));
}

PRISONMP_TEST(launcher_passes_the_steam_id_to_the_game) {
    const std::string vdf =
        "\"users\"\n{\n\t\"76561190000000001\"\n\t{\n\t\t\"PersonaName\"\t\t\"Old\"\n\t\t\"MostRecent\"\t\t\"0\"\n\t}\n"
        "\t\"76561190000000002\"\n\t{\n\t\t\"PersonaName\"\t\t\"Warden\"\n\t\t\"MostRecent\"\t\t\"1\"\n\t}\n}\n";
    const launcher::SteamAccount account = launcher::ParseSteamAccount(vdf);
    Check(account.name == "Warden" && account.steamId == "76561190000000002");
    launcher::JoinTarget target;
    target.host = "10.0.0.2";
    target.port = 27150;
    const auto args = launcher::GameArguments(target, "", account.name, account.steamId);
    Check(std::find(args.begin(), args.end(), "--prisonmp-steamid=76561190000000002") != args.end());

    prisonmp::StandaloneOptions options;
    std::string error;
    Check(prisonmp::ParseStandaloneOptions({"--prisonmp-connect=1.2.3.4:27150", "--prisonmp-steamid=76561190000000002"},
                                           options, error));
    Check(options.steamId == 76561190000000002ull);
    Check(prisonmp::ParseStandaloneOptions({"--prisonmp-connect=1.2.3.4:27150", "--prisonmp-steamid=bob"}, options,
                                           error));
    Check(options.steamId == 0);
    Check(!prisonmp::ParseStandaloneOptions(
        {"--prisonmp-connect=1.2.3.4:27150", "--prisonmp-steamid=1", "--prisonmp-steamid=2"}, options, error));
}

PRISONMP_TEST(scripts_check_permissions_and_remove_players) {
    std::vector<std::string> logs;
    std::vector<std::string> removed;
    AccessControl access;
    Check(Apply(access, "add_ace group.admin command.warp allow"));
    Check(Apply(access, "add_principal identifier." + kAdmin + " group.admin"));
    const std::vector<std::string> ids1 = {kAdmin};
    const std::vector<std::string> ids2 = {kPlayer, kSteam};
    ResourceHostActions actions;
    actions.log = [&logs](const std::string& line) { logs.push_back(line); };
    actions.readyActors = [] { return std::vector<uint16_t>{1, 2}; };
    actions.query = [&](const std::string& kind, const ScriptValue& argument, ScriptValue& out) {
        if (kind == "playerIdentifiers") {
            const auto& ids = argument.integerValue == 1 ? ids1 : ids2;
            out.type = ScriptValueType::Table;
            for (const std::string& id : ids) {
                out.tableKeys.push_back(prisonmp::ScriptInteger(static_cast<int64_t>(out.tableKeys.size() + 1)));
                out.tableValues.push_back(prisonmp::ScriptString(id));
            }
            return true;
        }
        if (kind == "isAllowed") {
            const std::string actor = Field(argument, "actor");
            out.type = ScriptValueType::Bool;
            out.boolValue = actor == "0" || access.IsAllowed(actor == "1" ? ids1 : ids2, Field(argument, "object"));
            return true;
        }
        return false;
    };
    actions.control = [&removed](const std::string& resource, const std::string& kind, const ScriptValue& argument) {
        removed.push_back(resource + " " + kind + " " + Field(argument, "actor") + " " + Field(argument, "reason"));
        return true;
    };
    ResourcePackage admin;
    admin.name = "admin";
    admin.version = 1;
    admin.permissions = {"players.admin"};
    const std::string source = R"lua(
prisonmp.registerCommand('warp', function(source) prisonmp.log('warp ran for ' .. source) end, true)
prisonmp.registerCommand('kickme', function(source) prisonmp.kickPlayer(source, 'asked for it') end)
prisonmp.on('resource_start', function()
    prisonmp.log('ids ' .. table.concat(prisonmp.getPlayerIdentifiers(2), ','))
    prisonmp.log('allowed ' .. tostring(prisonmp.isAllowed(1, 'command.warp')) .. ' ' ..
        tostring(prisonmp.isAllowed(2, 'command.warp')) .. ' ' .. tostring(prisonmp.isAllowed(0, 'anything')))
    prisonmp.log('ban ' .. tostring(prisonmp.banPlayer(2, 'griefing')))
    local ok = pcall(prisonmp.kickPlayer, 2, '')
    prisonmp.log('empty reason ' .. tostring(ok))
    ok = pcall(prisonmp.isAllowed, 1, 'bad..object')
    prisonmp.log('bad object ' .. tostring(ok))
end)
)lua";
    admin.serverSource = std::vector<uint8_t>(source.begin(), source.end());
    ResourcePackage plain;
    plain.name = "plain";
    plain.version = 1;
    const std::string plainSource = "prisonmp.on('resource_start', function() "
                                    "local ok, err = pcall(prisonmp.kickPlayer, 1, 'no') prisonmp.log('plain ' .. tostring(err)) end)";
    plain.serverSource = std::vector<uint8_t>(plainSource.begin(), plainSource.end());
    std::vector<ResourcePackage> packages = {admin, plain};
    ResourceManager manager(std::move(packages));
    manager.Attach(actions);
    manager.StartAll();
    const auto has = [&logs](const std::string& text) {
        return std::any_of(logs.begin(), logs.end(),
                           [&](const std::string& line) { return line.find(text) != std::string::npos; });
    };
    Check(has("message=ids " + kPlayer + "," + kSteam));
    Check(has("message=allowed true false true"));
    Check(has("message=ban true"));
    Check(has("message=empty reason false"));
    Check(has("message=bad object false"));
    Check(has("message=plain permission denied: prisonmp.kickPlayer requires players.admin"));
    Check(manager.OnCommand(2, "warp"));
    Check(!has("message=warp ran for 2"));
    Check(has("command warp denied for actor 2"));
    Check(manager.OnCommand(1, "warp"));
    Check(has("message=warp ran for 1"));
    Check(manager.OnCommand(0, "warp"));
    Check(has("message=warp ran for 0"));
    Check(manager.OnCommand(2, "kickme"));
    Check((removed == std::vector<std::string>{"admin banPlayer 2 griefing", "admin kickPlayer 2 asked for it"}));
    manager.StopAll();
}
