#include "prisonmp/access_control.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>
#include <thread>

namespace prisonmp {

namespace {

constexpr char kProofLabel[] = "prisonmp-identity-v1";
constexpr char kLicenseLabel[] = "prisonmp-license-v1";
constexpr char kIpLabel[] = "prisonmp-ip-v1";
constexpr char kJoinLabel[] = "prisonmp-join-v1";

// The first line of a secret file, false when there is no file. A file that
// another process is creating right now is empty for a moment, so an empty one
// gets a second to fill.
bool ReadSecretText(const std::filesystem::path& path, std::string& text) {
    for (int attempt = 0;; ++attempt) {
        std::ifstream in(path, std::ios::binary);
        std::error_code ec;
        if (!in && !std::filesystem::exists(path, ec)) {
            return false;
        }
        std::getline(in, text);
        if (!text.empty() || attempt == 100) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// Opens a new file for writing, null when it already exists.
std::FILE* CreateNewFile(const std::filesystem::path& path) {
#ifdef _WIN32
    std::FILE* file = nullptr;
    return _wfopen_s(&file, path.c_str(), L"wbx") == 0 ? file : nullptr;
#else
    return std::fopen(path.c_str(), "wbx");
#endif
}

bool IsWordChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool IsLowerHex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

bool ValidWord(std::string_view word) {
    return !word.empty() && std::all_of(word.begin(), word.end(), IsWordChar);
}

std::vector<std::string_view> Words(std::string_view line) {
    std::vector<std::string_view> words;
    size_t start = 0;
    while (start < line.size()) {
        while (start < line.size() && line[start] == ' ') {
            ++start;
        }
        if (start >= line.size()) {
            break;
        }
        size_t end = line.find(' ', start);
        if (end == std::string_view::npos) {
            end = line.size();
        }
        words.push_back(line.substr(start, end - start));
        start = end;
    }
    return words;
}

Sha256Digest HashParts(const char* label, const uint8_t* a, size_t aSize, const uint8_t* b, size_t bSize) {
    Sha256Stream stream;
    stream.Update(reinterpret_cast<const uint8_t*>(label), std::char_traits<char>::length(label) + 1);
    stream.Update(a, aSize);
    if (b != nullptr) {
        stream.Update(b, bSize);
    }
    return stream.Final();
}

int HexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

} // namespace

bool IsZeroDigest(const Sha256Digest& digest) {
    return std::all_of(digest.begin(), digest.end(), [](uint8_t b) { return b == 0; });
}

Sha256Digest IdentityProof(const IdentityKey& key, const Sha256Digest& serverId) {
    return HashParts(kProofLabel, key.data(), key.size(), serverId.data(), serverId.size());
}

Sha256Digest JoinProof(std::string_view password, const Sha256Digest& serverId, const Sha256Digest& challenge) {
    if (password.empty()) {
        return {};
    }
    std::vector<uint8_t> message(std::begin(kJoinLabel), std::end(kJoinLabel));
    message.insert(message.end(), serverId.begin(), serverId.end());
    message.insert(message.end(), challenge.begin(), challenge.end());
    return HmacSha256(reinterpret_cast<const uint8_t*>(password.data()), password.size(), message.data(),
                      message.size());
}

bool SameDigest(const Sha256Digest& a, const Sha256Digest& b) {
    uint8_t difference = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        difference = static_cast<uint8_t>(difference | (a[i] ^ b[i]));
    }
    return difference == 0;
}

std::string LicenseIdentifier(const Sha256Digest& proof) {
    if (IsZeroDigest(proof)) {
        return {};
    }
    const Sha256Digest digest = HashParts(kLicenseLabel, proof.data(), proof.size(), nullptr, 0);
    return "license:" + DigestHex(digest).substr(0, kLicenseHexChars);
}

std::string SteamIdentifier(uint64_t steamId) {
    return steamId == 0 ? std::string() : "steam:" + std::to_string(steamId);
}

std::string IpIdentifier(const std::array<uint8_t, 32>& key, std::string_view address) {
    if (address.empty()) {
        return {};
    }
    const Sha256Digest digest = HashParts(kIpLabel, key.data(), key.size(),
                                          reinterpret_cast<const uint8_t*>(address.data()), address.size());
    return "ip:" + DigestHex(digest).substr(0, kLicenseHexChars);
}

bool ValidIdentifier(std::string_view identifier) {
    for (const std::string_view prefix : {std::string_view("license:"), std::string_view("ip:")}) {
        if (identifier.rfind(prefix, 0) == 0) {
            const std::string_view hex = identifier.substr(prefix.size());
            return hex.size() == kLicenseHexChars && std::all_of(hex.begin(), hex.end(), IsLowerHex);
        }
    }
    if (identifier.rfind("steam:", 0) == 0) {
        const std::string_view digits = identifier.substr(6);
        return !digits.empty() && digits.size() <= 20 && digits[0] != '0' &&
               std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; });
    }
    return false;
}

