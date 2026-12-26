#pragma once

#include <filesystem>
#include <string>

namespace prisonmp {

bool CreateResource(const std::filesystem::path& base, const std::filesystem::path& root,
                    const std::string& name, std::string& error);

}
