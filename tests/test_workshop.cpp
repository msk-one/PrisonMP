#include "test_support.h"
#include "zip_writer.h"

#include "prisonmp/config.h"
#include "prisonmp/crypto.h"
#include "prisonmp/mod_sync.h"
#include "prisonmp/protocol.h"
#include "prisonmp/workshop.h"

#ifdef _WIN32
#include <process.h>
#define PRISONMP_GETPID _getpid
#else
#include <unistd.h>
#define PRISONMP_GETPID getpid
#endif

#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

// Steam Workshop mods: ids in mods=, the Web API details, zip reading,
// extraction on the server, the server's fetch and stamps, and clients
// taking matching files from the item's zip.

namespace {

namespace fs = std::filesystem;
using prisonmp::ModEntry;
using prisonmp::ModFile;
using prisonmp::ModManifest;
using prisonmp::Sha256Digest;
using prisonmp::WorkshopItem;
using prisonmp::WorkshopSource;
using prisonmp::ZipEntry;
using prisonmp::test::MakeZip;

constexpr const char* kUrl = "https://cdn.steamusercontent.com/ugc/1750181936819839401/8211517A294B4F2DB170C4301A13A7A8E76A8CC2/";

struct Dir {
    fs::path base;
    explicit Dir(const std::string& name) {
        base = fs::temp_directory_path() / ("prisonmp-workshop-" + name + "-" + std::to_string(PRISONMP_GETPID()));
        std::error_code ec;
        fs::remove_all(base, ec);
        fs::create_directories(base);
    }
    ~Dir() {
        std::error_code ec;
        fs::remove_all(base, ec);
    }
};

void WriteText(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    Check(out.good());
}

std::string ReadText(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

Sha256Digest Digest(const std::string& text) {
    Sha256Digest digest{};
    prisonmp::Sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size(), digest);
    return digest;
}

std::string Details(uint64_t id, uint64_t updated, const std::string& url, uint64_t app = 233450, int result = 1,
                    int banned = 0) {
    return "{\"publishedfileid\":\"" + std::to_string(id) + "\",\"result\":" + std::to_string(result) +
           ",\"creator\":\"76561198258810392\",\"creator_app_id\":233450,\"consumer_app_id\":" + std::to_string(app) +
           ",\"filename\":\"mods\\/Zones.mod\",\"file_size\":\"2019\",\"file_url\":\"" + url +
           "\",\"title\":\"Zones \\u00e9 \\\"quoted\\\"\",\"time_created\":1507287153,\"time_updated\":" +
           std::to_string(updated) + ",\"banned\":" + std::to_string(banned) +
           ",\"tags\":[{\"tag\":\"mod\"},{\"tag\":\"content\"}]}";
}

std::string Response(const std::vector<std::string>& items) {
    std::string out = "{\"response\":{\"result\":1,\"resultcount\":" + std::to_string(items.size()) +
                      ",\"publishedfiledetails\":[";
    for (size_t i = 0; i < items.size(); ++i) {
        out += (i ? "," : "") + items[i];
    }
    return out + "]}}";
}

std::vector<uint8_t> ZonesZip(const std::string& materials = "BEGIN Room Name Zone END\n") {
    return MakeZip({{"data\\materials.txt", materials, true},
                    {"data\\language\\base-language.txt", std::string(4000, 'x'), true},
                    {"data\\", "", false},
                    {"manifest.txt", "Name                 Zones  \nAuthor Murgh\n", false}});
}

// A source that serves fixed details and zips and counts calls.
struct FakeSteam {
    std::string json;
    std::map<std::string, std::vector<uint8_t>> files;
    int detailCalls = 0;
    int downloads = 0;
    bool lookupFails = false;

    WorkshopSource Source() {
        WorkshopSource source;
        source.details = [this](const std::string& form, std::string& out, std::string& error) {
            ++detailCalls;
            Check(form.find("itemcount=") == 0);
            if (lookupFails) {
                error = "offline";
                return false;
            }
            out = json;
            return true;
        };
        source.download = [this](const std::string& url, uint64_t maxBytes, std::vector<uint8_t>& body,
                                 std::string& error) {
            ++downloads;
            const auto it = files.find(url);
            if (it == files.end() || it->second.size() > maxBytes) {
                error = "no file";
                return false;
            }
            body = it->second;
            return true;
        };
        return source;
    }
};

} // namespace

