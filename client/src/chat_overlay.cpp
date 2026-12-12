#include "chat_overlay.h"

#include "gl_layer.h"

#include <windows.h>

#include <GL/gl.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

namespace prisonmp {

namespace {

constexpr UINT kRedrawMessage = WM_APP + 1;
constexpr UINT_PTR kTimerId = 1;
constexpr COLORREF kKeyColor = RGB(255, 0, 255);
constexpr COLORREF kPanelColor = RGB(18, 20, 24);
constexpr COLORREF kTextColor = RGB(236, 236, 236);
constexpr COLORREF kNoticeColor = RGB(170, 176, 186);
constexpr COLORREF kServerColor = RGB(255, 196, 64);
constexpr COLORREF kSpeakerColors[] = {RGB(110, 190, 255), RGB(255, 140, 120), RGB(130, 220, 140), RGB(230, 170, 255),
                                       RGB(255, 215, 110), RGB(120, 225, 220), RGB(255, 160, 200), RGB(200, 200, 120)};

struct OverlayState {
    ChatModel* model = nullptr;
    std::mutex* lock = nullptr;
    ChatOverlay::SendFn send;
    HANDLE thread = nullptr;
    DWORD threadId = 0;
    HWND window = nullptr;
    HWND game = nullptr;
    HHOOK hook = nullptr;
    HFONT font = nullptr;
    int fontHeight = 0;
    bool capsLock = false;
    uint64_t drawnRevision = ~0ull;
    size_t drawnCount = ~size_t{0};
    bool shown = false;
    // Whether the last redraw showed anything, and through which path.
    bool presented = false;
    bool presentedInFrame = false;
    HANDLE started = nullptr;
};

OverlayState g_state;
std::atomic<bool> g_paused{false};
std::atomic<bool> g_running{false};
std::atomic<HWND> g_gameWindow{nullptr};
// Set by every SwapBuffers of the game window. While swaps keep coming the
// panel is drawn into the game's own frame, which also shows over exclusive
// fullscreen; otherwise the layered window is used.
std::atomic<uint64_t> g_lastSwapMs{0};
constexpr uint64_t kSwapFreshMs = 1000;

// The panel as BGRA pixels with alpha, handed from the overlay thread to the
// game's render thread. Position is in game client coordinates.
struct FramePanel {
    std::mutex lock;
    GlLayerFrame layer;
    bool visible = false;
};

FramePanel g_frame;

GlLayer g_gl;

constexpr uint32_t kPanelAlpha = 230;

// Chat sits bottom-left like most games' chat, its last line just above the
// game's bottom toolbar, whose icons start at about 94% of the window height.
int ChatBottom(int clientHeight) {
    return clientHeight * 90 / 100;
}

uint64_t NowMs() {
    return GetTickCount64();
}

std::wstring Widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

std::string Narrow(const wchar_t* text, int length) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
    std::string narrow(static_cast<size_t>(std::max(size, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, length, narrow.data(), size, nullptr, nullptr);
    return narrow;
}

struct FindContext {
    HWND best = nullptr;
    long bestArea = 0;
};

BOOL CALLBACK FindGameWindow(HWND window, LPARAM param) {
    auto* context = reinterpret_cast<FindContext*>(param);
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    if (process != GetCurrentProcessId() || window == g_state.window || !IsWindowVisible(window) ||
        GetWindow(window, GW_OWNER) != nullptr) {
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
    if (g_state.game && IsWindow(g_state.game)) {
        return g_state.game;
    }
    FindContext context;
    EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&context));
    g_state.game = context.best;
    g_gameWindow.store(g_state.game);
    return g_state.game;
}

bool GameFocused() {
    const HWND game = GameWindow();
    return game && GetForegroundWindow() == game && !IsIconic(game);
}

void HideWindow() {
    if (g_state.shown) {
        ShowWindow(g_state.window, SW_HIDE);
        g_state.shown = false;
    }
}

void HideFrame() {
    std::lock_guard<std::mutex> guard(g_frame.lock);
    g_frame.visible = false;
}

void Hide() {
    HideWindow();
    HideFrame();
    g_state.presented = false;
}

bool SwapsFresh() {
    return NowMs() - g_lastSwapMs.load() < kSwapFreshMs;
}

struct DrawLine {
    std::wstring speaker;
    std::wstring text;
    COLORREF speakerColor = kTextColor;
    COLORREF textColor = kTextColor;
    bool input = false;
};

void Redraw(bool force) {
    if (!GameFocused()) {
        std::lock_guard<std::mutex> guard(*g_state.lock);
        g_state.model->CancelInput();
        Hide();
        return;
    }
    std::vector<DrawLine> lines;
    uint64_t revision = 0;
    {
        std::lock_guard<std::mutex> guard(*g_state.lock);
        revision = g_state.model->Revision();
        for (const ChatLine& line : g_state.model->Visible(NowMs())) {
            DrawLine draw;
            switch (line.kind) {
            case ChatLineKind::Chat:
                draw.speaker = Widen(line.speaker + ": ");
                draw.speakerColor = kSpeakerColors[line.actorId % 8];
                break;
            case ChatLineKind::Server:
                draw.speaker = L"[Server] ";
                draw.speakerColor = kServerColor;
                draw.textColor = kServerColor;
                break;
            case ChatLineKind::Notice:
                draw.textColor = kNoticeColor;
                break;
            }
            draw.text = Widen(line.text);
            lines.push_back(std::move(draw));
        }
        if (g_state.model->InputOpen()) {
            DrawLine input;
            input.speaker = L"> ";
            input.speakerColor = kServerColor;
            input.text = Widen(g_state.model->Input()) + L"_";
            input.input = true;
            lines.push_back(std::move(input));
        }
    }
    if (lines.empty()) {
        Hide();
        return;
    }
    const bool inFrame = SwapsFresh();
    if (!force && g_state.presented && g_state.presentedInFrame == inFrame && revision == g_state.drawnRevision &&
        lines.size() == g_state.drawnCount) {
        return;
    }
    g_state.drawnRevision = revision;
    g_state.drawnCount = lines.size();

    RECT client{};
    GetClientRect(g_state.game, &client);
    POINT origin = {0, 0};
    ClientToScreen(g_state.game, &origin);
    const int clientHeight = static_cast<int>(client.bottom - client.top);
    const int fontHeight = std::clamp(clientHeight / 48, 14, 30);
    if (fontHeight != g_state.fontHeight) {
        if (g_state.font) {
            DeleteObject(g_state.font);
        }
        g_state.font = CreateFontW(-fontHeight, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                                   L"Segoe UI");
        g_state.fontHeight = fontHeight;
    }
    const int padding = fontHeight / 3;
    const int width = std::clamp(static_cast<int>(client.right - client.left) * 2 / 5, 320, fontHeight * 34);
    const int textWidth = width - 2 * padding;

    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    HGDIOBJ oldFont = SelectObject(memory, g_state.font);
    std::vector<int> heights;
    int total = 0;
    for (const DrawLine& line : lines) {
        RECT measure = {0, 0, textWidth, 0};
        const std::wstring whole = line.speaker + line.text;
        DrawTextW(memory, whole.c_str(), static_cast<int>(whole.size()), &measure,
                  DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
        const int height = (measure.bottom - measure.top) + padding;
        heights.push_back(height);
        total += height + 2;
    }
    const int height = total;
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
    RECT all = {0, 0, width, height};
    HBRUSH key = CreateSolidBrush(kKeyColor);
    FillRect(memory, &all, key);
    DeleteObject(key);
    HBRUSH panel = CreateSolidBrush(kPanelColor);
    SetBkMode(memory, TRANSPARENT);
    int y = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        const DrawLine& line = lines[i];
        RECT box = {0, y, width, y + heights[i]};
        FillRect(memory, &box, panel);
        RECT text = {padding, y + padding / 2, width - padding, y + heights[i]};
        // The whole line wraps as one paragraph; the speaker at its start is
        // then repainted in its own colour over a fresh patch of panel.
        const std::wstring whole = line.speaker + line.text;
        SetTextColor(memory, line.textColor);
        DrawTextW(memory, whole.c_str(), static_cast<int>(whole.size()), &text,
                  DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
        if (!line.speaker.empty()) {
            SIZE speaker{};
            GetTextExtentPoint32W(memory, line.speaker.c_str(), static_cast<int>(line.speaker.size()), &speaker);
            RECT cover = {text.left, text.top, text.left + speaker.cx, text.top + speaker.cy};
            FillRect(memory, &cover, panel);
            SetTextColor(memory, line.speakerColor);
            DrawTextW(memory, line.speaker.c_str(), static_cast<int>(line.speaker.size()), &text,
                      DT_SINGLELINE | DT_NOPREFIX);
        }
        y += heights[i] + 2;
    }
    DeleteObject(panel);
    GdiFlush();

    g_state.presented = true;
    g_state.presentedInFrame = inFrame;
    if (inFrame) {
        HideWindow();
        const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
        const auto* source = static_cast<const uint32_t*>(bits);
        static_assert(kKeyColor == RGB(255, 0, 255), "kKeyPixel is kKeyColor as a BGRA DIB pixel");
        constexpr uint32_t kKeyPixel = 0x00FF00FFu;
        std::lock_guard<std::mutex> guard(g_frame.lock);
        g_frame.layer.pixels.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const uint32_t rgb = source[i] & 0x00FFFFFFu;
            g_frame.layer.pixels[i] = rgb == kKeyPixel ? 0u : (rgb | (kPanelAlpha << 24));
        }
        g_frame.layer.x = fontHeight;
        g_frame.layer.y = std::max(fontHeight, ChatBottom(clientHeight) - height);
        g_frame.layer.width = width;
        g_frame.layer.height = height;
        g_frame.visible = true;
        ++g_frame.layer.serial;
        SelectObject(memory, oldBitmap);
        SelectObject(memory, oldFont);
        DeleteObject(bitmap);
        DeleteDC(memory);
        ReleaseDC(nullptr, screen);
        return;
    }
    HideFrame();

    const int left = static_cast<int>(origin.x) + fontHeight;
    const int top = static_cast<int>(origin.y);
    const int bottom = top + ChatBottom(clientHeight);
    POINT position = {left, std::max(top + fontHeight, bottom - height)};
    SIZE size = {width, height};
    POINT source = {0, 0};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, static_cast<BYTE>(kPanelAlpha), 0};
    SetWindowPos(g_state.window, HWND_TOPMOST, position.x, position.y, width, height,
                 SWP_NOACTIVATE | (g_state.shown ? 0 : SWP_SHOWWINDOW));
    UpdateLayeredWindow(g_state.window, screen, &position, &size, memory, &source, kKeyColor, &blend,
                        ULW_COLORKEY | ULW_ALPHA);
    g_state.shown = true;
    SelectObject(memory, oldBitmap);
    SelectObject(memory, oldFont);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
}

// Characters for a key press, from the game thread's keyboard layout and the
// tracked modifier state, without touching any dead-key state.
std::string KeyText(const KBDLLHOOKSTRUCT& key) {
    BYTE state[256] = {};
    const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool control = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    if (control && !alt) {
        return {};
    }
    if (shift) {
        state[VK_SHIFT] = 0x80;
    }
    if (control && alt) {
        state[VK_CONTROL] = 0x80;
        state[VK_MENU] = 0x80;
    }
    if (g_state.capsLock) {
        state[VK_CAPITAL] = 0x01;
    }
    const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(g_state.game, nullptr));
    wchar_t buffer[8] = {};
    const int count = ToUnicodeEx(key.vkCode, key.scanCode, state, buffer, 8, 0x4, layout);
    if (count <= 0) {
        return {};
    }
    return Narrow(buffer, count);
}

