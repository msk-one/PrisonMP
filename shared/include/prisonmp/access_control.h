#pragma once

#include "prisonmp/crypto.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace prisonmp {

// Player identity, permissions (access control entries) and bans.
//
// Identifiers name a player across sessions:
// - license:<40 hex> is proven. Each game keeps a random key on its PC and
//   sends SHA-256 of that key and the server's id, so a server only learns a
//   proof that is worthless on any other server.
// - steam:<SteamID64> is what the launcher read from Steam's login file. It
//   is claimed, not proven: grant admin rights to license identifiers.
// - ip:<40 hex> is the player's address hashed with a key only this server
//   holds, so logs and bans never carry the address itself. Shared by
//   everyone behind one address; never grant rights to it.

using IdentityKey = std::array<uint8_t, 32>;

constexpr size_t kLicenseHexChars = 40;
constexpr size_t kMaxAceObjectBytes = 128;
constexpr size_t kMaxPrincipalBytes = 96;
constexpr size_t kMaxAceRules = 4096;
constexpr size_t kMaxPrincipalLinks = 4096;
constexpr size_t kMaxBans = 65536;
constexpr size_t kMaxBanReasonBytes = 200;

bool IsZeroDigest(const Sha256Digest& digest);
// The proof a game sends to the server with this id.
Sha256Digest IdentityProof(const IdentityKey& key, const Sha256Digest& serverId);
// The answer to a server's join challenge: HMAC-SHA256 with the join password
// as the key, over the server's id and the challenge. The password never goes
// over the network, and an answer is worthless on any other connection. All
// zero for an empty password.
Sha256Digest JoinProof(std::string_view password, const Sha256Digest& serverId, const Sha256Digest& challenge);
// Compares without telling through its timing where two digests differ.
bool SameDigest(const Sha256Digest& a, const Sha256Digest& b);
// "license:<40 hex>" for a proof; empty for the all-zero proof (no identity).
std::string LicenseIdentifier(const Sha256Digest& proof);
std::string SteamIdentifier(uint64_t steamId);
// "ip:<40 hex>" for an address under this server's ip key; empty for none.
std::string IpIdentifier(const std::array<uint8_t, 32>& key, std::string_view address);
// license:<40 lowercase hex>, ip:<40 lowercase hex> or steam:<SteamID64 digits>.
bool ValidIdentifier(std::string_view identifier);
// A valid identifier that is proven: license:.
bool ValidLicense(std::string_view identifier);
// A 32-byte random secret kept as 64 hex characters in a file, created on
// first use. Used for the game's identity key, the server's id and its ip key.
bool LoadOrCreateSecret(const std::filesystem::path& path, std::array<uint8_t, 32>& secret, std::string& error);
// The license: identifier that the player whose PC keeps this identity key
// has on the server with this id. The file is created when it is missing, so
// a game that starts later finds the same key. Empty with an error when the
// file can be neither read nor made.
std::string LicenseOfKeyFile(const std::filesystem::path& keyPath, const Sha256Digest& serverId, std::string& error);

// Principals: identifier.<identifier>, group.<name>, builtin.everyone.
bool ValidPrincipal(std::string_view principal);
// Objects: dot-separated words of letters, digits, '_' and '-', such as
// command.kick. A rule on command covers command.kick.
bool ValidAceObject(std::string_view object);

// One config or console line: "add_ace PRINCIPAL OBJECT allow|deny",
// "remove_ace PRINCIPAL OBJECT", "add_principal CHILD PARENT" or
// "remove_principal CHILD PARENT".
struct AceCommand {
    enum class Kind { AddAce, RemoveAce, AddPrincipal, RemovePrincipal };
    Kind kind = Kind::AddAce;
    std::string first;
    std::string second;
    bool allow = true;
};
// False with no error when the line's first word is not an ACE verb.
bool ParseAceCommand(std::string_view line, AceCommand& out, std::string& error, bool& isAceVerb);

// The group the op command puts players in.
constexpr const char* kAdminGroup = "group.admin";

class AccessControl {
public:
    bool Apply(const AceCommand& command, std::string& error);
    // Members of kAdminGroup besides the add_principal links (the op list).
    void Grant(const std::string& identifier) { granted_.insert(identifier); }
    void Revoke(const std::string& identifier) { granted_.erase(identifier); }
    bool HasLink(const std::string& child, const std::string& parent) const;
    // Whether any rule allows this group, or one it is in, something.
    bool GroupAllowsAnything(const std::string& group) const;
    // Whether any rule, allow or deny, names this group or one it is in.
    bool GroupHasRules(const std::string& group) const;
    // The most specific object (command.kick, then command) with a rule for
    // any principal the player reaches decides; deny beats allow there.
    // Nothing found is a deny.
    bool IsAllowed(const std::vector<std::string>& identifiers, std::string_view object) const;
    // Whether any rule is about root or something under it (root.word).
    bool HasRuleUnder(std::string_view root) const;
    // Every rule and link, one line each, for the console.
    std::vector<std::string> Describe() const;

private:
    std::vector<std::string> Reach(const std::vector<std::string>& identifiers) const;
    void FollowLinks(std::vector<std::string>& reached) const;
    std::map<std::pair<std::string, std::string>, bool> rules_;
    std::vector<std::pair<std::string, std::string>> links_;
    std::set<std::string> granted_;
};

struct BanEntry {
    uint64_t unixSeconds = 0;
    std::string reason;
};

// Banned identifiers, one "IDENTIFIER UNIX_SECONDS REASON" line each in a
// file the server rewrites through a .tmp file on every change.
class BanList {
public:
    BanList() = default;
    explicit BanList(std::string header) : header_(std::move(header)) {}
    bool Load(const std::filesystem::path& path, std::string& error);
    bool Add(const std::string& identifier, uint64_t unixSeconds, const std::string& reason, std::string& error);
    bool Remove(const std::string& identifier);
    // The first banned identifier among these, or null.
    const BanEntry* Find(const std::vector<std::string>& identifiers, std::string* which = nullptr) const;
    const std::map<std::string, BanEntry>& Entries() const { return entries_; }
    bool Save(std::string& error) const;

private:
    std::string header_ = "PrisonMP bans: IDENTIFIER UNIX_SECONDS REASON";
    std::filesystem::path path_;
    std::map<std::string, BanEntry> entries_;
};

// Players the op command made admins: a file like the ban list's, with the
// player's name at that time in place of the reason. Only proven identifiers.
class OpList {
public:
    bool Load(const std::filesystem::path& path, std::string& error);
    // Both write the file. On an error nothing has changed.
    bool Add(const std::string& license, uint64_t unixSeconds, const std::string& name, std::string& error);
    bool Remove(const std::string& license, std::string& error);
    const BanEntry* Find(const std::string& license) const { return list_.Find({license}); }
    const std::map<std::string, BanEntry>& Entries() const { return list_.Entries(); }

private:
    BanList list_{"PrisonMP admins made with op: LICENSE UNIX_SECONDS NAME"};
};

// Printable text of 1 to kMaxBanReasonBytes bytes, spaces allowed.
bool ValidReason(std::string_view reason);

} // namespace prisonmp
