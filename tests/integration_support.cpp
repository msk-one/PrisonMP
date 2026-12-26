#include "integration_support.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <fstream>
#include <sstream>

namespace prisonmp::test {

namespace {

std::wstring Widen(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    const int count = MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                          static_cast<int>(value.size()), nullptr, 0);
    if (count <= 0) {
        return {};
    }
    std::wstring wide(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                        wide.data(), count);
    return wide;
}

std::string Narrow(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int count = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                          static_cast<int>(value.size()), nullptr, 0,
                                          nullptr, nullptr);
    if (count <= 0) {
        return {};
    }
    std::string narrow(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                        narrow.data(), count, nullptr, nullptr);
    return narrow;
}

std::string NarrowError(DWORD error) {
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                            FORMAT_MESSAGE_FROM_SYSTEM |
                                            FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr, error, 0,
                                        reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::string message = "windows error " + std::to_string(error);
    if (length > 0 && buffer != nullptr) {
        std::wstring text(buffer, length);
        while (!text.empty() &&
               (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
            text.pop_back();
        }
        if (!text.empty()) {
            message = Narrow(text);
        }
    }
    if (buffer != nullptr) {
        LocalFree(buffer);
    }
    return message;
}

// Quotes one argument per CommandLineToArgvW rules.
std::wstring QuoteArg(const std::wstring& arg) {
    std::wstring out = L"\"";
    size_t i = 0;
    while (i < arg.size()) {
        const wchar_t c = arg[i];
        if (c == L'\\') {
            size_t run = 0;
            while (i + run < arg.size() && arg[i + run] == L'\\') {
                ++run;
            }
            const bool beforeQuote = i + run < arg.size() && arg[i + run] == L'"';
            out.append(run * (beforeQuote ? 2 : 1), L'\\');
            i += run;
            continue;
        }
        if (c == L'"') {
            out += L'\\';
        }
        out += c;
        ++i;
    }
    out += L'"';
    return out;
}

std::wstring BuildCommandLine(const std::filesystem::path& app,
                              const std::vector<std::string>& args) {
    std::wstring line = QuoteArg(app.native());
    for (const std::string& arg : args) {
        line += L' ';
        line += QuoteArg(Widen(arg));
    }
    return line;
}

std::filesystem::path ModulePath() {
    wchar_t buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    return std::filesystem::path(std::wstring(buffer, length));
}

uint64_t NextDirCounter() {
    static uint64_t counter = 0;
    return ++counter;
}

void CloseNativeHandle(void*& handle) {
    if (handle != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(handle));
        handle = nullptr;
    }
}

} // namespace

ChildProcess::~ChildProcess() {
    Terminate();
}

ChildProcess::ChildProcess(ChildProcess&& other) noexcept
    : processHandle_(other.processHandle_),
      threadHandle_(other.threadHandle_),
      stdinWrite_(other.stdinWrite_) {
    other.processHandle_ = nullptr;
    other.threadHandle_ = nullptr;
    other.stdinWrite_ = nullptr;
}

ChildProcess& ChildProcess::operator=(ChildProcess&& other) noexcept {
    if (this != &other) {
        Terminate();
        processHandle_ = other.processHandle_;
        threadHandle_ = other.threadHandle_;
        stdinWrite_ = other.stdinWrite_;
        other.processHandle_ = nullptr;
        other.threadHandle_ = nullptr;
        other.stdinWrite_ = nullptr;
    }
    return *this;
}