LRESULT CALLBACK KeyboardHook(int code, WPARAM message, LPARAM param) {
    if (code != HC_ACTION || g_paused.load() || !GameFocused()) {
        return CallNextHookEx(nullptr, code, message, param);
    }
    const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(param);
    const bool down = message == WM_KEYDOWN;
    const bool up = message == WM_KEYUP;
    if (key.vkCode == VK_CAPITAL && down) {
        g_state.capsLock = !g_state.capsLock;
    }
    const bool modifier = key.vkCode == VK_SHIFT || key.vkCode == VK_LSHIFT || key.vkCode == VK_RSHIFT ||
                          key.vkCode == VK_CONTROL || key.vkCode == VK_LCONTROL || key.vkCode == VK_RCONTROL ||
                          key.vkCode == VK_MENU || key.vkCode == VK_LMENU || key.vkCode == VK_RMENU ||
                          key.vkCode == VK_CAPITAL;
    std::string submitted;
    bool swallow = false;
    {
        std::lock_guard<std::mutex> guard(*g_state.lock);
        ChatModel& model = *g_state.model;
        if (!model.InputOpen()) {
            if (down && key.vkCode == VK_RETURN) {
                model.OpenInput();
                swallow = true;
            }
        } else if (!modifier && (down || up)) {
            swallow = true;
            if (down) {
                if (key.vkCode == VK_RETURN) {
                    if (auto text = model.Submit()) {
                        submitted = std::move(*text);
                    }
                } else if (key.vkCode == VK_ESCAPE) {
                    model.CancelInput();
                } else if (key.vkCode == VK_BACK) {
                    model.Backspace();
                } else {
                    model.Type(KeyText(key));
                }
            }
        }
    }
    if (!submitted.empty() && g_state.send) {
        g_state.send(std::move(submitted));
    }
    if (swallow) {
        PostMessageW(g_state.window, kRedrawMessage, 0, 0);
        return 1;
    }
    return CallNextHookEx(nullptr, code, message, param);
}

