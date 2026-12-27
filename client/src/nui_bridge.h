#pragma once

// NUI in the game (Windows only). The first resource with a ui_page starts
// prisonmp_nui.exe (CEF, offscreen); each resource's UI files are written
// where the host serves them; the host's frames are drawn over the game from
// the SwapBuffers hook; and while a page has focus, the game window's
// keyboard messages (and with the cursor, its mouse buttons and wheel) go to
// the page instead of the game. Without the host installed every call is a quiet no-op.

#include "prisonmp/resource_manifest.h"
#include "prisonmp/script_value.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace prisonmp::nui {

struct Callback {
    std::string resource;
    std::string name;
    std::string json;
    int64_t id = 0;
};

struct Drained {
    std::vector<Callback> callbacks;
    std::vector<std::string> logs;
};

// The network thread's side, where the resource host runs.
void Open(const std::string& resource, const UiBundle& ui);
void Close(const std::string& resource);
// sendNuiMessage, setNuiFocus and nuiReply from a client script.
bool Control(const std::string& resource, const std::string& kind, const ScriptValue& argument);
// The answer to a page's callback: status 200 with JSON, or 404 when no
// script took it.
void Reply(int64_t id, int status, const std::string& json);
Drained Drain();
bool HasFocus();
// Lab control: a click at a game client pixel, posted to the game window so
// it takes the same path as a real click.
void LabClick(int x, int y);
// Lab control: typed text, posted to the game window as WM_CHAR.
void LabType(const std::string& text);
// Lab control: a virtual key pressed and released, posted to the game window
// as WM_KEYDOWN and WM_KEYUP, so TranslateMessage makes its characters.
void LabKey(int key);

// The game's render thread, from the SwapBuffers hook.
// While the server menu is open only a page with focus still shows.
void SetHidden(bool hidden);
void DrawInFrame(void* deviceContext);

} // namespace prisonmp::nui
