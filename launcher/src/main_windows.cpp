// PrisonMP launcher, Windows front end: a headless app behind prisonmp://.
//
//   PrisonMP Launcher.exe                   register the prisonmp:// handler;
//                                           from the installer: open the server list too
//   PrisonMP Launcher.exe prisonmp://H:P    join H:P (what the browser runs)
//   --register | --unregister | --uninstall (restore stock DLL, unregister)
//   --name           change the player's name in the game
//   --game-dir DIR   use and remember this game folder
//   --game-running   exit code 2 while Prison Architect runs, else 0
//   --quiet          no windows, only the exit code and the log
//   --dry-run        change nothing and show nothing: the log says what this
//                    run would do, the exit code whether it could

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <commctrl.h>
#include <winhttp.h>

#include <atomic>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "launcher_app.h"
#include "launcher_core.h"
#include "prisonmp/crypto.h"
#include "prisonmp/protocol.h"
#include "prisonmp/version.h"

namespace fs = std::filesystem;
using namespace prisonmp::launcher;

namespace {

constexpr wchar_t kTitle[] = L"PrisonMP";

std::wstring Widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

std::string Narrow(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int size =
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string narrow(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), narrow.data(), size, nullptr, nullptr);
    return narrow;
}

fs::path SelfPath() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD size = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (size < buffer.size()) {
            buffer.resize(size);
            return fs::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
}

bool SetRegString(HKEY root, const std::wstring& subKey, const wchar_t* name, const std::wstring& value) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const LONG status = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                                       static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

std::wstring RegString(HKEY root, const wchar_t* subKey, const wchar_t* name) {
    wchar_t buffer[1024];
    DWORD size = sizeof(buffer);
    if (RegGetValueW(root, subKey, name, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS) {
        return {};
    }
    return buffer;
}

constexpr const wchar_t* kLinkScheme = L"Software\\Classes\\prisonmp";
constexpr const wchar_t* kLinkClass = L"Software\\Classes\\PrisonMP.Link";

constexpr int kPromptWidth = 360;

// A window with a line to type in, for passwords and the player's name: plain
// Win32, no resources.
struct TextPrompt {
    std::wstring message;
    int messageHeight = 36;
    bool hidden = false;
    size_t maxLength = 0;
    const wchar_t* button = L"OK";
    std::wstring text;
    bool accepted = false;
    bool done = false;
    HWND edit = nullptr;
};

LRESULT CALLBACK TextPromptProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<TextPrompt*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        state = static_cast<TextPrompt*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        const HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        const int editTop = 16 + state->messageHeight;
        const int buttonTop = editTop + 36;
        HWND label = CreateWindowW(L"STATIC", state->message.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
                                   12, 12, 336, state->messageHeight, window, nullptr, nullptr, nullptr);
        state->edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", state->text.c_str(),
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL |
                                          (state->hidden ? ES_PASSWORD : 0),
                                      12, editTop, 336, 24, window, nullptr, nullptr, nullptr);
        SendMessageW(state->edit, EM_SETLIMITTEXT, state->maxLength, 0);
        SendMessageW(state->edit, EM_SETSEL, 0, -1);
        HWND ok = CreateWindowW(L"BUTTON", state->button, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 186,
                                buttonTop, 78, 26, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), nullptr,
                                nullptr);
        HWND cancel = CreateWindowW(L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 270, buttonTop, 78, 26, window,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), nullptr, nullptr);
        for (HWND control : {label, state->edit, ok, cancel}) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        }
        SetFocus(state->edit);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
            if (LOWORD(wParam) == IDOK) {
                const int length = GetWindowTextLengthW(state->edit);
                std::wstring text(static_cast<size_t>(length) + 1, L'\0');
                GetWindowTextW(state->edit, text.data(), length + 1);
                text.resize(static_cast<size_t>(length));
                state->text = text;
                state->accepted = true;
            }
            DestroyWindow(window);
            return 0;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        if (state) {
            state->done = true;
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// Shows prompt until the player answers. Returns prompt.accepted.
bool ShowTextPrompt(const wchar_t* windowName, TextPrompt& prompt) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = TextPromptProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    windowClass.lpszClassName = windowName;
    RegisterClassW(&windowClass);
    RECT rect = {0, 0, kPromptWidth, prompt.messageHeight + 90};
    const DWORD style = WS_CAPTION | WS_SYSMENU | WS_POPUP;
    AdjustWindowRect(&rect, style, FALSE);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_DLGMODALFRAME, windowName, kTitle, style,
                                  (GetSystemMetrics(SM_CXSCREEN) - width) / 2,
                                  (GetSystemMetrics(SM_CYSCREEN) - height) / 2, width, height, nullptr, nullptr, instance,
                                  &prompt);
    if (!window) {
        return false;
    }
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
    MSG message;
    while (!prompt.done && GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return prompt.accepted;
}