// Draws the panel into the game's back buffer just before it is presented,
// on the game's render thread with its context current. Every piece of state
// touched is saved and restored, so the game's next frame is unaffected.
void DrawPanelGl(int clientWidth, int clientHeight) {
    DrawGlLayer(g_gl, g_frame.layer, clientWidth, clientHeight);
}

LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_TIMER:
        Redraw(false);
        return 0;
    case kRedrawMessage:
        Redraw(true);
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

DWORD WINAPI OverlayThread(void*) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = OverlayProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = L"PrisonMPChatOverlay";
    RegisterClassW(&windowClass);
    g_state.window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW |
                                         WS_EX_TOPMOST,
                                     windowClass.lpszClassName, L"PrisonMP chat", WS_POPUP, 0, 0, 1, 1, nullptr,
                                     nullptr, instance, nullptr);
    if (g_state.window) {
        g_state.hook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, GetModuleHandleW(nullptr), 0);
        SetTimer(g_state.window, kTimerId, 100, nullptr);
        g_state.capsLock = (GetKeyState(VK_CAPITAL) & 1) != 0;
    }
    SetEvent(g_state.started);
    if (!g_state.window) {
        return 1;
    }
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (g_state.hook) {
        UnhookWindowsHookEx(g_state.hook);
        g_state.hook = nullptr;
    }
    KillTimer(g_state.window, kTimerId);
    DestroyWindow(g_state.window);
    g_state.window = nullptr;
    if (g_state.font) {
        DeleteObject(g_state.font);
        g_state.font = nullptr;
    }
    return 0;
}

} // namespace

