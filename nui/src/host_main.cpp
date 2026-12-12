// prisonmp_nui.exe: the NUI host. Runs Chromium (CEF) offscreen for the game
// proxy in pops_api.dll, which starts it with a named pipe, a file mapping
// and the folder holding each resource's UI files. One browser shows a root
// page with one iframe per resource (https://nui-<resource>/<ui_page>); its
// frames go into the mapping, and the pipe carries control and input in and
// callbacks and console lines out. The host exits when the pipe closes.

#include <windows.h>

#include "include/base/cef_callback.h"
#include "include/cef_app.h"
#include "include/cef_browser.h"
#include "include/cef_client.h"
#include "include/cef_command_line.h"
#include "include/cef_parser.h"
#include "include/cef_resource_handler.h"
#include "include/cef_scheme.h"
#include "include/cef_task.h"
#include "include/wrapper/cef_closure_task.h"
#include "include/wrapper/cef_helpers.h"

#include "nui_shared.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using prisonmp::kNuiBufferBytes;
using prisonmp::kNuiFrameMagic;
using prisonmp::kNuiFrameVersion;
using prisonmp::kNuiHeaderBytes;
using prisonmp::kNuiMappingBytes;
using prisonmp::kNuiMaxHeight;
using prisonmp::kNuiMaxLineBytes;
using prisonmp::kNuiMaxWidth;
using prisonmp::NuiFrameHeader;

constexpr int kCallbackTimeoutMs = 10000;
constexpr char kRootHost[] = "nui-root";

constexpr char kRootPage[] = R"html(<!doctype html>
<html><head><meta charset="utf-8"><style>
html,body{margin:0;width:100%;height:100%;overflow:hidden;background:transparent}
iframe{position:absolute;left:0;top:0;width:100%;height:100%;border:0;background:transparent;pointer-events:none;z-index:1}
iframe.focus{pointer-events:auto;z-index:2}
</style></head><body><script>
const frames = {};
window.pmp = {
  open(name, url) {
    pmp.close(name);
    const el = document.createElement('iframe');
    const entry = {el, ready: false, queue: []};
    el.name = name;
    el.addEventListener('load', () => {
      entry.ready = true;
      for (const data of entry.queue) el.contentWindow.postMessage(data, '*');
      entry.queue = [];
    });
    el.src = url;
    frames[name] = entry;
    document.body.appendChild(el);
  },
  close(name) {
    const entry = frames[name];
    if (entry) { entry.el.remove(); delete frames[name]; }
  },
  msg(name, data) {
    const entry = frames[name];
    if (!entry) return;
    if (entry.ready) entry.el.contentWindow.postMessage(data, '*'); else entry.queue.push(data);
  },
  focus(name, on) {
    const entry = frames[name];
    if (!entry) return;
    entry.el.classList.toggle('focus', on);
    if (on) entry.el.focus();
  },
};
</script></body></html>)html";

struct HostState {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    std::mutex writeLock;
    HANDLE mapping = nullptr;
    uint8_t* view = nullptr;
    std::wstring root;
    int width = 1280;
    int height = 720;
    double scale = 1.0;
    CefRefPtr<CefBrowser> browser;
    bool rootReady = false;
    bool quitting = false;
    std::vector<std::string> pendingScripts;
    std::set<std::string> focused;
    std::vector<uint32_t> viewPixels;
    int viewWidth = 0;
    int viewHeight = 0;
    std::vector<uint32_t> popupPixels;
    CefRect popupRect;
    bool popupShown = false;
};

HostState g;

void Send(std::string line) {
    for (char& c : line) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    if (line.size() > kNuiMaxLineBytes - 1) {
        return;
    }
    line.push_back('\n');
    std::lock_guard<std::mutex> lock(g.writeLock);
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD written = 0;
    if (WriteFile(g.pipe, line.data(), static_cast<DWORD>(line.size()), nullptr, &overlapped) ||
        GetLastError() == ERROR_IO_PENDING) {
        GetOverlappedResult(g.pipe, &overlapped, &written, TRUE);
    }
    CloseHandle(overlapped.hEvent);
}

bool IsName(const std::string& text) {
    return !text.empty() && text.size() <= 64 && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

bool IsCallbackName(const std::string& text) {
    return !text.empty() && text.size() <= 64 && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
               c == '.' || c == ':';
    });
}