// Asks each window of a running game to close, as its close button does.
BOOL CALLBACK CloseGameWindow(HWND window, LPARAM) {
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) != nullptr) {
        return TRUE;
    }
    DWORD id = 0;
    GetWindowThreadProcessId(window, &id);
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (process == nullptr) {
        return TRUE;
    }
    wchar_t path[MAX_PATH] = {};
    DWORD size = MAX_PATH;
    if (QueryFullProcessImageNameW(process, 0, path, &size) &&
        _wcsicmp(fs::path(path).filename().c_str(), Widen(kGameExeName).c_str()) == 0) {
        PostMessageW(window, WM_CLOSE, 0, 0);
    }
    CloseHandle(process);
    return TRUE;
}

// One GET over WinHTTP, for the update check. Only https, and plain http to
// this PC itself, which the tests use.
struct HttpGet {
    HINTERNET session = nullptr;
    HINTERNET connection = nullptr;
    HINTERNET request = nullptr;

    ~HttpGet() {
        for (HINTERNET handle : {request, connection, session}) {
            if (handle != nullptr) {
                WinHttpCloseHandle(handle);
            }
        }
    }

    // With follow false a redirect is answered as it is.
    bool Open(const std::string& url, bool follow, int timeoutMs) {
        const std::wstring wide = Widen(url);
        wchar_t host[256] = {};
        wchar_t path[2048] = {};
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.lpszHostName = host;
        parts.dwHostNameLength = 255;
        parts.lpszUrlPath = path;
        parts.dwUrlPathLength = 2047;
        if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts)) {
            return false;
        }
        const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
        if (!secure && wcscmp(host, L"127.0.0.1") != 0) {
            return false;
        }
        session = WinHttpOpen(L"PrisonMP Launcher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
        if (session == nullptr) {
            return false;
        }
        WinHttpSetTimeouts(session, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
        connection = WinHttpConnect(session, host, parts.nPort, 0);
        request = connection == nullptr ? nullptr
                                        : WinHttpOpenRequest(connection, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                                             WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                             secure ? WINHTTP_FLAG_SECURE : 0);
        if (request == nullptr) {
            return false;
        }
        if (!follow) {
            DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
            WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
        }
        return WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
               WinHttpReceiveResponse(request, nullptr);
    }

    DWORD Number(DWORD what) const {
        DWORD value = 0;
        DWORD size = sizeof(value);
        return WinHttpQueryHeaders(request, what | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &value, &size,
                                   WINHTTP_NO_HEADER_INDEX)
                   ? value
                   : 0;
    }
};

// What the download window shows and the download thread fills in.
struct DownloadState {
    std::atomic<uint64_t> done{0};
    std::atomic<uint64_t> total{0};
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
    std::string error;
    std::string sha256;
};