PRISONMP_TEST(workshop_ids_urls_and_details_parse) {
    uint64_t id = 0;
    Check(prisonmp::ParseWorkshopId("1159657746", id) && id == 1159657746u);
    Check(prisonmp::ParseWorkshopId("18446744073709551615", id) && id == 18446744073709551615ull);
    Check(!prisonmp::ParseWorkshopId("18446744073709551616", id));
    Check(!prisonmp::ParseWorkshopId("0", id));
    Check(!prisonmp::ParseWorkshopId("", id));
    Check(!prisonmp::ParseWorkshopId("12a", id));
    Check(!prisonmp::ParseWorkshopId("alpha", id));
    Check(prisonmp::WorkshopDetailsForm({5, 7}) == "itemcount=2&publishedfileids%5B0%5D=5&publishedfileids%5B1%5D=7");

    Check(prisonmp::IsValidWorkshopUrl(kUrl));
    Check(!prisonmp::IsValidWorkshopUrl("https://cdn.steamusercontent.com/ugc/"));
    Check(!prisonmp::IsValidWorkshopUrl("http://cdn.steamusercontent.com/ugc/1/2/"));
    Check(!prisonmp::IsValidWorkshopUrl("https://cdn.steamusercontent.com.evil/ugc/1/2/"));
    Check(!prisonmp::IsValidWorkshopUrl("https://cdn.steamusercontent.com/ugc/1/../2/"));
    Check(!prisonmp::IsValidWorkshopUrl("https://cdn.steamusercontent.com/ugc/1?x=2"));
    Check(!prisonmp::IsValidWorkshopUrl(std::string("https://cdn.steamusercontent.com/ugc/") + std::string(300, '1')));

    const std::string json = Response({Details(11, 100, std::string(kUrl)), Details(12, 1, kUrl, 999),
                                       Details(13, 1, kUrl, 233450, 1, 1), Details(14, 1, kUrl, 233450, 9),
                                       Details(15, 1, "https://example.com/x")});
    std::vector<WorkshopItem> items;
    std::string error;
    Check(prisonmp::ParseWorkshopDetails(json, {11, 12, 13, 14, 15, 16}, items, error));
    Check(items.size() == 6);
    Check(items[0].usable && items[0].fileUrl == kUrl && items[0].timeUpdated == 100 && items[0].fileSize == 2019);
    Check(items[0].title == "Zones \xC3\xA9 \"quoted\"");
    Check(!items[1].usable && items[1].problem == "not a Prison Architect item");
    Check(!items[2].usable && items[2].problem == "banned");
    Check(!items[3].usable && items[3].problem == "not found (result 9)");
    Check(!items[4].usable && items[4].problem == "no file on Steam's CDN");
    Check(!items[5].usable && items[5].problem == "not in the response");
    Check(!prisonmp::ParseWorkshopDetails("{\"response\":{}}", {1}, items, error));
    Check(!prisonmp::ParseWorkshopDetails("<html>", {1}, items, error));
    Check(!prisonmp::ParseWorkshopDetails(json.substr(0, json.size() - 3), {1}, items, error));
}

