#include "test_support.h"

#include "prisonmp/config.h"
#include "prisonmp/crypto.h"
#include "prisonmp/mod_sync.h"
#include "prisonmp/protocol.h"

#ifdef _WIN32
#include <process.h>
#define PRISONMP_GETPID _getpid
#else
#include <unistd.h>
#define PRISONMP_GETPID getpid
#endif

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// Mod sync: names and paths the protocol carries, the manifest and its
// messages, the server's manifest builder, the client receiver and cache,
// and placing and restoring folders under the game's mods folder.

namespace {

namespace fs = std::filesystem;
using prisonmp::ModEntry;
using prisonmp::ModFile;
using prisonmp::ModFileChunk;
using prisonmp::ModFileRequest;
using prisonmp::ModManifest;
using prisonmp::ModManifestChunk;
using prisonmp::ModReceiver;
using prisonmp::ModsInstalled;
using prisonmp::ModsStatus;
using prisonmp::Sha256Digest;

struct Fixture {
    fs::path base;

    explicit Fixture(const std::string& name) {
        base = fs::temp_directory_path() / ("prisonmp-mods-" + name + "-" + std::to_string(PRISONMP_GETPID()));
        std::error_code ec;
        fs::remove_all(base, ec);
        fs::create_directories(base);
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(base, ec);
    }

    void File(const fs::path& path, const std::string& content) const {
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << content;
        Check(out.good());
    }

    static std::string Read(const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
};

Sha256Digest Digest(const std::string& text) {
    Sha256Digest digest{};
    prisonmp::Sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size(), digest);
    return digest;
}

ModFile MakeFile(const std::string& path, const std::string& content) {
    ModFile file;
    file.path = path;
    file.size = content.size();
    file.hash = Digest(content);
    return file;
}

// Serves the receiver's requests from the source folders the way the server
// does: every requested file in order, in chunks of at most chunkBytes.
void Serve(ModReceiver& receiver, const fs::path& root, const ModManifest& manifest,
           const std::vector<ModFileRequest>& requests, size_t chunkBytes) {
    const auto index = prisonmp::IndexModFiles(root, manifest);
    for (const ModFileRequest& request : requests) {
        for (const Sha256Digest& hash : request.files) {
            const std::string content = Fixture::Read(index.at(hash).path);
            size_t offset = 0;
            do {
                ModFileChunk chunk;
                chunk.file = hash;
                chunk.offset = offset;
                chunk.totalSize = content.size();
                const size_t take = (std::min)(chunkBytes, content.size() - offset);
                chunk.data.assign(content.begin() + static_cast<std::ptrdiff_t>(offset),
                                  content.begin() + static_cast<std::ptrdiff_t>(offset + take));
                std::string error;
                Check(receiver.OnFileChunk(chunk, error));
                offset += take;
            } while (offset < content.size());
        }
    }
}

std::vector<ModManifestChunk> ManifestChunks(const ModManifest& manifest, size_t pieceBytes) {
    const std::vector<uint8_t> body = prisonmp::EncodeModManifestBody(manifest);
    Check(!body.empty());
    Sha256Digest hash{};
    prisonmp::Sha256(body.data(), body.size(), hash);
    std::vector<ModManifestChunk> chunks;
    size_t offset = 0;
    do {
        ModManifestChunk chunk;
        chunk.setHash = hash;
        chunk.offset = static_cast<uint32_t>(offset);
        chunk.totalSize = static_cast<uint32_t>(body.size());
        const size_t take = (std::min)(pieceBytes, body.size() - offset);
        chunk.data.assign(body.begin() + static_cast<std::ptrdiff_t>(offset),
                          body.begin() + static_cast<std::ptrdiff_t>(offset + take));
        chunks.push_back(chunk);
        offset += take;
    } while (offset < body.size());
    return chunks;
}

} // namespace

