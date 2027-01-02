#pragma once

// In-game chat overlay for the proxy (Windows only). A panel at the game's
// bottom-left, above its toolbar, while the game has focus; Enter opens the input, Enter sends, Esc
// cancels. Keys are read with a low-level keyboard hook on the overlay's own
// thread and swallowed while typing, so the game keeps focus and never sees
// the text. While the game's SwapBuffers reaches DrawInFrame the panel is
// drawn into the game's own frame with OpenGL, which works in fullscreen,
// borderless and windowed modes; otherwise a layered click-through window is
// shown over the game.

#include "chat_model.h"

#include <functional>
#include <mutex>
#include <string>

namespace prisonmp {

class ChatOverlay {
public:
    using SendFn = std::function<void(std::string)>;

    // model and lock must outlive the overlay; send runs on the overlay
    // thread and must only queue. Returns false when the thread fails.
    bool Start(ChatModel& model, std::mutex& lock, SendFn send);
    // Asks for a redraw after the model changed.
    void Invalidate();
    void Stop();
    bool Running() const;
    // While an NUI page has keyboard focus, Enter does not open the input.
    static void SetPaused(bool paused);
    // While the game is loading into a server's prison the chat is out of
    // sight and takes no keys: lines that arrive wait in the history.
    static void SetHidden(bool hidden);
    // Called from the game's SwapBuffers hook on its render thread, with the
    // game's GL context current, just before the frame is presented.
    static void DrawInFrame(void* deviceContext);
};

} // namespace prisonmp
