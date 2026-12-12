#include "test_support.h"

#include "game_resources.h"
#include "prisonmp/resource_manifest.h"

#ifdef _WIN32
#include <process.h>
#define PRISONMP_GETPID _getpid
#else
#include <unistd.h>
#define PRISONMP_GETPID getpid
#endif

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

using prisonmp::LoadResourcePackages;
using prisonmp::ParseResourceDescriptor;
using prisonmp::ResourceDescriptor;
using prisonmp::ResourcePackage;
using prisonmp::ScriptValueType;
using prisonmp::ServerConfig;

const std::string kWorldRulesConf =
    "manifest_version=1\n"
    "name=world_rules\n"
    "version=1\n"
    "server=server.lua\n"
    "client=client.lua\n"
    "permissions=game.speed\n"
    "config=speed:int\n";
const std::string kServerLua = "prisonmp.log('server marker')\n";
const std::string kClientLua = "prisonmp.log('client marker')\n";

std::vector<uint8_t> Bytes(const std::string& text) {
    return std::vector<uint8_t>(text.begin(), text.end());
}

prisonmp::Sha256Digest Digest(const std::string& text) {
    prisonmp::Sha256Digest digest{};
    Check(prisonmp::Sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size(), digest));
    return digest;
}

struct Fixture {
    fs::path base;
    fs::path root;

    explicit Fixture(const std::string& name) {
        base = fs::temp_directory_path() /
               ("prisonmp-rm-" + name + "-" + std::to_string(PRISONMP_GETPID()));
        std::error_code ec;
        fs::remove_all(base, ec);
        root = base / "root";
        fs::create_directories(root);
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(base, ec);
    }

    void File(const fs::path& path, const std::string& content) {
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << content;
        Check(out.good());
    }

    void Resource(const std::string& dir, const std::string& conf,
                  const std::map<std::string, std::string>& files) {
        File(root / dir / "resource.conf", conf);
        for (const auto& [name, content] : files) {
            File(root / dir / name, content);
        }
    }

    ServerConfig Config(const std::vector<std::string>& names,
                        const std::map<std::string, std::string>& settings = {}) const {
        ServerConfig config;
        config.resourceRoot = root.string();
        config.resources = names;
        for (const auto& [name, value] : settings) {
            const size_t dot = name.find('.');
            config.resourceSettings[name.substr(0, dot)][name.substr(dot + 1)] = value;
        }
        return config;
    }
};

std::string SimpleConf(const std::string& name, bool client = true) {
    std::string conf = "manifest_version=1\nname=" + name + "\nversion=1\nserver=server.lua\n";
    if (client) {
        conf += "client=client.lua\n";
    }
    return conf;
}

bool LoadFails(const ServerConfig& config, const std::string& needle) {
    std::vector<ResourcePackage> packages;
    std::string error;
    if (LoadResourcePackages(config, packages, error)) {
        return false;
    }
    return error.find(needle) != std::string::npos;
}

bool ParseFails(const std::string& text) {
    ResourceDescriptor descriptor;
    std::string error;
    return !ParseResourceDescriptor(text, descriptor, error) && !error.empty();
}

} // namespace

PRISONMP_TEST(resource_descriptor_parses_world_rules_shape) {
    ResourceDescriptor descriptor;
    std::string error;
    Check(ParseResourceDescriptor(kWorldRulesConf, descriptor, error));
    Check(descriptor.name == "world_rules");
    Check(descriptor.version == 1);
    Check(descriptor.serverEntry == "server.lua");
    Check(descriptor.clientEntry == "client.lua");
    Check(descriptor.permissions == std::vector<std::string>{"game.speed"});
    Check(descriptor.config.size() == 1);
    Check(descriptor.config[0].key == "speed");
    Check(descriptor.config[0].type == ScriptValueType::Integer);

    ResourceDescriptor minimal;
    Check(ParseResourceDescriptor("# comment\r\nmanifest_version=1\r\nname=only_server\r\n"
                                  "version=7\r\nserver=main.lua\r\n",
                                  minimal, error));
    Check(minimal.clientEntry.empty() && minimal.permissions.empty() && minimal.config.empty());
    Check(minimal.version == 7);
}

