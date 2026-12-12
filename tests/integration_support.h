#pragma once

// Process and filesystem helpers for localhost process/network integration
// tests. Windows only: child processes are created with CreateProcessW and
// torn down by exact process handle, never by name.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace prisonmp::test {

// RAII wrapper around one CreateProcessW child. The destructor terminates the
// exact child process handle if it is still running and waits for it, so an
// abandoned or failed test never leaks child processes.
class ChildProcess {
public:
    ChildProcess() = default;
    ~ChildProcess();
    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;
    ChildProcess(ChildProcess&& other) noexcept;
    ChildProcess& operator=(ChildProcess&& other) noexcept;

    // Starts `app` with `args`, redirecting stdout and stderr (merged) to
    // `outputFile`. When redirectStdin is true the child reads from the read
    // end of a pipe whose write end stays in this object (StdinWrite) for
    // later operator input; the write handle is closed on destruction.
    bool Start(const std::filesystem::path& app,
               const std::vector<std::string>& args,
               const std::filesystem::path& outputFile,
               bool redirectStdin,
               std::string& error);

    // Waits up to timeoutMs for the child to exit. Returns true and sets
    // exitCode on exit; returns false while the child is still running.
    bool WaitExit(uint32_t timeoutMs, uint32_t& exitCode);

    // TerminateProcess on the exact child handle, then waits for it. Safe to
    // call after a successful WaitExit (becomes a no-op).
    void Terminate();

    bool Running() const { return processHandle_ != nullptr; }

    // Windows HANDLE of the stdin pipe write end, or nullptr.
    void* StdinWrite() const { return stdinWrite_; }

private:
    void* processHandle_ = nullptr; // HANDLE
    void* threadHandle_ = nullptr;  // HANDLE
    void* stdinWrite_ = nullptr;    // HANDLE
};

// Creates and returns a unique directory <build>/Testing/PrisonMP/<name>-<pid>-<n>.
std::filesystem::path MakeTestDir(const std::string& name);

// The build directory containing CMakeCache.txt, found by ascending from this
// module's location. Falls back to two parents of the module directory.
std::filesystem::path FindBuildRoot();

// prisonmp_server.exe / prisonmp_connector.exe next to this test executable.
std::filesystem::path ServerExecutable();
std::filesystem::path ConnectorExecutable();
std::filesystem::path NetemExecutable();

// Reads a whole text file; returns an empty string when it cannot be opened.
std::string ReadTextFile(const std::filesystem::path& path);

// Polls a file until it contains `needle` or the timeout elapses.
bool WaitForFileContent(const std::filesystem::path& path, const std::string& needle,
                        uint32_t timeoutMs);

// Counts non-overlapping occurrences of `needle` in `text`.
size_t CountOccurrences(const std::string& text, const std::string& needle);

} // namespace prisonmp::test
