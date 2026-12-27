#include "nui_bridge.h"

#include "chat_overlay.h"
#include "gl_layer.h"
#include "nui_shared.h"
#include "ui_overlay.h"
#include "prisonmp/script_json.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

namespace prisonmp::nui {
namespace {

namespace fs = std::filesystem;

constexpr DWORD kConnectTimeoutMs = 20000;
constexpr size_t kMaxOutbox = 512;
constexpr size_t kMaxDrained = 256;
// CEF's event flags (cef_event_flags_t).
constexpr int kCapsLock = 1 << 0;
constexpr int kShift = 1 << 1;
constexpr int kControl = 1 << 2;
constexpr int kAlt = 1 << 3;
constexpr int kLeftButton = 1 << 4;
constexpr int kMiddleButton = 1 << 5;
constexpr int kRightButton = 1 << 6;
constexpr int kAltGr = 1 << 12;

struct Focus {
    bool focus = false;
    bool cursor = false;
};

struct State {
    std::mutex lock;
    bool started = false;
    bool failed = false;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    HANDLE job = nullptr;
    uint8_t* view = nullptr;
    bool connected = false;
    std::deque<std::string> outbox;
    std::map<std::string, Focus> focus;
    Drained drained;
    fs::path files;
    std::mutex writeLock;
};

State g;
std::atomic<bool> g_keyboard{false};
std::atomic<bool> g_mouse{false};
std::atomic<bool> g_hidden{false};
std::atomic<HWND> g_window{nullptr};
std::atomic<int> g_viewWidth{0};
std::atomic<int> g_viewHeight{0};
// The window's DPI as a percentage of 96: pages lay out in CSS pixels of that
// scale, and input is sent in those units.
std::atomic<int> g_scale{100};
GlLayer g_layer;
std::atomic<int> g_buttons{0};

std::wstring Widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

void Queue(std::vector<std::string>& logs, std::string line) {
    if (logs.size() < kMaxDrained) {
        logs.push_back(std::move(line));
    }
}

// Caller holds g.lock or is the only writer that matters; writes are
// serialised by writeLock so the input hooks, render and network threads can
// all send.
bool WritePipe(const std::string& line) {
    std::lock_guard<std::mutex> guard(g.writeLock);
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD written = 0;
    bool ok = WriteFile(g.pipe, line.data(), static_cast<DWORD>(line.size()), nullptr, &overlapped) ||
              GetLastError() == ERROR_IO_PENDING;
    ok = ok && GetOverlappedResult(g.pipe, &overlapped, &written, TRUE) && written == line.size();
    CloseHandle(overlapped.hEvent);
    return ok;
}

void Send(std::string line) {
    if (line.size() >= kNuiMaxLineBytes) {
        return;
    }
    line.push_back('\n');
    {
        std::lock_guard<std::mutex> guard(g.lock);
        if (g.failed || !g.started) {
            return;
        }
        if (!g.connected) {
            if (g.outbox.size() < kMaxOutbox) {
                g.outbox.push_back(std::move(line));
            }
            return;
        }
    }
    WritePipe(line);
}

void Log(std::string line) {
    std::lock_guard<std::mutex> guard(g.lock);
    Queue(g.drained.logs, std::move(line));
}

void HandleLine(const std::string& line) {
    if (line.rfind("cb ", 0) == 0) {
        Callback callback;
        size_t at = 3;
        auto word = [&]() {
            const size_t space = line.find(' ', at);
            std::string out = line.substr(at, space == std::string::npos ? std::string::npos : space - at);
            at = space == std::string::npos ? line.size() : space + 1;
            return out;
        };
        callback.id = std::atoll(word().c_str());
        callback.resource = word();
        callback.name = word();
        callback.json = line.substr(at);
        std::lock_guard<std::mutex> guard(g.lock);
        if (g.drained.callbacks.size() < kMaxDrained) {
            g.drained.callbacks.push_back(std::move(callback));
        }
    } else if (line.rfind("console ", 0) == 0) {
        Log("event=nui-console " + line.substr(8, 300));
    } else if (line == "ready") {
        Log("event=nui-host-ready");
    }
}

void PipeThread(HANDLE process) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool connected = ConnectNamedPipe(g.pipe, &overlapped) != FALSE;
    if (!connected) {
        const DWORD error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) {
            connected = true;
        } else if (error == ERROR_IO_PENDING) {
            HANDLE waits[2] = {overlapped.hEvent, process};
            DWORD transferred = 0;
            connected = WaitForMultipleObjects(2, waits, FALSE, kConnectTimeoutMs) == WAIT_OBJECT_0 &&
                        GetOverlappedResult(g.pipe, &overlapped, &transferred, FALSE);
        }
    }
    if (!connected) {
        CancelIo(g.pipe);
        DWORD exitCode = 0;
        GetExitCodeProcess(process, &exitCode);
        std::lock_guard<std::mutex> guard(g.lock);
        g.failed = true;
        Queue(g.drained.logs, "event=nui-unavailable reason=host-did-not-connect exit=" + std::to_string(exitCode));
        CloseHandle(overlapped.hEvent);
        CloseHandle(process);
        return;
    }
    std::deque<std::string> pending;
    {
        std::lock_guard<std::mutex> guard(g.lock);
        g.connected = true;
        pending.swap(g.outbox);
        Queue(g.drained.logs, "event=nui-host-connected");
    }
    const int width = g_viewWidth.load();
    const int height = g_viewHeight.load();
    if (width > 0 && height > 0) {
        WritePipe("size " + std::to_string(width) + " " + std::to_string(height) + " " + std::to_string(g_scale.load()) +
                  "\n");
    }
    for (const std::string& line : pending) {
        WritePipe(line);
    }
    std::string buffer;
    char chunk[16384];
    while (true) {
        DWORD read = 0;
        ResetEvent(overlapped.hEvent);
        if (!ReadFile(g.pipe, chunk, sizeof(chunk), nullptr, &overlapped) && GetLastError() != ERROR_IO_PENDING) {
            break;
        }
        if (!GetOverlappedResult(g.pipe, &overlapped, &read, TRUE) || read == 0) {
            break;
        }
        buffer.append(chunk, read);
        size_t newline = 0;
        while ((newline = buffer.find('\n')) != std::string::npos) {
            HandleLine(buffer.substr(0, newline));
            buffer.erase(0, newline + 1);
        }
        if (buffer.size() > kNuiMaxLineBytes) {
            break;
        }
    }
    DWORD exitCode = 0;
    GetExitCodeProcess(process, &exitCode);
    {
        std::lock_guard<std::mutex> guard(g.lock);
        g.connected = false;
        g.failed = true;
        Queue(g.drained.logs, "event=nui-host-ended exit=" + std::to_string(exitCode));
    }
    CloseHandle(overlapped.hEvent);
    CloseHandle(process);
}

