#include "prisonmp/resource_manifest.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <utility>

namespace prisonmp {
namespace {

namespace fs = std::filesystem;

constexpr const char* kKnownPermissions[] = {"game.speed", "players.admin", "world.checkpoint", "world.edit"};
constexpr const char* kSpeedPermission = "game.speed";
constexpr const char* kSpeedConfigKey = "speed";
constexpr size_t kMaxUiPatterns = 64;
constexpr char kUiBundleMagic[4] = {'P', 'M', 'U', 'I'};
constexpr uint8_t kUiBundleVersion = 1;

bool IsUiSegment(std::string_view segment) {
    if (segment.empty() || segment[0] == '.') {
        return false;
    }
    return std::all_of(segment.begin(), segment.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
               c == '-' || c == '.';
    });
}

// A files= item: an exact path, or a directory path whose last segment is
// '*' (its files), '**' (everything below it) or '*.ext' (its files with
// that extension).
bool IsUiPattern(std::string_view pattern) {
    if (pattern.empty() || pattern.size() > kMaxUiPathBytes) {
        return false;
    }
    const size_t slash = pattern.rfind('/');
    const std::string_view last = slash == std::string_view::npos ? pattern : pattern.substr(slash + 1);
    if (slash != std::string_view::npos && !IsUiPath(pattern.substr(0, slash))) {
        return false;
    }
    if (last == "*" || last == "**") {
        return true;
    }
    if (last.size() > 2 && last[0] == '*' && last[1] == '.') {
        return IsUiSegment(last.substr(2));
    }
    return IsUiSegment(last);
}

void PutU16(std::vector<uint8_t>& out, size_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

void PutU32(std::vector<uint8_t>& out, size_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<uint8_t>(value >> shift));
    }
}

std::string_view Trim(std::string_view value) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!value.empty() && space(value.front())) {
        value.remove_prefix(1);
    }
    while (!value.empty() && space(value.back())) {
        value.remove_suffix(1);
    }
    return value;
}