bool IsFilePath(const std::string& text) {
    if (text.empty() || text.size() > 128) {
        return false;
    }
    size_t start = 0;
    while (true) {
        const size_t slash = text.find('/', start);
        const std::string segment = text.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (segment.empty() || segment[0] == '.' ||
            !std::all_of(segment.begin(), segment.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                       c == '-' || c == '.';
            })) {
            return false;
        }
        if (slash == std::string::npos) {
            return true;
        }
        start = slash + 1;
    }
}

std::wstring Widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

// --- Frames -----------------------------------------------------------------

void Publish() {
    if (g.view == nullptr || g.viewWidth <= 0 || g.viewHeight <= 0) {
        return;
    }
    auto* header = reinterpret_cast<NuiFrameHeader*>(g.view);
    const long back = 1 - header->front;
    auto* target = reinterpret_cast<uint32_t*>(g.view + kNuiHeaderBytes + static_cast<size_t>(back) * kNuiBufferBytes);
    const int width = g.viewWidth;
    const int height = g.viewHeight;
    std::memcpy(target, g.viewPixels.data(), static_cast<size_t>(width) * height * 4);
    if (g.popupShown && !g.popupPixels.empty()) {
        const CefRect& rect = g.popupRect;
        for (int y = 0; y < rect.height; ++y) {
            const int ty = rect.y + y;
            if (ty < 0 || ty >= height) {
                continue;
            }
            for (int x = 0; x < rect.width; ++x) {
                const int tx = rect.x + x;
                if (tx >= 0 && tx < width) {
                    target[static_cast<size_t>(ty) * width + tx] = g.popupPixels[static_cast<size_t>(y) * rect.width + x];
                }
            }
        }
    }
    header->width[back] = static_cast<uint32_t>(width);
    header->height[back] = static_cast<uint32_t>(height);
    InterlockedExchange(&header->front, back);
    InterlockedIncrement64(&header->serial);
}

// --- Resource handlers ------------------------------------------------------

class BytesHandler : public CefResourceHandler {
public:
    BytesHandler(int status, std::string mime, std::string body, CefResponse::HeaderMap headers = {})
        : status_(status), mime_(std::move(mime)), body_(std::move(body)), headers_(std::move(headers)) {}

    bool Open(CefRefPtr<CefRequest>, bool& handle_request, CefRefPtr<CefCallback>) override {
        handle_request = true;
        return true;
    }

    void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& response_length, CefString&) override {
        response->SetStatus(status_);
        response->SetMimeType(mime_);
        response->SetHeaderMap(headers_);
        response_length = static_cast<int64_t>(body_.size());
    }

    bool Read(void* data_out, int bytes_to_read, int& bytes_read, CefRefPtr<CefResourceReadCallback>) override {
        const size_t left = body_.size() - offset_;
        bytes_read = static_cast<int>((std::min)(left, static_cast<size_t>(bytes_to_read)));
        if (bytes_read <= 0) {
            bytes_read = 0;
            return false;
        }
        std::memcpy(data_out, body_.data() + offset_, static_cast<size_t>(bytes_read));
        offset_ += static_cast<size_t>(bytes_read);
        return true;
    }

    void Cancel() override {}

private:
    int status_;
    std::string mime_;
    std::string body_;
    CefResponse::HeaderMap headers_;
    size_t offset_ = 0;
    IMPLEMENT_REFCOUNTING(BytesHandler);
};

CefResponse::HeaderMap CorsHeaders() {
    CefResponse::HeaderMap headers;
    headers.insert({"Access-Control-Allow-Origin", "*"});
    headers.insert({"Access-Control-Allow-Methods", "GET, POST, OPTIONS"});
    headers.insert({"Access-Control-Allow-Headers", "*"});
    headers.insert({"Cache-Control", "no-store"});
    return headers;
}

CefRefPtr<CefResourceHandler> NotFound() {
    return new BytesHandler(404, "text/plain", "not found", CorsHeaders());
}

std::string UrlPath(CefRefPtr<CefRequest> request) {
    CefURLParts parts;
    if (!CefParseURL(request->GetURL(), parts)) {
        return {};
    }
    std::string path = CefString(&parts.path).ToString();
    return path.empty() ? path : path.substr(1);
}

// https://nui-<resource>/<path>: the resource's own files. HTML pages get
// GetParentResourceName().
class FileFactory : public CefSchemeHandlerFactory {
public:
    explicit FileFactory(std::string resource) : resource_(std::move(resource)) {}

    CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString&,
                                         CefRefPtr<CefRequest> request) override {
        const std::string path = UrlPath(request);
        if (!IsFilePath(path)) {
            return NotFound();
        }
        std::wstring file = g.root + L"\\" + Widen(resource_) + L"\\" + Widen(path);
        std::replace(file.begin(), file.end(), L'/', L'\\');
        HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            return NotFound();
        }
        LARGE_INTEGER size{};
        std::string body;
        if (GetFileSizeEx(handle, &size) && size.QuadPart <= 8 * 1024 * 1024) {
            body.resize(static_cast<size_t>(size.QuadPart));
            DWORD read = 0;
            if (!body.empty() && (!ReadFile(handle, body.data(), static_cast<DWORD>(body.size()), &read, nullptr) ||
                                  read != body.size())) {
                body.clear();
            }
        }
        CloseHandle(handle);
        const size_t dot = path.rfind('.');
        std::string mime = dot == std::string::npos ? std::string() : CefGetMimeType(path.substr(dot + 1)).ToString();
        if (mime.empty()) {
            mime = "application/octet-stream";
        }
        if (mime == "text/html") {
            const std::string script =
                "<script>window.GetParentResourceName=function(){return \"" + resource_ + "\"};</script>";
            std::string lower = body;
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
            const size_t head = lower.find("<head");
            const size_t close = head == std::string::npos ? std::string::npos : lower.find('>', head);
            body.insert(close == std::string::npos ? 0 : close + 1, script);
        }
        CefResponse::HeaderMap headers;
        headers.insert({"Cache-Control", "no-store"});
        return new BytesHandler(200, mime, std::move(body), headers);
    }

private:
    std::string resource_;
    IMPLEMENT_REFCOUNTING(FileFactory);
};

class CallbackHandler;
std::mutex g_callbackLock;
std::map<long long, CefRefPtr<CallbackHandler>> g_callbacks;
std::atomic<long long> g_nextCallback{1};

// https://<resource>/<name>: a page's callback to the resource's client
// script. The answer comes back over the pipe as "reply <id> <status> <json>".
class CallbackHandler : public CefResourceHandler {
public:
    CallbackHandler(std::string resource, std::string name) : resource_(std::move(resource)), name_(std::move(name)) {}

    bool Open(CefRefPtr<CefRequest> request, bool& handle_request, CefRefPtr<CefCallback> callback) override {
        if (request->GetMethod().ToString() == "OPTIONS") {
            status_ = 204;
            handle_request = true;
            return true;
        }
        std::string body;
        if (CefRefPtr<CefPostData> post = request->GetPostData()) {
            CefPostData::ElementVector elements;
            post->GetElements(elements);
            for (const auto& element : elements) {
                if (element->GetType() == PDE_TYPE_BYTES && element->GetBytesCount() <= kNuiMaxLineBytes - 256) {
                    std::string bytes(element->GetBytesCount(), '\0');
                    element->GetBytes(bytes.size(), bytes.data());
                    body += bytes;
                }
            }
        }
        if (body.empty()) {
            body = "{}";
        }
        id_ = g_nextCallback++;
        {
            std::lock_guard<std::mutex> lock(g_callbackLock);
            pending_ = callback;
            g_callbacks[id_] = this;
        }
        handle_request = false;
        Send("cb " + std::to_string(id_) + " " + resource_ + " " + name_ + " " + body);
        const long long id = id_;
        CefPostDelayedTask(TID_IO, base::BindOnce([](long long expired) { Answer(expired, 504, "{}"); }, id),
                           kCallbackTimeoutMs);
        return true;
    }

    static void Answer(long long id, int status, const std::string& body) {
        CefRefPtr<CallbackHandler> handler;
        CefRefPtr<CefCallback> callback;
        {
            std::lock_guard<std::mutex> lock(g_callbackLock);
            const auto it = g_callbacks.find(id);
            if (it == g_callbacks.end()) {
                return;
            }
            handler = it->second;
            g_callbacks.erase(it);
            handler->status_ = status;
            handler->body_ = body;
            callback = handler->pending_;
            handler->pending_ = nullptr;
        }
        if (callback) {
            callback->Continue();
        }
    }

