#include "test_support.h"

#include "game_resources.h"
#include "resource_manager.h"
#include "resource_starter.h"
#include "resource_trial.h"

#include "prisonmp/resource_api.h"
#include "prisonmp/resource_manifest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define PRISONMP_GETPID _getpid
#else
#include <unistd.h>
#define PRISONMP_GETPID getpid
#endif

// The resource author kit: dependencies in resource.conf and their start
// order, exports between resources (server and client), and server
// key/value storage with its file.

namespace {

using prisonmp::ClientResourceActions;
using prisonmp::ClientResourceHost;
using prisonmp::ResourceEvent;
using prisonmp::ResourceEventKind;
using prisonmp::ResourceHostActions;
using prisonmp::ResourceManager;
using prisonmp::ResourcePackage;
using prisonmp::ResourceRunState;
using prisonmp::ServerConfig;
using prisonmp::VerifiedResource;

namespace fs = std::filesystem;

std::vector<uint8_t> Bytes(const std::string& text) {
    return std::vector<uint8_t>(text.begin(), text.end());
}

ResourcePackage Package(const std::string& name, const std::string& source,
                        std::vector<std::string> dependencies = {}) {
    ResourcePackage package;
    package.name = name;
    package.version = 1;
    package.serverSource = Bytes(source);
    package.dependencies = std::move(dependencies);
    return package;
}

struct Logs {
    std::vector<std::string> lines;
    bool Has(const std::string& fragment) const {
        return std::any_of(lines.begin(), lines.end(),
                           [&](const std::string& line) { return line.find(fragment) != std::string::npos; });
    }
};

ResourceHostActions ActionsFor(Logs& logs) {
    ResourceHostActions actions;
    actions.log = [&logs](const std::string& line) { logs.lines.push_back(line); };
    actions.readyActors = [] { return std::vector<uint16_t>{}; };
    return actions;
}

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string& name) {
        path = fs::temp_directory_path() / ("prisonmp-kit-" + name + "-" + std::to_string(PRISONMP_GETPID()));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void File(const fs::path& relative, const std::string& content) const {
        fs::create_directories((path / relative).parent_path());
        std::ofstream out(path / relative, std::ios::binary | std::ios::trunc);
        out << content;
        Check(out.good());
    }
};

std::string Conf(const std::string& name, const std::string& extra = "") {
    return "manifest_version=1\nname=" + name + "\nversion=1\nserver=server.lua\n" + extra;
}

std::string ReadSource(const std::string& relative) {
    std::ifstream in(fs::path(PRISONMP_SOURCE_ROOT) / relative, std::ios::binary);
    Check(in.good());
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

bool Loads(const TempDir& dir, const std::vector<std::string>& names, std::vector<std::string>& order,
           std::string& error) {
    ServerConfig config;
    config.resourceRoot = (dir.path / "root").string();
    config.resources = names;
    std::vector<ResourcePackage> packages;
    if (!prisonmp::LoadResourcePackages(config, packages, error)) {
        return false;
    }
    order.clear();
    for (const ResourcePackage& package : packages) {
        order.push_back(package.name);
    }
    return true;
}

} // namespace

PRISONMP_TEST(resource_dependencies_parse_and_order_the_load) {
    prisonmp::ResourceDescriptor descriptor;
    std::string error;
    Check(prisonmp::ParseResourceDescriptor(Conf("b", "dependencies=a, c\n"), descriptor, error));
    Check((descriptor.dependencies == std::vector<std::string>{"a", "c"}));
    Check(!prisonmp::ParseResourceDescriptor(Conf("b", "dependencies=b\n"), descriptor, error));
    Check(error.find("itself") != std::string::npos);
    Check(!prisonmp::ParseResourceDescriptor(Conf("b", "dependencies=a,a\n"), descriptor, error));
    Check(!prisonmp::ParseResourceDescriptor(Conf("b", "dependencies=../a\n"), descriptor, error));

    TempDir dir("deps");
    dir.File("root/a/resource.conf", Conf("a"));
    dir.File("root/a/server.lua", "");
    dir.File("root/b/resource.conf", Conf("b", "dependencies=a\n"));
    dir.File("root/b/server.lua", "");
    dir.File("root/c/resource.conf", Conf("c", "dependencies=b\n"));
    dir.File("root/c/server.lua", "");
    std::vector<std::string> order;
    Check(Loads(dir, {"c", "b", "a"}, order, error));
    Check((order == std::vector<std::string>{"a", "b", "c"}));
    Check(Loads(dir, {"a", "c", "b"}, order, error));
    Check((order == std::vector<std::string>{"a", "b", "c"}));
    Check(!Loads(dir, {"b"}, order, error));
    Check(error.find("depends on 'a'") != std::string::npos);

    dir.File("root/a/resource.conf", Conf("a", "dependencies=c\n"));
    Check(!Loads(dir, {"a", "b", "c"}, order, error));
    Check(error.find("cycle") != std::string::npos);
}