PRISONMP_TEST(resource_descriptor_rejects_malformed_fields) {
    const std::string base = "manifest_version=1\nname=r\nversion=1\nserver=server.lua\n";
    Check(ParseFails("manifest_version=2\nname=r\nversion=1\nserver=server.lua\n"));
    Check(ParseFails("manifest_version=1\nname=r\nversion=0\nserver=server.lua\n"));
    Check(ParseFails("manifest_version=1\nname=r\nversion=-1\nserver=server.lua\n"));
    Check(ParseFails("manifest_version=1\nname=r\nversion=1\n"));
    Check(ParseFails("manifest_version=1\nname=Bad-Name\nversion=1\nserver=server.lua\n"));
    Check(ParseFails(base + "unknown=1\n"));
    Check(ParseFails(base + "name=r\n"));
    Check(ParseFails(base + "client=../client.lua\n"));
    Check(ParseFails(base + "client=sub/client.lua\n"));
    Check(ParseFails(base + "client=sub\\client.lua\n"));
    Check(ParseFails(base + "client=client.txt\n"));
    Check(ParseFails(base + "client=C:client.lua\n"));
    Check(ParseFails(base + "client=server.lua\n"));
    Check(ParseFails(base + "permissions=game.everything\n"));
    Check(ParseFails(base + "permissions=game.speed,game.speed\n"));
    Check(ParseFails(base + "config=speed:float\n"));
    Check(ParseFails(base + "config=speed\n"));
    Check(ParseFails(base + "config=speed:int,speed:bool\n"));
    Check(ParseFails(base + "config=Speed:int\n"));
    Check(ParseFails("manifest_version=1\nname=r\nversion=1\nserver=server.lua\njunk\n"));
}

PRISONMP_TEST(resource_packages_load_server_client_config_and_hashes) {
    Fixture fixture("valid");
    fixture.Resource("world_rules", kWorldRulesConf,
                     {{"server.lua", kServerLua}, {"client.lua", kClientLua}});
    std::vector<ResourcePackage> packages;
    std::string error;
    Check(LoadResourcePackages(fixture.Config({"world_rules"}, {{"world_rules.speed", "2"}}),
                               packages, error));
    Check(packages.size() == 1);
    const ResourcePackage& package = packages[0];
    Check(package.name == "world_rules" && package.version == 1);
    Check(package.permissions == std::vector<std::string>{"game.speed"});
    Check(package.serverSource == Bytes(kServerLua));
    Check(package.clientSource == Bytes(kClientLua));
    Check(package.serverHash == Digest(kServerLua));
    Check(package.clientHash == Digest(kClientLua));
    Check(package.config.size() == 1);
    Check(package.config.at("speed").type == ScriptValueType::Integer);
    Check(package.config.at("speed").integerValue == 2);
    Check(error.find("marker") == std::string::npos);

    std::vector<uint8_t> canonical;
    canonical.push_back(5);
    canonical.insert(canonical.end(), {'s', 'p', 'e', 'e', 'd'});
    Check(prisonmp::EncodeScriptValue(package.config.at("speed"), canonical));
    prisonmp::Sha256Digest expectedConfig{};
    Check(prisonmp::Sha256(canonical.data(), canonical.size(), expectedConfig));
    Check(package.configHash == expectedConfig);

    const prisonmp::ResourceManifest manifest = prisonmp::MakeManifest(packages);
    Check(manifest.resources.size() == 1);
    Check(manifest.resources[0].name == "world_rules");
    Check(manifest.resources[0].clientSize == kClientLua.size());
    Check(manifest.resources[0].clientHash == package.clientHash);
    Check(manifest.resources[0].configHash == package.configHash);
    Check(manifest.setHash == prisonmp::ResourceSetHash(packages));

    std::vector<ResourcePackage> again;
    Check(LoadResourcePackages(fixture.Config({"world_rules"}, {{"world_rules.speed", "2"}}), again,
                               error));
    Check(prisonmp::ResourceSetHash(again) == manifest.setHash);

    fixture.File(fixture.root / "world_rules" / "server.lua", kServerLua + "-- changed\n");
    std::vector<ResourcePackage> changed;
    Check(LoadResourcePackages(fixture.Config({"world_rules"}, {{"world_rules.speed", "2"}}),
                               changed, error));
    Check(prisonmp::ResourceSetHash(changed) != manifest.setHash);

    std::vector<ResourcePackage> otherSpeed;
    fixture.File(fixture.root / "world_rules" / "server.lua", kServerLua);
    Check(LoadResourcePackages(fixture.Config({"world_rules"}, {{"world_rules.speed", "1"}}),
                               otherSpeed, error));
    Check(otherSpeed[0].configHash != package.configHash);
    Check(prisonmp::ResourceSetHash(otherSpeed) != manifest.setHash);
}