PRISONMP_TEST(workshop_zip_reads_inflates_and_refuses_bad_archives) {
    const std::vector<uint8_t> zip = ZonesZip();
    std::vector<ZipEntry> entries;
    std::string error;
    Check(prisonmp::ReadZipDirectory(zip, entries, error));
    Check(entries.size() == 3);
    Check(entries[0].path == "data/materials.txt" && entries[0].method == 8);
    Check(entries[1].path == "data/language/base-language.txt" && entries[1].size == 4000);
    Check(entries[2].path == "manifest.txt" && entries[2].method == 0);
    std::vector<uint8_t> bytes;
    Check(prisonmp::InflateZipEntry(zip, entries[1], bytes, error));
    Check(std::string(bytes.begin(), bytes.end()) == std::string(4000, 'x'));
    Check(prisonmp::InflateZipEntry(zip, entries[2], bytes, error));
    Check(std::string(bytes.begin(), bytes.end()).find("Zones") != std::string::npos);

    ZipEntry wrongCrc = entries[0];
    wrongCrc.crc ^= 1;
    Check(!prisonmp::InflateZipEntry(zip, wrongCrc, bytes, error) && error.find("CRC") != std::string::npos);
    ZipEntry wrongSize = entries[1];
    wrongSize.size = 3999;
    Check(!prisonmp::InflateZipEntry(zip, wrongSize, bytes, error));
    wrongSize.size = 4001;
    Check(!prisonmp::InflateZipEntry(zip, wrongSize, bytes, error));
    ZipEntry outside = entries[0];
    outside.localOffset = zip.size();
    Check(!prisonmp::InflateZipEntry(zip, outside, bytes, error));

    const std::vector<uint8_t> empty = MakeZip({{"empty.txt", "", true}, {"stored.txt", "", false}});
    Check(prisonmp::ReadZipDirectory(empty, entries, error) && entries.size() == 2);
    Check(prisonmp::InflateZipEntry(empty, entries[0], bytes, error) && bytes.empty());
    Check(prisonmp::InflateZipEntry(empty, entries[1], bytes, error) && bytes.empty());

    Check(!prisonmp::ReadZipDirectory({}, entries, error));
    Check(!prisonmp::ReadZipDirectory(std::vector<uint8_t>(zip.begin(), zip.begin() + 40), entries, error));
    std::vector<uint8_t> cut(zip.begin(), zip.end() - 3);
    Check(!prisonmp::ReadZipDirectory(cut, entries, error));
    const std::vector<uint8_t> encrypted = MakeZip({{"a.txt", "secret", false, 1}});
    Check(!prisonmp::ReadZipDirectory(encrypted, entries, error) && error.find("encrypted") != std::string::npos);
}

PRISONMP_TEST(workshop_zip_extracts_only_safe_paths) {
    Dir dir("extract");
    std::string error;
    Check(prisonmp::ExtractWorkshopZip(ZonesZip(), dir.base / "item", error));
    Check(ReadText(dir.base / "item" / "data" / "materials.txt") == "BEGIN Room Name Zone END\n");
    Check(ReadText(dir.base / "item" / "data" / "language" / "base-language.txt") == std::string(4000, 'x'));
    Check(ReadText(dir.base / "item" / "manifest.txt").find("Zones") != std::string::npos);
    for (const char* bad : {"..\\escape.txt", "/abs.txt", "data/../x.txt", "c:/x.txt", "data/CON"}) {
        Check(!prisonmp::ExtractWorkshopZip(MakeZip({{bad, "x", true}}), dir.base / "bad", error));
        Check(error.find("unsupported file path") != std::string::npos);
        Check(!fs::exists(dir.base / "escape.txt"));
    }
    Check(!prisonmp::ExtractWorkshopZip(MakeZip({{"a.txt", "1", true}, {"A.TXT", "2", true}}), dir.base / "twice",
                                        error));
    Check(error.find("twice") != std::string::npos);
}

PRISONMP_TEST(workshop_import_takes_matching_files_into_the_cache) {
    Dir dir("import");
    const fs::path cache = dir.base / "cache";
    const std::string manifestText = "Name                 Zones  \nAuthor Murgh\n";
    ModEntry mod;
    mod.name = "1159657746";
    mod.gameName = "Zones";
    mod.workshopUrl = kUrl;
    for (const auto& [path, content] : std::vector<std::pair<std::string, std::string>>{
             {"data/language/base-language.txt", std::string(4000, 'x')},
             {"data/materials.txt", "SERVER COPY\n"},
             {"manifest.txt", manifestText},
             {"data/extra.txt", "only on the server"}}) {
        ModFile file;
        file.path = path;
        file.size = content.size();
        file.hash = Digest(content);
        mod.files.push_back(file);
    }
    prisonmp::WorkshopImport result;
    std::string error;
    Check(prisonmp::ImportWorkshopZip(ZonesZip("STEAM COPY\n\n"), mod, cache, result, error));
    Check(result.files == 2 && result.bytes == 4000 + manifestText.size() && result.mismatched == 1);
    Check(ReadText(prisonmp::ModCachePath(cache, Digest(manifestText))) == manifestText);
    Check(!fs::exists(prisonmp::ModCachePath(cache, Digest("SERVER COPY\n"))));
    Check(prisonmp::ImportWorkshopZip(ZonesZip("STEAM COPY!\n"), mod, cache, result, error));
    Check(result.files == 0 && result.mismatched == 1);
    Check(!prisonmp::ImportWorkshopZip({1, 2, 3}, mod, cache, result, error));

    ModManifest manifest;
    manifest.mods.push_back(mod);
    ModEntry plain;
    plain.name = "plain";
    plain.gameName = "Plain";
    plain.files.push_back(mod.files[3]);
    manifest.mods.push_back(plain);
    FakeSteam steam;
    steam.files[kUrl] = ZonesZip("SERVER COPY\n");
    prisonmp::WorkshopFetch fetch;
    prisonmp::FetchWorkshopFiles(manifest, cache, steam.Source(), fetch);
    Check(steam.downloads == 1 && fetch.items == 1 && fetch.failedItems == 0 && fetch.imported.files == 1);
    Check(fetch.log.size() == 1 && fetch.log[0].find("event=mod-workshop-fetched mod=1159657746") == 0);
    Check(fetch.log[0].find("files=1 of=2") != std::string::npos);
    prisonmp::FetchWorkshopFiles(manifest, cache, steam.Source(), fetch);
    Check(steam.downloads == 2 && fetch.imported.files == 0);
    WriteText(prisonmp::ModCachePath(cache, Digest("only on the server")), "only on the server");
    prisonmp::FetchWorkshopFiles(manifest, cache, steam.Source(), fetch);
    Check(steam.downloads == 2 && fetch.items == 0);
    std::error_code ec;
    fs::remove_all(cache, ec);
    steam.files.clear();
    prisonmp::FetchWorkshopFiles(manifest, cache, steam.Source(), fetch);
    Check(fetch.items == 1 && fetch.failedItems == 1 && fetch.log[0].find("event=mod-workshop-failed") == 0);
}

