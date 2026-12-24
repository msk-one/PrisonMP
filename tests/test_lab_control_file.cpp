#include "lab_control_file.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "test_support.h"

namespace {

using prisonmp::lab::CommandFile;
using prisonmp::lab::TakeCommandFile;

namespace fs = std::filesystem;

struct TempCommandFile {
    fs::path path;

    explicit TempCommandFile(const std::string& name) : path(fs::temp_directory_path() / ("prisonmp-command-file-" + name + ".txt")) {
        Remove();
    }
    ~TempCommandFile() { Remove(); }

    void Write(const std::string& text) const {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
        out.flush();
        Check(out.good());
    }

    void Remove() const {
        std::error_code error;
        fs::remove(path, error);
    }
};

} // namespace

PRISONMP_TEST(lab_command_file_is_read_once_and_removed) {
    const TempCommandFile file("once");
    std::vector<std::string> lines = {"stale"};
    Check(TakeCommandFile(file.path, lines) == CommandFile::None);
    Check(lines.empty());
    file.Write("capture one\r\nchat hello there\n");
    Check(TakeCommandFile(file.path, lines) == CommandFile::Taken);
    Check(lines == std::vector<std::string>({"capture one", "chat hello there"}));
    Check(!fs::exists(file.path));
    Check(TakeCommandFile(file.path, lines) == CommandFile::None);
    Check(lines.empty());
}

PRISONMP_TEST(lab_command_file_gives_at_most_32_lines) {
    const TempCommandFile file("many");
    std::string text;
    for (int i = 0; i < 40; ++i) {
        text += "key " + std::to_string(i) + "\n";
    }
    file.Write(text);
    std::vector<std::string> lines;
    Check(TakeCommandFile(file.path, lines) == CommandFile::Taken);
    Check(lines.size() == 32 && lines.back() == "key 31");
}

#ifdef _WIN32
// A scanner can hold a new file for a moment without sharing it.
PRISONMP_TEST(lab_command_file_that_cannot_be_opened_waits_for_the_next_poll) {
    const TempCommandFile file("locked");
    file.Write("capture kept\n");
    const HANDLE holder =
        CreateFileW(file.path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(holder != INVALID_HANDLE_VALUE);
    std::vector<std::string> lines;
    const CommandFile whileHeld = TakeCommandFile(file.path, lines);
    const bool nothingHandedOut = lines.empty();
    CloseHandle(holder);
    Check(whileHeld == CommandFile::Held);
    Check(nothingHandedOut);
    Check(fs::exists(file.path));
    Check(TakeCommandFile(file.path, lines) == CommandFile::Taken);
    Check(lines == std::vector<std::string>({"capture kept"}));
    Check(!fs::exists(file.path));
}

// A holder that shares reading but not deleting: the commands wait, because
// a file left in place would run them again at every poll.
PRISONMP_TEST(lab_command_file_that_cannot_be_removed_runs_once) {
    const TempCommandFile file("undeletable");
    file.Write("chat once\n");
    const HANDLE holder = CreateFileW(file.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(holder != INVALID_HANDLE_VALUE);
    std::vector<std::string> lines;
    const CommandFile whileHeld = TakeCommandFile(file.path, lines);
    const bool nothingHandedOut = lines.empty();
    CloseHandle(holder);
    Check(whileHeld == CommandFile::Held);
    Check(nothingHandedOut);
    Check(TakeCommandFile(file.path, lines) == CommandFile::Taken);
    Check(lines == std::vector<std::string>({"chat once"}));
    Check(TakeCommandFile(file.path, lines) == CommandFile::None);
}
#endif