PRISONMP_TEST(resource_packages_client_entry_is_optional) {
    Fixture fixture("optional");
    fixture.Resource("server_only", SimpleConf("server_only", false), {{"server.lua", kServerLua}});
    std::vector<ResourcePackage> packages;
    std::string error;
    Check(LoadResourcePackages(fixture.Config({"server_only"}), packages, error));
    Check(packages.size() == 1 && packages[0].clientSource.empty());
    Check(packages[0].clientHash == Digest(""));
    const prisonmp::ResourceManifest manifest = prisonmp::MakeManifest(packages);
    Check(manifest.resources[0].clientSize == 0);
    Check(prisonmp::MakeResourceChunks(packages, manifest.setHash).empty());
}

PRISONMP_TEST(resource_packages_empty_selection_uses_empty_set_hash) {
    ServerConfig config;
    std::vector<ResourcePackage> packages{ResourcePackage{}};
    std::string error;
    Check(LoadResourcePackages(config, packages, error));
    Check(packages.empty());
    Check(prisonmp::ResourceSetHash(packages) == Digest(""));
    Check(prisonmp::MakeManifest(packages).resources.empty());
}

PRISONMP_TEST(resource_packages_reject_bad_selection_and_layout) {
    Fixture fixture("layout");
    fixture.Resource("alpha", SimpleConf("alpha"), {{"server.lua", "a"}, {"client.lua", "b"}});
    fixture.Resource("mismatch", SimpleConf("other_name"), {{"server.lua", "a"}});
    fixture.Resource("no_server", SimpleConf("no_server", false), {});
    fixture.Resource("dir_entry", SimpleConf("dir_entry", false), {});
    fs::create_directories(fixture.root / "dir_entry" / "server.lua");
    fixture.Resource("no_client", SimpleConf("no_client"), {{"server.lua", "a"}});

    ServerConfig noRoot = fixture.Config({"alpha"});
    noRoot.resourceRoot.clear();
    Check(LoadFails(noRoot, "resource_root"));
    ServerConfig badRoot = fixture.Config({"alpha"});
    badRoot.resourceRoot = (fixture.base / "missing").string();
    Check(LoadFails(badRoot, "resource_root"));
    Check(LoadFails(fixture.Config({"missing"}), "missing"));
    Check(LoadFails(fixture.Config({"mismatch"}), "does not match"));
    Check(LoadFails(fixture.Config({"no_server"}), "server.lua"));
    Check(LoadFails(fixture.Config({"dir_entry"}), "regular file"));
    Check(LoadFails(fixture.Config({"no_client"}), "client.lua"));
    Check(LoadFails(fixture.Config({"alpha", "alpha"}), "duplicate"));

    std::vector<std::string> seventeen;
    for (int i = 0; i < 17; ++i) {
        const std::string name = "r" + std::to_string(i);
        fixture.Resource(name, SimpleConf(name, false), {{"server.lua", "a"}});
        seventeen.push_back(name);
    }
    Check(LoadFails(fixture.Config(seventeen), "16"));
    seventeen.pop_back();
    std::vector<ResourcePackage> packages;
    std::string error;
    Check(LoadResourcePackages(fixture.Config(seventeen), packages, error));
    Check(packages.size() == 16);
}