PRISONMP_TEST(resource_exports_cross_vms_with_copies_and_errors) {
    Logs logs;
    std::vector<ResourcePackage> packages;
    packages.push_back(Package("scores", R"lua(
local totals = {}
prisonmp.export('add', function(who, points)
    totals[who] = (totals[who] or 0) + points
    return totals[who], { who = who }
end)
prisonmp.export('broken', function() error('no scores today') end)
prisonmp.export('spin', function() while true do end end)
prisonmp.export('callBack', function() return exports.board:ping() end)
)lua"));
    packages.push_back(Package("board", R"lua(
prisonmp.export('ping', function() return 'pong' end)
prisonmp.on('resource_start', function()
    local total, info = exports.scores:add('east', 3)
    total = exports.scores.add('east', 4)
    prisonmp.log('total ' .. total .. ' ' .. info.who)
    local ok, err = pcall(exports.scores.broken)
    prisonmp.log('broken ' .. tostring(ok) .. ' ' .. tostring(err))
    ok, err = pcall(prisonmp.callExport, 'scores', 'missing')
    prisonmp.log('missing ' .. tostring(err))
    ok, err = pcall(exports.scores.callBack)
    prisonmp.log('cycle ' .. tostring(err))
    ok, err = pcall(exports.scores.add, 'east', function() end)
    prisonmp.log('function arg ' .. tostring(ok))
    ok, err = pcall(exports.nobody.thing)
    prisonmp.log('nobody ' .. tostring(err))
end)
prisonmp.on('board:spin', function()
    local ok, err = pcall(exports.scores.spin)
    prisonmp.log('spin ' .. tostring(ok) .. ' ' .. tostring(err))
end)
)lua", {"scores"}));
    ResourceManager manager(std::move(packages));
    manager.Attach(ActionsFor(logs));
    manager.StartAll();
    Check(manager.State("board") == ResourceRunState::Running);
    Check(logs.Has("message=total 7 east"));
    Check(logs.Has("message=broken false scores: scores/server.lua:7: no scores today"));
    Check(manager.State("scores") == ResourceRunState::Running);
    Check(logs.Has("message=missing scores: no export named missing"));
    Check(logs.Has("message=cycle scores: export call cycle: resource board is already running a call"));
    Check(logs.Has("message=function arg false"));
    Check(logs.Has("message=nobody resource nobody is not running"));
    Check(!logs.Has("prelude:"));

    prisonmp::ScriptEvent spin;
    spin.name = "board:spin";
    Check(manager.OnClientEvent(1, spin));
    Check(logs.Has("message=spin false scores: instruction limit exceeded"));
    Check(manager.State("scores") == ResourceRunState::Failed);
    Check(manager.State("board") == ResourceRunState::Running);
    manager.StopAll();
}

PRISONMP_TEST(resource_dependencies_drive_start_stop_and_restart) {
    Logs logs;
    std::vector<ResourcePackage> packages;
    packages.push_back(Package("base", "prisonmp.export('v', function() return 1 end)"));
    packages.push_back(Package("mode", "prisonmp.on('resource_start', function() prisonmp.log('mode sees ' .. exports.base:v()) end)",
                               {"base"}));
    packages.push_back(Package("extra", "prisonmp.log('extra up')", {"mode"}));
    packages.push_back(Package("loner", "prisonmp.log('loner up')"));
    ResourceManager manager(std::move(packages));
    manager.Attach(ActionsFor(logs));
    manager.StartAll();
    Check(logs.Has("message=mode sees 1"));
    std::string error;
    Check(manager.Stop("base", error));
    Check(manager.State("mode") == ResourceRunState::Stopped);
    Check(manager.State("extra") == ResourceRunState::Stopped);
    Check(manager.State("loner") == ResourceRunState::Running);
    Check(!manager.Start("mode", error));
    Check(error.find("dependency base is not running") != std::string::npos);
    Check(manager.Start("base", error));
    Check(manager.Start("mode", error) && manager.Start("extra", error));
    logs.lines.clear();
    Check(manager.Restart("base", error));
    Check(manager.State("mode") == ResourceRunState::Running);
    Check(manager.State("extra") == ResourceRunState::Running);
    Check(logs.Has("event=resource-restarted resource=mode dependency=base"));
    Check(logs.Has("event=resource-restarted resource=extra dependency=base"));
    logs.lines.clear();
    manager.StopAll();
    const auto at = [&logs](const std::string& line) {
        return std::find(logs.lines.begin(), logs.lines.end(), line) - logs.lines.begin();
    };
    Check(at("event=resource-stopped resource=extra") < at("event=resource-stopped resource=mode"));
    Check(at("event=resource-stopped resource=mode") < at("event=resource-stopped resource=base"));
    Check(at("event=resource-stopped resource=base") < static_cast<std::ptrdiff_t>(logs.lines.size()));
}

PRISONMP_TEST(resource_kvp_persists_per_resource_with_limits) {
    TempDir dir("kvp");
    const std::string writer = R"lua(
prisonmp.on('resource_start', function()
    prisonmp.setKvp('score:east', 12)
    prisonmp.setKvp('score:west', 3.5)
    prisonmp.setKvp('name', 'Block C')
    prisonmp.setKvp('list', { 'a', 'b', 'c' })
    prisonmp.setKvp('map', { flag = true, n = 2 })
    prisonmp.setKvp('gone', 'soon')
    prisonmp.log('deleted ' .. tostring(prisonmp.deleteKvp('gone')) .. ' ' .. tostring(prisonmp.deleteKvp('never')))
    local ok, err = pcall(prisonmp.setKvp, 'bad key', 1)
    prisonmp.log('bad key ' .. tostring(ok))
    ok, err = pcall(prisonmp.setKvp, 'f', function() end)
    prisonmp.log('function value ' .. tostring(ok))
    ok, err = pcall(prisonmp.setKvp, 'big', string.rep('x', 5000))
    prisonmp.log('long string ' .. tostring(ok))
    local chunk = { string.rep('y', 4000), string.rep('z', 4000) }
    ok, err = pcall(function() for i = 1, 200 do prisonmp.setKvp('fill' .. i, chunk) end end)
    prisonmp.log('full ' .. tostring(ok) .. ' ' .. tostring(err))
    for i = 1, 200 do prisonmp.setKvp('fill' .. i, nil) end
end)
)lua";
    const std::string reader = R"lua(
prisonmp.on('resource_start', function()
    local list = prisonmp.getKvp('list')
    local map = prisonmp.getKvp('map')
    prisonmp.log('read ' .. prisonmp.getKvp('score:east') .. ' ' .. math.type(prisonmp.getKvp('score:east')) .. ' ' ..
        prisonmp.getKvp('score:west') .. ' ' .. prisonmp.getKvp('name') .. ' ' .. #list .. list[3] .. ' ' ..
        tostring(map.flag) .. map.n .. ' ' .. tostring(prisonmp.getKvp('gone')))
    prisonmp.log('keys ' .. table.concat(prisonmp.getKvpKeys('score:'), ',') .. ' all ' .. #prisonmp.getKvpKeys())
end)
)lua";
    {
        Logs logs;
        std::vector<ResourcePackage> packages;
        packages.push_back(Package("store", writer));
        packages.push_back(Package("other", "prisonmp.on('resource_start', function() prisonmp.log('other sees ' .. tostring(prisonmp.getKvp('name'))) end)"));
        ResourceManager manager(std::move(packages));
        manager.Attach(ActionsFor(logs));
        manager.SetDataDirectory(dir.path / "data");
        manager.StartAll();
        Check(logs.Has("message=deleted true false"));
        Check(logs.Has("message=bad key false"));
        Check(logs.Has("message=function value false"));
        Check(logs.Has("message=long string false"));
        Check(logs.Has("message=full false") && logs.Has("storage full (1 MiB)"));
        Check(logs.Has("message=other sees nil"));
        Check(!fs::exists(dir.path / "data" / "store.kvp"));
        manager.StopAll();
        Check(fs::exists(dir.path / "data" / "store.kvp"));
        Check(!fs::exists(dir.path / "data" / "store.kvp.tmp"));
        Check(!fs::exists(dir.path / "data" / "other.kvp"));
    }
    Logs logs;
    std::vector<ResourcePackage> packages;
    packages.push_back(Package("store", reader));
    ResourceManager manager(std::move(packages));
    manager.Attach(ActionsFor(logs));
    manager.SetDataDirectory(dir.path / "data");
    manager.StartAll();
    Check(logs.Has("event=resource-storage-loaded resource=store keys=5 skipped=0"));
    Check(logs.Has("message=read 12 integer 3.5 Block C 3c true2 nil"));
    Check(logs.Has("message=keys score:east,score:west all 5"));
    manager.StopAll();
}

PRISONMP_TEST(client_resource_exports_reach_other_client_vms) {
    std::vector<std::string> logs;
    ClientResourceActions actions;
    actions.log = [&logs](const std::string& line) { logs.push_back(line); };
    ClientResourceHost host(actions);
    VerifiedResource hud;
    hud.name = "hud";
    hud.version = 1;
    hud.clientSource = Bytes("prisonmp.export('label', function(n) return 'Block ' .. n end)");
    VerifiedResource tablet;
    tablet.name = "tablet";
    tablet.version = 1;
    tablet.clientSource =
        Bytes("prisonmp.on('resource_start', function() prisonmp.log('got ' .. exports.hud:label(7)) end)");
    host.SetResources({hud, tablet});
    std::string error;
    for (const std::string name : {"hud", "tablet"}) {
        ResourceEvent start;
        start.resource = name;
        start.kind = ResourceEventKind::Start;
        Check(host.OnEvent(start, error));
    }
    Check(std::any_of(logs.begin(), logs.end(),
                      [](const std::string& line) { return line.find("message=got Block 7") != std::string::npos; }));
    host.StopAll();
}

// docs/resource-api.md names every function and event the runtime offers.
PRISONMP_TEST(api_reference_covers_the_registry) {
    const std::string doc = ReadSource("docs/resource-api.md");
    for (const prisonmp::ResourceFunctionSpec& spec : prisonmp::ResourceFunctionRegistry()) {
        const std::string name = spec.name;
        const bool found = prisonmp::IsResourceApiFunction(spec)
                               ? doc.find("`" + name + "(") != std::string::npos ||
                                     doc.find("`" + name + "`") != std::string::npos
                               : doc.find("`" + name + "`") != std::string::npos;
        if (!found) {
            std::fprintf(stderr, "resource-api.md is missing %s\n", name.c_str());
        }
        Check(found);
    }
}

PRISONMP_TEST(reload_validates_before_stop_and_restores_previous_code_on_failure) {
    TempDir dir("reload");
    dir.File("server.conf", "config_version=1\nresource_root=" + (dir.path / "root").string() +
                            "\nresources=base,mode\n");
    const std::string manifest = "manifest_version=1\nname=base\nversion=1\nserver=main.lua\n"
                                 "client=view.lua\nui_page=index.html\nfiles=*.css\n";
    dir.File("root/base/resource.conf", manifest);
    dir.File("root/base/view.lua", "prisonmp.log('client')");
    dir.File("root/base/index.html", "hello");
    dir.File("root/base/page.css", "body{}");
    dir.File("root/base/main.lua", R"lua(
        prisonmp.setKvp('greeting', 'hi')
        GlobalState.value = 42
        prisonmp.registerCommand('old', function() prisonmp.log('old runs') end)
        prisonmp.export('version', function() return 1 end)
        prisonmp.on('resource_stop', function() prisonmp.log('base stopped') end)
    )lua");
    dir.File("root/mode/resource.conf", Conf("mode", "dependencies=base\n"));
    dir.File("root/mode/server.lua", "prisonmp.log('mode sees ' .. exports.base:version())");
    ServerConfig config;
    std::string error;
    Check(prisonmp::LoadServerConfig(dir.path / "server.conf", config, error));
    std::vector<ResourcePackage> packages;
    Check(prisonmp::LoadResourcePackages(config, packages, error));
    ResourceManager manager(std::move(packages));
    Logs logs;
    auto actions = ActionsFor(logs);
    actions.readyActors = [] { return std::vector<uint16_t>{2}; };
    manager.Attach(std::move(actions));
    manager.StartAll();
    Check(logs.Has("mode sees 1"));
    const auto hash = manager.SetHash();
    const auto chunks = manager.EncodedChunks();
    const auto encoded = manager.EncodedManifest();
    const auto reject = [&](const std::string& file) {
        error.clear();
        Check(!manager.Reload("base", config, error));
        Check(error.find(file) != std::string::npos);
        Check(!logs.Has("base stopped"));
        Check(manager.OnCommand(0, "old"));
        Check(manager.State("mode") == ResourceRunState::Running);
    };
    dir.File("root/base/main.lua", "\nlocal a = )");
    reject("base/main.lua:2");
    const std::string edited = R"lua(
        assert(prisonmp.getKvp('greeting') == 'hi' and GlobalState.value == 42)
        prisonmp.registerCommand('new', function() prisonmp.log('new runs') end)
        prisonmp.export('version', function() return 2 end)
        prisonmp.on('player_ready', function(actor) prisonmp.log('back ' .. actor) end)
    )lua";
    dir.File("root/base/main.lua", edited);
    dir.File("root/base/view.lua", "changed");
    reject("view.lua");
    dir.File("root/base/view.lua", "prisonmp.log('client')");
    dir.File("root/base/page.css", "different");
    reject("page.css");
    dir.File("root/base/page.css", "body{}");
    dir.File("root/base/resource.conf", manifest + "permissions=game.speed\n");
    reject("resource.conf");
    dir.File("root/base/resource.conf", manifest);
    dir.File("server.conf", "config_version=1\nresources=\n");
    reject("server.conf");
    dir.File("server.conf", "config_version=1\nresource_root=" + (dir.path / "root").string() +
                            "\nresources=base,mode\n");
    Check(manager.Reload("base", config, error));
    Check(logs.Has("base stopped") && logs.Has("back 2") && logs.Has("mode sees 2"));
    Check(!manager.OnCommand(0, "old"));
    Check(manager.OnCommand(0, "new"));
    Check(manager.SetHash() == hash && manager.EncodedChunks() == chunks && manager.EncodedManifest() == encoded);
    dir.File("root/base/main.lua", "prisonmp.setKvp('effect', 9)\nerror('oops')");
    Check(!manager.Reload("base", config, error));
    Check(error.find("base/main.lua:2") != std::string::npos && error.find("restored") != std::string::npos);
    Check(manager.OnCommand(0, "new") && manager.State("mode") == ResourceRunState::Running);
    Check(manager.Restart("base", error) && manager.OnCommand(0, "new"));
    dir.File("root/base/main.lua", "assert(prisonmp.getKvp('effect') == 9)\nprisonmp.log('no export')");
    Check(!manager.Reload("base", config, error));
    Check(logs.Has("no export") && error.find("restored") != std::string::npos);
    Check(manager.OnCommand(0, "new") && manager.State("mode") == ResourceRunState::Running);
    manager.StopAll();
}