// Matches [a-z][a-z0-9_]{0,31}, the same rule the server configuration uses.
bool IsIdentifier(std::string_view value) {
    if (value.empty() || value.size() > 32 || value.front() < 'a' || value.front() > 'z') {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

// A bare file name inside the resource directory: identifier + ".lua".
bool IsEntryName(std::string_view value) {
    constexpr std::string_view kSuffix = ".lua";
    return value.size() > kSuffix.size() && value.substr(value.size() - kSuffix.size()) == kSuffix &&
           IsIdentifier(value.substr(0, value.size() - kSuffix.size()));
}

bool ParseUnsigned(std::string_view text, uint32_t& out) {
    if (text.empty() || text.front() == '+' || text.front() == '-') {
        return false;
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), out, 10);
    return result.ec == std::errc() && result.ptr == text.data() + text.size();
}

std::vector<std::string_view> SplitList(std::string_view value) {
    std::vector<std::string_view> items;
    size_t start = 0;
    while (start <= value.size()) {
        const size_t comma = value.find(',', start);
        const size_t end = comma == std::string_view::npos ? value.size() : comma;
        items.push_back(Trim(value.substr(start, end - start)));
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return items;
}

bool ParseConfigType(std::string_view text, ScriptValueType& type) {
    if (text == "int") {
        type = ScriptValueType::Integer;
    } else if (text == "bool") {
        type = ScriptValueType::Bool;
    } else if (text == "string") {
        type = ScriptValueType::String;
    } else {
        return false;
    }
    return true;
}

bool ParseConfigValue(const std::string& raw, ScriptValueType type, ScriptValue& value) {
    value = ScriptValue{};
    value.type = type;
    switch (type) {
    case ScriptValueType::Integer: {
        const auto result =
            std::from_chars(raw.data(), raw.data() + raw.size(), value.integerValue, 10);
        return !raw.empty() && result.ec == std::errc() && result.ptr == raw.data() + raw.size();
    }
    case ScriptValueType::Bool:
        if (raw != "true" && raw != "false") {
            return false;
        }
        value.boolValue = raw == "true";
        return true;
    case ScriptValueType::String:
        if (raw.size() > kMaxScriptValueStringBytes) {
            return false;
        }
        value.stringValue = raw;
        return true;
    default:
        return false;
    }
}

const char* TypeName(ScriptValueType type) {
    switch (type) {
    case ScriptValueType::Integer:
        return "integer";
    case ScriptValueType::Bool:
        return "boolean";
    case ScriptValueType::String:
        return "string of at most 255 bytes";
    default:
        return "value";
    }
}

bool Within(const fs::path& base, const fs::path& path) {
    const fs::path relative = path.lexically_relative(base);
    return !relative.empty() && relative.is_relative() && *relative.begin() != "..";
}

// Reads a regular file that must canonically be exactly 'expected' (no links,
// no escape). The size is checked before and after reading, so a file that
// grows or shrinks while loading is rejected.
bool ReadBoundedFile(const fs::path& expected, size_t limit, const std::string& label,
                     const std::string& limitText, std::vector<uint8_t>& out, std::string& error) {
    std::error_code ec;
    const fs::path resolved = fs::canonical(expected, ec);
    if (ec) {
        error = label + " is missing";
        return false;
    }
    if (resolved != expected) {
        error = label + " must not be a link and must stay inside the resource root";
        return false;
    }
    if (!fs::is_regular_file(fs::status(resolved, ec)) || ec) {
        error = label + " is not a regular file";
        return false;
    }
    const uintmax_t size = fs::file_size(resolved, ec);
    if (ec) {
        error = label + " size cannot be read";
        return false;
    }
    if (size > limit) {
        error = label + " exceeds " + limitText;
        return false;
    }
    std::ifstream in(resolved, std::ios::binary);
    if (!in.good()) {
        error = label + " cannot be opened";
        return false;
    }
    out.assign(limit + 1, 0);
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    out.resize(static_cast<size_t>(in.gcount()));
    if (out.size() != size || fs::file_size(resolved, ec) != size || ec) {
        error = label + " changed size while loading";
        return false;
    }
    return true;
}

Sha256Digest HashBytes(const std::vector<uint8_t>& bytes) {
    Sha256Digest digest{};
    Sha256(bytes.data(), bytes.size(), digest);
    return digest;
}

Sha256Digest HashConfig(const std::map<std::string, ScriptValue>& config) {
    std::vector<uint8_t> canonical;
    for (const auto& [key, value] : config) {
        canonical.push_back(static_cast<uint8_t>(key.size()));
        canonical.insert(canonical.end(), key.begin(), key.end());
        EncodeScriptValue(value, canonical);
    }
    return HashBytes(canonical);
}

// Expands the descriptor's files= patterns and reads every file into the
// package's UI bundle. A pattern that matches nothing is an error, so a typo
// never ships a page without its scripts.
bool LoadUi(const fs::path& dir, const ResourceDescriptor& descriptor, const std::string& prefix,
            ResourcePackage& package, std::string& error) {
    std::set<std::string> paths;
    std::vector<std::string> patterns = descriptor.files;
    if (!descriptor.uiPage.empty()) {
        patterns.push_back(descriptor.uiPage);
    }
    for (const std::string& pattern : patterns) {
        const size_t slash = pattern.rfind('/');
        const std::string folder = slash == std::string::npos ? std::string() : pattern.substr(0, slash);
        const std::string last = slash == std::string::npos ? pattern : pattern.substr(slash + 1);
        if (last.find('*') == std::string::npos) {
            paths.insert(pattern);
            continue;
        }
        std::error_code ec;
        const fs::path base = folder.empty() ? dir : dir / fs::path(folder);
        if (!fs::is_directory(fs::symlink_status(base, ec)) || ec) {
            error = prefix + "files '" + pattern + "': no such directory";
            return false;
        }
        const std::string extension = last.size() > 1 && last[1] == '.' ? last.substr(1) : std::string();
        size_t matched = 0;
        auto take = [&](const fs::directory_entry& entry) -> bool {
            std::error_code statusError;
            const fs::file_status status = entry.symlink_status(statusError);
            if (statusError || fs::is_symlink(status)) {
                error = prefix + "files '" + pattern + "': links are not allowed";
                return false;
            }
            if (!fs::is_regular_file(status)) {
                return true;
            }
            const std::string relative = entry.path().lexically_relative(dir).generic_string();
            if (!IsUiPath(relative)) {
                return true;
            }
            if (!extension.empty() && (relative.size() < extension.size() ||
                                       relative.compare(relative.size() - extension.size(), extension.size(),
                                                        extension) != 0)) {
                return true;
            }
            paths.insert(relative);
            ++matched;
            if (paths.size() > kMaxUiFiles) {
                error = prefix + "more than " + std::to_string(kMaxUiFiles) + " UI files";
                return false;
            }
            return true;
        };
        if (last == "**") {
            for (fs::recursive_directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
                if (!take(*it)) {
                    return false;
                }
            }
        } else {
            for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
                if (!take(*it)) {
                    return false;
                }
            }
        }
        if (ec) {
            error = prefix + "files '" + pattern + "' cannot be listed";
            return false;
        }
        if (matched == 0) {
            error = prefix + "files '" + pattern + "' matches nothing";
            return false;
        }
    }
    if (paths.size() > kMaxUiFiles) {
        error = prefix + "more than " + std::to_string(kMaxUiFiles) + " UI files";
        return false;
    }
    UiBundle bundle;
    bundle.page = descriptor.uiPage;
    size_t total = 0;
    for (const std::string& path : paths) {
        UiFile file;
        file.path = path;
        if (!ReadBoundedFile(dir / fs::path(path), kMaxResourceUiBytes, prefix + path, "8 MiB", file.data, error)) {
            return false;
        }
        total += file.data.size();
        if (total > kMaxResourceUiBytes) {
            error = prefix + "UI files exceed 8 MiB";
            return false;
        }
        bundle.files.push_back(std::move(file));
    }
    package.uiBundle = EncodeUiBundle(bundle);
    if (package.uiBundle.empty() || package.uiBundle.size() > kMaxResourceUiBytes) {
        error = prefix + "UI files exceed 8 MiB";
        return false;
    }
    return true;
}

Sha256Digest UiHashOf(const ResourcePackage& package) {
    return package.uiBundle.empty() ? HashBytes({}) : package.uiHash;
}

bool LoadOne(const fs::path& root, const ServerConfig& config, const std::string& name,
             ResourcePackage& package, std::string& error, const ResourcePackage* loaded = nullptr) {
    const std::string prefix = "resource '" + name + "': ";
    std::error_code ec;
    const fs::path expectedDir = root / name;
    const fs::path dir = fs::canonical(expectedDir, ec);
    if (ec) {
        error = prefix + "directory is missing under resource_root";
        return false;
    }
    if (dir != expectedDir || !Within(root, dir)) {
        error = prefix + "directory must not be a link and must stay inside the resource root";
        return false;
    }
    if (!fs::is_directory(fs::status(dir, ec)) || ec) {
        error = prefix + "is not a directory";
        return false;
    }

    std::vector<uint8_t> descriptorBytes;
    if (!ReadBoundedFile(dir / kResourceDescriptorFile, kMaxResourceDescriptorBytes,
                         prefix + kResourceDescriptorFile, "4 KiB", descriptorBytes, error)) {
        return false;
    }
    package.descriptorHash = HashBytes(descriptorBytes);
    if (loaded && loaded->descriptorHash != package.descriptorHash) {
        error = prefix + "resource.conf changed";
        return false;
    }
    ResourceDescriptor descriptor;
    std::string parseError;
    if (!ParseResourceDescriptor(
            std::string_view(reinterpret_cast<const char*>(descriptorBytes.data()),
                             descriptorBytes.size()),
            descriptor, parseError)) {
        error = prefix + parseError;
        return false;
    }
    if (descriptor.name != name) {
        error = prefix + "manifest name '" + descriptor.name + "' does not match its directory";
        return false;
    }

    if (!ReadBoundedFile(dir / descriptor.serverEntry, kMaxResourceEntryBytes,
                         prefix + descriptor.serverEntry, "64 KiB", package.serverSource, error)) {
        return false;
    }
    package.clientSource.clear();
    if (!descriptor.clientEntry.empty() &&
        !ReadBoundedFile(dir / descriptor.clientEntry, kMaxResourceEntryBytes,
                         prefix + descriptor.clientEntry, "64 KiB", package.clientSource, error)) {
        return false;
    }

    std::map<std::string, std::string> settings;
    if (const auto it = config.resourceSettings.find(name); it != config.resourceSettings.end()) {
        settings = it->second;
    }
    package.config.clear();
    for (const ResourceConfigDeclaration& declaration : descriptor.config) {
        const auto setting = settings.find(declaration.key);
        if (setting == settings.end()) {
            error = prefix + "missing configuration '" + name + "." + declaration.key + "'";
            return false;
        }
        ScriptValue value;
        if (!ParseConfigValue(setting->second, declaration.type, value)) {
            error = prefix + "configuration '" + name + "." + declaration.key + "' must be a " +
                    TypeName(declaration.type);
            return false;
        }
        package.config[declaration.key] = value;
        settings.erase(setting);
    }
    if (!settings.empty()) {
        error = prefix + "undeclared configuration '" + name + "." + settings.begin()->first + "'";
        return false;
    }
    const bool speedPolicy = std::find(descriptor.permissions.begin(), descriptor.permissions.end(),
                                       kSpeedPermission) != descriptor.permissions.end();
    if (const auto speed = package.config.find(kSpeedConfigKey);
        speedPolicy && speed != package.config.end() &&
        (speed->second.type != ScriptValueType::Integer ||
         (speed->second.integerValue != 1 && speed->second.integerValue != 2))) {
        error = prefix + "configuration '" + name + ".speed' must be 1 or 2";
        return false;
    }

    package.name = name;
    package.version = descriptor.version;
    package.serverEntry = descriptor.serverEntry;
    package.clientEntry = descriptor.clientEntry;
    package.permissions = descriptor.permissions;
    package.dependencies = descriptor.dependencies;
    package.serverHash = HashBytes(package.serverSource);
    package.clientHash = HashBytes(package.clientSource);
    package.configHash = HashConfig(package.config);
    package.uiBundle.clear();
    if ((!descriptor.uiPage.empty() || !descriptor.files.empty()) &&
        !LoadUi(dir, descriptor, prefix, package, error)) {
        return false;
    }
    package.uiHash = HashBytes(package.uiBundle);
    return true;
}

} // namespace