PRISONMP_TEST(resource_packages_reject_links_escaping_the_root) {
    Fixture fixture("links");
    const fs::path outside = fixture.base / "outside" / "escape";
    fixture.File(outside / "resource.conf", SimpleConf("escape", false));
    fixture.File(outside / "server.lua", kServerLua);
#ifdef _WIN32
    const std::string command = "cmd /c mklink /J \"" + (fixture.root / "escape").string() + "\" \"" +
                                outside.string() + "\" >nul";
    Check(std::system(command.c_str()) == 0);
#else
    std::error_code linkError;
    fs::create_directory_symlink(outside, fixture.root / "escape", linkError);
    Check(!linkError);
#endif
    Check(fs::exists(fixture.root / "escape" / "server.lua"));
    Check(LoadFails(fixture.Config({"escape"}), "resource root"));
    std::error_code ec;
    fs::remove(fixture.root / "escape", ec);
    Check(fs::exists(outside / "server.lua"));
}

PRISONMP_TEST(resource_packages_enforce_entry_size_limits) {
    Fixture fixture("sizes");
    const std::string exact(prisonmp::kMaxResourceEntryBytes, 'x');
    fixture.Resource("exact", SimpleConf("exact"), {{"server.lua", exact}, {"client.lua", exact}});
    fixture.Resource("too_big", SimpleConf("too_big"), {{"server.lua", "a"}, {"client.lua", exact + "y"}});
    fixture.Resource("big_server", SimpleConf("big_server", false), {{"server.lua", exact + "y"}});
    std::vector<ResourcePackage> packages;
    std::string error;
    Check(LoadResourcePackages(fixture.Config({"exact"}), packages, error));
    Check(packages[0].clientSource.size() == prisonmp::kMaxResourceEntryBytes);
    Check(LoadFails(fixture.Config({"too_big"}), "64 KiB"));
    Check(LoadFails(fixture.Config({"big_server"}), "64 KiB"));

    std::vector<std::string> sixteen;
    for (int i = 0; i < 16; ++i) {
        const std::string name = "full" + std::to_string(i);
        fixture.Resource(name, SimpleConf(name), {{"server.lua", "a"}, {"client.lua", exact}});
        sixteen.push_back(name);
    }
    Check(LoadResourcePackages(fixture.Config(sixteen), packages, error));
    uint64_t total = 0;
    for (const ResourcePackage& package : packages) {
        total += package.clientSource.size();
    }
    Check(total == prisonmp::kMaxResourceTotalClientBytes);
}

PRISONMP_TEST(resource_packages_validate_declared_configuration) {
    Fixture fixture("config");
    fixture.Resource("world_rules", kWorldRulesConf,
                     {{"server.lua", kServerLua}, {"client.lua", kClientLua}});
    fixture.Resource("typed", SimpleConf("typed", false) + "config=enabled:bool,label:string\n",
                     {{"server.lua", "a"}});
    fixture.Resource("plain", SimpleConf("plain", false), {{"server.lua", "a"}});

    Check(LoadFails(fixture.Config({"world_rules"}), "missing"));
    Check(LoadFails(fixture.Config({"world_rules"}, {{"world_rules.speed", "fast"}}), "integer"));
    Check(LoadFails(fixture.Config({"world_rules"}, {{"world_rules.speed", "3"}}), "speed"));
    Check(LoadFails(fixture.Config({"world_rules"}, {{"world_rules.speed", "0"}}), "speed"));
    Check(LoadFails(fixture.Config({"world_rules"},
                                   {{"world_rules.speed", "1"}, {"world_rules.extra", "1"}}),
                    "undeclared"));
    Check(LoadFails(fixture.Config({"plain"}, {{"plain.speed", "1"}}), "undeclared"));
    Check(LoadFails(fixture.Config({"typed"}, {{"typed.enabled", "yes"}, {"typed.label", "x"}}),
                    "boolean"));
    Check(LoadFails(fixture.Config({"typed"}, {{"typed.enabled", "true"},
                                               {"typed.label", std::string(256, 'a')}}),
                    "string"));

    std::vector<ResourcePackage> packages;
    std::string error;
    Check(LoadResourcePackages(
        fixture.Config({"typed"}, {{"typed.enabled", "false"}, {"typed.label", "north wing"}}),
        packages, error));
    Check(packages[0].config.at("enabled").type == ScriptValueType::Bool);
    Check(!packages[0].config.at("enabled").boolValue);
    Check(packages[0].config.at("label").stringValue == "north wing");
    Check(LoadResourcePackages(fixture.Config({"world_rules"}, {{"world_rules.speed", "1"}}),
                               packages, error));
    Check(error.find("north") == std::string::npos);
}

