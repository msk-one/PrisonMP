#pragma once

#include "prisonmp/access_control.h"
#include "prisonmp/address_limits.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

// Inferred per-RPC payload bounds and joiner role rules: logged (observe) or
// rejected (enforce). Unregistered RPC ids are rejected in both.
enum class StockRpcPolicyMode {
    Observe,
    Enforce,
};

// What the game asks before it creates a prison, for the world the server
// serves (server.conf's world options; the save keys are in world_store.cpp).
struct WorldOptions {
    std::optional<bool> gangs;
    std::optional<bool> staffNeeds;
    std::optional<bool> escapePlans;
    std::optional<bool> events;
    std::optional<bool> continuousIntake;
    std::optional<bool> fogOfWar;
    std::optional<bool> weather;
    std::optional<bool> unlimitedFunds;
    std::optional<bool> cheats;
};

struct ServerConfig {
    std::string serverName = "PrisonMP";
    // The owner's words on the server menu, "\n" in the file for a new line.
    std::string serverMessage;
    std::string listenHost = "127.0.0.1";
    uint16_t listenPort = 27150;
    int maxPlayers = 8;
    std::string joinPassword;
    // open_server=1: the operator wants a public server without a password. A
    // public server that has neither does not start.
    bool openServer = false;
    // No game hosts any more, so nothing needs a host key. The old host_key
    // key is read and ignored so existing server.conf files still start.
    bool hostKeyIgnored = false;
    StockRpcPolicyMode stockRpcPolicy = StockRpcPolicyMode::Enforce;
    // Seconds between desync probes of every ready client; 0 disables them.
    uint32_t syncCheckSeconds = 15;
    // Game speed is fixed at 1x: no game may change speed or pause, only
    // server resources with game.speed. The old speed_control key is read
    // and ignored so existing server.conf files still start.
    bool speedControlIgnored = false;
    // Opt-in listing on the master server, which reaches this server on its
    // own listen port to check it before listing it.
    bool publicListing = false;
    std::string masterServer = "hub.prison.mp:27160";
    // What one address may do before its players hold sessions, and how long
    // a connection may stay without one. 0 turns a limit off.
    AddressLimitSettings addressLimits;
    uint32_t sessionDeadlineSeconds = 120;
    // Chat lines one player may send: so many a minute, and so many at once
    // after a quiet while. 0 a minute turns the limit off.
    // Tell a player whose PrisonMP is older than the server's, once in the
    // chat, that a newer release is out.
    bool updateNotice = true;
    uint32_t chatLinesPerMinute = 60;
    uint32_t chatBurst = 5;
    std::string logPath;
    // The world the server owns: a .prison file loaded at boot. A public
    // server needs one, because no game may host on it. On loopback a test
    // client may host while it is empty.
    std::string worldPath;
    // 15-bit content (DLC) mask a joiner enables for the world (stock RPC 1).
    uint32_t contentMask = 0;
    // The DLC a player's game must have to join (dlc.h), 0 for none. The
    // server asks every game that connects and refuses one without them.
    uint16_t requiredDlc = 0;
    // The game's failure conditions in the world the server serves. Off
    // (false) switches them off and brings a failed prison back; on keeps
    // the world's own setting.
    bool failureConditions = false;
    // The game's rule that wages may not push the daily cashflow below zero
    // before the prison has an accountant. false lifts it for every player.
    bool staffBudgetLimit = true;
    // The options the game offers when a prison is created, 0 or 1 in
    // server.conf. Unset keeps what the world says.
    WorldOptions worldOptions;
    // Checkpoints of the simulator's live world: seconds between them (0
    // keeps only the console and shutdown checkpoints) and the file they go
    // to (empty: the world path plus ".checkpoint"). A checkpoint file that
    // exists is loaded at boot instead of the world file.
    uint32_t checkpointSeconds = 300;
    std::string checkpointPath;
    std::string resourceRoot;
    std::vector<std::string> resources;
    // The folder of each resource's key/value storage (<name>.kvp). Empty:
    // the world path plus ".data", or "resource-data" without a world.
    std::string resourceDataPath;
    // Permissions: add_ace and add_principal lines, applied in order.
    std::vector<AceCommand> aceCommands;
    // The server's random id (players' license identifiers derive from it,
    // so keep the file to keep them) and the ban list.
    std::string identityPath = "server.identity";
    std::string bansPath = "bans.txt";
    // Admins made with the op command. Empty: ops.txt next to the ban list.
    std::string opsPath;
    // host_admin=1: the player on the PC that runs this server is an admin.
    // The server knows them by that PC's identity key, host_key_path= or
    // %LOCALAPPDATA%\PrisonMP\identity.key of the user who runs the server.
    bool hostAdmin = false;
    std::string hostKeyPath;
    // Key for ip: identifiers (ip_key_path=), created on first start.
    std::string ipKeyPath = "ip.key";
    // The admin web panel: HOST:PORT to listen on (empty keeps it off) and
    // the file holding its login token (created on first start).
    std::string adminWebHost;
    uint16_t adminWebPort = 0;
    std::string adminTokenPath = "admin.token";
    // Game mod folders every player must run, in enable order, read from
    // modRoot/<name>/ and delivered to players before they join.
    std::string modRoot = "mods";
    std::vector<std::string> mods;
    // A numeric mods= entry is a Steam Workshop item: looked up and fetched
    // into modRoot/<id>/ at startup unless workshopFetch is off, from
    // workshopMirror (details.json and <content id>.zip) when set.
    bool workshopFetch = true;
    std::string workshopMirror;
    std::map<std::string, std::map<std::string, std::string>> resourceSettings;
};

// Whether only this PC can reach the server. Any other listen_host is public.
bool ListensOnLoopback(const ServerConfig& config);
// What a public server must have before it listens, once the command line has
// had its say about the listen host. Always true on loopback.
bool ValidatePublicServer(const ServerConfig& config, std::string& error);
bool ParseServerConfig(std::string_view text, ServerConfig& out, std::string& error);
bool LoadServerConfig(const std::filesystem::path& path, ServerConfig& out, std::string& error);

} // namespace prisonmp