bool ParseResourceDescriptor(std::string_view text, ResourceDescriptor& out, std::string& error) {
    ResourceDescriptor descriptor;
    std::set<std::string> seen;
    bool hasManifestVersion = false;
    size_t position = 0;
    size_t lineNumber = 0;
    while (position <= text.size()) {
        ++lineNumber;
        const size_t newline = text.find('\n', position);
        std::string_view line = Trim(newline == std::string_view::npos
                                         ? text.substr(position)
                                         : text.substr(position, newline - position));
        position = newline == std::string_view::npos ? text.size() + 1 : newline + 1;
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "resource.conf line " + std::to_string(lineNumber) + ": ";
        if (std::any_of(line.begin(), line.end(),
                        [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; })) {
            error = where + "control character in line";
            return false;
        }
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            error = where + "expected key=value";
            return false;
        }
        const std::string key(Trim(line.substr(0, equals)));
        const std::string_view value = Trim(line.substr(equals + 1));
        if (!seen.insert(key).second) {
            error = where + "duplicate key '" + key + "'";
            return false;
        }
        if (key == "manifest_version") {
            uint32_t version = 0;
            if (!ParseUnsigned(value, version) || version != kResourceManifestVersion) {
                error = where + "manifest_version must be 1";
                return false;
            }
            hasManifestVersion = true;
        } else if (key == "name") {
            if (!IsIdentifier(value)) {
                error = where + "invalid resource name";
                return false;
            }
            if (value == "prisonmp") {
                error = where + "resource name 'prisonmp' is reserved";
                return false;
            }
            descriptor.name = std::string(value);
        } else if (key == "version") {
            if (!ParseUnsigned(value, descriptor.version) || descriptor.version == 0) {
                error = where + "version must be a positive integer";
                return false;
            }
        } else if (key == "server" || key == "client") {
            if (!IsEntryName(value)) {
                error = where + key + " must be a plain lowercase .lua file name";
                return false;
            }
            (key == "server" ? descriptor.serverEntry : descriptor.clientEntry) = std::string(value);
        } else if (key == "ui_page") {
            if (value.size() > kMaxUiPathBytes || !IsUiPath(value)) {
                error = where + "ui_page must be a relative path of letters, digits, '_', '-' and '.'";
                return false;
            }
            descriptor.uiPage = std::string(value);
        } else if (key == "files") {
            for (const std::string_view item : SplitList(value)) {
                if (!IsUiPattern(item)) {
                    error = where + "bad files entry '" + std::string(item) + "'";
                    return false;
                }
                if (descriptor.files.size() >= kMaxUiPatterns) {
                    error = where + "at most " + std::to_string(kMaxUiPatterns) + " files entries";
                    return false;
                }
                descriptor.files.emplace_back(item);
            }
        } else if (key == "permissions") {
            for (const std::string_view item : SplitList(value)) {
                const bool known = std::any_of(std::begin(kKnownPermissions), std::end(kKnownPermissions),
                                               [&](const char* permission) { return item == permission; });
                if (!known) {
                    error = where + "unknown permission '" + std::string(item) + "'";
                    return false;
                }
                if (std::find(descriptor.permissions.begin(), descriptor.permissions.end(), item) !=
                    descriptor.permissions.end()) {
                    error = where + "duplicate permission '" + std::string(item) + "'";
                    return false;
                }
                descriptor.permissions.emplace_back(item);
            }
        } else if (key == "dependencies") {
            for (const std::string_view item : SplitList(value)) {
                if (!IsIdentifier(item)) {
                    error = where + "bad dependencies entry '" + std::string(item) + "'";
                    return false;
                }
                if (std::find(descriptor.dependencies.begin(), descriptor.dependencies.end(), item) !=
                    descriptor.dependencies.end()) {
                    error = where + "duplicate dependency '" + std::string(item) + "'";
                    return false;
                }
                if (descriptor.dependencies.size() >= kMaxResourcesPerManifest) {
                    error = where + "at most " + std::to_string(kMaxResourcesPerManifest) + " dependencies";
                    return false;
                }
                descriptor.dependencies.emplace_back(item);
            }
        } else if (key == "config") {
            for (const std::string_view item : SplitList(value)) {
                const size_t colon = item.find(':');
                ResourceConfigDeclaration declaration;
                if (colon == std::string_view::npos || !IsIdentifier(item.substr(0, colon)) ||
                    !ParseConfigType(item.substr(colon + 1), declaration.type)) {
                    error = where + "config entries must be key:int, key:bool or key:string";
                    return false;
                }
                declaration.key = std::string(item.substr(0, colon));
                const bool duplicate = std::any_of(
                    descriptor.config.begin(), descriptor.config.end(),
                    [&](const ResourceConfigDeclaration& other) { return other.key == declaration.key; });
                if (duplicate) {
                    error = where + "duplicate config key '" + declaration.key + "'";
                    return false;
                }
                descriptor.config.push_back(std::move(declaration));
            }
        } else {
            error = where + "unknown key '" + key + "'";
            return false;
        }
    }
    if (!hasManifestVersion || descriptor.name.empty() || descriptor.version == 0 ||
        descriptor.serverEntry.empty()) {
        error = "resource.conf requires manifest_version, name, version and server";
        return false;
    }
    if (descriptor.serverEntry == descriptor.clientEntry) {
        error = "resource.conf server and client entries must differ";
        return false;
    }
    if (!descriptor.uiPage.empty() && descriptor.clientEntry.empty()) {
        error = "resource.conf ui_page requires a client entry";
        return false;
    }
    if (std::find(descriptor.dependencies.begin(), descriptor.dependencies.end(), descriptor.name) !=
        descriptor.dependencies.end()) {
        error = "resource.conf dependencies must not name the resource itself";
        return false;
    }
    out = std::move(descriptor);
    return true;
}