PRISONMP_TEST(reload_stops_started_dependents_if_an_export_closes_the_candidate) {
    TempDir dir("export-rollback");
    dir.File("root/base/resource.conf", Conf("base"));
    dir.File("root/base/server.lua", "prisonmp.export('read', function() return 1 end)");
    dir.File("root/first/resource.conf", Conf("first", "dependencies=base\n"));
    dir.File("root/first/server.lua", "prisonmp.log('first is up')");
    dir.File("root/second/resource.conf", Conf("second", "dependencies=base\n"));
    dir.File("root/second/server.lua", "assert(exports.base:read() == 1)");
    ServerConfig config;
    config.resourceRoot = (dir.path / "root").string();
    config.resources = {"base", "first", "second"};
    std::vector<ResourcePackage> packages;
    std::string error;
    Check(prisonmp::LoadResourcePackages(config, packages, error));
    ResourceManager manager(std::move(packages));
    Logs logs;
    manager.Attach(ActionsFor(logs));
    manager.StartAll();
    dir.File("root/base/server.lua", "prisonmp.export('read', function() while true do end end)");
    Check(!manager.Reload("base", config, error));
    Check(error.find("restored") != std::string::npos);
    for (const auto& name : config.resources) {
        Check(manager.State(name) == ResourceRunState::Running);
    }
    manager.StopAll();
}