PRISONMP_TEST(resource_chunks_split_client_entries_in_manifest_order) {
    ResourcePackage a;
    a.name = "alpha";
    a.version = 1;
    a.clientSource.assign(prisonmp::kMaxResourceChunkBytes * 2 + 5, 'a');
    ResourcePackage b;
    b.name = "beta";
    b.version = 2;
    ResourcePackage c;
    c.name = "gamma";
    c.version = 3;
    c.clientSource.assign(10, 'c');
    const std::vector<ResourcePackage> packages{a, b, c};
    const prisonmp::Sha256Digest set = prisonmp::ResourceSetHash(packages);
    const auto chunks = prisonmp::MakeResourceChunks(packages, set);
    Check(chunks.size() == 4);
    Check(chunks[0].name == "alpha" && chunks[0].offset == 0 &&
          chunks[0].data.size() == prisonmp::kMaxResourceChunkBytes);
    Check(chunks[1].offset == prisonmp::kMaxResourceChunkBytes);
    Check(chunks[2].offset == prisonmp::kMaxResourceChunkBytes * 2 && chunks[2].data.size() == 5);
    Check(chunks[3].name == "gamma" && chunks[3].offset == 0 && chunks[3].totalSize == 10);
    for (const auto& chunk : chunks) {
        Check(chunk.setHash == set);
        Check(!prisonmp::EncodeResourceChunk(chunk).empty());
    }
}

namespace {

struct DeliveredSet {
    std::vector<ResourcePackage> packages;
    prisonmp::ResourceManifest manifest;
    std::vector<prisonmp::ResourceChunk> chunks;
};

DeliveredSet MakeDeliveredSet() {
    DeliveredSet set;
    ResourcePackage big;
    big.name = "big";
    big.version = 1;
    big.clientSource.assign(prisonmp::kMaxResourceChunkBytes + 100, 'b');
    ResourcePackage none;
    none.name = "none";
    none.version = 4;
    ResourcePackage little;
    little.name = "small";
    little.version = 2;
    little.clientSource = Bytes(kClientLua);
    for (ResourcePackage* package : {&big, &none, &little}) {
        Check(prisonmp::Sha256(package->clientSource.data(), package->clientSource.size(),
                               package->clientHash));
        set.packages.push_back(*package);
    }
    set.manifest = prisonmp::MakeManifest(set.packages);
    set.chunks = prisonmp::MakeResourceChunks(set.packages, set.manifest.setHash);
    return set;
}

} // namespace

PRISONMP_TEST(resource_receiver_verifies_complete_set) {
    const DeliveredSet set = MakeDeliveredSet();
    prisonmp::ResourceReceiver receiver;
    std::string error;
    Check(receiver.OnManifest(set.manifest, set.manifest.setHash, error));
    Check(!receiver.Complete() && receiver.Resources().empty());
    for (size_t i = 0; i < set.chunks.size(); ++i) {
        Check(receiver.OnChunk(set.chunks[i], error));
        Check(receiver.Complete() == (i + 1 == set.chunks.size()));
    }
    Check(receiver.SetHash() == set.manifest.setHash);
    const auto& resources = receiver.Resources();
    Check(resources.size() == 3);
    Check(resources[0].name == "big" && resources[0].clientSource == set.packages[0].clientSource);
    Check(resources[1].name == "none" && resources[1].clientSource.empty());
    Check(resources[2].name == "small" && resources[2].clientSource == Bytes(kClientLua));

    prisonmp::ResourceReceiver empty;
    prisonmp::ResourceManifest emptyManifest = prisonmp::MakeManifest({});
    Check(empty.OnManifest(emptyManifest, prisonmp::Sha256Digest{}, error));
    Check(empty.Complete() && empty.Resources().empty());
}