// --- Input ------------------------------------------------------------------

// The game's window runs SDL 1.2's ANSI message loop. While a page has focus
// a WH_GETMESSAGE hook on that thread takes keyboard (and with the cursor,
// mouse button and wheel) messages before the game sees them: it runs
// TranslateMessage itself and reads the characters with PeekMessageW, so the
// player's layout, dead keys and AltGr give the same text as in any other
// app, without the ANSI code page in between. Swallowed messages become
// WM_NULL.

thread_local bool t_inHook = false;

int Modifiers() {
    int flags = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) {
        flags |= kShift;
    }
    if (GetKeyState(VK_CONTROL) & 0x8000) {
        flags |= kControl;
    }
    if (GetKeyState(VK_MENU) & 0x8000) {
        flags |= kAlt;
    }
    if (GetKeyState(VK_CAPITAL) & 1) {
        flags |= kCapsLock;
    }
    return flags | g_buttons;
}

// A character typed with Ctrl and Alt held is AltGr (Polish letters, German @):
// Chromium drops a character that looks like a Ctrl+Alt shortcut, so it is
// sent as AltGr instead, as CEF's own sample does.
void SendChar(const MSG& message) {
    int modifiers = Modifiers();
    if ((modifiers & (kControl | kAlt)) == (kControl | kAlt)) {
        modifiers = (modifiers & ~(kControl | kAlt)) | kAltGr;
    }
    Send("key char " + std::to_string(static_cast<int>(message.wParam & 0xFFFF)) + " " +
         std::to_string(static_cast<int>(message.lParam)) + " " + std::to_string(modifiers));
}