    void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& response_length, CefString&) override {
        response->SetStatus(status_);
        response->SetMimeType("application/json");
        response->SetHeaderMap(CorsHeaders());
        response_length = static_cast<int64_t>(body_.size());
    }

    bool Read(void* data_out, int bytes_to_read, int& bytes_read, CefRefPtr<CefResourceReadCallback>) override {
        const size_t left = body_.size() - offset_;
        bytes_read = static_cast<int>((std::min)(left, static_cast<size_t>(bytes_to_read)));
        if (bytes_read <= 0) {
            bytes_read = 0;
            return false;
        }
        std::memcpy(data_out, body_.data() + offset_, static_cast<size_t>(bytes_read));
        offset_ += static_cast<size_t>(bytes_read);
        return true;
    }

    void Cancel() override {
        std::lock_guard<std::mutex> lock(g_callbackLock);
        g_callbacks.erase(id_);
        pending_ = nullptr;
    }

private:
    std::string resource_;
    std::string name_;
    long long id_ = 0;
    int status_ = 200;
    std::string body_;
    size_t offset_ = 0;
    CefRefPtr<CefCallback> pending_;
    IMPLEMENT_REFCOUNTING(CallbackHandler);
};

class CallbackFactory : public CefSchemeHandlerFactory {
public:
    explicit CallbackFactory(std::string resource) : resource_(std::move(resource)) {}

    CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString&,
                                         CefRefPtr<CefRequest> request) override {
        const std::string name = UrlPath(request);
        if (!IsCallbackName(name)) {
            return NotFound();
        }
        return new CallbackHandler(resource_, name);
    }

private:
    std::string resource_;
    IMPLEMENT_REFCOUNTING(CallbackFactory);
};

class RootFactory : public CefSchemeHandlerFactory {
public:
    CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString&,
                                         CefRefPtr<CefRequest> request) override {
        if (!UrlPath(request).empty()) {
            return NotFound();
        }
        return new BytesHandler(200, "text/html", kRootPage);
    }

private:
    IMPLEMENT_REFCOUNTING(RootFactory);
};

// --- Browser ----------------------------------------------------------------

void RunScript(const std::string& script) {
    if (!g.browser || !g.rootReady) {
        g.pendingScripts.push_back(script);
        return;
    }
    CefRefPtr<CefFrame> frame = g.browser->GetMainFrame();
    frame->ExecuteJavaScript(script, frame->GetURL(), 0);
}

void Quit() {
    if (g.quitting) {
        return;
    }
    g.quitting = true;
    if (g.browser) {
        g.browser->GetHost()->CloseBrowser(true);
    } else {
        CefQuitMessageLoop();
    }
}

class Client : public CefClient,
               public CefRenderHandler,
               public CefLifeSpanHandler,
               public CefDisplayHandler,
               public CefLoadHandler,
               public CefContextMenuHandler,
               public CefRequestHandler {
public:
    CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
    CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
    CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
    CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
    CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }

    // The view in CSS pixels; Chromium paints it at the window's scale, so
    // frames come out at the game's client size.
    void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override {
        rect = CefRect(0, 0, (std::max)(1, static_cast<int>(g.width / g.scale)),
                       (std::max)(1, static_cast<int>(g.height / g.scale)));
    }

    bool GetScreenInfo(CefRefPtr<CefBrowser> browser, CefScreenInfo& info) override {
        CefRect rect;
        GetViewRect(browser, rect);
        info.device_scale_factor = static_cast<float>(g.scale);
        info.rect = rect;
        info.available_rect = rect;
        return true;
    }

    void OnPaint(CefRefPtr<CefBrowser>, CefRenderHandler::PaintElementType type, const RectList&, const void* buffer, int width,
                 int height) override {
        if (width <= 0 || height <= 0 || width > static_cast<int>(kNuiMaxWidth) ||
            height > static_cast<int>(kNuiMaxHeight)) {
            return;
        }
        const auto* pixels = static_cast<const uint32_t*>(buffer);
        const size_t count = static_cast<size_t>(width) * height;
        if (type == PET_POPUP) {
            g.popupPixels.assign(pixels, pixels + count);
            g.popupRect.width = width;
            g.popupRect.height = height;
        } else {
            g.viewPixels.assign(pixels, pixels + count);
            g.viewWidth = width;
            g.viewHeight = height;
        }
        Publish();
    }

    void OnPopupShow(CefRefPtr<CefBrowser>, bool show) override {
        g.popupShown = show;
        if (!show) {
            g.popupPixels.clear();
            Publish();
        }
    }

    void OnPopupSize(CefRefPtr<CefBrowser>, const CefRect& rect) override {
        g.popupRect = rect;
    }

    bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString&, const CefString&,
                       CefLifeSpanHandler::WindowOpenDisposition, bool, const CefPopupFeatures&, CefWindowInfo&, CefRefPtr<CefClient>&,
                       CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) override {
        return true;
    }

    void OnAfterCreated(CefRefPtr<CefBrowser> browser) override {
        g.browser = browser;
        Send("ready");
    }

    void OnBeforeClose(CefRefPtr<CefBrowser>) override {
        g.browser = nullptr;
        CefQuitMessageLoop();
    }

    void OnLoadEnd(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int) override {
        if (!frame->IsMain() || g.rootReady) {
            return;
        }
        g.rootReady = true;
        std::vector<std::string> scripts;
        scripts.swap(g.pendingScripts);
        for (const std::string& script : scripts) {
            RunScript(script);
        }
    }

    bool OnConsoleMessage(CefRefPtr<CefBrowser>, cef_log_severity_t level, const CefString& message,
                          const CefString& source, int line) override {
        Send("console " + std::to_string(static_cast<int>(level)) + " " + source.ToString() + ":" +
             std::to_string(line) + " " + message.ToString().substr(0, 1000));
        return true;
    }

    void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams>,
                             CefRefPtr<CefMenuModel> model) override {
        model->Clear();
    }

    void OnRenderProcessTerminated(CefRefPtr<CefBrowser>, CefRequestHandler::TerminationStatus status, int error_code,
                                   const CefString&) override {
        Send("console 4 host:0 render process ended status=" + std::to_string(static_cast<int>(status)) +
             " code=" + std::to_string(error_code));
    }