PRISONMP_TEST(reload_can_recover_a_failed_resource_without_losing_its_dependents) {
    TempDir dir("repair");
    dir.File("root/base/resource.conf", Conf("base"));
    dir.File("root/base/server.lua", "prisonmp.registerCommand('breakit', function() error('oops') end)");
    dir.File("root/mode/resource.conf", Conf("mode", "dependencies=base\n"));
    dir.File("root/mode/server.lua", "prisonmp.log('mode started')");
    ServerConfig config;
    config.resourceRoot = (dir.path / "root").string();
    config.resources = {"base", "mode"};
    std::vector<ResourcePackage> packages;
    std::string error;
    Check(prisonmp::LoadResourcePackages(config, packages, error));
    ResourceManager manager(std::move(packages));
    Logs logs;
    manager.Attach(ActionsFor(logs));
    manager.StartAll();
    Check(manager.OnCommand(0, "breakit") && manager.State("base") == ResourceRunState::Failed);
    logs.lines.clear();
    dir.File("root/base/server.lua", "prisonmp.log('repaired')");
    Check(manager.Reload("base", config, error));
    Check(logs.Has("repaired") && logs.Has("mode started"));
    Check(manager.State("mode") == ResourceRunState::Running);
    Check(!manager.OnCommand(0, "breakit"));
    Check(!manager.Reload("not_loaded", config, error));
    manager.StopAll();
}

