#include "resource_starter.h"

#include <fstream>
#include <map>
#include <regex>
#include <sstream>

namespace prisonmp {

bool CreateResource(const std::filesystem::path& base, const std::filesystem::path& root,
                    const std::string& name, std::string& error) {
    namespace fs = std::filesystem;
    if (!std::regex_match(name, std::regex("[a-z][a-z0-9_]{0,28}")) ||
        std::regex_match(name, std::regex("con|prn|aux|nul|com[1-9]|lpt[1-9]"))) {
        error = "Choose a name like night_shift: start with a lowercase letter, use only a-z, 0-9 and _, "
                "at most 29 characters to leave room for hi_, and avoid Windows device names.";
        return false;
    }

    std::map<std::string, std::string> files;
    for (const char* file : {"resource.conf", "server.lua", "client.lua", ".luarc.json"}) {
        std::ifstream in(base / "resources" / "resource-kit" / "starter" / file, std::ios::binary);
        std::ostringstream contents;
        if (!in || !(contents << in.rdbuf())) {
            error = std::string("Cannot read resources/resource-kit/starter/") + file + ". Run this from the server folder.";
            return false;
        }
        std::string text = contents.str();
        for (size_t pos = 0; (pos = text.find("starter", pos)) != std::string::npos; pos += name.size()) {
            text.replace(pos, 7, name);
        }
        files.emplace(file, std::move(text));
    }

    const fs::path target = root / name;
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec || !fs::create_directory(target, ec)) {
        error = "Cannot create resources/" + name + ": " + (ec ? ec.message() : "folder already exists");
        return false;
    }
    for (const auto& [file, text] : files) {
        std::ofstream out(target / file, std::ios::binary);
        out << text;
        out.close();
        if (!out) {
            error = "Cannot write resources/" + name + "/" + file + ". Check the incomplete folder before retrying.";
            return false;
        }
    }
    return true;
}

}