PRISONMP_TEST(mod_names_and_paths_follow_the_folder_rules) {
    Check(prisonmp::IsValidModName("alpha"));
    Check(prisonmp::IsValidModName("2134567890"));
    Check(prisonmp::IsValidModName("Better Food (v2)"));
    Check(!prisonmp::IsValidModName(""));
    Check(!prisonmp::IsValidModName("."));
    Check(!prisonmp::IsValidModName(".."));
    Check(!prisonmp::IsValidModName("a,b"));
    Check(!prisonmp::IsValidModName("a/b"));
    Check(!prisonmp::IsValidModName("a\\b"));
    Check(!prisonmp::IsValidModName("a:b"));
    Check(!prisonmp::IsValidModName(" lead"));
    Check(!prisonmp::IsValidModName("trail "));
    Check(!prisonmp::IsValidModName("trail."));
    Check(!prisonmp::IsValidModName("CON"));
    Check(!prisonmp::IsValidModName("nul.txt"));
    Check(!prisonmp::IsValidModName(std::string("tab\there")));
    Check(!prisonmp::IsValidModName("caf\xC3\xA9"));
    Check(!prisonmp::IsValidModName(std::string(prisonmp::kMaxModNameBytes + 1, 'a')));
    Check(prisonmp::IsValidModPath("manifest.txt"));
    Check(prisonmp::IsValidModPath("data/sprites/a,b.png"));
    Check(!prisonmp::IsValidModPath(""));
    Check(!prisonmp::IsValidModPath("/abs.txt"));
    Check(!prisonmp::IsValidModPath("data//x.txt"));
    Check(!prisonmp::IsValidModPath("data/../x.txt"));
    Check(!prisonmp::IsValidModPath("data/./x.txt"));
    Check(!prisonmp::IsValidModPath("data/"));
    Check(!prisonmp::IsValidModPath("c:/x.txt"));
    Check(!prisonmp::IsValidModPath("data\\x.txt"));
    Check(!prisonmp::IsValidModPath(std::string(prisonmp::kMaxModPathBytes + 1, 'a')));
    Check(prisonmp::IsValidModGameName("PrisonMP Test Mod"));
    Check(prisonmp::IsValidModGameName("caf\xC3\xA9: a/b"));
    Check(!prisonmp::IsValidModGameName(""));
    Check(!prisonmp::IsValidModGameName("a,b"));
    Check(!prisonmp::IsValidModGameName("say \"hi\""));
    Check(!prisonmp::IsValidModGameName(" lead"));
    Check(!prisonmp::IsValidModGameName("trail "));
    Check(!prisonmp::IsValidModGameName(std::string("tab\there")));
    Check(!prisonmp::IsValidModGameName(std::string(prisonmp::kMaxModGameNameBytes + 1, 'a')));
}

PRISONMP_TEST(mod_game_name_parses_like_the_game) {
    Check(prisonmp::ParseModGameName("Name                 \"PrisonMP Test Mod\"\r\nAuthor \"R\"\r\n") ==
          "PrisonMP Test Mod");
    Check(prisonmp::ParseModGameName("Author x\n\tName\tPlain extra\n") == "Plain");
    Check(prisonmp::ParseModGameName("Name \"Unclosed quote") == "Unclosed quote");
    Check(prisonmp::ParseModGameName("BEGIN Thing\n  Name Inner\nEND\nName Outer\n") == "Outer");
    Check(prisonmp::ParseModGameName("BEGIN Sprite x 1 END\nName After\n") == "After");
    Check(prisonmp::ParseModGameName("Names Wrong\nname lower\n").empty());
    Check(prisonmp::ParseModGameName("Name\n").empty());
    Check(prisonmp::ParseModGameName("").empty());
    Check(prisonmp::ParseModGameName("Name First\nName Second\n") == "First");
}