std::string LicenseOfKeyFile(const std::filesystem::path& keyPath, const Sha256Digest& serverId, std::string& error) {
    IdentityKey key{};
    if (!LoadOrCreateSecret(keyPath, key, error)) {
        return {};
    }
    return LicenseIdentifier(IdentityProof(key, serverId));
}

bool LoadOrCreateSecret(const std::filesystem::path& path, std::array<uint8_t, 32>& secret, std::string& error) {
    std::string text;
    if (!ReadSecretText(path, text)) {
        if (!SecureRandomBytes(secret.data(), secret.size())) {
            error = "no random bytes for " + path.u8string();
            return false;
        }
        std::error_code ec;
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        if (std::FILE* file = CreateNewFile(path)) {
            Sha256Digest asDigest{};
            std::copy(secret.begin(), secret.end(), asDigest.begin());
            const std::string line = DigestHex(asDigest) + '\n';
            const bool written = std::fwrite(line.data(), 1, line.size(), file) == line.size();
            if (std::fclose(file) != 0 || !written) {
                error = "cannot write " + path.u8string();
                return false;
            }
            return true;
        }
        // Another process created it first: its secret is the one to use.
        if (!ReadSecretText(path, text)) {
            error = "cannot write " + path.u8string();
            return false;
        }
    }
    while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) {
        text.pop_back();
    }
    if (text.size() != secret.size() * 2) {
        error = "malformed secret file " + path.u8string();
        return false;
    }
    for (size_t i = 0; i < secret.size(); ++i) {
        const int high = HexValue(text[2 * i]);
        const int low = HexValue(text[2 * i + 1]);
        if (high < 0 || low < 0) {
            error = "malformed secret file " + path.u8string();
            return false;
        }
        secret[i] = static_cast<uint8_t>(high * 16 + low);
    }
    return true;
}

bool ValidPrincipal(std::string_view principal) {
    if (principal.size() > kMaxPrincipalBytes) {
        return false;
    }
    if (principal == "builtin.everyone") {
        return true;
    }
    if (principal.rfind("identifier.", 0) == 0) {
        return ValidIdentifier(principal.substr(11));
    }
    if (principal.rfind("group.", 0) == 0) {
        return ValidWord(principal.substr(6));
    }
    return false;
}

bool ValidAceObject(std::string_view object) {
    if (object.empty() || object.size() > kMaxAceObjectBytes) {
        return false;
    }
    size_t start = 0;
    while (true) {
        const size_t dot = object.find('.', start);
        const std::string_view word = object.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
        if (!ValidWord(word)) {
            return false;
        }
        if (dot == std::string_view::npos) {
            return true;
        }
        start = dot + 1;
    }
}

bool ParseAceCommand(std::string_view line, AceCommand& out, std::string& error, bool& isAceVerb) {
    const std::vector<std::string_view> words = Words(line);
    isAceVerb = false;
    if (words.empty()) {
        return false;
    }
    const std::string_view verb = words[0];
    AceCommand command;
    size_t expected = 3;
    if (verb == "add_ace") {
        command.kind = AceCommand::Kind::AddAce;
        expected = 4;
    } else if (verb == "remove_ace") {
        command.kind = AceCommand::Kind::RemoveAce;
    } else if (verb == "add_principal") {
        command.kind = AceCommand::Kind::AddPrincipal;
    } else if (verb == "remove_principal") {
        command.kind = AceCommand::Kind::RemovePrincipal;
    } else {
        return false;
    }
    isAceVerb = true;
    const bool ace = command.kind == AceCommand::Kind::AddAce || command.kind == AceCommand::Kind::RemoveAce;
    if (words.size() != expected) {
        error = std::string(verb) + (ace ? (expected == 4 ? " needs PRINCIPAL OBJECT allow|deny" : " needs PRINCIPAL OBJECT")
                                         : " needs CHILD PARENT");
        return false;
    }
    if (!ValidPrincipal(words[1])) {
        error = "invalid principal '" + std::string(words[1]) +
                "' (identifier.license:..., identifier.steam:..., group.NAME or builtin.everyone)";
        return false;
    }
    if (ace) {
        if (!ValidAceObject(words[2])) {
            error = "invalid object '" + std::string(words[2]) + "' (words of letters, digits, '_' or '-' joined by '.')";
            return false;
        }
        if (expected == 4) {
            if (words[3] != "allow" && words[3] != "deny") {
                error = "add_ace ends with allow or deny";
                return false;
            }
            command.allow = words[3] == "allow";
        }
    } else {
        if (words[2].rfind("group.", 0) != 0 || !ValidPrincipal(words[2])) {
            error = "invalid parent '" + std::string(words[2]) + "' (a parent is group.NAME)";
            return false;
        }
        if (words[1] == words[2]) {
            error = "a principal cannot be its own parent";
            return false;
        }
    }
    command.first = std::string(words[1]);
    command.second = std::string(words[2]);
    out = std::move(command);
    return true;
}

