#pragma once

// Draws a BGRA picture into the game's current OpenGL frame (Windows only),
// saving and restoring the GL state it touches. Used by the in-frame chat
// panel and the resource UI from the game's SwapBuffers hook.

#include <windows.h>

#include <GL/gl.h>

#include <cstdint>
#include <vector>

namespace prisonmp {

// Render-thread GL objects, rebuilt when the game's context changes.
struct GlLayer {
    HGLRC context = nullptr;
    GLuint texture = 0;
    uint64_t uploadedSerial = 0;
    void(APIENTRY* useProgram)(GLuint) = nullptr;
    void(APIENTRY* bindFramebuffer)(GLenum, GLuint) = nullptr;
    void(APIENTRY* bindBuffer)(GLenum, GLuint) = nullptr;
    void(APIENTRY* activeTexture)(GLenum) = nullptr;
};

// The picture and where it goes, in game client coordinates. A new serial
// uploads the pixels again.
struct GlLayerFrame {
    std::vector<uint32_t> pixels;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    uint64_t serial = 0;
};

void DrawGlLayer(GlLayer& layer, const GlLayerFrame& frame, int clientWidth, int clientHeight);
// A premultiplied BGRA picture at the client's top left (the NUI frame); a new
// serial uploads the pixels again.
void DrawGlPixels(GlLayer& layer, const uint32_t* pixels, int width, int height, uint64_t serial, int clientWidth,
                  int clientHeight);

} // namespace prisonmp