PRISONMP_TEST(mod_manifest_body_roundtrips_and_rejects_duplicates) {
    ModManifest manifest;
    manifest.mods.push_back(
        {"alpha", {MakeFile("manifest.txt", "Name Alpha"), MakeFile("data/x.lua", "")}, "Alpha", ""});
    manifest.mods.push_back({"Beta Mod", {MakeFile("manifest.txt", "Name Beta")}, "Beta", ""});
    const std::vector<uint8_t> body = prisonmp::EncodeModManifestBody(manifest);
    Check(!body.empty());
    ModManifest decoded;
    Check(prisonmp::DecodeModManifestBody(body.data(), body.size(), decoded));
    Check(decoded.mods.size() == 2);
    Check(decoded.mods[1].name == "Beta Mod");
    Check(decoded.mods[1].gameName == "Beta");
    Check(decoded.mods[0].files[1].path == "data/x.lua");
    Check(decoded.mods[0].files[1].size == 0);
    Check(prisonmp::EncodeModManifestBody(decoded) == body);
    for (size_t size = 0; size < body.size(); ++size) {
        Check(!prisonmp::DecodeModManifestBody(body.data(), size, decoded));
    }
    ModManifest twice = manifest;
    twice.mods[1].name = "ALPHA";
    Check(prisonmp::EncodeModManifestBody(twice).empty());
    ModManifest sameGameName = manifest;
    sameGameName.mods[1].gameName = "ALPHA";
    Check(prisonmp::EncodeModManifestBody(sameGameName).empty());
    ModManifest noGameName = manifest;
    noGameName.mods[1].gameName.clear();
    Check(prisonmp::EncodeModManifestBody(noGameName).empty());
    ModManifest paths = manifest;
    paths.mods[0].files[1].path = "MANIFEST.TXT";
    Check(prisonmp::EncodeModManifestBody(paths).empty());
    ModManifest badPath = manifest;
    badPath.mods[0].files[0].path = "../escape.txt";
    Check(prisonmp::EncodeModManifestBody(badPath).empty());
    ModManifest huge = manifest;
    huge.mods[0].files[0].size = prisonmp::kMaxModFileBytes + 1;
    Check(prisonmp::EncodeModManifestBody(huge).empty());
    ModManifest empty;
    const std::vector<uint8_t> none = prisonmp::EncodeModManifestBody(empty);
    Check(none.size() == 2);
    Check(prisonmp::DecodeModManifestBody(none.data(), none.size(), decoded) && decoded.mods.empty());
    Check(prisonmp::ModEnabledList(manifest) == "Alpha,Beta");
    Check(prisonmp::ModSetBytes(manifest) == 19);
}

PRISONMP_TEST(mod_messages_roundtrip_and_reject_bad_bounds) {
    ModManifestChunk chunk;
    chunk.setHash = Digest("set");
    chunk.offset = 4;
    chunk.totalSize = 10;
    chunk.data = {1, 2, 3, 4, 5, 6};
    std::vector<uint8_t> encoded = prisonmp::EncodeModManifestChunk(chunk);
    ModManifestChunk chunkBack;
    Check(prisonmp::DecodeModManifestChunk(encoded.data(), encoded.size(), chunkBack));
    Check(chunkBack.offset == 4 && chunkBack.totalSize == 10 && chunkBack.data == chunk.data);
    chunk.data.push_back(7);
    Check(prisonmp::EncodeModManifestChunk(chunk).empty());
    chunk.data.clear();
    Check(prisonmp::EncodeModManifestChunk(chunk).empty());

    ModFileRequest request;
    request.setHash = Digest("set");
    request.files = {Digest("a"), Digest("b")};
    encoded = prisonmp::EncodeModFileRequest(request);
    ModFileRequest requestBack;
    Check(prisonmp::DecodeModFileRequest(encoded.data(), encoded.size(), requestBack));
    Check(requestBack.files == request.files);
    request.files.clear();
    Check(prisonmp::EncodeModFileRequest(request).empty());
    request.files.assign(prisonmp::kMaxModFileRequestHashes + 1, Digest("a"));
    Check(prisonmp::EncodeModFileRequest(request).empty());

    ModFileChunk file;
    file.file = Digest("f");
    file.offset = 0;
    file.totalSize = 0;
    encoded = prisonmp::EncodeModFileChunk(file);
    ModFileChunk fileBack;
    Check(prisonmp::DecodeModFileChunk(encoded.data(), encoded.size(), fileBack));
    Check(fileBack.totalSize == 0 && fileBack.data.empty());
    file.totalSize = 5;
    Check(prisonmp::EncodeModFileChunk(file).empty());
    file.data = {1, 2, 3, 4, 5};
    encoded = prisonmp::EncodeModFileChunk(file);
    Check(prisonmp::DecodeModFileChunk(encoded.data(), encoded.size(), fileBack) && fileBack.data.size() == 5);
    file.totalSize = prisonmp::kMaxModFileBytes + 1;
    Check(prisonmp::EncodeModFileChunk(file).empty());

    ModsInstalled installed;
    installed.setHash = Digest("set");
    installed.status = ModsStatus::RestartRequired;
    installed.detail = "scanned early";
    encoded = prisonmp::EncodeModsInstalled(installed);
    ModsInstalled installedBack;
    Check(prisonmp::DecodeModsInstalled(encoded.data(), encoded.size(), installedBack));
    Check(installedBack.status == ModsStatus::RestartRequired && installedBack.detail == "scanned early");
    encoded[33] = 3;
    Check(!prisonmp::DecodeModsInstalled(encoded.data(), encoded.size(), installedBack));
    installed.detail = "line\nbreak";
    Check(prisonmp::EncodeModsInstalled(installed).empty());
}

