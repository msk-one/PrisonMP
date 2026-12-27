#pragma once

// Resource UI in the game (Windows only): the panels and notifications of a
// UiModel drawn into the game's own frame with OpenGL from the SwapBuffers
// hook, and button clicks read with a low-level mouse hook on the overlay's
// own thread. Clicks and presses on a panel are swallowed while the game has
// focus, so the game never sees them; everything else passes through. The UI
// is drawn whether or not the game has focus (it is part of the game's own
// frame). There is no layered-window fallback: without the SwapBuffers hook
// nothing shows.

#include "ui_model.h"

#include <functional>
#include <mutex>

namespace prisonmp {

class UiOverlay {
public:
    // A finished click on a button; runs on the overlay thread and must only
    // queue.
    using ClickFn = std::function<void(const UiHit& hit)>;

    // model and lock must outlive the overlay. Returns false when the thread
    // fails.
    static bool Start(UiModel& model, std::mutex& lock, ClickFn click);
    // Asks for a redraw after the model changed.
    static void Invalidate();
    // Lab control: a click at a game client pixel, hit tested on the overlay
    // thread like a real one.
    static void ClickAt(int x, int y);
    static void Stop();
    // Asks the game window to close, as its close button does.
    static void CloseGame();
    // While an NUI page has the cursor, clicks go to the page, not the panels.
    static void SetPaused(bool paused);
    // While the server menu is open the panels neither show nor take clicks.
    static void SetHidden(bool hidden);
    // Called from the game's SwapBuffers hook on its render thread, with the
    // game's GL context current, just before the frame is presented.
    static void DrawInFrame(void* deviceContext);
};

} // namespace prisonmp