PRISONMP_TEST(workshop_sync_fetches_stamps_and_respects_operator_folders) {
    Dir dir("sync");
    const fs::path root = dir.base / "mods";
    FakeSteam steam;
    steam.json = Response({Details(1159657746, 100, kUrl)});
    steam.files[kUrl] = ZonesZip();
    std::map<std::string, std::string> urls;
    std::vector<std::string> log;
    std::string error;
    const std::vector<std::string> mods = {"local", "1159657746"};
    WriteText(root / "local" / "manifest.txt", "Name Local\n");

    Check(prisonmp::SyncWorkshopMods(root, mods, true, steam.Source(), urls, log, error));
    Check(steam.detailCalls == 1 && steam.downloads == 1);
    Check(urls.size() == 1 && urls["1159657746"] == kUrl);
    Check(log.size() == 1 && log[0].find("event=workshop-fetched id=1159657746") == 0);
    Check(log[0].find("title=\"Zones \xC3\xA9  quoted \"") != std::string::npos);
    Check(ReadText(root / "1159657746" / "data" / "materials.txt") == "BEGIN Room Name Zone END\n");
    ModManifest manifest;
    Check(prisonmp::BuildModManifest(root, mods, manifest, error));
    Check(manifest.mods[1].gameName == "Zones" && manifest.mods[1].files.size() == 3);

    log.clear();
    Check(prisonmp::SyncWorkshopMods(root, mods, true, steam.Source(), urls, log, error));
    Check(steam.downloads == 1 && urls["1159657746"] == kUrl);
    Check(log.size() == 1 && log[0] == "event=workshop-current id=1159657746 updated=100");

    steam.json = Response({Details(1159657746, 200, kUrl)});
    steam.files[kUrl] = ZonesZip("NEW\n");
    log.clear();
    Check(prisonmp::SyncWorkshopMods(root, mods, true, steam.Source(), urls, log, error));
    Check(steam.downloads == 2 && ReadText(root / "1159657746" / "data" / "materials.txt") == "NEW\n");
    Check(!fs::exists(root / "1159657746.prisonmp-new"));

    steam.json = Response({Details(1159657746, 300, kUrl)});
    steam.files.clear();
    log.clear();
    Check(prisonmp::SyncWorkshopMods(root, mods, true, steam.Source(), urls, log, error));
    Check(urls.empty() && log[0].find("event=workshop-cached id=1159657746 reason=\"fetch failed") == 0);
    Check(ReadText(root / "1159657746" / "data" / "materials.txt") == "NEW\n");

    steam.lookupFails = true;
    log.clear();
    Check(prisonmp::SyncWorkshopMods(root, mods, true, steam.Source(), urls, log, error));
    Check(urls.empty() && log.size() == 2 && log[1] == "event=workshop-cached id=1159657746 reason=lookup-failed");
    log.clear();
    const int calls = steam.detailCalls;
    Check(prisonmp::SyncWorkshopMods(root, mods, false, steam.Source(), urls, log, error));
    Check(steam.detailCalls == calls && log[0] == "event=workshop-cached id=1159657746 reason=fetch-off");

    steam.lookupFails = false;
    steam.json = Response({Details(2, 1, kUrl, 233450, 9)});
    Check(!prisonmp::SyncWorkshopMods(root, {"2"}, true, steam.Source(), urls, log, error));
    Check(error == "mod 2: workshop item not found (result 9)");
    steam.lookupFails = true;
    Check(!prisonmp::SyncWorkshopMods(root, {"2"}, true, steam.Source(), urls, log, error));
    Check(error == "mod 2: workshop item not fetched: offline");
    Check(!prisonmp::SyncWorkshopMods(root, {"2"}, false, steam.Source(), urls, log, error));
    Check(error == "mod 2: workshop item not fetched (workshop_fetch=0)");

    // A folder the operator placed (no stamp) is used as is.
    steam.lookupFails = false;
    steam.json = Response({Details(3, 1, kUrl)});
    steam.files[kUrl] = ZonesZip();
    WriteText(root / "3" / "manifest.txt", "Name Mine\n");
    log.clear();
    const int downloads = steam.downloads;
    Check(prisonmp::SyncWorkshopMods(root, {"3"}, true, steam.Source(), urls, log, error));
    Check(steam.downloads == downloads && urls.empty());
    Check(log[0] == "event=workshop-local id=3 reason=no-stamp");
    Check(ReadText(root / "3" / "manifest.txt") == "Name Mine\n");

    // A broken zip leaves nothing behind.
    steam.json = Response({Details(4, 1, kUrl)});
    steam.files[kUrl] = MakeZip({{"..\\x.txt", "x", true}});
    Check(!prisonmp::SyncWorkshopMods(root, {"4"}, true, steam.Source(), urls, log, error));
    Check(error.find("mod 4: cannot fetch workshop item: unsupported file path") == 0);
    Check(!fs::exists(root / "4") && !fs::exists(root / "4.prisonmp-new"));
}