PRISONMP_TEST(sha256_stream_matches_one_shot) {
    std::string data;
    for (int i = 0; i < 1000; ++i) {
        data.push_back(static_cast<char>(i * 7));
    }
    const Sha256Digest whole = Digest(data);
    for (const size_t split : {size_t{0}, size_t{1}, size_t{55}, size_t{63}, size_t{64}, size_t{65}, size_t{999}}) {
        prisonmp::Sha256Stream stream;
        stream.Update(reinterpret_cast<const uint8_t*>(data.data()), split);
        stream.Update(reinterpret_cast<const uint8_t*>(data.data()) + split, data.size() - split);
        Check(stream.Final() == whole);
    }
    Check(prisonmp::DigestHex(Digest("")) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

PRISONMP_TEST(mod_manifest_builds_from_folders_sorted_and_hashed) {
    Fixture fixture("build");
    const fs::path root = fixture.base / "mods";
    fixture.File(root / "alpha" / "manifest.txt", "Name Alpha");
    fixture.File(root / "alpha" / "data" / "b.txt", "bbb");
    fixture.File(root / "alpha" / "data" / "a.txt", "");
    fixture.File(root / "Beta Mod" / "manifest.txt", "Name Beta");
    ModManifest manifest;
    std::string error;
    Check(prisonmp::BuildModManifest(root, {"alpha", "Beta Mod"}, manifest, error));
    Check(manifest.mods.size() == 2);
    Check(manifest.mods[0].files.size() == 3);
    Check(manifest.mods[0].files[0].path == "data/a.txt");
    Check(manifest.mods[0].files[1].path == "data/b.txt");
    Check(manifest.mods[0].files[2].path == "manifest.txt");
    Check(manifest.mods[0].files[1].hash == Digest("bbb"));
    Check(manifest.mods[0].files[0].size == 0);
    Check(manifest.mods[0].gameName == "Alpha");
    Check(manifest.mods[1].gameName == "Beta");
    fixture.File(root / "nomanifest" / "data" / "x.txt", "x");
    Check(!prisonmp::BuildModManifest(root, {"nomanifest"}, manifest, error));
    Check(error == "mod nomanifest: manifest.txt not found");
    fixture.File(root / "noname" / "Manifest.TXT", "Author Someone\n");
    Check(!prisonmp::BuildModManifest(root, {"noname"}, manifest, error));
    Check(error == "mod noname: manifest.txt has no Name");
    fixture.File(root / "comma" / "manifest.txt", "Name \"A, B\"\n");
    Check(!prisonmp::BuildModManifest(root, {"comma"}, manifest, error));
    Check(error.find("cannot go in the game's mod list") != std::string::npos);
    fixture.File(root / "alpha2" / "manifest.txt", "Name alpha\n");
    Check(!prisonmp::BuildModManifest(root, {"alpha", "alpha2"}, manifest, error));
    Check(error == "mods alpha and alpha2 share the manifest Name 'alpha'");
    Check(!prisonmp::BuildModManifest(root, {"missing"}, manifest, error));
    Check(error == "mod missing: folder not found");
    Check(!prisonmp::BuildModManifest(root, {"bad,name"}, manifest, error));
    fixture.File(root / "gamma" / "caf\xC3\xA9.txt", "x");
    Check(!prisonmp::BuildModManifest(root, {"gamma"}, manifest, error));
    Check(error.find("unsupported file path") != std::string::npos);
    ModManifest none;
    Check(prisonmp::BuildModManifest(root, {}, none, error) && none.mods.empty());
}

PRISONMP_TEST(mod_receiver_pulls_missing_files_into_the_cache) {
    Fixture fixture("receive");
    const fs::path root = fixture.base / "server";
    const fs::path cache = fixture.base / "cache";
    std::string big;
    for (int i = 0; i < 200000; ++i) {
        big.push_back(static_cast<char>((i * 31) & 0xFF));
    }
    fixture.File(root / "alpha" / "manifest.txt", "Name Alpha");
    fixture.File(root / "alpha" / "data" / "big.bin", big);
    fixture.File(root / "alpha" / "data" / "empty.txt", "");
    fixture.File(root / "alpha" / "data" / "copy.txt", "Name Alpha");
    ModManifest manifest;
    std::string error;
    Check(prisonmp::BuildModManifest(root, {"alpha"}, manifest, error));

    ModReceiver receiver(cache);
    std::vector<ModFileRequest> requests;
    const std::vector<ModManifestChunk> chunks = ManifestChunks(manifest, 40);
    Check(chunks.size() > 2);
    for (size_t i = 0; i < chunks.size(); ++i) {
        Check(receiver.OnManifestChunk(chunks[i], error));
        Check(receiver.HaveManifest() == (i + 1 == chunks.size()));
    }
    Check(!receiver.Complete() && !receiver.Requested());
    requests = receiver.StartRequests();
    Check(receiver.Requested() && receiver.StartRequests().empty());
    Check(!receiver.Complete());
    Check(receiver.MissingFiles() == 3);
    Check(receiver.MissingBytes() == big.size() + 10);
    Check(requests.size() == 1 && requests[0].files.size() == 3);
    Serve(receiver, root, manifest, requests, prisonmp::kMaxModChunkBytes);
    Check(receiver.Complete());
    Check(receiver.ReceivedFiles() == 3);
    Check(Fixture::Read(prisonmp::ModCachePath(cache, Digest(big))) == big);
    Check(fs::exists(prisonmp::ModCachePath(cache, Digest(""))));

    ModReceiver again(cache);
    for (const ModManifestChunk& chunk : chunks) {
        Check(again.OnManifestChunk(chunk, error));
    }
    requests = again.StartRequests();
    Check(again.Complete() && requests.empty() && again.MissingFiles() == 0);
}

PRISONMP_TEST(mod_receiver_rejects_bad_manifests_and_files) {
    Fixture fixture("reject");
    const fs::path root = fixture.base / "server";
    const fs::path cache = fixture.base / "cache";
    fixture.File(root / "alpha" / "manifest.txt", "Name Alpha");
    fixture.File(root / "alpha" / "data.txt", "payload");
    ModManifest manifest;
    std::string error;
    Check(prisonmp::BuildModManifest(root, {"alpha"}, manifest, error));
    std::vector<ModFileRequest> requests;

    std::vector<ModManifestChunk> chunks = ManifestChunks(manifest, 1000);
    chunks[0].setHash[0] ^= 1;
    ModReceiver wrongHash(cache);
    Check(!wrongHash.OnManifestChunk(chunks[0], error));

    chunks = ManifestChunks(manifest, 20);
    ModReceiver outOfOrder(cache);
    Check(!outOfOrder.OnManifestChunk(chunks[1], error));

    ModReceiver receiver(cache);
    for (const ModManifestChunk& chunk : ManifestChunks(manifest, 1000)) {
        Check(receiver.OnManifestChunk(chunk, error));
    }
    requests = receiver.StartRequests();
    Check(requests.size() == 1 && requests[0].files.size() == 2);
    ModFileChunk wrong;
    wrong.file = requests[0].files[1];
    wrong.totalSize = 7;
    wrong.data.assign(7, 'x');
    Check(!receiver.OnFileChunk(wrong, error));
    ModFileChunk tampered;
    tampered.file = requests[0].files[0];
    tampered.totalSize = 7;
    tampered.data = {'p', 'a', 'y', 'l', 'o', 'a', 'X'};
    if (tampered.file != Digest("payload")) {
        tampered.totalSize = 10;
        tampered.data.assign(10, 'X');
    }
    Check(!receiver.OnFileChunk(tampered, error));
    Check(error == "mod file hash mismatch");
    Check(!fs::exists(prisonmp::ModCachePath(cache, tampered.file)));
}

PRISONMP_TEST(mod_set_install_sets_player_folders_aside_and_restores_them) {
    Fixture fixture("install");
    const fs::path root = fixture.base / "server";
    const fs::path cache = fixture.base / "cache";
    const fs::path mods = fixture.base / "profile" / "mods";
    fixture.File(root / "alpha" / "manifest.txt", "Name Alpha");
    fixture.File(root / "alpha" / "data" / "x.lua", "return 1");
    fixture.File(root / "beta" / "manifest.txt", "Name Beta");
    fixture.File(mods / "alpha" / "manifest.txt", "Players own alpha");
    fixture.File(mods / "mine" / "manifest.txt", "Players other mod");
    fixture.File(mods / "123456" / "manifest.txt", "Name \"Beta\"\n");
    const fs::path aside = fixture.base / "profile" / "mods.prisonmp-own";
    ModManifest manifest;
    std::string error;
    Check(prisonmp::BuildModManifest(root, {"alpha", "beta"}, manifest, error));
    ModReceiver receiver(cache);
    std::vector<ModFileRequest> requests;
    for (const ModManifestChunk& chunk : ManifestChunks(manifest, 1000)) {
        Check(receiver.OnManifestChunk(chunk, error));
    }
    requests = receiver.StartRequests();
    Serve(receiver, root, manifest, requests, 4);
    Check(receiver.Complete());

    Check(prisonmp::InstallModSet(manifest, cache, mods, error));
    Check(Fixture::Read(mods / "alpha" / "manifest.txt") == "Name Alpha");
    Check(Fixture::Read(mods / "alpha" / "data" / "x.lua") == "return 1");
    Check(Fixture::Read(mods / "beta" / "manifest.txt") == "Name Beta");
    Check(Fixture::Read(aside / "alpha" / "manifest.txt") == "Players own alpha");
    Check(Fixture::Read(aside / "123456" / "manifest.txt") == "Name \"Beta\"\n");
    Check(!fs::exists(mods / "123456"));
    Check(fs::exists(mods / "alpha" / prisonmp::kModMarkerFile));
    Check(Fixture::Read(mods / "mine" / "manifest.txt") == "Players other mod");
    Check(!fs::exists(aside / "mine"));
    // A second install replaces the folders it placed and keeps the
    // player's folders set aside once.
    Check(prisonmp::InstallModSet(manifest, cache, mods, error));
    Check(Fixture::Read(aside / "alpha" / "manifest.txt") == "Players own alpha");

    Check(prisonmp::RestoreModFolders(mods, error));
    Check(Fixture::Read(mods / "alpha" / "manifest.txt") == "Players own alpha");
    Check(Fixture::Read(mods / "123456" / "manifest.txt") == "Name \"Beta\"\n");
    Check(!fs::exists(mods / "beta"));
    Check(!fs::exists(aside));
    Check(Fixture::Read(mods / "mine" / "manifest.txt") == "Players other mod");
    Check(prisonmp::RestoreModFolders(mods, error));
    Check(prisonmp::RestoreModFolders(fixture.base / "nowhere", error));
}

PRISONMP_TEST(config_reads_mods_and_mod_root) {
    prisonmp::ServerConfig config;
    std::string error;
    Check(prisonmp::ParseServerConfig("config_version=1\nmods=alpha,Better Food,2134567\nmod_root=D:/pa-mods\n",
                                      config, error));
    Check(config.mods.size() == 3);
    Check(config.mods[1] == "Better Food");
    Check(config.modRoot == "D:/pa-mods");
    prisonmp::ServerConfig defaults;
    Check(prisonmp::ParseServerConfig("config_version=1\n", defaults, error));
    Check(defaults.mods.empty() && defaults.modRoot == "mods");
    Check(!prisonmp::ParseServerConfig("config_version=1\nmods=alpha,ALPHA\n", config, error));
    Check(error.find("duplicate mod") != std::string::npos);
    Check(!prisonmp::ParseServerConfig("config_version=1\nmods=alpha,,beta\n", config, error));
    Check(!prisonmp::ParseServerConfig("config_version=1\nmods=../up\n", config, error));
    Check(!prisonmp::ParseServerConfig("config_version=1\nmod_root=\n", config, error));
}

PRISONMP_TEST(game_proxy_mod_sync_wiring) {
    std::ifstream in(fs::path(PRISONMP_SOURCE_ROOT) / "client" / "src" / "game_proxy.cpp", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t attach = source.find("reason == DLL_PROCESS_ATTACH");
    Check(attach != std::string::npos);
    const size_t early = source.find("game_mods::InstallEarly()", attach);
    const size_t thread = source.find("CreateThread(", attach);
    Check(early != std::string::npos && thread != std::string::npos && early < thread);
    const size_t parse = source.find("ParseStandaloneOptions(args, g_options");
    Check(parse != std::string::npos);
    Check(source.find("game_mods::SetLaunchMode(g_options.mode", parse) != std::string::npos);
    Check(source.find("game_mods::OnTransportConnected()") != std::string::npos);
    Check(source.find("game_mods::Poll(") != std::string::npos);

    // Join and host arm the set before the stock call; a left world's set
    // goes as CloseMap starts, after the final checkpoint, except at
    // shutdown.
    for (const char* hook : {"void __fastcall HostHook(", "void __fastcall JoinHook("}) {
        const size_t at = source.find(hook);
        Check(at != std::string::npos);
        const size_t before = source.find("game_mods::BeforeJoin()", at);
        const size_t stock = source.find("(self, a, b, c);", at);
        Check(before != std::string::npos && stock != std::string::npos && before < stock);
    }
    const size_t close = source.find("void __fastcall CloseMapHook(");
    const size_t upload = source.find("UploadFinalCheckpoint(app)", close);
    const size_t shutdown = source.find("!= g_closeMapShutdownReturn", close);
    const size_t swap = source.find("game_mods::BeforeMapClose(", close);
    const size_t closed = source.find("g_closeMap(app, leaveNetwork)", close);
    Check(close != std::string::npos && upload != std::string::npos && shutdown != std::string::npos &&
          swap != std::string::npos && closed != std::string::npos);
    Check(upload < shutdown && shutdown < swap && swap < closed);
    // A save the session does not wait for is dropped, with the receiver put back.
    const size_t stale = source.find("event=save-dropped reason=not-awaited");
    Check(stale != std::string::npos && source.find("g_saveReceiverReset(context);", stale) != std::string::npos &&
          source.find("g_saveReceiverReset(context);", stale) < source.find("g_saveDecompressContinuation(context, block);"));
    // A close that keeps the network keeps the player's autosave held too.
    const size_t held = source.find("if (leaveNetwork) {", close);
    Check(held != std::string::npos && held < closed && source.find("HoldAutosave(false);", close) > held &&
          source.find("HoldAutosave(false);", close) < source.find("}", held));
    // A close that keeps the network (a land purchase) keeps the set.
    Check(source.find("game_mods::BeforeMapClose(leaveNetwork &&", close) == swap);
    const size_t leave = source.find("void __fastcall LeaveHook(");
    const size_t kept = source.find("event=leave-kept-session", leave);
    const size_t left = source.find("game_mods::OnWorldLeft()", leave);
    Check(leave != std::string::npos && kept != std::string::npos && left != std::string::npos && kept < left);

    // The stock online entries leave the main menu in a PrisonMP session,
    // and the constructor's result is passed through.
    const size_t menu = source.find("void* __fastcall MainMenuBuildHook(void* menu)");
    Check(menu != std::string::npos);
    Check(source.find("void* result = g_mainMenuBuild(menu);", menu) != std::string::npos);
    Check(source.find("return result;", menu) != std::string::npos);
    for (const char* entry : {"\"StartOnlineGame\"", "\"JoinOnlineGame\"", "\"MultiplayerOptions\""}) {
        Check(source.find(entry) != std::string::npos);
    }
    Check(source.find("CreateNamedHook(\"MainMenuBuild\", &MainMenuBuildHook") != std::string::npos);
}

PRISONMP_TEST(mod_switch_decision_follows_world_and_join) {
    using prisonmp::DecideModSwitch;
    using prisonmp::ModSwitch;
    using prisonmp::ModSwitchState;
    ModSwitchState state;
    state.canRescan = true;
    state.joinRequested = true;
    Check(DecideModSwitch(state) == ModSwitch::Wait);

    state.delivered = true;
    Check(DecideModSwitch(state) == ModSwitch::SwitchBeforeWorld);
    state.joinRequested = false;
    Check(DecideModSwitch(state) == ModSwitch::Wait);

    state.setRunning = true;
    Check(DecideModSwitch(state) == ModSwitch::ReportActive);
    state.worldLoaded = true;
    Check(DecideModSwitch(state) == ModSwitch::ReportActive);

    state.setRunning = false;
    state.joinRequested = true;
    Check(DecideModSwitch(state) == ModSwitch::RestartRequired);
    state.worldLoaded = false;
    state.canRescan = false;
    Check(DecideModSwitch(state) == ModSwitch::RestartRequired);
    state.canRescan = true;
    Check(DecideModSwitch(state) == ModSwitch::SwitchBeforeWorld);
}

PRISONMP_TEST(game_proxy_game_lua_wiring) {
    std::ifstream in(fs::path(PRISONMP_SOURCE_ROOT) / "client" / "src" / "game_proxy.cpp", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // Evals run on the game thread before the frame is presented; the bridge
    // is armed (gated on a loaded map) before the hooks are enabled, and its
    // events reach the client resources from the network thread.
    const size_t swap = source.find("BOOL WINAPI SwapBuffersHook(");
    const size_t frame = source.find("game_lua::OnFrame()", swap);
    const size_t present = source.find("g_swapBuffers(deviceContext)", swap);
    Check(swap != std::string::npos && frame != std::string::npos && present != std::string::npos && frame < present);
    const size_t install = source.find("game_lua::Install(");
    const size_t gate = source.find("&prisonmp::game_mods::MapLoaded", install);
    const size_t enable = source.find("MH_EnableHook(MH_ALL_HOOKS)", install);
    Check(install != std::string::npos && gate != std::string::npos && enable != std::string::npos && gate < enable);
    const size_t drain = source.find("game_lua::DrainEvents()");
    Check(drain != std::string::npos && source.find("g_resourceHost.OnLocalEvent(event.name, event.args)", drain) != std::string::npos);
    Check(source.find("game_lua::QueueEval(source, resultEvent)") != std::string::npos);
}

// Layers in the frame: pages, native panels, chat; a page with focus moves in
// front of the panels, and chat stays on top.
PRISONMP_TEST(game_proxy_draws_a_focused_page_in_front_of_native_panels) {
    std::ifstream in(fs::path(PRISONMP_SOURCE_ROOT) / "client" / "src" / "game_proxy.cpp", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t swap = source.find("BOOL WINAPI SwapBuffersHook(");
    const size_t present = source.find("g_swapBuffers(deviceContext)", swap);
    Check(swap != std::string::npos && present != std::string::npos);
    const std::string hook = source.substr(swap, present - swap);
    const size_t focus = hook.find("const bool pageInFront = prisonmp::nui::HasFocus();");
    const size_t behind = hook.find("if (!pageInFront) {\n        prisonmp::nui::DrawInFrame(deviceContext);");
    const size_t panels = hook.find("prisonmp::UiOverlay::DrawInFrame(deviceContext);");
    const size_t front = hook.find("if (pageInFront) {\n        prisonmp::nui::DrawInFrame(deviceContext);");
    const size_t chat = hook.find("prisonmp::ChatOverlay::DrawInFrame(deviceContext);");
    Check(focus != std::string::npos && behind != std::string::npos && panels != std::string::npos &&
          front != std::string::npos && chat != std::string::npos);
    Check(focus < behind && behind < panels && panels < front && front < chat);
}

PRISONMP_TEST(game_lua_sandbox_exposes_reads_only) {
    std::ifstream in(fs::path(PRISONMP_SOURCE_ROOT) / "client" / "src" / "game_lua.cpp", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t begin = source.find("constexpr char kSandboxChunk[] = R\"lua(");
    const size_t end = source.find(")lua\";", begin);
    Check(begin != std::string::npos && end != std::string::npos);
    const std::string chunk = source.substr(begin, end - begin);
    // Client scripts get the game's read functions through copying wrappers;
    // no setter, spawner, loader or OS access is named in the sandbox.
    for (const char* name : {"\"SetProperty\"", "\"Spawn\"", "\"Delete\"", "\"CreateJob\"", "\"ObjectIds\"",
                             "\"io\"", "\"os\"", "\"debug\"", "\"loadstring\"", "\"dofile\"", "\"require\"",
                             "\"getfenv\"", "\"setfenv\"", "\"collectgarbage\""}) {
        Check(chunk.find(name) == std::string::npos);
    }
    Check(chunk.find("local worldGetCell = native(getCell)") != std::string::npos);
    Check(chunk.find("World = {GetCell = worldGetCell}") != std::string::npos);
    Check(chunk.find("GetProperty = native(raw.GetProperty)") != std::string::npos);
    Check(chunk.find("for k in pairs(g) do g[k] = nil end") != std::string::npos);
    Check(chunk.find("out.string.dump = nil") != std::string::npos);
    // Every eval runs under the instruction limit.
    const size_t run = source.find("int RunChunk(");
    const size_t limit = source.find("SetInstructionLimit(lua, kEvalInstructionLimit);", run);
    const size_t call = source.find("g_protectedCall(", run);
    const size_t clear = source.find("SetInstructionLimit(lua, 0);", run);
    Check(run != std::string::npos && limit < call && call < clear);
    // The simulator state keeps the game's tables whole and drops the cell
    // globals after each chunk.
    Check(chunk.find("if simulator then") != std::string::npos);
    const size_t eval = source.find("void RunEval(");
    Check(source.find("request.simulator &&", eval) != std::string::npos &&
          source.find("kCellGlobalsCleanup", eval) != std::string::npos);
}
