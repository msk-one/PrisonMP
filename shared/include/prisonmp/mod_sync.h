#pragma once

// Mod sync shared by the server, the proxy and the connector: the server
// builds its manifest from mod folders; clients keep a content-addressed
// file cache, receive missing files, and place the set under the game's
// mods folder, setting aside a player's own folder of the same name until
// the session ends.

#include "prisonmp/crypto.h"
#include "prisonmp/protocol.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace prisonmp {

// Marks a folder PrisonMP placed under the game's mods folder; holds the
// mod's hash in hex. Player folders set aside move to the sibling folder
// <mods>`kModOwnSuffix`, out of the game's scan.
constexpr const char* kModMarkerFile = ".prisonmp-mod";
constexpr const char* kModOwnSuffix = ".prisonmp-own";

// Reads root/<name>/ for each name in order. Files are sorted by path; any
// path the protocol cannot carry, a link, a missing or unusable manifest.txt
// Name, or a broken limit fails the load with an error naming the mod.
bool BuildModManifest(const std::filesystem::path& root, const std::vector<std::string>& names, ModManifest& out,
                      std::string& error);

// Hash of one mod's file list (name, paths, sizes and hashes).
Sha256Digest ModEntryHash(const ModEntry& mod);

// The Name value of a manifest.txt as the game reads it: the first
// top-level "Name" key, its value one token or a double-quoted string.
// Empty when there is none.
std::string ParseModGameName(std::string_view manifestText);

// The game's comma-separated enabled list for the set (manifest Names).
std::string ModEnabledList(const ModManifest& manifest);

uint64_t ModSetBytes(const ModManifest& manifest);

struct ModFileSource {
    std::filesystem::path path;
    uint64_t size = 0;
};

// Every distinct file of the set by hash, for serving requests.
std::map<Sha256Digest, ModFileSource> IndexModFiles(const std::filesystem::path& root, const ModManifest& manifest);

std::filesystem::path ModCachePath(const std::filesystem::path& cacheDir, const Sha256Digest& hash);

// Distinct hashes of the set missing from the cache, in manifest order.
std::vector<Sha256Digest> MissingModFiles(const ModManifest& manifest, const std::filesystem::path& cacheDir);

// Receives one file in order into "<hash>.part" and moves it into the cache
// once all bytes arrived and their SHA-256 matches.
class ModFileWriter {
public:
    ModFileWriter() = default;
    ModFileWriter(const ModFileWriter&) = delete;
    ModFileWriter& operator=(const ModFileWriter&) = delete;
    ~ModFileWriter();

    bool Begin(const std::filesystem::path& cacheDir, const Sha256Digest& hash, uint64_t size, std::string& error);
    // Returns false on an out-of-order, oversized or failed write. done is
    // set once the file is verified and in the cache.
    bool Write(const ModFileChunk& chunk, bool& done, std::string& error);
    bool Active() const { return file_ != nullptr; }
    const Sha256Digest& Hash() const { return hash_; }
    void Abort();

private:
    std::FILE* file_ = nullptr;
    std::filesystem::path cacheDir_;
    std::filesystem::path partPath_;
    Sha256Digest hash_{};
    uint64_t size_ = 0;
    uint64_t written_ = 0;
    Sha256Stream stream_;
};

// A client's side of mod delivery: reassembles the manifest, asks for the
// files the cache lacks, and writes them as they arrive in request order.
class ModReceiver {
public:
    explicit ModReceiver(std::filesystem::path cacheDir) : cacheDir_(std::move(cacheDir)) {}

    // Returns false on a protocol error.
    bool OnManifestChunk(const ModManifestChunk& chunk, std::string& error);
    // Once the manifest is in (and any workshop files were put in the
    // cache): the requests for every file the cache still lacks. Call once.
    std::vector<ModFileRequest> StartRequests();
    bool OnFileChunk(const ModFileChunk& chunk, std::string& error);

    bool HaveManifest() const { return haveManifest_; }
    bool Requested() const { return requested_; }
    // The manifest is in, requests started and every file is in the cache.
    bool Complete() const { return haveManifest_ && requested_ && pending_.empty(); }
    const ModManifest& Manifest() const { return manifest_; }
    const Sha256Digest& SetHash() const { return setHash_; }
    size_t MissingFiles() const { return missingFiles_; }
    uint64_t MissingBytes() const { return missingBytes_; }
    size_t ReceivedFiles() const { return receivedFiles_; }
    uint64_t ReceivedBytes() const { return receivedBytes_; }
    const std::filesystem::path& CacheDir() const { return cacheDir_; }

private:
    std::filesystem::path cacheDir_;
    std::vector<uint8_t> body_;
    Sha256Digest setHash_{};
    uint32_t bodyTotal_ = 0;
    bool started_ = false;
    bool haveManifest_ = false;
    bool requested_ = false;
    ModManifest manifest_;
    std::map<Sha256Digest, uint64_t> sizes_;
    std::vector<Sha256Digest> pending_;
    size_t next_ = 0;
    ModFileWriter writer_;
    size_t missingFiles_ = 0;
    uint64_t missingBytes_ = 0;
    size_t receivedFiles_ = 0;
    uint64_t receivedBytes_ = 0;
};

// Places the set under modsDir from the cache: folders PrisonMP placed
// before are replaced. A player's folder that shares a set mod's folder name
// or manifest Name moves to the sibling set-aside folder, so the game cannot
// enable it in place of the server's copy. Every file must already be in the
// cache.
bool InstallModSet(const ModManifest& manifest, const std::filesystem::path& cacheDir,
                   const std::filesystem::path& modsDir, std::string& error);

// Undoes InstallModSet: removes folders carrying the marker and moves the
// player's folders back. Safe to run when nothing was installed.
bool RestoreModFolders(const std::filesystem::path& modsDir, std::string& error);

// What the game proxy does with a delivered set after the startup scan.
struct ModSwitchState {
    bool delivered = false;     // the set is complete in the cache
    bool setRunning = false;    // the game's last scan ran exactly this set
    bool worldLoaded = false;   // a server world is loaded
    bool canRescan = false;     // the game's rescan and data reload resolved
    bool joinRequested = false; // the game started to join since the last world
};

enum class ModSwitch : uint8_t {
    Wait,              // nothing to report yet (no set, or no join asked)
    ReportActive,      // the game runs the set
    SwitchBeforeWorld, // report active; switch in before the server world is read
    RestartRequired,   // the set cannot be switched in this process now
};

ModSwitch DecideModSwitch(const ModSwitchState& state);

} // namespace prisonmp