void DownloadTo(const std::string& url, const fs::path& path, uint64_t maxBytes, DownloadState& state) {
    HttpGet http;
    std::ofstream out;
    if (!http.Open(url, true, 30000) || http.Number(WINHTTP_QUERY_STATUS_CODE) != 200) {
        state.error = "the download did not start";
    } else if (out.open(path, std::ios::binary | std::ios::trunc); !out.good()) {
        state.error = "the file could not be written";
    } else {
        state.total = http.Number(WINHTTP_QUERY_CONTENT_LENGTH);
        prisonmp::Sha256Stream hash;
        std::vector<uint8_t> buffer(64 * 1024);
        while (state.error.empty() && !state.cancel.load()) {
            DWORD read = 0;
            if (!WinHttpReadData(http.request, buffer.data(), static_cast<DWORD>(buffer.size()), &read)) {
                state.error = "the download broke off";
            } else if (read == 0) {
                break;
            } else if (state.done.load() + read > maxBytes) {
                state.error = "the file is larger than a PrisonMP installer";
            } else {
                hash.Update(buffer.data(), read);
                out.write(reinterpret_cast<const char*>(buffer.data()), read);
                state.done += read;
            }
        }
        out.close();
        if (state.error.empty() && !state.cancel.load()) {
            if (!out.good() || (state.total.load() != 0 && state.done.load() != state.total.load())) {
                state.error = "the download is not complete";
            } else {
                state.sha256 = prisonmp::DigestHex(hash.Final());
            }
        }
    }
    state.finished = true;
}

constexpr UINT_PTR kDownloadTimer = 1;
constexpr int kDownloadCancel = 100;

LRESULT CALLBACK DownloadWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<DownloadState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_TIMER:
        if (state != nullptr) {
            const uint64_t done = state->done.load();
            const uint64_t total = state->total.load();
            SendDlgItemMessageW(window, 2, PBM_SETPOS, total == 0 ? 0 : static_cast<WPARAM>(done * 1000 / total), 0);
            const std::wstring text = total == 0 ? std::to_wstring(done / (1024 * 1024)) + L" MB"
                                                 : std::to_wstring(done / (1024 * 1024)) + L" of " +
                                                       std::to_wstring(total / (1024 * 1024)) + L" MB";
            SetDlgItemTextW(window, 1, text.c_str());
            if (state->finished.load()) {
                DestroyWindow(window);
            }
        }
        return 0;
    case WM_COMMAND:
        if (LOWORD(wParam) == kDownloadCancel && state != nullptr) {
            state->cancel = true;
        }
        return 0;
    case WM_CLOSE:
        if (state != nullptr) {
            state->cancel = true;
        }
        return 0;
    case WM_DESTROY:
        KillTimer(window, kDownloadTimer);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

class WindowsPlatform : public Platform {
public:
    std::string RedirectOf(const std::string& url) override {
        HttpGet http;
        if (!http.Open(url, false, 4000)) {
            return {};
        }
        wchar_t location[2048] = {};
        DWORD size = sizeof(location) - sizeof(wchar_t);
        return WinHttpQueryHeaders(http.request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, location, &size,
                                   WINHTTP_NO_HEADER_INDEX)
                   ? Narrow(location)
                   : std::string();
    }

    bool FetchText(const std::string& url, uint64_t maxBytes, std::string& text) override {
        HttpGet http;
        if (!http.Open(url, true, 8000) || http.Number(WINHTTP_QUERY_STATUS_CODE) != 200) {
            return false;
        }
        text.clear();
        char buffer[4096];
        DWORD read = 0;
        while (WinHttpReadData(http.request, buffer, sizeof(buffer), &read) && read != 0) {
            if (text.size() + read > maxBytes) {
                return false;
            }
            text.append(buffer, read);
        }
        return !text.empty();
    }