// Characters TranslateMessage just posted for this key, read as UTF-16.
void TakeCharacters(HWND window) {
    MSG message{};
    while (PeekMessageW(&message, window, WM_CHAR, WM_CHAR, PM_REMOVE) ||
           PeekMessageW(&message, window, WM_SYSCHAR, WM_SYSCHAR, PM_REMOVE)) {
        SendChar(message);
    }
    while (PeekMessageW(&message, window, WM_DEADCHAR, WM_DEADCHAR, PM_REMOVE) ||
           PeekMessageW(&message, window, WM_SYSDEADCHAR, WM_SYSDEADCHAR, PM_REMOVE)) {
    }
}

bool TakeKey(MSG& message) {
    switch (message.message) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (message.wParam == VK_F4 && (GetKeyState(VK_MENU) & 0x8000)) {
            return false;
        }
        Send("key down " + std::to_string(static_cast<int>(message.wParam)) + " " +
             std::to_string(static_cast<int>(message.lParam)) + " " + std::to_string(Modifiers()));
        TranslateMessage(&message);
        TakeCharacters(message.hwnd);
        return true;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        Send("key up " + std::to_string(static_cast<int>(message.wParam)) + " " +
             std::to_string(static_cast<int>(message.lParam)) + " " + std::to_string(Modifiers()));
        return true;
    case WM_CHAR:
    case WM_SYSCHAR:
        SendChar(message);
        return true;
    case WM_DEADCHAR:
    case WM_SYSDEADCHAR:
        return true;
    default:
        return false;
    }
}

POINT PagePoint(POINT client) {
    const int scale = g_scale.load();
    return {client.x * 100 / scale, client.y * 100 / scale};
}

void SendClick(const char* button, bool down, POINT point, int count) {
    Send(std::string(down ? "down " : "up ") + button + " " + std::to_string(point.x) + " " + std::to_string(point.y) +
         " " + std::to_string(count) + " " + std::to_string(Modifiers()));
}

bool TakeMouse(const MSG& message) {
    static DWORD lastTime = 0;
    static POINT lastPoint{};
    static int clicks = 0;
    const POINT point = PagePoint({static_cast<short>(LOWORD(message.lParam)), static_cast<short>(HIWORD(message.lParam))});
    switch (message.message) {
    case WM_MOUSEMOVE:
        Send("move " + std::to_string(point.x) + " " + std::to_string(point.y) + " " + std::to_string(Modifiers()));
        return false;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK: {
        const bool left = message.message == WM_LBUTTONDOWN || message.message == WM_LBUTTONDBLCLK;
        const bool right = message.message == WM_RBUTTONDOWN || message.message == WM_RBUTTONDBLCLK;
        const bool nearby = std::abs(point.x - lastPoint.x) <= GetSystemMetrics(SM_CXDOUBLECLK) &&
                            std::abs(point.y - lastPoint.y) <= GetSystemMetrics(SM_CYDOUBLECLK);
        clicks = nearby && message.time - lastTime <= GetDoubleClickTime() ? clicks + 1 : 1;
        lastTime = message.time;
        lastPoint = point;
        g_buttons |= left ? kLeftButton : right ? kRightButton : kMiddleButton;
        SendClick(left ? "l" : right ? "r" : "m", true, point, clicks);
        return true;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP: {
        const bool left = message.message == WM_LBUTTONUP;
        const bool right = message.message == WM_RBUTTONUP;
        g_buttons &= ~(left ? kLeftButton : right ? kRightButton : kMiddleButton);
        SendClick(left ? "l" : right ? "r" : "m", false, point, clicks);
        return true;
    }
    case WM_MOUSEWHEEL: {
        POINT screen{static_cast<short>(LOWORD(message.lParam)), static_cast<short>(HIWORD(message.lParam))};
        ScreenToClient(message.hwnd, &screen);
        const POINT at = PagePoint(screen);
        Send("wheel 0 " + std::to_string(static_cast<short>(HIWORD(message.wParam))) + " " + std::to_string(at.x) + " " +
             std::to_string(at.y) + " " + std::to_string(Modifiers()));
        return true;
    }
    default:
        return false;
    }
}

LRESULT CALLBACK MessageHook(int code, WPARAM removal, LPARAM param) {
    auto* message = reinterpret_cast<MSG*>(param);
    if (code == HC_ACTION && removal == PM_REMOVE && !t_inHook && message->hwnd == g_window.load()) {
        t_inHook = true;
        const bool keyboard = g_keyboard.load() && message->message >= WM_KEYFIRST && message->message <= WM_KEYLAST;
        const bool mouse = g_mouse.load() && message->message >= WM_MOUSEFIRST && message->message <= WM_MOUSELAST;
        if ((keyboard && TakeKey(*message)) || (mouse && TakeMouse(*message))) {
            message->message = WM_NULL;
            message->wParam = 0;
            message->lParam = 0;
        }
        t_inHook = false;
    }
    return CallNextHookEx(nullptr, code, removal, param);
}

// The hook stays on the game window's thread once a frame has been drawn; it
// only reads two atomics while no page has focus.
void HookWindowThread(HWND window) {
    static std::atomic<DWORD> hooked{0};
    const DWORD thread = GetWindowThreadProcessId(window, nullptr);
    if (thread == 0 || hooked.load() == thread) {
        return;
    }
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&MessageHook), &self);
    static HHOOK hook = nullptr;
    if (hook != nullptr) {
        UnhookWindowsHookEx(hook);
    }
    hook = SetWindowsHookExW(WH_GETMESSAGE, MessageHook, self, thread);
    hooked = thread;
    Log("event=nui-input-hook ok=" + std::string(hook != nullptr ? "1" : "0") + " thread=" + std::to_string(thread));
}