std::string ServerEntryDigest(const ServerConfig& config, const ResourcePackage& loaded) {
    std::error_code ec;
    const fs::path root = fs::canonical(config.resourceRoot, ec);
    std::vector<uint8_t> source;
    std::string error;
    if (ec || !ReadBoundedFile(root / loaded.name / loaded.serverEntry, kMaxResourceEntryBytes,
                               loaded.serverEntry, "64 KiB", source, error)) {
        return {};
    }
    return Sha256Hex(source.data(), source.size());
}

bool ReadServerEdit(const ServerConfig& config, const ResourcePackage& loaded, std::vector<uint8_t>& source,
                    std::string& error) {
    if (!config.configPath.empty()) {
        std::ifstream in(config.configPath, std::ios::binary);
        std::vector<uint8_t> bytes(config.configSize + 1);
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!in.eof() || in.bad() || static_cast<size_t>(in.gcount()) != config.configSize ||
            Sha256Hex(bytes.data(), config.configSize) != config.configDigest) {
            error = config.configPath.filename().string() + " changed or cannot be read";
            return false;
        }
    }
    std::error_code ec;
    const fs::path root = fs::canonical(config.resourceRoot, ec);
    if (ec || !IsIdentifier(loaded.name)) {
        error = "cannot find " + loaded.name + " under resource_root";
        return false;
    }
    ResourcePackage disk;
    if (!LoadOne(root, config, loaded.name, disk, error, &loaded)) {
        return false;
    }
    if (disk.clientSource != loaded.clientSource) {
        error = loaded.name + "/" + loaded.clientEntry + " changed";
        return false;
    }
    if (disk.uiBundle != loaded.uiBundle) {
        UiBundle before;
        UiBundle after;
        DecodeUiBundle(loaded.uiBundle.data(), loaded.uiBundle.size(), before);
        DecodeUiBundle(disk.uiBundle.data(), disk.uiBundle.size(), after);
        size_t index = 0;
        while (index < before.files.size() && index < after.files.size() &&
               before.files[index].path == after.files[index].path &&
               before.files[index].data == after.files[index].data) {
            ++index;
        }
        const std::string oldPath = index < before.files.size() ? before.files[index].path : "";
        const std::string newPath = index < after.files.size() ? after.files[index].path : "";
        const std::string path = oldPath.empty() || (!newPath.empty() && newPath < oldPath) ? newPath : oldPath;
        error = loaded.name + "/" + path + " changed";
        return false;
    }
    source = std::move(disk.serverSource);
    return true;
}