    bool Download(const std::string& title, const std::string& url, const fs::path& path, uint64_t maxBytes,
                  std::string& sha256, std::string& error) override {
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_PROGRESS_CLASS};
        InitCommonControlsEx(&controls);
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSW type{};
        type.lpfnWndProc = DownloadWindowProc;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        type.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        type.lpszClassName = L"PrisonMPDownload";
        RegisterClassW(&type);
        const int width = 440;
        const int height = 150;
        const HWND window = CreateWindowExW(WS_EX_TOPMOST, type.lpszClassName, Widen(title).c_str(),
                                            WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                                            (GetSystemMetrics(SM_CXSCREEN) - width) / 2,
                                            (GetSystemMetrics(SM_CYSCREEN) - height) / 2, width, height, nullptr,
                                            nullptr, instance, nullptr);
        if (window == nullptr) {
            error = "the download window could not be opened";
            return false;
        }
        const HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        const auto child = [&](const wchar_t* kind, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
            const HWND control = CreateWindowExW(0, kind, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, window,
                                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            return control;
        };
        child(L"STATIC", L"Starting...", 0, 16, 14, 400, 20, 1);
        const HWND bar = child(PROGRESS_CLASSW, L"", 0, 16, 40, 392, 20, 2);
        SendMessageW(bar, PBM_SETRANGE32, 0, 1000);
        child(L"BUTTON", L"Cancel", BS_PUSHBUTTON, 320, 72, 88, 26, kDownloadCancel);
        DownloadState state;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
        std::thread worker(DownloadTo, url, path, maxBytes, std::ref(state));
        SetTimer(window, kDownloadTimer, 100, nullptr);
        SetForegroundWindow(window);
        MSG message;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (!IsDialogMessageW(window, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        worker.join();
        UnregisterClassW(type.lpszClassName, instance);
        if (state.cancel.load()) {
            error.clear();
            return false;
        }
        error = state.error;
        sha256 = state.sha256;
        return error.empty() && !sha256.empty();
    }

    bool StartLauncher(const fs::path& launcher) override {
        return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", launcher.c_str(), nullptr,
                                                       launcher.parent_path().c_str(), SW_SHOWNORMAL)) > 32;
    }

