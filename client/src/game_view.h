#pragma once

#include <cstdint>

// The game's view: camera centre and zoom, and the cell under the mouse, read
// from the game's application object (the fields its debug overlay prints as
// "View", "Zoom" and "Mouse"). Camera moves are applied on the game thread.
namespace prisonmp::game_view {

using LogFn = void (*)(const char* line);

struct View {
    float cameraX = 0;
    float cameraY = 0;
    // World cells per screen pixel.
    float zoom = 0;
    float mouseX = 0;
    float mouseY = 0;
    int32_t screenWidth = 0;
    int32_t screenHeight = 0;
};

// Checks the instruction bytes the offsets come from; false leaves the view
// unavailable.
bool Install(uint8_t* module, LogFn log);
// False when not installed or the game has no application object yet.
bool Read(View& out);
// The world's clock (TimeIndex, World+0x80) and money (Balance, World+0x7F0,
// as the world's save fields register them). Game thread or a sample.
bool ReadWorld(double& timeIndex, float& balance);
// Game thread only.
bool SetBalance(float balance);
// The world object (application +0x198), nullptr without one.
uint8_t* WorldObject();
// The application object itself, nullptr before the game made it.
uint8_t* AppObject();
// An object's position by its unique id (Id.u); index is its Id.i when
// known (tried first), else -1 to search every slot. Game thread only.
bool ObjectPosition(int64_t unique, int32_t index, float& x, float& y);
// The slot (Id.i) of the object with that unique id in the world's object
// list, or -1 when the world has none.
int32_t ObjectIndex(int64_t unique);
// Queues a camera centre for the next frame.
bool RequestCamera(float x, float y);
// Game thread (SwapBuffers): applies a queued camera centre.
void OnFrame();

} // namespace prisonmp::game_view