PRISONMP_TEST(resource_receiver_rejects_tampered_delivery) {
    const DeliveredSet set = MakeDeliveredSet();
    auto fresh = [&](prisonmp::ResourceReceiver& receiver) {
        std::string error;
        Check(receiver.OnManifest(set.manifest, prisonmp::Sha256Digest{}, error));
    };
    std::string error;

    prisonmp::ResourceReceiver stale;
    prisonmp::Sha256Digest wrongSet = set.manifest.setHash;
    wrongSet[0] ^= 0x01;
    Check(!stale.OnManifest(set.manifest, wrongSet, error) && stale.Failed());

    prisonmp::ResourceReceiver corrupt;
    fresh(corrupt);
    prisonmp::ResourceChunk last = set.chunks.back();
    last.data[0] ^= 0x20;
    Check(!corrupt.OnChunk(last, error) && error.find("hash") != std::string::npos);
    Check(corrupt.Failed() && !corrupt.Complete() && corrupt.Resources().empty());
    Check(!corrupt.OnChunk(set.chunks[0], error));

    prisonmp::ResourceReceiver duplicate;
    fresh(duplicate);
    Check(duplicate.OnChunk(set.chunks[0], error));
    Check(!duplicate.OnChunk(set.chunks[0], error) && duplicate.Failed());

    prisonmp::ResourceReceiver total;
    fresh(total);
    prisonmp::ResourceChunk resized = set.chunks[0];
    resized.totalSize += 1;
    Check(!total.OnChunk(resized, error));

    prisonmp::ResourceReceiver wrongChunkSet;
    fresh(wrongChunkSet);
    prisonmp::ResourceChunk otherSet = set.chunks[0];
    otherSet.setHash = wrongSet;
    Check(!wrongChunkSet.OnChunk(otherSet, error));

    prisonmp::ResourceReceiver unexpected;
    fresh(unexpected);
    prisonmp::ResourceChunk forNone = set.chunks.back();
    forNone.name = "none";
    Check(!unexpected.OnChunk(forNone, error));
    prisonmp::ResourceReceiver unknown;
    fresh(unknown);
    prisonmp::ResourceChunk forUnknown = set.chunks.back();
    forUnknown.name = "server.lua";
    Check(!unknown.OnChunk(forUnknown, error));

    prisonmp::ResourceReceiver overflow;
    fresh(overflow);
    prisonmp::ResourceChunk past = set.chunks.back();
    past.data.push_back('x');
    Check(!overflow.OnChunk(past, error));

    prisonmp::ResourceReceiver gap;
    fresh(gap);
    Check(!gap.OnChunk(set.chunks[1], error));

    prisonmp::ResourceReceiver early;
    Check(!early.OnChunk(set.chunks[0], error));

    prisonmp::ResourceReceiver twice;
    fresh(twice);
    Check(!twice.OnManifest(set.manifest, prisonmp::Sha256Digest{}, error));

    prisonmp::ResourceReceiver duplicateNames;
    prisonmp::ResourceManifest dupManifest = set.manifest;
    dupManifest.resources.push_back(dupManifest.resources[0]);
    Check(!duplicateNames.OnManifest(dupManifest, prisonmp::Sha256Digest{}, error));

    prisonmp::ResourceReceiver emptyClientHash;
    prisonmp::ResourceManifest badEmpty = set.manifest;
    badEmpty.resources[1].clientHash[0] ^= 0x01;
    Check(!emptyClientHash.OnManifest(badEmpty, prisonmp::Sha256Digest{}, error));
}

