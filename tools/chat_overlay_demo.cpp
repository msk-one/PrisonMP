// Shows the in-game chat overlay over a stand-in game window, so its look and
// keys can be checked without Prison Architect. Windows only, not shipped.
//
//   prisonmp_chat_overlay_demo [--seconds N] [--screenshot FILE.bmp]
//
// Enter opens the input, Enter sends (the line comes back as your own chat),
// Esc cancels. With --screenshot the window area is saved and the demo exits.

#include <windows.h>

#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include "chat_model.h"
#include "chat_overlay.h"

namespace {

prisonmp::ChatModel g_model;
std::mutex g_lock;
prisonmp::ChatOverlay g_overlay;

LRESULT CALLBACK GameProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(window, &paint);
        RECT rect;
        GetClientRect(window, &rect);
        HBRUSH floor = CreateSolidBrush(RGB(92, 104, 84));
        FillRect(dc, &rect, floor);
        DeleteObject(floor);
        HBRUSH wall = CreateSolidBrush(RGB(140, 132, 120));
        for (int x = 0; x < rect.right; x += 96) {
            RECT line = {x, 0, x + 6, rect.bottom};
            FillRect(dc, &line, wall);
        }
        DeleteObject(wall);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

bool SaveBitmap(HWND window, const std::wstring& path) {
    RECT rect;
    GetWindowRect(window, &rect);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ old = SelectObject(memory, bitmap);
    BitBlt(memory, 0, 0, width, height, screen, rect.left, rect.top, SRCCOPY | CAPTUREBLT);
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = width;
    header.biHeight = height;
    header.biPlanes = 1;
    header.biBitCount = 24;
    const DWORD stride = static_cast<DWORD>((width * 3 + 3) & ~3);
    std::vector<char> pixels(static_cast<size_t>(stride) * static_cast<size_t>(height));
    GetDIBits(memory, bitmap, 0, static_cast<UINT>(height), pixels.data(), reinterpret_cast<BITMAPINFO*>(&header),
              DIB_RGB_COLORS);
    SelectObject(memory, old);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(file) + sizeof(header);
    file.bfSize = file.bfOffBits + static_cast<DWORD>(pixels.size());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file), sizeof(file));
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    out.write(pixels.data(), static_cast<std::streamsize>(pixels.size()));
    return static_cast<bool>(out);
}

void Feed() {
    using namespace prisonmp;
    std::lock_guard<std::mutex> guard(g_lock);
    const uint64_t now = GetTickCount64();
    g_model.SetSelfActor(2);
    std::vector<PresencePlayer> players = {{1, StockRole::Host, true, "Warden Alpha"}, {2, StockRole::Client, false, "You"}};
    Presence presence;
    presence.change = PresenceChange::Joined;
    presence.actorId = 2;
    presence.players = players;
    g_model.OnPresence(presence, now);
    players[1].ready = true;
    players.push_back({3, StockRole::Client, true, "Cook \xC3\x89lise"});
    presence.actorId = 3;
    presence.players = players;
    g_model.OnPresence(presence, now);
    presence.change = PresenceChange::Ready;
    g_model.OnPresence(presence, now);
    Chat chat;
    chat.actorId = 1;
    chat.text = "Lockdown at 9, keep the canteen doors shut. Someone needs to build two more cells in block C before the intake.";
    g_model.OnChat(chat, now);
    chat.actorId = 3;
    chat.text = "on it";
    g_model.OnChat(chat, now);
    chat.actorId = 0;
    chat.text = "Server restart in 10 minutes";
    g_model.OnChat(chat, now);
}

}

int wmain(int argc, wchar_t** argv) {
    DWORD seconds = 120;
    std::wstring screenshot;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--seconds" && i + 1 < argc) {
            seconds = static_cast<DWORD>(_wtoi(argv[++i]));
        } else if (arg == L"--screenshot" && i + 1 < argc) {
            screenshot = argv[++i];
        }
    }
    // Physical pixels throughout, so the screenshot rectangle matches the screen.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = GameProc;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = L"PrisonMPOverlayDemo";
    RegisterClassW(&windowClass);
    HWND game = CreateWindowExW(0, windowClass.lpszClassName, L"PrisonMP chat overlay demo", WS_OVERLAPPEDWINDOW,
                                120, 80, 1280, 760, nullptr, nullptr, windowClass.hInstance, nullptr);
    ShowWindow(game, SW_SHOW);
    SetForegroundWindow(game);
    Feed();
    g_overlay.Start(g_model, g_lock, [](std::string text) {
        prisonmp::Chat chat;
        chat.actorId = 2;
        chat.text = std::move(text);
        std::lock_guard<std::mutex> guard(g_lock);
        g_model.OnChat(chat, GetTickCount64());
    });
    if (!screenshot.empty()) {
        std::lock_guard<std::mutex> guard(g_lock);
        g_model.OpenInput();
        g_model.Type("see you in the yard");
    }
    g_overlay.Invalidate();
    const ULONGLONG end = GetTickCount64() + seconds * 1000ull;
    const ULONGLONG shotAt = GetTickCount64() + 1500;
    bool shot = false;
    MSG message;
    while (GetTickCount64() < end) {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                g_overlay.Stop();
                return 0;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!screenshot.empty() && !shot && GetTickCount64() >= shotAt) {
            const bool focused = GetForegroundWindow() == game;
            std::printf("focused=%d saved=%d\n", focused ? 1 : 0, SaveBitmap(game, screenshot) ? 1 : 0);
            shot = true;
            break;
        }
        Sleep(10);
    }
    g_overlay.Stop();
    DestroyWindow(game);
    return 0;
}