bool AccessControl::Apply(const AceCommand& command, std::string& error) {
    switch (command.kind) {
    case AceCommand::Kind::AddAce:
        if (rules_.size() >= kMaxAceRules && rules_.count({command.first, command.second}) == 0) {
            error = "too many ACE rules";
            return false;
        }
        rules_[{command.first, command.second}] = command.allow;
        return true;
    case AceCommand::Kind::RemoveAce:
        if (rules_.erase({command.first, command.second}) == 0) {
            error = "no such ACE rule";
            return false;
        }
        return true;
    case AceCommand::Kind::AddPrincipal: {
        const std::pair<std::string, std::string> link{command.first, command.second};
        if (std::find(links_.begin(), links_.end(), link) != links_.end()) {
            return true;
        }
        if (links_.size() >= kMaxPrincipalLinks) {
            error = "too many principal links";
            return false;
        }
        links_.push_back(link);
        return true;
    }
    case AceCommand::Kind::RemovePrincipal: {
        const auto it = std::find(links_.begin(), links_.end(), std::make_pair(command.first, command.second));
        if (it == links_.end()) {
            error = "no such principal link";
            return false;
        }
        links_.erase(it);
        return true;
    }
    }
    return false;
}

std::vector<std::string> AccessControl::Reach(const std::vector<std::string>& identifiers) const {
    std::vector<std::string> reached = {"builtin.everyone"};
    for (const std::string& identifier : identifiers) {
        reached.push_back("identifier." + identifier);
        if (granted_.count(identifier) != 0 && std::find(reached.begin(), reached.end(), kAdminGroup) == reached.end()) {
            reached.push_back(kAdminGroup);
        }
    }
    FollowLinks(reached);
    return reached;
}

void AccessControl::FollowLinks(std::vector<std::string>& reached) const {
    for (size_t i = 0; i < reached.size(); ++i) {
        for (const auto& link : links_) {
            if (link.first == reached[i] &&
                std::find(reached.begin(), reached.end(), link.second) == reached.end()) {
                reached.push_back(link.second);
            }
        }
    }
}

bool AccessControl::HasLink(const std::string& child, const std::string& parent) const {
    return std::find(links_.begin(), links_.end(), std::make_pair(child, parent)) != links_.end();
}

bool AccessControl::GroupAllowsAnything(const std::string& group) const {
    std::vector<std::string> reached = {group};
    FollowLinks(reached);
    return std::any_of(rules_.begin(), rules_.end(), [&](const auto& rule) {
        return rule.second && std::find(reached.begin(), reached.end(), rule.first.first) != reached.end();
    });
}

bool AccessControl::GroupHasRules(const std::string& group) const {
    std::vector<std::string> reached = {group};
    FollowLinks(reached);
    return std::any_of(rules_.begin(), rules_.end(), [&](const auto& rule) {
        return std::find(reached.begin(), reached.end(), rule.first.first) != reached.end();
    });
}

bool AccessControl::IsAllowed(const std::vector<std::string>& identifiers, std::string_view object) const {
    if (!ValidAceObject(object)) {
        return false;
    }
    const std::vector<std::string> reached = Reach(identifiers);
    std::string current(object);
    while (true) {
        bool allow = false;
        bool deny = false;
        for (const std::string& principal : reached) {
            const auto it = rules_.find({principal, current});
            if (it != rules_.end()) {
                (it->second ? allow : deny) = true;
            }
        }
        if (deny) {
            return false;
        }
        if (allow) {
            return true;
        }
        const size_t dot = current.rfind('.');
        if (dot == std::string::npos) {
            return false;
        }
        current.resize(dot);
    }
}

bool AccessControl::HasRuleUnder(std::string_view root) const {
    return std::any_of(rules_.begin(), rules_.end(), [root](const auto& rule) {
        const std::string& object = rule.first.second;
        return object == root ||
               (object.size() > root.size() && object.compare(0, root.size(), root) == 0 && object[root.size()] == '.');
    });
}

std::vector<std::string> AccessControl::Describe() const {
    std::vector<std::string> lines;
    for (const auto& [key, allow] : rules_) {
        lines.push_back("add_ace " + key.first + " " + key.second + (allow ? " allow" : " deny"));
    }
    for (const auto& link : links_) {
        lines.push_back("add_principal " + link.first + " " + link.second);
    }
    return lines;
}