bool LoadResourcePackages(const ServerConfig& config, std::vector<ResourcePackage>& out,
                          std::string& error) {
    out.clear();
    if (config.resources.empty()) {
        return true;
    }
    if (config.resources.size() > kMaxResourcesPerManifest) {
        error = "at most 16 resources may be selected";
        return false;
    }
    if (config.resourceRoot.empty()) {
        error = "resource_root is required when resources are selected";
        return false;
    }
    std::error_code ec;
    const fs::path root = fs::canonical(config.resourceRoot, ec);
    if (ec || !fs::is_directory(fs::status(root, ec)) || ec) {
        error = "resource_root is not an existing directory";
        return false;
    }
    std::vector<ResourcePackage> packages;
    std::set<std::string> names;
    uint64_t totalClientBytes = 0;
    uint64_t totalUiBytes = 0;
    for (const std::string& name : config.resources) {
        if (!IsIdentifier(name) || !names.insert(name).second) {
            error = "invalid or duplicate resource name '" + name + "'";
            return false;
        }
        ResourcePackage package;
        if (!LoadOne(root, config, name, package, error)) {
            return false;
        }
        totalClientBytes += package.clientSource.size();
        if (totalClientBytes > kMaxResourceTotalClientBytes) {
            error = "selected client entries exceed 1 MiB in total";
            return false;
        }
        totalUiBytes += package.uiBundle.size();
        if (totalUiBytes > kMaxResourceTotalUiBytes) {
            error = "selected UI files exceed 32 MiB in total";
            return false;
        }
        packages.push_back(std::move(package));
    }
    for (const ResourcePackage& package : packages) {
        for (const std::string& dependency : package.dependencies) {
            if (names.count(dependency) == 0) {
                error = "resource '" + package.name + "' depends on '" + dependency +
                        "', which is not in resources=";
                return false;
            }
        }
    }
    // Stable order: each pass takes the first resource, in configured order,
    // whose dependencies are all placed.
    std::vector<ResourcePackage> ordered;
    std::set<std::string> placed;
    while (!packages.empty()) {
        const auto next = std::find_if(packages.begin(), packages.end(), [&](const ResourcePackage& package) {
            return std::all_of(package.dependencies.begin(), package.dependencies.end(),
                               [&](const std::string& dependency) { return placed.count(dependency) != 0; });
        });
        if (next == packages.end()) {
            error = "resource dependencies form a cycle (involving '" + packages.front().name + "')";
            return false;
        }
        placed.insert(next->name);
        ordered.push_back(std::move(*next));
        packages.erase(next);
    }
    out = std::move(ordered);
    return true;
}