PRISONMP_TEST(resource_ui_files_are_bundled_and_delivered) {
    const std::string conf = SimpleConf("hud") + "ui_page=html/index.html\nfiles=html/*, html/img/*.png\n";
    ResourceDescriptor descriptor;
    std::string error;
    Check(ParseResourceDescriptor(conf, descriptor, error));
    Check(descriptor.uiPage == "html/index.html");
    Check((descriptor.files == std::vector<std::string>{"html/*", "html/img/*.png"}));
    Check(ParseFails(SimpleConf("hud") + "ui_page=../index.html\n"));
    Check(ParseFails(SimpleConf("hud") + "ui_page=/index.html\n"));
    Check(ParseFails(SimpleConf("hud") + "files=html/../secret/*\n"));
    Check(ParseFails(SimpleConf("hud") + "files=html/a*b\n"));
    Check(ParseFails(SimpleConf("hud") + "files=.git/**\n"));
    Check(ParseFails(SimpleConf("hud", false) + "ui_page=html/index.html\n"));

    Fixture fixture("ui");
    fixture.Resource("hud", conf,
                     {{"server.lua", kServerLua},
                      {"client.lua", kClientLua},
                      {"html/index.html", "<html>hud</html>"},
                      {"html/app.js", "console.log(1)"},
                      {"html/.hidden", "secret"},
                      {"html/img/a.png", "png"},
                      {"html/img/b.txt", "txt"}});
    std::vector<ResourcePackage> packages;
    Check(LoadResourcePackages(fixture.Config({"hud"}), packages, error));
    Check(packages.size() == 1 && !packages[0].uiBundle.empty());
    prisonmp::UiBundle bundle;
    Check(prisonmp::DecodeUiBundle(packages[0].uiBundle.data(), packages[0].uiBundle.size(), bundle));
    Check(bundle.page == "html/index.html" && bundle.files.size() == 3);
    Check(bundle.files[0].path == "html/app.js" && bundle.files[1].path == "html/img/a.png" &&
          bundle.files[2].path == "html/index.html");
    Check(bundle.files[2].data == Bytes("<html>hud</html>"));

    const prisonmp::ResourceManifest manifest = prisonmp::MakeManifest(packages);
    Check(manifest.resources[0].uiSize == packages[0].uiBundle.size());
    Check(manifest.resources[0].uiHash == packages[0].uiHash);
    prisonmp::ResourceManifest decoded;
    const std::vector<uint8_t> wire = prisonmp::EncodeResourceManifest(manifest);
    Check(prisonmp::DecodeResourceManifest(wire.data(), wire.size(), decoded));
    Check(decoded.resources[0].uiSize == manifest.resources[0].uiSize &&
          decoded.resources[0].uiHash == manifest.resources[0].uiHash);

    const auto chunks = prisonmp::MakeResourceChunks(packages, manifest.setHash);
    Check(chunks.size() == 2 && chunks[0].part == prisonmp::ResourcePart::Client &&
          chunks[1].part == prisonmp::ResourcePart::Ui);
    prisonmp::ResourceReceiver receiver;
    Check(receiver.OnManifest(decoded, prisonmp::Sha256Digest{}, error));
    for (const prisonmp::ResourceChunk& chunk : chunks) {
        prisonmp::ResourceChunk back;
        const std::vector<uint8_t> bytes = prisonmp::EncodeResourceChunk(chunk);
        Check(prisonmp::DecodeResourceChunk(bytes.data(), bytes.size(), back));
        Check(back.part == chunk.part);
        Check(receiver.OnChunk(back, error));
    }
    Check(receiver.Complete() && receiver.Resources().size() == 1);
    Check(receiver.Resources()[0].ui.page == "html/index.html" && receiver.Resources()[0].ui.files.size() == 3);
    Check(receiver.Resources()[0].clientSource == Bytes(kClientLua));

    prisonmp::ResourceReceiver tampered;
    prisonmp::ResourceManifest badUi = decoded;
    badUi.resources[0].uiHash[0] ^= 0x01;
    Check(tampered.OnManifest(badUi, prisonmp::Sha256Digest{}, error));
    Check(tampered.OnChunk(chunks[0], error));
    Check(!tampered.OnChunk(chunks[1], error));

    fixture.File(fixture.root / "hud" / "html" / "index.html", "<html>changed</html>");
    std::vector<ResourcePackage> changed;
    Check(LoadResourcePackages(fixture.Config({"hud"}), changed, error));
    Check(prisonmp::ResourceSetHash(changed) != manifest.setHash);

    fixture.Resource("nothing", SimpleConf("nothing") + "ui_page=html/index.html\nfiles=html/*.css\n",
                     {{"server.lua", kServerLua}, {"client.lua", kClientLua}, {"html/index.html", "x"}});
    Check(LoadFails(fixture.Config({"nothing"}), "matches nothing"));
    fixture.Resource("nopage", SimpleConf("nopage") + "ui_page=html/missing.html\n",
                     {{"server.lua", kServerLua}, {"client.lua", kClientLua}});
    Check(LoadFails(fixture.Config({"nopage"}), "missing"));
}