bool ValidReason(std::string_view reason) {
    return !reason.empty() && reason.size() <= kMaxBanReasonBytes &&
           std::all_of(reason.begin(), reason.end(), [](char c) {
               const auto byte = static_cast<unsigned char>(c);
               return byte >= 0x20 && byte != 0x7f;
           });
}

bool BanList::Load(const std::filesystem::path& path, std::string& error) {
    path_ = path;
    entries_.clear();
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return true;
    }
    std::string line;
    size_t number = 0;
    while (std::getline(in, line)) {
        ++number;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const size_t first = line.find(' ');
        const size_t second = first == std::string::npos ? std::string::npos : line.find(' ', first + 1);
        const std::string identifier = line.substr(0, first);
        const std::string time =
            first == std::string::npos ? std::string() : line.substr(first + 1, second == std::string::npos ? std::string::npos : second - first - 1);
        const std::string reason = second == std::string::npos ? std::string("banned") : line.substr(second + 1);
        uint64_t seconds = 0;
        bool digits = !time.empty() && time.size() <= 19 &&
                      std::all_of(time.begin(), time.end(), [](char c) { return c >= '0' && c <= '9'; });
        if (digits) {
            seconds = std::stoull(time);
        }
        if (!ValidIdentifier(identifier) || !digits || !ValidReason(reason) || entries_.size() >= kMaxBans) {
            error = path.u8string() + ":" + std::to_string(number) + ": expected IDENTIFIER UNIX_SECONDS REASON";
            return false;
        }
        entries_[identifier] = {seconds, reason};
    }
    return true;
}

bool BanList::Add(const std::string& identifier, uint64_t unixSeconds, const std::string& reason, std::string& error) {
    if (!ValidIdentifier(identifier)) {
        error = "invalid identifier '" + identifier + "'";
        return false;
    }
    if (!ValidReason(reason)) {
        error = "a reason is 1-200 bytes of printable text";
        return false;
    }
    if (entries_.size() >= kMaxBans && entries_.count(identifier) == 0) {
        error = "ban list is full";
        return false;
    }
    entries_[identifier] = {unixSeconds, reason};
    return true;
}

bool BanList::Remove(const std::string& identifier) {
    return entries_.erase(identifier) != 0;
}

const BanEntry* BanList::Find(const std::vector<std::string>& identifiers, std::string* which) const {
    for (const std::string& identifier : identifiers) {
        const auto it = entries_.find(identifier);
        if (it != entries_.end()) {
            if (which != nullptr) {
                *which = identifier;
            }
            return &it->second;
        }
    }
    return nullptr;
}

bool BanList::Save(std::string& error) const {
    if (path_.empty()) {
        return true;
    }
    std::error_code ec;
    if (path_.has_parent_path()) {
        std::filesystem::create_directories(path_.parent_path(), ec);
    }
    std::filesystem::path temporary = path_;
    temporary += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << "# " << header_ << '\n';
        for (const auto& [identifier, entry] : entries_) {
            out << identifier << ' ' << entry.unixSeconds << ' ' << entry.reason << '\n';
        }
        if (!out.good()) {
            error = "cannot write " + temporary.u8string();
            return false;
        }
    }
    std::filesystem::rename(temporary, path_, ec);
    if (ec) {
        error = "cannot replace " + path_.u8string() + ": " + ec.message();
        return false;
    }
    return true;
}

bool ValidLicense(std::string_view identifier) {
    return identifier.rfind("license:", 0) == 0 && ValidIdentifier(identifier);
}

bool OpList::Load(const std::filesystem::path& path, std::string& error) {
    if (!list_.Load(path, error)) {
        return false;
    }
    for (const auto& [identifier, entry] : list_.Entries()) {
        if (!ValidLicense(identifier)) {
            error = path.u8string() + ": " + identifier + " is not a license: identifier";
            return false;
        }
    }
    return true;
}

bool OpList::Add(const std::string& license, uint64_t unixSeconds, const std::string& name, std::string& error) {
    if (!ValidLicense(license)) {
        error = "only a license: identifier can be an admin";
        return false;
    }
    BanList changed = list_;
    if (!changed.Add(license, unixSeconds, name, error) || !changed.Save(error)) {
        return false;
    }
    list_ = std::move(changed);
    return true;
}

bool OpList::Remove(const std::string& license, std::string& error) {
    BanList changed = list_;
    if (!changed.Remove(license)) {
        error = license + " was not made an admin with op";
        return false;
    }
    if (!changed.Save(error)) {
        return false;
    }
    list_ = std::move(changed);
    return true;
}

} // namespace prisonmp