PRISONMP_TEST(developer_mode_waits_for_a_stable_edit_and_retries_only_on_save) {
    TempDir dir("watch");
    dir.File("root/notes/resource.conf", Conf("notes"));
    dir.File("root/notes/server.lua", "prisonmp.log('first')");
    ServerConfig config;
    config.resourceRoot = (dir.path / "root").string();
    config.resources = {"notes"};
    std::string error;
    std::vector<ResourcePackage> packages;
    Check(prisonmp::LoadResourcePackages(config, packages, error));
    ResourceManager manager(std::move(packages));
    Logs logs;
    auto actions = ActionsFor(logs);
    std::vector<std::string> errors;
    actions.scriptError = [&](const std::string&, const std::string& text) {
        if (!text.empty()) {
            errors.push_back(text);
        }
    };
    manager.Attach(std::move(actions));
    manager.StartAll();
    dir.File("root/notes/server.lua", "do not run");
    manager.PollEdits(config, 1000);
    manager.PollEdits(config, 2000);
    Check(errors.empty() && !logs.Has("resource-reloaded"));
    config.developerMode = true;
    manager.PollEdits(config, 3000);
    dir.File("root/notes/server.lua", "prisonmp.log('second')");
    manager.PollEdits(config, 4000);
    Check(!logs.Has("second") && errors.empty());
    manager.PollEdits(config, 5000);
    Check(logs.Has("second") && errors.empty());
    dir.File("root/notes/server.lua", "local broken = )");
    manager.PollEdits(config, 6000);
    manager.PollEdits(config, 7000);
    manager.PollEdits(config, 8000);
    Check(errors.size() == 1 && errors.front().find("notes/server.lua:1") != std::string::npos);
    Check(manager.State("notes") == ResourceRunState::Running);
    dir.File("root/notes/server.lua", "prisonmp.log('third')");
    manager.PollEdits(config, 9000);
    manager.PollEdits(config, 10000);
    Check(logs.Has("third"));
    Check(manager.Stop("notes", error));
    dir.File("root/notes/server.lua", "prisonmp.log('fourth')");
    manager.PollEdits(config, 11000);
    manager.PollEdits(config, 12000);
    Check(!logs.Has("fourth"));
    manager.StopAll();
}