Sha256Digest ResourceSetHash(const std::vector<ResourcePackage>& packages) {
    std::vector<uint8_t> canonical;
    for (const ResourcePackage& package : packages) {
        canonical.push_back(static_cast<uint8_t>(package.name.size()));
        canonical.insert(canonical.end(), package.name.begin(), package.name.end());
        for (int shift = 0; shift < 32; shift += 8) {
            canonical.push_back(static_cast<uint8_t>(package.version >> shift));
        }
        const Sha256Digest uiHash = UiHashOf(package);
        for (const Sha256Digest* digest : {&package.serverHash, &package.clientHash, &package.configHash, &uiHash}) {
            canonical.insert(canonical.end(), digest->begin(), digest->end());
        }
    }
    return HashBytes(canonical);
}

ResourceManifest MakeManifest(const std::vector<ResourcePackage>& packages) {
    ResourceManifest manifest;
    manifest.setHash = ResourceSetHash(packages);
    for (const ResourcePackage& package : packages) {
        ResourceEntry entry;
        entry.name = package.name;
        entry.version = package.version;
        entry.clientSize = static_cast<uint32_t>(package.clientSource.size());
        entry.clientHash = package.clientHash;
        entry.configHash = package.configHash;
        entry.uiSize = static_cast<uint32_t>(package.uiBundle.size());
        entry.uiHash = UiHashOf(package);
        manifest.resources.push_back(std::move(entry));
    }
    return manifest;
}