PRISONMP_TEST(resource_ui_bundle_decoder_rejects_bad_input) {
    prisonmp::UiBundle bundle;
    bundle.page = "index.html";
    bundle.files.push_back({"index.html", Bytes("<p>hi</p>")});
    bundle.files.push_back({"app.js", Bytes("1")});
    const std::vector<uint8_t> good = prisonmp::EncodeUiBundle(bundle);
    prisonmp::UiBundle out;
    Check(prisonmp::DecodeUiBundle(good.data(), good.size(), out) && out.files.size() == 2);
    std::vector<uint8_t> truncated(good.begin(), good.end() - 1);
    Check(!prisonmp::DecodeUiBundle(truncated.data(), truncated.size(), out));
    std::vector<uint8_t> trailing = good;
    trailing.push_back(0);
    Check(!prisonmp::DecodeUiBundle(trailing.data(), trailing.size(), out));
    std::vector<uint8_t> badMagic = good;
    badMagic[0] = 'X';
    Check(!prisonmp::DecodeUiBundle(badMagic.data(), badMagic.size(), out));

    prisonmp::UiBundle orphan = bundle;
    orphan.page = "other.html";
    const std::vector<uint8_t> orphanBytes = prisonmp::EncodeUiBundle(orphan);
    Check(!prisonmp::DecodeUiBundle(orphanBytes.data(), orphanBytes.size(), out));
    prisonmp::UiBundle twice = bundle;
    twice.files.push_back({"app.js", Bytes("2")});
    const std::vector<uint8_t> twiceBytes = prisonmp::EncodeUiBundle(twice);
    Check(!prisonmp::DecodeUiBundle(twiceBytes.data(), twiceBytes.size(), out));
    prisonmp::UiBundle escape = bundle;
    escape.files.push_back({"../x", Bytes("2")});
    Check(prisonmp::EncodeUiBundle(escape).empty());

    Check(prisonmp::IsUiPath("html/img/a.png") && !prisonmp::IsUiPath("html//a") && !prisonmp::IsUiPath("a/./b") &&
          !prisonmp::IsUiPath("a\\b") && !prisonmp::IsUiPath("") && !prisonmp::IsUiPath("a/.."));

    prisonmp::ResourceChunk big;
    big.name = "hud";
    big.totalSize = prisonmp::kMaxResourceChunkTotalBytes + 1;
    big.data = Bytes("x");
    Check(prisonmp::EncodeResourceChunk(big).empty());
    big.part = prisonmp::ResourcePart::Ui;
    const std::vector<uint8_t> uiChunk = prisonmp::EncodeResourceChunk(big);
    Check(!uiChunk.empty());
    std::vector<uint8_t> badPart = uiChunk;
    const size_t partAt = 1 + 32 + 2 + big.name.size();
    Check(badPart[partAt] == 1);
    badPart[partAt] = 2;
    prisonmp::ResourceChunk back;
    Check(!prisonmp::DecodeResourceChunk(badPart.data(), badPart.size(), back));
}