private:
    IMPLEMENT_REFCOUNTING(Client);
};

CefRefPtr<Client> g_client;

class App : public CefApp, public CefBrowserProcessHandler {
public:
    CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }

    void OnBeforeCommandLineProcessing(const CefString& process_type, CefRefPtr<CefCommandLine> line) override {
        if (!process_type.empty()) {
            return;
        }
        line->AppendSwitchWithValue("autoplay-policy", "no-user-gesture-required");
        line->AppendSwitch("disable-extensions");
        line->AppendSwitch("disable-component-update");
        line->AppendSwitch("disable-background-networking");
        // Every page comes from the server the game joined, so one renderer
        // holds them all, and the GPU and network services run inside this
        // process: 3 processes and about 150 MB private instead of 8 and 410.
        line->AppendSwitchWithValue("renderer-process-limit", "1");
        line->AppendSwitch("disable-site-isolation-trials");
        line->AppendSwitchWithValue("disable-features", "SpareRendererForSitePerProcess,IsolateOrigins,site-per-process,"
                                                         "OptimizationGuideOnDeviceModel,OptimizationHints,MediaRouter");
        line->AppendSwitchWithValue("enable-features", "NetworkServiceInProcess2");
        line->AppendSwitch("in-process-gpu");
        // Frames are read back to memory for the game either way, so software
        // compositing costs about the same CPU and saves the GPU process's
        // memory. PRISONMP_NUI_GPU=1 turns the GPU on (never under Wine).
        const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
        wchar_t gpu[8] = {};
        const bool gpuOn = GetEnvironmentVariableW(L"PRISONMP_NUI_GPU", gpu, 8) > 0 && gpu[0] == L'1';
        if (wine || !gpuOn) {
            line->AppendSwitch("disable-gpu");
            line->AppendSwitch("disable-gpu-compositing");
        }
    }

    void OnContextInitialized() override {
        CefRegisterSchemeHandlerFactory("https", kRootHost, new RootFactory());
        g_client = new Client();
        CefWindowInfo window;
        window.SetAsWindowless(nullptr);
        CefBrowserSettings settings;
        settings.windowless_frame_rate = 60;
        settings.background_color = CefColorSetARGB(0, 0, 0, 0);
        CefBrowserHost::CreateBrowser(window, g_client, std::string("https://") + kRootHost + "/", settings, nullptr,
                                      nullptr);
    }

private:
    IMPLEMENT_REFCOUNTING(App);
};

// --- Commands from the game -------------------------------------------------

