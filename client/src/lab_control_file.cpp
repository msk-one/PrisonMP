#include "lab_control_file.h"

#include <fstream>
#include <system_error>
#include <utility>

namespace prisonmp::lab {

namespace {

constexpr size_t kMaxCommandLines = 32;

} // namespace

CommandFile TakeCommandFile(const std::filesystem::path& path, std::vector<std::string>& lines) {
    lines.clear();
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        return CommandFile::None;
    }
    std::vector<std::string> read;
    {
        std::ifstream in(path);
        if (!in.is_open()) {
            return CommandFile::Held;
        }
        std::string line;
        while (read.size() < kMaxCommandLines && std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            read.push_back(line);
        }
        if (in.bad()) {
            return CommandFile::Held;
        }
    }
    if (!std::filesystem::remove(path, error)) {
        return error ? CommandFile::Held : CommandFile::None;
    }
    lines = std::move(read);
    return CommandFile::Taken;
}

} // namespace prisonmp::lab