PRISONMP_TEST(workshop_mirror_reads_details_and_zips_from_a_folder) {
    Dir dir("mirror");
    WriteText(dir.base / "details.json", Response({Details(9, 1, kUrl)}));
    const std::vector<uint8_t> zip = ZonesZip();
    {
        std::ofstream out(dir.base / "1750181936819839401.zip", std::ios::binary);
        out.write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
    }
    const WorkshopSource source = prisonmp::MirrorWorkshopSource(dir.base);
    std::string json;
    std::string error;
    Check(source.details("itemcount=1", json, error) && json.find("\"publishedfileid\":\"9\"") != std::string::npos);
    std::vector<uint8_t> body;
    Check(source.download(kUrl, 1 << 20, body, error) && body == zip);
    Check(!source.download(kUrl, 10, body, error));
    Check(!source.download("https://cdn.steamusercontent.com/ugc/77/AA/", 1 << 20, body, error));
}

PRISONMP_TEST(workshop_url_travels_in_the_manifest_and_config_reads_workshop_keys) {
    ModManifest manifest;
    ModEntry mod;
    mod.name = "1159657746";
    mod.gameName = "Zones";
    mod.workshopUrl = kUrl;
    ModFile file;
    file.path = "manifest.txt";
    file.size = 3;
    file.hash = Digest("abc");
    mod.files.push_back(file);
    manifest.mods.push_back(mod);
    const std::vector<uint8_t> body = prisonmp::EncodeModManifestBody(manifest);
    ModManifest decoded;
    Check(prisonmp::DecodeModManifestBody(body.data(), body.size(), decoded));
    Check(decoded.mods[0].workshopUrl == kUrl);
    manifest.mods[0].workshopUrl = "https://example.com/zip";
    Check(prisonmp::EncodeModManifestBody(manifest).empty());

    prisonmp::ServerConfig config;
    std::string error;
    Check(config.workshopFetch && config.workshopMirror.empty());
    Check(prisonmp::ParseServerConfig("config_version=1\nworkshop_fetch=0\nworkshop_mirror=D:/mirror\n", config,
                                      error));
    Check(!config.workshopFetch && config.workshopMirror == "D:/mirror");
    Check(!prisonmp::ParseServerConfig("config_version=1\nworkshop_fetch=yes\n", config, error));
}
