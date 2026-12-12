#pragma once

// Steam Workshop items for mod sync. Prison Architect's workshop items are
// legacy Steam files: one zip per item ("mods/<name>.mod"), listed with a
// CDN URL by the public ISteamRemoteStorage/GetPublishedFileDetails Web API,
// which needs no key, login or subscription. The server fetches an item
// into mod_root/<id>/ and names its URL in the manifest; clients take the
// files that match from the same zip before asking the server for the rest.

#include "prisonmp/protocol.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

constexpr uint64_t kPrisonArchitectAppId = 233450;
// The largest workshop zip either side downloads.
constexpr uint64_t kMaxWorkshopZipBytes = 1024ull * 1024 * 1024;

// A mods= entry naming a workshop item: 1..20 digits, not zero.
bool ParseWorkshopId(std::string_view name, uint64_t& id);

struct WorkshopItem {
    uint64_t id = 0;
    // Found, Prison Architect's and not banned.
    bool usable = false;
    std::string problem;
    std::string title;
    std::string fileUrl;
    uint64_t fileSize = 0;
    uint64_t timeUpdated = 0;
};

// Form body for GetPublishedFileDetails.
std::string WorkshopDetailsForm(const std::vector<uint64_t>& ids);
// One item per requested id, in order; an id missing from the response is
// not usable. False when the response is not a details response.
bool ParseWorkshopDetails(std::string_view json, const std::vector<uint64_t>& ids, std::vector<WorkshopItem>& items,
                          std::string& error);

struct ZipEntry {
    // '/'-separated (the game's own zips use backslashes).
    std::string path;
    uint64_t size = 0;
    uint64_t compressedSize = 0;
    uint16_t method = 0;
    uint32_t crc = 0;
    uint64_t localOffset = 0;
};

// The zip's files from its central directory; folders are skipped.
// Encrypted, split and zip64 archives are refused.
bool ReadZipDirectory(const std::vector<uint8_t>& zip, std::vector<ZipEntry>& entries, std::string& error);
// Stored or deflated, checked against the entry's size and CRC-32.
bool InflateZipEntry(const std::vector<uint8_t>& zip, const ZipEntry& entry, std::vector<uint8_t>& out,
                     std::string& error);

// Writes every file of the zip under dir, created here. Each path must pass
// IsValidModPath and the files must fit the mod set limits.
bool ExtractWorkshopZip(const std::vector<uint8_t>& zip, const std::filesystem::path& dir, std::string& error);

struct WorkshopImport {
    size_t files = 0;
    uint64_t bytes = 0;
    // Files the zip has at a wanted path whose bytes differ (the item
    // changed on Steam since the server fetched it).
    size_t mismatched = 0;
};

// Puts each file of mod the cache lacks into the cache when the zip holds
// the same path (any case) with the same size and SHA-256.
bool ImportWorkshopZip(const std::vector<uint8_t>& zip, const ModEntry& mod, const std::filesystem::path& cacheDir,
                       WorkshopImport& result, std::string& error);

struct WorkshopFetch {
    size_t items = 0;
    size_t failedItems = 0;
    uint64_t downloadedBytes = 0;
    WorkshopImport imported;
    std::vector<std::string> log;
};

// Where workshop details and files come from.
struct WorkshopSource {
    // GetPublishedFileDetails for the form body.
    std::function<bool(const std::string& form, std::string& json, std::string& error)> details;
    // The file at a CDN URL, at most maxBytes.
    std::function<bool(const std::string& url, uint64_t maxBytes, std::vector<uint8_t>& body, std::string& error)>
        download;
};

// Steam's Web API and CDN over HTTPS (WinHTTP on Windows, the curl tool
// elsewhere), limited to api.steampowered.com and IsValidWorkshopUrl.
WorkshopSource SteamWorkshopSource();
// An offline copy: dir/details.json and dir/<content id>.zip for each URL
// .../ugc/<content id>/<hash>/.
WorkshopSource MirrorWorkshopSource(const std::filesystem::path& dir);

// Client: for each mod with a workshopUrl whose files the cache lacks,
// downloads the zip and imports what matches. Failures only leave files for
// the server to send.
void FetchWorkshopFiles(const ModManifest& manifest, const std::filesystem::path& cacheDir,
                        const WorkshopSource& source, WorkshopFetch& result);

// Brings each workshop entry of mods (ParseWorkshopId) under root up to
// date. Folders PrisonMP fetched carry a stamp in root/.prisonmp-workshop/
// and are replaced when Steam has a newer file; a folder without a stamp is
// the operator's and is used as is. urls gets the CDN URL of every entry
// whose folder matches Steam's current file. With fetch false nothing is
// looked up. Fails only when a workshop entry has no usable folder.
bool SyncWorkshopMods(const std::filesystem::path& root, const std::vector<std::string>& mods, bool fetch,
                      const WorkshopSource& source, std::map<std::string, std::string>& urls,
                      std::vector<std::string>& log, std::string& error);

} // namespace prisonmp