std::vector<std::string> Words(const std::string& line, size_t count, std::string& rest) {
    std::vector<std::string> words;
    size_t start = 0;
    while (words.size() < count && start <= line.size()) {
        const size_t space = line.find(' ', start);
        words.push_back(line.substr(start, space == std::string::npos ? std::string::npos : space - start));
        if (space == std::string::npos) {
            start = line.size() + 1;
            break;
        }
        start = space + 1;
    }
    rest = start <= line.size() ? line.substr(start) : std::string();
    return words;
}

int Int(const std::string& text) {
    return std::atoi(text.c_str());
}

void UpdateFocus() {
    if (g.browser) {
        g.browser->GetHost()->SetFocus(!g.focused.empty());
    }
}

void MouseEvent(CefMouseEvent& event, const std::string& x, const std::string& y, const std::string& mods) {
    event.x = Int(x);
    event.y = Int(y);
    event.modifiers = static_cast<uint32_t>(Int(mods));
}

void HandleLine(const std::string& line) {
    std::string rest;
    const std::vector<std::string> head = Words(line, 1, rest);
    const std::string& verb = head.empty() ? std::string() : head[0];
    std::string tail;
    if (verb == "quit") {
        Quit();
    } else if (verb == "open") {
        const auto w = Words(rest, 2, tail);
        if (w.size() == 2 && IsName(w[0]) && IsFilePath(w[1])) {
            CefRegisterSchemeHandlerFactory("https", "nui-" + w[0], new FileFactory(w[0]));
            CefRegisterSchemeHandlerFactory("https", w[0], new CallbackFactory(w[0]));
            RunScript("pmp.open(\"" + w[0] + "\",\"https://nui-" + w[0] + "/" + w[1] + "\")");
        }
    } else if (verb == "close") {
        if (IsName(rest)) {
            RunScript("pmp.close(\"" + rest + "\")");
            g.focused.erase(rest);
            UpdateFocus();
        }
    } else if (verb == "msg") {
        const auto w = Words(rest, 1, tail);
        if (w.size() == 1 && IsName(w[0]) && !tail.empty()) {
            RunScript("pmp.msg(\"" + w[0] + "\"," + tail + ")");
        }
    } else if (verb == "focus") {
        const auto w = Words(rest, 2, tail);
        if (w.size() == 2 && IsName(w[0])) {
            const bool on = w[1] == "1";
            if (on) {
                g.focused.insert(w[0]);
            } else {
                g.focused.erase(w[0]);
            }
            RunScript("pmp.focus(\"" + w[0] + "\"," + (on ? "true" : "false") + ")");
            UpdateFocus();
        }
    } else if (verb == "size") {
        const auto w = Words(rest, 3, tail);
        if (w.size() >= 2) {
            g.width = (std::max)(1, (std::min)(Int(w[0]), static_cast<int>(kNuiMaxWidth)));
            g.height = (std::max)(1, (std::min)(Int(w[1]), static_cast<int>(kNuiMaxHeight)));
            g.scale = w.size() == 3 ? (std::max)(100, (std::min)(Int(w[2]), 400)) / 100.0 : 1.0;
            if (g.browser) {
                g.browser->GetHost()->NotifyScreenInfoChanged();
                g.browser->GetHost()->WasResized();
            }
        }
    } else if (verb == "reply") {
        const auto w = Words(rest, 2, tail);
        if (w.size() == 2) {
            const long long id = std::atoll(w[0].c_str());
            const int status = Int(w[1]);
            CefPostTask(TID_IO, base::BindOnce(&CallbackHandler::Answer, id, status, tail.empty() ? "{}" : tail));
        }
    } else if (!g.browser) {
        return;
    } else if (verb == "move") {
        const auto w = Words(rest, 3, tail);
        if (w.size() == 3) {
            CefMouseEvent event;
            MouseEvent(event, w[0], w[1], w[2]);
            g.browser->GetHost()->SendMouseMoveEvent(event, false);
        }
    } else if (verb == "leave") {
        CefMouseEvent event;
        g.browser->GetHost()->SendMouseMoveEvent(event, true);
    } else if (verb == "down" || verb == "up") {
        const auto w = Words(rest, 5, tail);
        if (w.size() == 5) {
            CefMouseEvent event;
            MouseEvent(event, w[1], w[2], w[4]);
            const cef_mouse_button_type_t button = w[0] == "r" ? MBT_RIGHT : w[0] == "m" ? MBT_MIDDLE : MBT_LEFT;
            g.browser->GetHost()->SendMouseClickEvent(event, button, verb == "up", (std::max)(1, Int(w[3])));
        }
    } else if (verb == "wheel") {
        const auto w = Words(rest, 5, tail);
        if (w.size() == 5) {
            CefMouseEvent event;
            MouseEvent(event, w[2], w[3], w[4]);
            g.browser->GetHost()->SendMouseWheelEvent(event, Int(w[0]), Int(w[1]));
        }
    } else if (verb == "key") {
        const auto w = Words(rest, 4, tail);
        if (w.size() == 4) {
            CefKeyEvent event;
            event.modifiers = static_cast<uint32_t>(Int(w[3]));
            event.windows_key_code = Int(w[1]);
            event.native_key_code = Int(w[2]);
            if (w[0] == "char") {
                event.type = KEYEVENT_CHAR;
                event.character = static_cast<char16_t>(Int(w[1]));
                event.unmodified_character = event.character;
            } else {
                event.type = w[0] == "down" ? KEYEVENT_RAWKEYDOWN : KEYEVENT_KEYUP;
            }
            g.browser->GetHost()->SendKeyEvent(event);
        }
    }
}