bool ChatOverlay::Start(ChatModel& model, std::mutex& lock, SendFn send) {
    if (g_running.exchange(true)) {
        return true;
    }
    g_state.model = &model;
    g_state.lock = &lock;
    g_state.send = std::move(send);
    g_state.started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_state.thread = CreateThread(nullptr, 0, OverlayThread, nullptr, 0, &g_state.threadId);
    if (!g_state.thread) {
        g_running = false;
        return false;
    }
    WaitForSingleObject(g_state.started, 2000);
    CloseHandle(g_state.started);
    g_state.started = nullptr;
    return g_state.window != nullptr;
}

void ChatOverlay::Invalidate() {
    if (g_running.load() && g_state.window) {
        PostMessageW(g_state.window, kRedrawMessage, 0, 0);
    }
}

void ChatOverlay::Stop() {
    if (!g_running.exchange(false)) {
        return;
    }
    PostThreadMessageW(g_state.threadId, WM_QUIT, 0, 0);
    WaitForSingleObject(g_state.thread, 2000);
    CloseHandle(g_state.thread);
    g_state.thread = nullptr;
}

void ChatOverlay::SetPaused(bool paused) {
    g_paused = paused;
}

bool ChatOverlay::Running() const {
    return g_running.load();
}

void ChatOverlay::DrawInFrame(void* deviceContext) {
    if (!g_running.load()) {
        return;
    }
    const HWND game = g_gameWindow.load();
    if (game == nullptr || WindowFromDC(static_cast<HDC>(deviceContext)) != game) {
        return;
    }
    g_lastSwapMs.store(NowMs());
    std::lock_guard<std::mutex> guard(g_frame.lock);
    if (!g_frame.visible || g_frame.layer.pixels.empty()) {
        return;
    }
    RECT client{};
    GetClientRect(game, &client);
    DrawPanelGl(static_cast<int>(client.right - client.left), static_cast<int>(client.bottom - client.top));
}

} // namespace prisonmp