PRISONMP_TEST(resource_trial_runs_ready_before_chat_and_keeps_storage_in_memory) {
    TempDir dir("trial");
    dir.File("root/notes/resource.conf", Conf("notes", "config=greeting:string\n"));
    dir.File("root/notes/server.lua", R"lua(
        assert(prisonmp.getKvp('seen') == nil)
        prisonmp.on('player_ready', function(actor)
            assert(#prisonmp.getPlayers() == actor)
            prisonmp.setKvp('seen', actor)
            prisonmp.log(prisonmp.getConfig('greeting') .. ' ' .. prisonmp.getPlayerName(actor))
        end)
        prisonmp.registerCommand('who', function(source)
            assert(prisonmp.getKvp('seen') == 2)
            prisonmp.triggerClient('notes:count', source, #prisonmp.getPlayers())
        end)
        prisonmp.on('chat_message', function(actor, text)
            prisonmp.log('heard ' .. text)
            return false
        end)
    )lua");
    ServerConfig config;
    config.resources = {"notes"};
    config.resourceRoot = (dir.path / "root").string();
    config.resourceDataPath = (dir.path / "saved").string();
    config.resourceSettings["notes"]["greeting"] = "Welcome";
    for (int i = 0; i < 2; ++i) {
        std::ostringstream out;
        Check(prisonmp::TryResources(config, 2, {"/who", "hello"}, out));
        const std::string text = out.str();
        Check(text.find("Welcome Ada") < text.find("Welcome Bo"));
        Check(text.find("Welcome Bo") < text.find("name=who"));
        Check(text.find("target=1 event=notes:count 2") != std::string::npos);
        Check(text.find("heard hello") != std::string::npos && text.find("chat-cancelled") != std::string::npos);
        Check(!fs::exists(dir.path / "saved"));
    }
    std::ostringstream failures;
    Check(!prisonmp::TryResources(config, 1, {"/missing"}, failures));
    Check(!prisonmp::TryResources(config, 0, {}, failures));
    Check(!prisonmp::TryResources(config, 9, {}, failures));
    Check(!prisonmp::TryResources(config, 1, {"/who"}, failures));
    Check(failures.str().find("notes/server.lua:") != std::string::npos);
}

PRISONMP_TEST(resource_starter_refuses_bad_names_and_existing_directories) {
    TempDir dir("new");
    std::string error;
    const fs::path root = dir.path / "resources";
    for (const char* bad : {"", "..", "../outside", "A", "2fast", "a-b", "aux", "com1", "lpt9",
                            "this_name_is_too_long_for_the_command"}) {
        Check(!prisonmp::CreateResource(PRISONMP_SOURCE_ROOT, root, bad, error));
        Check(!error.empty());
    }
    Check(!fs::exists(dir.path / "outside"));
    dir.File("resources/mine/server.lua", "my code");
    Check(!prisonmp::CreateResource(PRISONMP_SOURCE_ROOT, root, "mine", error));
    Check(!fs::exists(root / "mine" / "resource.conf"));
    std::string text;
    std::getline(std::ifstream(root / "mine" / "server.lua"), text);
    Check(text == "my code");
    Check(!prisonmp::CreateResource(dir.path, root, "new_one", error));
    Check(!fs::exists(root / "new_one"));
}

PRISONMP_TEST(resource_starter_runs_from_the_console_and_in_game) {
    TempDir dir("starter");
    const fs::path root = dir.path / "resources";
    std::string error;
    Check(prisonmp::CreateResource(PRISONMP_SOURCE_ROOT, root, "shift_2", error));
    Check(fs::exists(root / "shift_2" / ".luarc.json"));
    ServerConfig config;
    config.resourceRoot = root.string();
    config.resources = {"shift_2"};
    std::vector<ResourcePackage> packages;
    Check(prisonmp::LoadResourcePackages(config, packages, error));
    std::string notice;
    ClientResourceActions client;
    client.notify = [&](const std::string&, const std::string& text, int32_t, std::string&) {
        notice = text;
        return true;
    };
    ClientResourceHost host(client);
    VerifiedResource resource;
    resource.name = "shift_2";
    resource.version = 1;
    resource.clientSource = packages.at(0).clientSource;
    host.SetResources({resource});
    ResourceEvent start;
    start.resource = resource.name;
    start.kind = ResourceEventKind::Start;
    Check(host.OnEvent(start, error));
    Logs logs;
    auto actions = ActionsFor(logs);
    actions.sendScriptEvent = [&](int32_t actor, const prisonmp::ScriptEvent& event) {
        Check(actor == 2);
        host.OnScriptEvent(event);
        return true;
    };
    ResourceManager manager(std::move(packages));
    manager.Attach(std::move(actions));
    manager.StartAll();
    Check(manager.OnCommand(0, "hi_shift_2"));
    Check(logs.Has("message=Hello from shift_2!"));
    Check(notice.empty());
    Check(manager.OnCommand(2, "hi_shift_2"));
    Check(notice == "Hello from shift_2!");
    manager.StopAll();
    host.StopAll();
}

// The guide's resource (resources/hello) runs as the guide describes it.
PRISONMP_TEST(guide_hello_resource_runs_on_both_sides) {
    TempDir dir("hello");
    prisonmp::ResourceDescriptor descriptor;
    std::string error;
    Check(prisonmp::ParseResourceDescriptor(ReadSource("resources/hello/resource.conf"), descriptor, error));
    const auto serverPackage = [] {
        ResourcePackage package = Package("hello", ReadSource("resources/hello/server.lua"));
        return package;
    };
    std::vector<std::pair<int32_t, std::string>> sent;
    const auto actions = [&sent](Logs& logs) {
        ResourceHostActions out = ActionsFor(logs);
        out.readyActors = [] { return std::vector<uint16_t>{1, 2}; };
        out.sendScriptEvent = [&sent](int32_t target, const prisonmp::ScriptEvent& event) {
            std::string text = event.name;
            for (const prisonmp::ScriptValue& value : event.args) {
                text += " " + value.stringValue;
            }
            sent.emplace_back(target, text);
            return true;
        };
        out.query = [](const std::string& kind, const prisonmp::ScriptValue& argument, prisonmp::ScriptValue& value) {
            if (kind != "playerName") {
                return false;
            }
            value = prisonmp::ScriptString(argument.integerValue == 1 ? "Ada" : "Bo");
            return true;
        };
        return out;
    };
    {
        Logs logs;
        std::vector<ResourcePackage> packages;
        packages.push_back(serverPackage());
        ResourceManager manager(std::move(packages));
        manager.Attach(actions(logs));
        manager.SetDataDirectory(dir.path / "data");
        manager.StartAll();
        Check(logs.Has("message=hello started, 0 visits so far"));
        prisonmp::ScriptEvent wave;
        wave.name = "hello:wave";
        Check(manager.OnClientEvent(2, wave));
        Check(manager.State("hello") == ResourceRunState::Running);
        manager.StopAll();
    }
    Check(fs::exists(dir.path / "data" / "hello.kvp"));
    Logs logs;
    std::vector<ResourcePackage> packages;
    packages.push_back(serverPackage());
    ResourceManager manager(std::move(packages));
    manager.Attach(actions(logs));
    manager.SetDataDirectory(dir.path / "data");
    manager.StartAll();
    Check(logs.Has("message=hello started, 2 visits so far"));
    manager.StopAll();

    std::vector<std::string> panels;
    std::vector<prisonmp::ScriptEvent> toServer;
    ClientResourceActions client;
    client.log = [&logs](const std::string& line) { logs.lines.push_back(line); };
    client.uiPanel = [&panels](const std::string&, const std::string& id, const prisonmp::ScriptValue&, std::string&) {
        panels.push_back(id);
        return true;
    };
    client.notify = [&panels](const std::string&, const std::string& text, int32_t, std::string&) {
        panels.push_back("notice " + text);
        return true;
    };
    client.sendScriptEvent = [&toServer](const prisonmp::ScriptEvent& event) {
        toServer.push_back(event);
        return true;
    };
    ClientResourceHost host(client);
    VerifiedResource hello;
    hello.name = "hello";
    hello.version = 1;
    hello.clientSource = Bytes(ReadSource("resources/hello/client.lua"));
    host.SetResources({hello});
    ResourceEvent start;
    start.resource = "hello";
    start.kind = ResourceEventKind::Start;
    Check(host.OnEvent(start, error));
    Check(host.Running("hello"));
    Check(host.KeyBindings().size() == 1 && host.KeyBindings()[0].key == "F9");
    Check(host.RunCommand("wave"));
    Check(toServer.size() == 1 && toServer[0].name == "hello:wave");
    prisonmp::ScriptEvent greet;
    greet.name = "hello:greet";
    greet.args = {prisonmp::ScriptString("Welcome, Ada")};
    host.OnScriptEvent(greet);
    Check(std::find(panels.begin(), panels.end(), "hello") != panels.end());
    Check(std::find(panels.begin(), panels.end(), "notice Welcome, Ada") != panels.end());
    host.StopAll();
    for (const auto& entry : sent) {
        logs.lines.push_back(std::to_string(entry.first) + " " + entry.second);
    }
    Check(logs.Has("1 hello:greet Welcome, Ada"));
    Check(logs.Has("2 hello:greet Welcome, Bo"));
    Check(logs.Has("-1 hello:greet Bo waves"));
}