std::vector<ResourceChunk> MakeResourceChunks(const std::vector<ResourcePackage>& packages,
                                              const Sha256Digest& setHash) {
    std::vector<ResourceChunk> chunks;
    for (const ResourcePackage& package : packages) {
        for (const ResourcePart part : {ResourcePart::Client, ResourcePart::Ui}) {
            const std::vector<uint8_t>& bytes = part == ResourcePart::Client ? package.clientSource : package.uiBundle;
            const size_t total = bytes.size();
            for (size_t offset = 0; offset < total; offset += kMaxResourceChunkBytes) {
                const size_t size = std::min(kMaxResourceChunkBytes, total - offset);
                ResourceChunk chunk;
                chunk.setHash = setHash;
                chunk.name = package.name;
                chunk.part = part;
                chunk.offset = static_cast<uint32_t>(offset);
                chunk.totalSize = static_cast<uint32_t>(total);
                chunk.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                                  bytes.begin() + static_cast<std::ptrdiff_t>(offset + size));
                chunks.push_back(std::move(chunk));
            }
        }
    }
    return chunks;
}

bool IsUiPath(std::string_view path) {
    if (path.empty() || path.size() > kMaxUiPathBytes) {
        return false;
    }
    size_t start = 0;
    while (true) {
        const size_t slash = path.find('/', start);
        const std::string_view segment =
            path.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (!IsUiSegment(segment)) {
            return false;
        }
        if (slash == std::string_view::npos) {
            return true;
        }
        start = slash + 1;
    }
}