// Caller holds g.lock. Returns true when the page lost the cursor and should
// be told the mouse left.
bool UpdateInputLocked() {
    bool keyboard = false;
    bool mouse = false;
    for (const auto& [resource, focus] : g.focus) {
        keyboard = keyboard || focus.focus;
        mouse = mouse || (focus.focus && focus.cursor);
    }
    const bool had = g_mouse.exchange(mouse);
    if (mouse && !had) {
        g_buttons = 0;
    }
    g_keyboard = keyboard;
    ChatOverlay::SetPaused(keyboard);
    UiOverlay::SetPaused(mouse);
    return had && !mouse;
}

// --- Start ------------------------------------------------------------------

// Removes the per-process folders (named by pid) under parent whose process
// is gone, so a killed game or host leaves nothing behind for long.
void RemoveStaleFolders(const std::filesystem::path& parent) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec)) {
        const std::wstring name = it->path().filename().wstring();
        if (name.empty() || name.size() > 10 || !std::all_of(name.begin(), name.end(), [](wchar_t c) {
                return c >= L'0' && c <= L'9';
            })) {
            continue;
        }
        const DWORD pid = static_cast<DWORD>(std::wcstoul(name.c_str(), nullptr, 10));
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        const bool alive = process != nullptr && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
        if (process != nullptr) {
            CloseHandle(process);
        }
        if (!alive) {
            std::error_code removeError;
            std::filesystem::remove_all(it->path(), removeError);
        }
    }
}

fs::path HostPath() {
    wchar_t buffer[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"PRISONMP_NUI_DIR", buffer, MAX_PATH) > 0) {
        return fs::path(buffer) / "prisonmp_nui.exe";
    }
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&HostPath), &self) &&
        GetModuleFileNameW(self, buffer, MAX_PATH) > 0) {
        const fs::path beside = fs::path(buffer).parent_path() / "prisonmp_nui" / "prisonmp_nui.exe";
        std::error_code ec;
        if (fs::exists(beside, ec)) {
            return beside;
        }
    }
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH) > 0) {
        return fs::path(buffer) / "PrisonMP" / "nui" / "prisonmp_nui.exe";
    }
    return {};
}

