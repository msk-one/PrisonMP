#include "gl_layer.h"

namespace prisonmp {

namespace {

constexpr GLenum kGlCurrentProgram = 0x8B8D;
constexpr GLenum kGlFramebuffer = 0x8D40;
constexpr GLenum kGlDrawFramebufferBinding = 0x8CA6;
constexpr GLenum kGlPixelUnpackBuffer = 0x88EC;
constexpr GLenum kGlPixelUnpackBufferBinding = 0x88EF;
constexpr GLenum kGlActiveTexture = 0x84E0;
constexpr GLenum kGlTexture0 = 0x84C0;
constexpr GLint kGlClampToEdge = 0x812F;

} // namespace

static void DrawPixels(GlLayer& layer, const uint32_t* pixels, int width, int height, uint64_t serial, int x, int y,
                       bool premultiplied, int clientWidth, int clientHeight) {
    const HGLRC context = wglGetCurrentContext();
    if (context == nullptr || clientWidth <= 0 || clientHeight <= 0) {
        return;
    }
    if (context != layer.context) {
        layer = GlLayer{};
        layer.context = context;
        layer.useProgram = reinterpret_cast<void(APIENTRY*)(GLuint)>(wglGetProcAddress("glUseProgram"));
        layer.bindFramebuffer =
            reinterpret_cast<void(APIENTRY*)(GLenum, GLuint)>(wglGetProcAddress("glBindFramebuffer"));
        layer.bindBuffer = reinterpret_cast<void(APIENTRY*)(GLenum, GLuint)>(wglGetProcAddress("glBindBuffer"));
        layer.activeTexture = reinterpret_cast<void(APIENTRY*)(GLenum)>(wglGetProcAddress("glActiveTexture"));
    }
    GLint program = 0;
    GLint framebuffer = 0;
    GLint unpackBuffer = 0;
    GLint activeTexture = 0;
    if (layer.useProgram) {
        glGetIntegerv(kGlCurrentProgram, &program);
        layer.useProgram(0);
    }
    if (layer.bindFramebuffer) {
        glGetIntegerv(kGlDrawFramebufferBinding, &framebuffer);
        layer.bindFramebuffer(kGlFramebuffer, 0);
    }
    if (layer.bindBuffer) {
        glGetIntegerv(kGlPixelUnpackBufferBinding, &unpackBuffer);
        layer.bindBuffer(kGlPixelUnpackBuffer, 0);
    }
    if (layer.activeTexture) {
        glGetIntegerv(kGlActiveTexture, &activeTexture);
        layer.activeTexture(kGlTexture0);
    }
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glPushClientAttrib(GL_CLIENT_ALL_ATTRIB_BITS);
    glMatrixMode(GL_TEXTURE);
    glPushMatrix();
    glLoadIdentity();
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, clientWidth, clientHeight, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    glViewport(0, 0, clientWidth, clientHeight);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_FOG);
    glDisable(GL_TEXTURE_GEN_S);
    glDisable(GL_TEXTURE_GEN_T);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(premultiplied ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);

    if (layer.texture == 0) {
        glGenTextures(1, &layer.texture);
        layer.uploadedSerial = 0;
    }
    glBindTexture(GL_TEXTURE_2D, layer.texture);
    if (layer.uploadedSerial != serial) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kGlClampToEdge);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kGlClampToEdge);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, pixels);
        layer.uploadedSerial = serial;
    }
    const GLfloat left = static_cast<GLfloat>(x);
    const GLfloat top = static_cast<GLfloat>(y);
    const GLfloat right = left + static_cast<GLfloat>(width);
    const GLfloat bottom = top + static_cast<GLfloat>(height);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f);
    glVertex2f(left, top);
    glTexCoord2f(1.0f, 0.0f);
    glVertex2f(right, top);
    glTexCoord2f(1.0f, 1.0f);
    glVertex2f(right, bottom);
    glTexCoord2f(0.0f, 1.0f);
    glVertex2f(left, bottom);
    glEnd();

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_TEXTURE);
    glPopMatrix();
    glPopClientAttrib();
    glPopAttrib();
    if (layer.activeTexture) {
        layer.activeTexture(static_cast<GLenum>(activeTexture));
    }
    if (layer.bindBuffer) {
        layer.bindBuffer(kGlPixelUnpackBuffer, static_cast<GLuint>(unpackBuffer));
    }
    if (layer.bindFramebuffer) {
        layer.bindFramebuffer(kGlFramebuffer, static_cast<GLuint>(framebuffer));
    }
    if (layer.useProgram) {
        layer.useProgram(static_cast<GLuint>(program));
    }
}

void DrawGlLayer(GlLayer& layer, const GlLayerFrame& frame, int clientWidth, int clientHeight) {
    DrawPixels(layer, frame.pixels.data(), frame.width, frame.height, frame.serial, frame.x, frame.y, false, clientWidth,
               clientHeight);
}

void DrawGlPixels(GlLayer& layer, const uint32_t* pixels, int width, int height, uint64_t serial, int clientWidth,
                  int clientHeight) {
    DrawPixels(layer, pixels, width, height, serial, 0, 0, true, clientWidth, clientHeight);
}

} // namespace prisonmp