std::vector<uint8_t> EncodeUiBundle(const UiBundle& bundle) {
    if (bundle.files.size() > kMaxUiFiles || (!bundle.page.empty() && !IsUiPath(bundle.page))) {
        return {};
    }
    std::vector<uint8_t> out(std::begin(kUiBundleMagic), std::end(kUiBundleMagic));
    out.push_back(kUiBundleVersion);
    PutU16(out, bundle.page.size());
    out.insert(out.end(), bundle.page.begin(), bundle.page.end());
    PutU16(out, bundle.files.size());
    for (const UiFile& file : bundle.files) {
        if (!IsUiPath(file.path) || file.data.size() > kMaxResourceUiBytes) {
            return {};
        }
        PutU16(out, file.path.size());
        out.insert(out.end(), file.path.begin(), file.path.end());
        PutU32(out, file.data.size());
        out.insert(out.end(), file.data.begin(), file.data.end());
        if (out.size() > kMaxResourceUiBytes) {
            return {};
        }
    }
    return out;
}

bool DecodeUiBundle(const uint8_t* data, size_t size, UiBundle& out) {
    size_t at = 0;
    auto need = [&](size_t count) { return count <= size - at; };
    auto u16 = [&](size_t& value) {
        if (!need(2)) {
            return false;
        }
        value = static_cast<size_t>(data[at]) | static_cast<size_t>(data[at + 1]) << 8;
        at += 2;
        return true;
    };
    auto u32 = [&](size_t& value) {
        if (!need(4)) {
            return false;
        }
        value = 0;
        for (int i = 0; i < 4; ++i) {
            value |= static_cast<size_t>(data[at + static_cast<size_t>(i)]) << (8 * i);
        }
        at += 4;
        return true;
    };
    auto text = [&](size_t length, std::string& value) {
        if (length > kMaxUiPathBytes || !need(length)) {
            return false;
        }
        value.assign(reinterpret_cast<const char*>(data + at), length);
        at += length;
        return true;
    };
    if (data == nullptr || size > kMaxResourceUiBytes || size < sizeof(kUiBundleMagic) + 1 ||
        !std::equal(std::begin(kUiBundleMagic), std::end(kUiBundleMagic), data) ||
        data[sizeof(kUiBundleMagic)] != kUiBundleVersion) {
        return false;
    }
    at = sizeof(kUiBundleMagic) + 1;
    UiBundle bundle;
    size_t length = 0;
    size_t count = 0;
    if (!u16(length) || !text(length, bundle.page) || (!bundle.page.empty() && !IsUiPath(bundle.page)) ||
        !u16(count) || count > kMaxUiFiles) {
        return false;
    }
    std::set<std::string> seen;
    for (size_t i = 0; i < count; ++i) {
        UiFile file;
        size_t bytes = 0;
        if (!u16(length) || !text(length, file.path) || !IsUiPath(file.path) || !seen.insert(file.path).second ||
            !u32(bytes) || !need(bytes)) {
            return false;
        }
        file.data.assign(data + at, data + at + bytes);
        at += bytes;
        bundle.files.push_back(std::move(file));
    }
    if (at != size || (!bundle.page.empty() && seen.count(bundle.page) == 0)) {
        return false;
    }
    out = std::move(bundle);
    return true;
}

} // namespace prisonmp