// Caller holds g.lock.
bool StartLocked() {
    if (g.started || g.failed) {
        return g.started && !g.failed;
    }
    g.started = true;
    const fs::path exe = HostPath();
    std::error_code ec;
    if (exe.empty() || !fs::exists(exe, ec)) {
        g.failed = true;
        Queue(g.drained.logs, "event=nui-unavailable reason=host-missing");
        return false;
    }
    wchar_t base[MAX_PATH] = {};
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    const std::wstring pid = std::to_wstring(GetCurrentProcessId());
    g.files = fs::path(base) / "PrisonMP" / "nui-files" / pid;
    RemoveStaleFolders(g.files.parent_path());
    fs::remove_all(g.files, ec);
    fs::create_directories(g.files, ec);

    const std::wstring mappingName = L"Local\\prisonmp-nui-" + pid;
    g.mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                   static_cast<DWORD>(static_cast<uint64_t>(kNuiMappingBytes) >> 32),
                                   static_cast<DWORD>(kNuiMappingBytes & 0xFFFFFFFFu), mappingName.c_str());
    g.view = g.mapping ? static_cast<uint8_t*>(MapViewOfFile(g.mapping, FILE_MAP_ALL_ACCESS, 0, 0, kNuiMappingBytes))
                       : nullptr;
    const std::wstring pipeName = L"\\\\.\\pipe\\prisonmp-nui-" + pid;
    g.pipe = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                              PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536,
                              65536, 0, nullptr);
    if (g.view == nullptr || g.pipe == INVALID_HANDLE_VALUE) {
        g.failed = true;
        Queue(g.drained.logs, "event=nui-unavailable reason=ipc error=" + std::to_string(GetLastError()));
        return false;
    }
    auto* header = reinterpret_cast<NuiFrameHeader*>(g.view);
    header->magic = kNuiFrameMagic;
    header->version = kNuiFrameVersion;
    header->front = 0;
    header->serial = 0;

    g.job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (g.job != nullptr) {
        SetInformationJobObject(g.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    std::wstring command = L"\"" + exe.wstring() + L"\" --prisonmp-pipe=" + pipeName + L" --prisonmp-shm=" +
                           mappingName + L" \"--prisonmp-root=" + g.files.wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        exe.parent_path().c_str(), &startup, &process)) {
        g.failed = true;
        Queue(g.drained.logs, "event=nui-unavailable reason=host-start error=" + std::to_string(GetLastError()));
        return false;
    }
    if (g.job != nullptr) {
        AssignProcessToJobObject(g.job, process.hProcess);
    }
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    Queue(g.drained.logs, "event=nui-host-started pid=" + std::to_string(process.dwProcessId));
    std::thread(PipeThread, process.hProcess).detach();
    return true;
}

} // namespace

void Open(const std::string& resource, const UiBundle& ui) {
    fs::path dir;
    {
        std::lock_guard<std::mutex> guard(g.lock);
        if (!StartLocked()) {
            return;
        }
        dir = g.files / Widen(resource);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    for (const UiFile& file : ui.files) {
        const fs::path path = dir / Widen(file.path);
        fs::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(file.data.data()), static_cast<std::streamsize>(file.data.size()));
        if (!out.good()) {
            Log("event=nui-open-failed resource=" + resource + " file=" + file.path);
            return;
        }
    }
    Send("open " + resource + " " + ui.page);
    Log("event=nui-open resource=" + resource + " page=" + ui.page + " files=" + std::to_string(ui.files.size()));
}