void ReadPipe() {
    std::string buffer;
    char chunk[16384];
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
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
            std::string line = buffer.substr(0, newline);
            buffer.erase(0, newline + 1);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            CefPostTask(TID_UI, base::BindOnce(&HandleLine, std::move(line)));
        }
        if (buffer.size() > kNuiMaxLineBytes) {
            break;
        }
    }
    CloseHandle(overlapped.hEvent);
    CefPostTask(TID_UI, base::BindOnce(&Quit));
}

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

std::wstring LocalAppData(const wchar_t* tail) {
    wchar_t base[MAX_PATH] = {};
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (size == 0 || size >= MAX_PATH) {
        return {};
    }
    std::wstring path = std::wstring(base) + L"\\PrisonMP";
    CreateDirectoryW(path.c_str(), nullptr);
    path += tail;
    return path;
}

} // namespace

int APIENTRY wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int) {
    CefMainArgs args(instance);
    CefRefPtr<App> app = new App();
    const int code = CefExecuteProcess(args, app, nullptr);
    if (code >= 0) {
        return code;
    }
    CefRefPtr<CefCommandLine> line = CefCommandLine::CreateCommandLine();
    line->InitFromString(GetCommandLineW());
    const std::wstring pipeName = line->GetSwitchValue("prisonmp-pipe").ToWString();
    const std::wstring mappingName = line->GetSwitchValue("prisonmp-shm").ToWString();
    g.root = line->GetSwitchValue("prisonmp-root").ToWString();
    if (pipeName.empty() || mappingName.empty() || g.root.empty()) {
        return 2;
    }
    g.pipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED,
                         nullptr);
    if (g.pipe == INVALID_HANDLE_VALUE) {
        return 3;
    }
    g.mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mappingName.c_str());
    if (g.mapping != nullptr) {
        g.view = static_cast<uint8_t*>(MapViewOfFile(g.mapping, FILE_MAP_ALL_ACCESS, 0, 0, kNuiMappingBytes));
    }
    auto* header = reinterpret_cast<NuiFrameHeader*>(g.view);
    if (header == nullptr || header->magic != kNuiFrameMagic || header->version != kNuiFrameVersion) {
        return 4;
    }

    CefSettings settings;
    settings.no_sandbox = true;
    settings.windowless_rendering_enabled = true;
    settings.background_color = CefColorSetARGB(0, 0, 0, 0);
    settings.log_severity = LOGSEVERITY_WARNING;
    // Each host gets its own profile folder: Chromium locks a profile, and two
    // games on one machine each run a host.
    const std::wstring cache = LocalAppData(L"\\nui-cache");
    CreateDirectoryW(cache.c_str(), nullptr);
    RemoveStaleFolders(cache);
    const std::wstring profile = cache + L"\\" + std::to_wstring(GetCurrentProcessId());
    CefString(&settings.root_cache_path) = profile;
    CefString(&settings.log_file) =
        LocalAppData(L"\\logs\\nui-host-") + std::to_wstring(GetCurrentProcessId()) + L".log";
    if (!CefInitialize(args, settings, app, nullptr)) {
        Send("console 4 host:0 CefInitialize failed");
        return 5;
    }
    std::thread reader(ReadPipe);
    reader.detach();
    CefRunMessageLoop();
    g_client = nullptr;
    CefShutdown();
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(profile), ec);
    return 0;
}
