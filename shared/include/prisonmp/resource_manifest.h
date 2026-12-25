#pragma once

#include "prisonmp/config.h"
#include "prisonmp/crypto.h"
#include "prisonmp/protocol.h"
#include "prisonmp/script_value.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

constexpr uint32_t kResourceManifestVersion = 1;
constexpr size_t kMaxResourceDescriptorBytes = 4096;
constexpr const char* kResourceDescriptorFile = "resource.conf";

struct ResourceConfigDeclaration {
    std::string key;
    ScriptValueType type = ScriptValueType::Integer;
};

// One parsed resource.conf. The client entry is optional (empty when absent).
struct ResourceDescriptor {
    std::string name;
    uint32_t version = 0;
    std::string serverEntry;
    std::string clientEntry;
    std::vector<std::string> permissions;
    std::vector<ResourceConfigDeclaration> config;
    // NUI: the page shown for this resource and the file patterns sent with
    // it (exact paths, or a last segment of *, ** or *.ext).
    std::string uiPage;
    std::vector<std::string> files;
    // Resources that must run before this one (dependencies=a,b).
    std::vector<std::string> dependencies;
};

bool ParseResourceDescriptor(std::string_view text, ResourceDescriptor& out, std::string& error);

struct ResourcePackage {
    std::string name;
    uint32_t version = 0;
    std::vector<std::string> permissions;
    std::map<std::string, ScriptValue> config;
    std::vector<uint8_t> serverSource;
    std::vector<uint8_t> clientSource;
    Sha256Digest serverHash{};
    Sha256Digest clientHash{};
    Sha256Digest configHash{};
    // The encoded UiBundle, empty when the resource has no UI.
    std::vector<uint8_t> uiBundle;
    Sha256Digest uiHash{};
    std::vector<std::string> dependencies;
    Sha256Digest descriptorHash{};
    std::string serverEntry = "server.lua";
    std::string clientEntry = "client.lua";
};

// A resource's UI files as delivered to games: the page to show and every
// file by its relative path ('/' separated).
constexpr size_t kMaxUiFiles = 512;
constexpr size_t kMaxUiPathBytes = 128;

struct UiFile {
    std::string path;
    std::vector<uint8_t> data;
};

struct UiBundle {
    std::string page;
    std::vector<UiFile> files;
};

// Relative paths of segments [A-Za-z0-9_.-], none empty, '.' or '..', none
// starting with '.'.
bool IsUiPath(std::string_view path);
std::vector<uint8_t> EncodeUiBundle(const UiBundle& bundle);
// Rejects bad paths, duplicates, a page that is not one of the files and
// anything past the limits.
bool DecodeUiBundle(const uint8_t* data, size_t size, UiBundle& out);

// Loads every selected resource from config.resourceRoot in configured order,
// moved so each comes after its dependencies (which must be selected too).
// Any invalid selected resource, missing dependency or dependency cycle
// fails the whole load; errors never contain source text or configuration
// values.
bool LoadResourcePackages(const ServerConfig& config, std::vector<ResourcePackage>& out,
                          std::string& error);
bool ReadServerEdit(const ServerConfig& config, const ResourcePackage& loaded, std::vector<uint8_t>& source,
                    std::string& error);
std::string ServerEntryDigest(const ServerConfig& config, const ResourcePackage& loaded);

// SHA-256 over the ordered list of (name, version, server, client and config
// hashes). An empty list hashes the empty byte string.
Sha256Digest ResourceSetHash(const std::vector<ResourcePackage>& packages);
ResourceManifest MakeManifest(const std::vector<ResourcePackage>& packages);

// Splits every client entry into ResourceChunk messages of at most
// kMaxResourceChunkBytes, in manifest order. Entries without client code
// produce no chunks.
std::vector<ResourceChunk> MakeResourceChunks(const std::vector<ResourcePackage>& packages,
                                              const Sha256Digest& setHash);

} // namespace prisonmp
