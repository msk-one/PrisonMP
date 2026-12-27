#include "test_support.h"

#include "game_resources.h"
#include "resource_manager.h"
#include "resource_starter.h"

#include "prisonmp/resource_api.h"
#include "prisonmp/resource_manifest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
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

// The two starter game modes load and answer on both sides.
PRISONMP_TEST(starter_game_modes_run_on_both_sides) {
    for (const std::string name : {"empty_shell", "coop_architect"}) {
        prisonmp::ResourceDescriptor descriptor;
        std::string error;
        Check(prisonmp::ParseResourceDescriptor(ReadSource("resources/" + name + "/resource.conf"), descriptor, error));
        Logs logs;
        std::vector<ResourcePackage> packages;
        packages.push_back(Package(name, ReadSource("resources/" + name + "/server.lua")));
        ResourceManager manager(std::move(packages));
        manager.Attach(ActionsFor(logs));
        manager.StartAll();
        if (manager.State(name) != ResourceRunState::Running) {
            for (const std::string& line : logs.lines) {
                std::cout << name << ": " << line << '\n';
            }
        }
        Check(manager.State(name) == ResourceRunState::Running);
        Check(manager.OnCommand(0, name == "empty_shell" ? "rules" : "vote 2"));
        Check(logs.Has(name == "empty_shell" ? "message=Build together" : "message=Votes are for players"));
        Check(manager.State(name) == ResourceRunState::Running);
        manager.StopAll();

        std::vector<std::string> panels;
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
        ClientResourceHost host(client);
        VerifiedResource resource;
        resource.name = name;
        resource.version = 1;
        resource.clientSource = Bytes(ReadSource("resources/" + name + "/client.lua"));
        host.SetResources({resource});
        ResourceEvent start;
        start.resource = name;
        start.kind = ResourceEventKind::Start;
        Check(host.OnEvent(start, error));
        Check(host.Running(name));
        prisonmp::ScriptEvent notice;
        notice.name = name == "empty_shell" ? "empty_shell:welcome" : "coop_architect:notice";
        notice.args = {prisonmp::ScriptString("Hello there")};
        host.OnScriptEvent(notice);
        Check(std::find(panels.begin(), panels.end(), "notice Hello there") != panels.end());
        if (name == "coop_architect") {
            Check(std::find(panels.begin(), panels.end(), "coop") != panels.end());
            Check(host.Commands().size() == 1 && host.Commands()[0].name == "status");
        }
        host.StopAll();
    }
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
    Check(host.Commands().size() == 1 && host.Commands()[0].name == "wave" && !host.Commands()[0].description.empty());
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