void Close(const std::string& resource) {
    fs::path dir;
    bool leave = false;
    {
        std::lock_guard<std::mutex> guard(g.lock);
        if (!g.started || g.failed) {
            return;
        }
        g.focus.erase(resource);
        leave = UpdateInputLocked();
        dir = g.files / Widen(resource);
    }
    if (leave) {
        Send("leave");
    }
    Send("close " + resource);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

bool Control(const std::string& resource, const std::string& kind, const ScriptValue& argument) {
    {
        std::lock_guard<std::mutex> guard(g.lock);
        if (!g.started || g.failed) {
            return false;
        }
    }
    if (kind == "sendNuiMessage") {
        std::string json;
        if (!ScriptValueToJson(argument, json)) {
            return false;
        }
        Send("msg " + resource + " " + json);
        return true;
    }
    if (kind == "setNuiFocus") {
        if (argument.tableValues.size() != 2) {
            return false;
        }
        Focus focus{argument.tableValues[0].boolValue, argument.tableValues[1].boolValue};
        bool leave = false;
        {
            std::lock_guard<std::mutex> guard(g.lock);
            g.focus[resource] = focus;
            leave = UpdateInputLocked();
        }
        if (leave) {
            Send("leave");
        }
        Send("focus " + resource + (focus.focus ? " 1" : " 0"));
        return true;
    }
    if (kind == "nuiReply") {
        std::string json;
        if (argument.tableValues.size() != 2 || !ScriptValueToJson(argument.tableValues[1], json)) {
            return false;
        }
        Reply(argument.tableValues[0].integerValue, 200, json);
        return true;
    }
    return false;
}

void Reply(int64_t id, int status, const std::string& json) {
    Send("reply " + std::to_string(id) + " " + std::to_string(status) + " " + json);
}

Drained Drain() {
    Drained out;
    std::lock_guard<std::mutex> guard(g.lock);
    out.callbacks.swap(g.drained.callbacks);
    out.logs.swap(g.drained.logs);
    return out;
}

bool HasFocus() {
    std::lock_guard<std::mutex> guard(g.lock);
    for (const auto& [resource, focus] : g.focus) {
        if (focus.focus) {
            return true;
        }
    }
    return false;
}

void LabClick(int x, int y) {
    const HWND window = g_window.load();
    if (window == nullptr) {
        return;
    }
    const LPARAM at = MAKELPARAM(x, y);
    PostMessageW(window, WM_MOUSEMOVE, 0, at);
    PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, at);
    PostMessageW(window, WM_LBUTTONUP, 0, at);
}

void LabType(const std::string& text) {
    const HWND window = g_window.load();
    if (window == nullptr) {
        return;
    }
    for (const wchar_t c : Widen(text)) {
        if (c >= 0x20) {
            PostMessageW(window, WM_CHAR, c, 1);
        }
    }
}

void LabKey(int key) {
    const HWND window = g_window.load();
    if (window == nullptr) {
        return;
    }
    const UINT scan = MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC);
    PostMessageW(window, WM_KEYDOWN, static_cast<WPARAM>(key), static_cast<LPARAM>(1u | (scan << 16)));
    PostMessageW(window, WM_KEYUP, static_cast<WPARAM>(key), static_cast<LPARAM>(1u | (scan << 16) | (3u << 30)));
}

void SetHidden(bool hidden) {
    g_hidden = hidden;
}

void DrawInFrame(void* deviceContext) {
    if (g_hidden.load() && !HasFocus()) {
        return;
    }
    uint8_t* view = nullptr;
    {
        std::lock_guard<std::mutex> guard(g.lock);
        if (!g.started || g.failed) {
            return;
        }
        view = g.view;
    }
    const HWND window = WindowFromDC(static_cast<HDC>(deviceContext));
    RECT client{};
    if (window == nullptr || !GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) {
        return;
    }
    g_window = window;
    HookWindowThread(window);
    const int width = (std::min)(static_cast<int>(client.right), static_cast<int>(kNuiMaxWidth));
    const int height = (std::min)(static_cast<int>(client.bottom), static_cast<int>(kNuiMaxHeight));
    const UINT dpi = GetDpiForWindow(window);
    const int scale = dpi >= 96 ? static_cast<int>(dpi * 100 / 96) : 100;
    const bool resized = g_viewWidth.exchange(width) != width;
    const bool taller = g_viewHeight.exchange(height) != height;
    if (resized || taller || g_scale.exchange(scale) != scale) {
        Send("size " + std::to_string(width) + " " + std::to_string(height) + " " + std::to_string(scale));
    }
    auto* header = reinterpret_cast<NuiFrameHeader*>(view);
    const long long serial = header->serial;
    if (serial == 0) {
        return;
    }
    const long front = header->front & 1;
    const int frameWidth = static_cast<int>(header->width[front]);
    const int frameHeight = static_cast<int>(header->height[front]);
    if (frameWidth <= 0 || frameHeight <= 0 || frameWidth > static_cast<int>(kNuiMaxWidth) ||
        frameHeight > static_cast<int>(kNuiMaxHeight)) {
        return;
    }
    const auto* pixels =
        reinterpret_cast<const uint32_t*>(view + kNuiHeaderBytes + static_cast<size_t>(front) * kNuiBufferBytes);
    DrawGlPixels(g_layer, pixels, frameWidth, frameHeight, static_cast<uint64_t>(serial), client.right, client.bottom);
}

} // namespace prisonmp::nui
