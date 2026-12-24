#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace prisonmp::lab {

enum class CommandFile {
    None,  // no file
    Taken, // read and removed: its lines are the caller's to run, once
    Held,  // another program holds it; it stays in place for the next try
};

// Takes the lines (at most 32) out of a lab command file. The file is
// removed before its lines are handed out, so no command runs twice, and a
// file that cannot be opened or removed yet hands out nothing.
CommandFile TakeCommandFile(const std::filesystem::path& path, std::vector<std::string>& lines);

} // namespace prisonmp::lab