bool ChildProcess::Start(const std::filesystem::path& app,
                         const std::vector<std::string>& args,
                         const std::filesystem::path& outputFile,
                         bool redirectStdin,
                         std::string& error) {
    if (processHandle_ != nullptr) {
        error = "process already started";
        return false;
    }

    SECURITY_ATTRIBUTES inherit{};
    inherit.nLength = sizeof(inherit);
    inherit.bInheritHandle = TRUE;
    HANDLE stdoutHandle = CreateFileW(outputFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                      &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                      nullptr);
    if (stdoutHandle == INVALID_HANDLE_VALUE) {
        error = "cannot open child output file: " + NarrowError(GetLastError());
        return false;
    }

    HANDLE stdinRead = nullptr;
    if (redirectStdin) {
        if (!CreatePipe(&stdinRead, reinterpret_cast<PHANDLE>(&stdinWrite_), nullptr, 0) ||
            !SetHandleInformation(stdinRead, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
            error = "cannot create stdin pipe: " + NarrowError(GetLastError());
            ::CloseHandle(stdinRead);
            ::CloseHandle(stdoutHandle);
            CloseNativeHandle(stdinWrite_);
            return false;
        }
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = stdoutHandle;
    startup.hStdError = stdoutHandle;
    startup.hStdInput = redirectStdin ? stdinRead : GetStdHandle(STD_INPUT_HANDLE);

    std::wstring commandLine = BuildCommandLine(app, args);
    PROCESS_INFORMATION info{};
    const BOOL created = CreateProcessW(app.c_str(), commandLine.data(), nullptr, nullptr,
                                        TRUE, 0, nullptr, nullptr, &startup, &info);
    const DWORD createError = GetLastError();

    ::CloseHandle(stdoutHandle);
    if (stdinRead != nullptr) {
        ::CloseHandle(stdinRead);
    }
    if (!created) {
        CloseNativeHandle(stdinWrite_);
        error = "CreateProcessW failed: " + NarrowError(createError);
        return false;
    }

    processHandle_ = info.hProcess;
    threadHandle_ = info.hThread;
    return true;
}

bool ChildProcess::WaitExit(uint32_t timeoutMs, uint32_t& exitCode) {
    if (processHandle_ == nullptr) {
        return false;
    }
    if (WaitForSingleObject(static_cast<HANDLE>(processHandle_), timeoutMs) !=
        WAIT_OBJECT_0) {
        return false;
    }
    DWORD code = 0;
    if (!GetExitCodeProcess(static_cast<HANDLE>(processHandle_), &code)) {
        return false;
    }
    exitCode = static_cast<uint32_t>(code);
    return true;
}

void ChildProcess::Terminate() {
    CloseNativeHandle(stdinWrite_);
    if (processHandle_ == nullptr) {
        return;
    }
    HANDLE process = static_cast<HANDLE>(processHandle_);
    if (WaitForSingleObject(process, 0) != WAIT_OBJECT_0) {
        TerminateProcess(process, 1);
        WaitForSingleObject(process, INFINITE);
    }
    CloseNativeHandle(processHandle_);
    CloseNativeHandle(threadHandle_);
}

std::filesystem::path FindBuildRoot() {
    std::filesystem::path dir = ModulePath().parent_path();
    for (int i = 0; i < 8; ++i) {
        std::error_code ec;
        if (std::filesystem::exists(dir / "CMakeCache.txt", ec)) {
            return dir;
        }
        const std::filesystem::path parent = dir.parent_path();
        if (parent.empty() || parent == dir) {
            break;
        }
        dir = parent;
    }
    const std::filesystem::path moduleDir = ModulePath().parent_path();
    return moduleDir.parent_path().parent_path();
}

std::filesystem::path MakeTestDir(const std::string& name) {
    const std::string leaf = name + "-" + std::to_string(GetCurrentProcessId()) + "-" +
                             std::to_string(NextDirCounter());
    const std::filesystem::path dir = FindBuildRoot() / "Testing" / "PrisonMP" / leaf;
    // Windows gives a process id out again, and a log of that earlier run would
    // be appended to and counted.
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir);
    return dir;
}

std::filesystem::path ServerExecutable() {
    return ModulePath().parent_path() / L"prisonmp_server.exe";
}

std::filesystem::path ConnectorExecutable() {
    return ModulePath().parent_path() / L"prisonmp_connector.exe";
}

std::filesystem::path NetemExecutable() {
    return ModulePath().parent_path() / L"prisonmp_netem.exe";
}

std::string ReadTextFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        return {};
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

bool WaitForFileContent(const std::filesystem::path& path, const std::string& needle,
                        uint32_t timeoutMs) {
    const uint64_t deadline = GetTickCount64() + timeoutMs;
    while (GetTickCount64() <= deadline) {
        const std::string content = ReadTextFile(path);
        if (content.find(needle) != std::string::npos) {
            return true;
        }
        Sleep(50);
    }
    return false;
}

size_t CountOccurrences(const std::string& text, const std::string& needle) {
    if (needle.empty()) {
        return 0;
    }
    size_t count = 0;
    size_t offset = 0;
    while ((offset = text.find(needle, offset)) != std::string::npos) {
        ++count;
        offset += needle.size();
    }
    return count;
}

} // namespace prisonmp::test
