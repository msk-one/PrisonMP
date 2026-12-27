#include "ui_overlay.h"

#include "gl_layer.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

namespace prisonmp {

namespace {

constexpr UINT kRedrawMessage = WM_APP + 1;
constexpr UINT kClickMessage = WM_APP + 2;
constexpr UINT_PTR kTimerId = 1;
constexpr COLORREF kKeyColor = RGB(255, 0, 255);
constexpr uint32_t kKeyPixel = 0x00FF00FFu;
constexpr COLORREF kPanelColor = RGB(18, 20, 24);
constexpr COLORREF kTitleColor = RGB(255, 196, 64);
constexpr COLORREF kTextColor = RGB(236, 236, 236);
constexpr COLORREF kButtonColor = RGB(52, 58, 70);
constexpr COLORREF kButtonHoverColor = RGB(84, 96, 120);
constexpr COLORREF kButtonPressedColor = RGB(120, 92, 32);
constexpr COLORREF kNoticeColor = RGB(28, 32, 40);
constexpr COLORREF kNoticeBarColor = RGB(255, 196, 64);
constexpr uint32_t kPanelAlpha = 235;

struct UiState {
    UiModel* model = nullptr;
    std::mutex* lock = nullptr;
    UiOverlay::ClickFn click;
    HANDLE thread = nullptr;
    DWORD threadId = 0;
    HANDLE started = nullptr;
    HWND window = nullptr;
    HWND game = nullptr;
    HHOOK hook = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    int fontHeight = 0;
    // The last drawn layout, for hit testing (overlay thread only).
    UiLayout layout;
    bool visible = false;
    std::string hoverPanel;
    std::string hoverButton;
    std::string pressedPanel;
    std::string pressedButton;
    bool leftSwallowed = false;
    bool rightSwallowed = false;
    // What the last redraw was made from, to skip identical redraws.
    uint64_t drawnRevision = ~0ull;
    size_t drawnNotices = ~size_t{0};
    int drawnWidth = -1;
    int drawnHeight = -1;
    std::string drawnHover;
    std::string drawnPressed;
};

UiState g_ui;
std::atomic<bool> g_paused{false};
std::atomic<bool> g_hidden{false};
std::atomic<bool> g_running{false};
std::atomic<HWND> g_gameWindow{nullptr};

struct FrameState {
    std::mutex lock;
    GlLayerFrame layer;
    bool visible = false;
};
FrameState g_frame;
GlLayer g_gl;

std::wstring Widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>((std::max)(size, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

struct FindContext {
    HWND best = nullptr;
    long bestArea = 0;
};

BOOL CALLBACK FindGameWindow(HWND window, LPARAM param) {
    auto* context = reinterpret_cast<FindContext*>(param);
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    if (process != GetCurrentProcessId() || !IsWindowVisible(window) || GetWindow(window, GW_OWNER) != nullptr) {
        return TRUE;
    }
    wchar_t name[64] = {};
    GetClassNameW(window, name, 64);
    if (std::wstring(name).rfind(L"PrisonMP", 0) == 0) {
        return TRUE;
    }
    RECT client{};
    GetClientRect(window, &client);
    const long area = (client.right - client.left) * (client.bottom - client.top);
    if (area > context->bestArea) {
        context->best = window;
        context->bestArea = area;
    }
    return TRUE;
}

HWND GameWindow() {
    if (g_ui.game && IsWindow(g_ui.game)) {
        return g_ui.game;
    }
    FindContext context;
    EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&context));
    g_ui.game = context.best;
    g_gameWindow.store(g_ui.game);
    return g_ui.game;
}

bool GameFocused() {
    const HWND game = GameWindow();
    return game && GetForegroundWindow() == game && !IsIconic(game);
}

void HideFrame() {
    std::lock_guard<std::mutex> guard(g_frame.lock);
    g_frame.visible = false;
}

void EnsureFonts(int fontHeight) {
    if (fontHeight == g_ui.fontHeight && g_ui.font) {
        return;
    }
    if (g_ui.font) {
        DeleteObject(g_ui.font);
    }
    if (g_ui.boldFont) {
        DeleteObject(g_ui.boldFont);
    }
    g_ui.font = CreateFontW(-fontHeight, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_ui.boldFont = CreateFontW(-fontHeight, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_ui.fontHeight = fontHeight;
}

void Fill(HDC dc, const UiBox& box, COLORREF color) {
    RECT rect = {box.x, box.y, box.x + box.width, box.y + box.height};
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

void Text(HDC dc, const UiBox& box, const std::string& text, COLORREF color, UINT format, int inset) {
    const std::wstring wide = Widen(text);
    RECT rect = {box.x + inset, box.y, box.x + box.width - inset, box.y + box.height};
    SetTextColor(dc, color);
    DrawTextW(dc, wide.c_str(), static_cast<int>(wide.size()), &rect,
              format | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

void Redraw(bool force) {
    const HWND game = GameWindow();
    if (game == nullptr) {
        return;
    }
    if (!GameFocused()) {
        g_ui.hoverPanel.clear();
        g_ui.hoverButton.clear();
    }
    RECT client{};
    GetClientRect(game, &client);
    const int width = static_cast<int>(client.right - client.left);
    const int height = static_cast<int>(client.bottom - client.top);
    if (width <= 0 || height <= 0) {
        return;
    }
    std::vector<UiPanel> panels;
    std::vector<UiNotice> notices;
    uint64_t revision = 0;
    {
        std::lock_guard<std::mutex> guard(*g_ui.lock);
        revision = g_ui.model->Revision();
        panels = g_ui.model->Panels();
        notices = g_ui.model->Notices(GetTickCount64());
    }
    const std::string hover = g_ui.hoverPanel + "/" + g_ui.hoverButton;
    const std::string pressed = g_ui.pressedPanel + "/" + g_ui.pressedButton;
    if (!force && revision == g_ui.drawnRevision && notices.size() == g_ui.drawnNotices &&
        width == g_ui.drawnWidth && height == g_ui.drawnHeight && hover == g_ui.drawnHover &&
        pressed == g_ui.drawnPressed) {
        return;
    }
    g_ui.drawnRevision = revision;
    g_ui.drawnNotices = notices.size();
    g_ui.drawnWidth = width;
    g_ui.drawnHeight = height;
    g_ui.drawnHover = hover;
    g_ui.drawnPressed = pressed;
    if (panels.empty() && notices.empty()) {
        g_ui.visible = false;
        g_ui.layout = UiLayout{};
        HideFrame();
        return;
    }
    const int fontHeight = std::clamp(height / 54, 13, 28);
    EnsureFonts(fontHeight);

    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    HGDIOBJ oldFont = SelectObject(memory, g_ui.font);
    auto measure = [memory](const std::string& text) {
        const std::wstring wide = Widen(text);
        SIZE size{};
        GetTextExtentPoint32W(memory, wide.c_str(), static_cast<int>(wide.size()), &size);
        return static_cast<int32_t>(size.cx);
    };
    auto measureTitle = [memory, &measure](const std::string& text) {
        SelectObject(memory, g_ui.boldFont);
        const int32_t size = measure(text);
        SelectObject(memory, g_ui.font);
        return size;
    };
    g_ui.layout = LayoutUi(std::move(panels), std::move(notices), width, height, fontHeight, measure, measureTitle);
    g_ui.visible = true;
    const UiLayout& layout = g_ui.layout;

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bitmap == nullptr || bits == nullptr) {
        SelectObject(memory, oldFont);
        DeleteDC(memory);
        ReleaseDC(nullptr, screen);
        return;
    }
    HGDIOBJ oldBitmap = SelectObject(memory, bitmap);
    Fill(memory, UiBox{0, 0, width, height}, kKeyColor);
    SetBkMode(memory, TRANSPARENT);
    const int padding = layout.padding;
    for (size_t i = 0; i < layout.boxes.size(); ++i) {
        const UiPanel& panel = layout.panels[i];
        const UiPanelLayout& boxes = layout.boxes[i];
        Fill(memory, boxes.box, kPanelColor);
        if (!panel.title.empty()) {
            SelectObject(memory, g_ui.boldFont);
            Text(memory, boxes.title, panel.title, kTitleColor, DT_LEFT, 0);
            SelectObject(memory, g_ui.font);
        }
        for (size_t l = 0; l < boxes.lines.size() && l < panel.lines.size(); ++l) {
            Text(memory, boxes.lines[l], panel.lines[l], kTextColor, DT_LEFT, 0);
        }
        for (size_t b = 0; b < boxes.buttons.size() && b < panel.buttons.size(); ++b) {
            const bool isPressed = g_ui.pressedPanel == panel.resource + ":" + panel.id &&
                                   g_ui.pressedButton == panel.buttons[b].id;
            const bool isHover = g_ui.hoverPanel == panel.resource + ":" + panel.id &&
                                 g_ui.hoverButton == panel.buttons[b].id;
            Fill(memory, boxes.buttons[b],
                 isPressed ? kButtonPressedColor : (isHover ? kButtonHoverColor : kButtonColor));
            Text(memory, boxes.buttons[b], panel.buttons[b].label, kTextColor, DT_CENTER, padding / 2);
        }
    }
    for (size_t i = 0; i < layout.noticeBoxes.size(); ++i) {
        const UiBox& box = layout.noticeBoxes[i];
        Fill(memory, box, kNoticeColor);
        Fill(memory, UiBox{box.x, box.y, (std::max)(padding / 3, 2), box.height}, kNoticeBarColor);
        Text(memory, box, layout.notices[i].text, kTextColor, DT_CENTER, padding);
    }
    GdiFlush();
    {
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        const auto* source = static_cast<const uint32_t*>(bits);
        std::lock_guard<std::mutex> guard(g_frame.lock);
        g_frame.layer.pixels.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const uint32_t rgb = source[i] & 0x00FFFFFFu;
            g_frame.layer.pixels[i] = rgb == kKeyPixel ? 0u : (rgb | (kPanelAlpha << 24));
        }
        g_frame.layer.x = 0;
        g_frame.layer.y = 0;
        g_frame.layer.width = width;
        g_frame.layer.height = height;
        ++g_frame.layer.serial;
        g_frame.visible = true;
    }
    SelectObject(memory, oldBitmap);
    SelectObject(memory, oldFont);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
}

bool CursorHit(UiHit& hit) {
    POINT point{};
    if (!GetCursorPos(&point) || !ScreenToClient(g_ui.game, &point)) {
        return false;
    }
    return HitTestUi(g_ui.layout, point.x, point.y, hit);
}

LRESULT CALLBACK MouseHook(int code, WPARAM message, LPARAM param) {
    if (code != HC_ACTION || g_paused.load() || g_hidden.load() || !g_ui.visible || !GameFocused()) {
        g_ui.leftSwallowed = false;
        g_ui.rightSwallowed = false;
        return CallNextHookEx(nullptr, code, message, param);
    }
    UiHit hit;
    const bool onPanel = CursorHit(hit);
    const std::string panelKey = onPanel ? hit.resource + ":" + hit.panel : std::string();
    switch (message) {
    case WM_MOUSEMOVE: {
        const std::string button = onPanel ? hit.button : std::string();
        if (panelKey != g_ui.hoverPanel || button != g_ui.hoverButton) {
            g_ui.hoverPanel = panelKey;
            g_ui.hoverButton = button;
            PostMessageW(g_ui.window, kRedrawMessage, 0, 0);
        }
        break;
    }
    case WM_LBUTTONDOWN:
        if (onPanel) {
            g_ui.leftSwallowed = true;
            g_ui.pressedPanel = panelKey;
            g_ui.pressedButton = hit.button;
            PostMessageW(g_ui.window, kRedrawMessage, 0, 0);
            return 1;
        }
        break;
    case WM_LBUTTONUP:
        if (g_ui.leftSwallowed) {
            g_ui.leftSwallowed = false;
            const bool clicked = onPanel && !hit.button.empty() && panelKey == g_ui.pressedPanel &&
                                 hit.button == g_ui.pressedButton;
            g_ui.pressedPanel.clear();
            g_ui.pressedButton.clear();
            PostMessageW(g_ui.window, kRedrawMessage, 0, 0);
            if (clicked && g_ui.click) {
                g_ui.click(hit);
            }
            return 1;
        }
        break;
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
        if (onPanel) {
            g_ui.rightSwallowed = true;
            return 1;
        }
        break;
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
        if (g_ui.rightSwallowed) {
            g_ui.rightSwallowed = false;
            return 1;
        }
        break;
    case WM_MOUSEWHEEL:
        if (onPanel) {
            return 1;
        }
        break;
    default:
        break;
    }
    return CallNextHookEx(nullptr, code, message, param);
}

LRESULT CALLBACK UiProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_TIMER:
        Redraw(false);
        return 0;
    case kRedrawMessage:
        Redraw(false);
        return 0;
    case kClickMessage: {
        UiHit hit;
        if (g_ui.visible && HitTestUi(g_ui.layout, static_cast<int32_t>(wParam), static_cast<int32_t>(lParam), hit) &&
            !hit.button.empty() && g_ui.click) {
            g_ui.click(hit);
        }
        return 0;
    }
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

DWORD WINAPI UiThread(void*) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = UiProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = L"PrisonMPUiOverlay";
    RegisterClassW(&windowClass);
    g_ui.window = CreateWindowExW(0, windowClass.lpszClassName, L"PrisonMP UI", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                  instance, nullptr);
    if (g_ui.window) {
        g_ui.hook = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, instance, 0);
        SetTimer(g_ui.window, kTimerId, 100, nullptr);
    }
    SetEvent(g_ui.started);
    if (!g_ui.window) {
        return 1;
    }
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (g_ui.hook) {
        UnhookWindowsHookEx(g_ui.hook);
        g_ui.hook = nullptr;
    }
    KillTimer(g_ui.window, kTimerId);
    DestroyWindow(g_ui.window);
    g_ui.window = nullptr;
    for (HFONT* font : {&g_ui.font, &g_ui.boldFont}) {
        if (*font) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
    return 0;
}

} // namespace

bool UiOverlay::Start(UiModel& model, std::mutex& lock, ClickFn click) {
    if (g_running.exchange(true)) {
        return true;
    }
    g_ui.model = &model;
    g_ui.lock = &lock;
    g_ui.click = std::move(click);
    g_ui.started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_ui.thread = CreateThread(nullptr, 0, UiThread, nullptr, 0, &g_ui.threadId);
    if (!g_ui.thread) {
        g_running = false;
        return false;
    }
    WaitForSingleObject(g_ui.started, 2000);
    CloseHandle(g_ui.started);
    g_ui.started = nullptr;
    return g_ui.window != nullptr;
}

void UiOverlay::Invalidate() {
    if (g_running.load() && g_ui.window) {
        PostMessageW(g_ui.window, kRedrawMessage, 0, 0);
    }
}

void UiOverlay::ClickAt(int x, int y) {
    if (g_running.load() && g_ui.window) {
        PostMessageW(g_ui.window, kClickMessage, static_cast<WPARAM>(x), static_cast<LPARAM>(y));
    }
}

void UiOverlay::SetPaused(bool paused) {
    g_paused = paused;
}

void UiOverlay::SetHidden(bool hidden) {
    g_hidden = hidden;
}

void UiOverlay::CloseGame() {
    if (const HWND game = g_gameWindow.load()) {
        PostMessageW(game, WM_CLOSE, 0, 0);
    }
}

void UiOverlay::Stop() {
    if (!g_running.exchange(false)) {
        return;
    }
    PostThreadMessageW(g_ui.threadId, WM_QUIT, 0, 0);
    WaitForSingleObject(g_ui.thread, 2000);
    CloseHandle(g_ui.thread);
    g_ui.thread = nullptr;
}

void UiOverlay::DrawInFrame(void* deviceContext) {
    if (!g_running.load() || g_hidden.load()) {
        return;
    }
    const HWND game = g_gameWindow.load();
    if (game == nullptr || WindowFromDC(static_cast<HDC>(deviceContext)) != game) {
        return;
    }
    std::lock_guard<std::mutex> guard(g_frame.lock);
    if (!g_frame.visible || g_frame.layer.pixels.empty()) {
        return;
    }
    RECT client{};
    GetClientRect(game, &client);
    DrawGlLayer(g_gl, g_frame.layer, static_cast<int>(client.right - client.left),
                static_cast<int>(client.bottom - client.top));
}

} // namespace prisonmp