    bool StartInstaller(const fs::path& installer, const std::string& carryOn) override {
        // Inno Setup: its own progress window, no questions, and the choices
        // of the installation it replaces. It writes its log next to the
        // launcher's, for the day an update goes wrong. Started with /SILENT
        // it opens the new launcher when it is done, with the link of /JOIN
        // (CarryOnLink made sure it holds no quote and no space).
        std::error_code ignored;
        fs::create_directories(DataDir() / "logs", ignored);
        const std::wstring options =
            L"/SILENT /LOG=\"" + (DataDir() / "logs" / "installer.log").wstring() + L"\"" +
            (carryOn.empty() ? std::wstring() : L" /JOIN=\"" + Widen(carryOn) + L"\"");
        return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", installer.c_str(), options.c_str(), nullptr,
                                                       SW_SHOWNORMAL)) > 32;
    }

    std::string UpdateBase() override {
        wchar_t buffer[256];
        const DWORD size = GetEnvironmentVariableW(L"PRISONMP_UPDATE_BASE", buffer, 256);
        return size > 0 && size < 256 ? Narrow(buffer) : std::string();
    }

    void ShowError(const std::string& message) override {
        MessageBoxW(nullptr, Widen(message).c_str(), kTitle, MB_OK | MB_ICONERROR);
    }

    void ShowInfo(const std::string& message) override {
        MessageBoxW(nullptr, Widen(message).c_str(), kTitle, MB_OK | MB_ICONINFORMATION);
    }

    void OfferDownload(const std::string& message, const std::string& url) override {
        if (MessageBoxW(nullptr, Widen(message + "\n\nOK opens the download page.").c_str(), kTitle,
                        MB_OKCANCEL | MB_ICONINFORMATION | MB_SETFOREGROUND) == IDOK) {
            OpenUrl(url);
        }
    }

    bool PromptPassword(const std::string& serverName, std::string& password) override {
        TextPrompt prompt;
        prompt.message = L"Join password for " + Widen(serverName) + L":";
        prompt.hidden = true;
        prompt.maxLength = prisonmp::kMaxJoinSecretBytes;
        prompt.button = L"Join";
        if (!ShowTextPrompt(L"PrisonMPPassword", prompt)) {
            return false;
        }
        password = Narrow(prompt.text);
        SecureZeroMemory(prompt.text.data(), prompt.text.size() * sizeof(wchar_t));
        return true;
    }

    bool PromptName(const std::string& message, std::string& name) override {
        TextPrompt prompt;
        prompt.message = Widen(message);
        prompt.messageHeight = 88;
        prompt.maxLength = 64;
        prompt.button = L"Save";
        prompt.text = Widen(name);
        if (!ShowTextPrompt(L"PrisonMPName", prompt)) {
            return false;
        }
        name = Narrow(prompt.text);
        return true;
    }

    bool AskYesNo(const std::string& question) override {
        return MessageBoxW(nullptr, Widen(question).c_str(), kTitle,
                           MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND | MB_TOPMOST) == IDYES;
    }

    fs::path PromptGameDir() override {
        ShowInfo("Prison Architect was not found automatically. Pick the folder that contains "
                 "Prison Architect64.exe (usually steamapps\\common\\Prison Architect).");
        fs::path chosen;
        IFileOpenDialog* dialog = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
            DWORD options = 0;
            dialog->GetOptions(&options);
            dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
            dialog->SetTitle(L"Locate Prison Architect");
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->Show(nullptr)) && SUCCEEDED(dialog->GetResult(&item))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    chosen = path;
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            dialog->Release();
        }
        return chosen;
    }

    std::vector<fs::path> GameDirCandidates() override {
        std::vector<fs::path> candidates;
        const fs::path uninstall = RegString(
            HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Steam App 233450",
            L"InstallLocation");
        if (!uninstall.empty()) {
            candidates.push_back(uninstall);
        }
        const fs::path steam = RegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
        std::vector<fs::path> libraries;
        if (!steam.empty()) {
            std::ifstream vdf(steam / "steamapps" / "libraryfolders.vdf");
            std::stringstream text;
            text << vdf.rdbuf();
            libraries = ParseSteamLibraryFolders(text.str());
        }
        std::vector<char> drives;
        const DWORD mask = GetLogicalDrives();
        for (char letter = 'C'; letter <= 'Z'; ++letter) {
            const wchar_t root[] = {static_cast<wchar_t>(letter), L':', L'\\', L'\0'};
            if ((mask & (1u << (letter - 'A'))) && GetDriveTypeW(root) == DRIVE_FIXED) {
                drives.push_back(letter);
            }
        }
        for (auto& candidate : CandidateGameDirs(steam, libraries, drives)) {
            candidates.push_back(std::move(candidate));
        }
        return candidates;
    }

    std::vector<fs::path> SteamLoginUserFiles() override {
        const fs::path steam = RegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
        if (steam.empty()) {
            return {};
        }
        return {steam / "config" / "loginusers.vdf"};
    }

    bool GameRunning() override {
        const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            return false;
        }
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        bool running = false;
        const std::wstring exe = Widen(kGameExeName);
        for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
            if (_wcsicmp(entry.szExeFile, exe.c_str()) == 0) {
                running = true;
                break;
            }
        }
        CloseHandle(snapshot);
        return running;
    }

    CloseGameResult OfferToCloseGame(const std::string& message) override {
        if (MessageBoxW(nullptr, Widen(message).c_str(), kTitle,
                        MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION | MB_SETFOREGROUND) != IDYES) {
            return CloseGameResult::Declined;
        }
        EnumWindows(CloseGameWindow, 0);
        for (int waited = 0; waited < 200 && GameRunning(); ++waited) {
            Sleep(100);
        }
        return GameRunning() ? CloseGameResult::StillRunning : CloseGameResult::Closed;
    }

    // Starts the EXE directly with the Steam app id in its environment, then
    // waits for it so the launcher outlives the session.
    bool LaunchGame(const fs::path& gameDir, const std::vector<std::string>& arguments, std::string& error) override {
        std::wstring commandLine = QuoteArgument((gameDir / kGameExeName).wstring());
        for (const auto& argument : arguments) {
            commandLine += L" " + QuoteArgument(Widen(argument));
        }
        SetEnvironmentVariableW(L"SteamAppId", Widen(kSteamAppId).c_str());
        SetEnvironmentVariableW(L"SteamGameId", Widen(kSteamAppId).c_str());
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        const std::wstring workingDir = gameDir.wstring();
        const BOOL started = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr,
                                            workingDir.c_str(), &startup, &process);
        SecureZeroMemory(commandLine.data(), commandLine.size() * sizeof(wchar_t));
        if (!started) {
            error = "Windows error " + std::to_string(GetLastError()) + ".";
            return false;
        }
        CloseHandle(process.hThread);
        WaitForSingleObject(process.hProcess, INFINITE);
        CloseHandle(process.hProcess);
        return true;
    }

    // Launchers up to 0.2.0 take the links back whenever somebody starts them,
    // by writing the command into kLinkScheme. Windows does not look there when
    // CurVer names another key, and they know nothing of that one.
    bool RegisterProtocol() override {
        const std::wstring exe = SelfPath().wstring();
        for (const std::wstring key : {kLinkClass, kLinkScheme}) {
            if (!SetRegString(HKEY_CURRENT_USER, key, nullptr, L"URL:PrisonMP") ||
                !SetRegString(HKEY_CURRENT_USER, key, L"URL Protocol", L"") ||
                !SetRegString(HKEY_CURRENT_USER, key + L"\\DefaultIcon", nullptr, L"\"" + exe + L"\",0") ||
                !SetRegString(HKEY_CURRENT_USER, key + L"\\shell\\open\\command", nullptr,
                              L"\"" + exe + L"\" \"%1\"")) {
                return false;
            }
        }
        return SetRegString(HKEY_CURRENT_USER, kLinkClass, L"Launcher", exe) &&
               SetRegString(HKEY_CURRENT_USER, kLinkClass, L"Release", Widen(prisonmp::kVersion)) &&
               SetRegString(HKEY_CURRENT_USER, kLinkScheme + std::wstring(L"\\CurVer"), nullptr, L"PrisonMP.Link");
    }

    void UnregisterProtocol() override {
        RegDeleteTreeW(HKEY_CURRENT_USER, kLinkScheme);
        RegDeleteTreeW(HKEY_CURRENT_USER, kLinkClass);
    }

    OtherLauncher LinkOwner() override {
        const fs::path owner = RegString(HKEY_CURRENT_USER, kLinkClass, L"Launcher");
        std::error_code error;
        if (RegString(HKEY_CURRENT_USER, L"Software\\Classes\\prisonmp\\CurVer", nullptr).empty() || owner.empty() ||
            !fs::is_regular_file(owner, error) || fs::equivalent(owner, SelfPath(), error)) {
            return {};
        }
        return {owner, Narrow(RegString(HKEY_CURRENT_USER, kLinkClass, L"Release").c_str())};
    }

    void OpenUrl(const std::string& url) override {
        ShellExecuteW(nullptr, L"open", Widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    fs::path DataDir() override {
        wchar_t buffer[MAX_PATH];
        const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
        const fs::path base = size > 0 && size < MAX_PATH ? fs::path(buffer) : fs::temp_directory_path();
        return base / "PrisonMP";
    }

    fs::path GameModsDir() override {
        wchar_t buffer[MAX_PATH];
        const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
        return size > 0 && size < MAX_PATH ? fs::path(buffer) / "Introversion" / "Prison Architect" / "mods"
                                           : fs::path();
    }

    fs::path BundledProxy() override {
        const fs::path dir = SelfPath().parent_path();
        std::error_code error;
        for (const auto& candidate : {dir / "proxy" / "pops_api.dll", dir / "pops_api.dll"}) {
            if (fs::is_regular_file(candidate, error)) {
                return candidate;
            }
        }
        return {};
    }
};

}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        args.push_back(Narrow(argv[i]));
    }
    LocalFree(argv);
    WindowsPlatform platform;
    return RunLauncher(platform, args);
}
