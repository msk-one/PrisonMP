#include "lab_control.h"
#include "nui_bridge.h"

#include "ui_overlay.h"

#include <windows.h>

#include <GL/gl.h>
#include <zlib.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace prisonmp::lab {

namespace {

namespace fs = std::filesystem;

constexpr GLenum kGlReadFramebuffer = 0x8CA8;
constexpr GLenum kGlReadFramebufferBinding = 0x8CAA;
constexpr GLenum kGlPixelPackBuffer = 0x88EB;
constexpr GLenum kGlPixelPackBufferBinding = 0x88ED;
constexpr size_t kMaxPendingCaptures = 8;

LogFn g_log = nullptr;
ChatFn g_chat = nullptr;
KeyFn g_key = nullptr;
bool g_enabled = false;
fs::path g_dir;
uint64_t g_lastPollMs = 0;
std::mutex g_lock;
std::deque<std::string> g_captures;

void Logf(const char* format, ...) {
    if (g_log == nullptr) {
        return;
    }
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g_log(line);
}

bool ValidName(const std::string& name) {
    if (name.empty() || name.size() > 64) {
        return false;
    }
    for (const char ch : name) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' ||
                        ch == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

void Append32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value >> 24));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void AppendChunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
    Append32(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    const uLong crc = crc32(0L, out.data() + start, static_cast<uInt>(out.size() - start));
    Append32(out, static_cast<uint32_t>(crc));
}

// RGB rows bottom-up (as glReadPixels gives them) to a PNG file.
bool WritePng(const fs::path& path, const std::vector<uint8_t>& rgb, int width, int height) {
    const size_t stride = static_cast<size_t>(width) * 3;
    std::vector<uint8_t> raw;
    raw.reserve((stride + 1) * static_cast<size_t>(height));
    for (int y = height - 1; y >= 0; --y) {
        raw.push_back(0);
        const uint8_t* row = rgb.data() + static_cast<size_t>(y) * stride;
        raw.insert(raw.end(), row, row + stride);
    }
    uLongf packedSize = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> packed(packedSize);
    if (compress2(packed.data(), &packedSize, raw.data(), static_cast<uLong>(raw.size()), 3) != Z_OK) {
        return false;
    }
    packed.resize(packedSize);
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> header;
    Append32(header, static_cast<uint32_t>(width));
    Append32(header, static_cast<uint32_t>(height));
    header.insert(header.end(), {8, 2, 0, 0, 0});
    AppendChunk(png, "IHDR", header);
    AppendChunk(png, "IDAT", packed);
    AppendChunk(png, "IEND", {});
    const fs::path temp = path.string() + ".part";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        if (!out.good()) {
            return false;
        }
    }
    std::error_code error;
    fs::rename(temp, path, error);
    return !error;
}

void Run(const std::string& line) {
    std::istringstream words(line);
    std::string verb;
    words >> verb;
    if (verb == "capture") {
        std::string name;
        words >> name;
        if (!ValidName(name)) {
            Logf("event=lab-command-rejected command=capture reason=name");
            return;
        }
        std::lock_guard<std::mutex> guard(g_lock);
        if (g_captures.size() >= kMaxPendingCaptures) {
            Logf("event=lab-command-rejected command=capture reason=busy");
            return;
        }
        g_captures.push_back(name);
        Logf("event=lab-capture-armed name=%s", name.c_str());
    } else if (verb == "click") {
        int x = -1;
        int y = -1;
        if (!(words >> x >> y) || x < 0 || y < 0) {
            Logf("event=lab-command-rejected command=click reason=coordinates");
            return;
        }
        UiOverlay::ClickAt(x, y);
        Logf("event=lab-click x=%d y=%d", x, y);
    } else if (verb == "nuiclick") {
        int x = -1;
        int y = -1;
        if (!(words >> x >> y) || x < 0 || y < 0) {
            Logf("event=lab-command-rejected command=nuiclick reason=coordinates");
            return;
        }
        nui::LabClick(x, y);
        Logf("event=lab-nuiclick x=%d y=%d", x, y);
    } else if (verb == "nuitype") {
        const size_t space = line.find(' ');
        const std::string text = space == std::string::npos ? std::string() : line.substr(space + 1);
        if (text.empty() || text.size() > 120) {
            Logf("event=lab-command-rejected command=nuitype reason=text");
            return;
        }
        nui::LabType(text);
        Logf("event=lab-nuitype bytes=%zu", text.size());
    } else if (verb == "nuikey") {
        int key = 0;
        if (!(words >> key) || key <= 0 || key > 0xFE) {
            Logf("event=lab-command-rejected command=nuikey reason=key");
            return;
        }
        nui::LabKey(key);
        Logf("event=lab-nuikey key=%d", key);
    } else if (verb == "chat") {
        const size_t space = line.find(' ');
        const std::string text = space == std::string::npos ? std::string() : line.substr(space + 1);
        if (text.empty() || text.size() > 200 || g_chat == nullptr) {
            Logf("event=lab-command-rejected command=chat reason=text");
            return;
        }
        g_chat(text);
        Logf("event=lab-chat bytes=%zu", text.size());
    } else if (verb == "key") {
        std::string name;
        words >> name;
        if (name.empty() || name.size() > 3 || g_key == nullptr) {
            Logf("event=lab-command-rejected command=key reason=name");
            return;
        }
        g_key(name);
        Logf("event=lab-key key=%s", name.c_str());
    } else if (!verb.empty()) {
        Logf("event=lab-command-rejected command=%s reason=unknown", verb.c_str());
    }
}

} // namespace

bool Init(LogFn log, ChatFn chat, KeyFn key) {
    g_log = log;
    g_chat = chat;
    g_key = key;
    char value[8] = {};
    size_t size = 0;
    g_enabled = getenv_s(&size, value, sizeof(value), "PRISONMP_LAB_CONTROL") == 0 && std::string(value) == "1";
    if (!g_enabled) {
        return false;
    }
    char local[MAX_PATH] = {};
    if (GetEnvironmentVariableA("LOCALAPPDATA", local, MAX_PATH) == 0) {
        g_enabled = false;
        return false;
    }
    g_dir = fs::path(local) / "PrisonMP" / "lab";
    std::error_code error;
    fs::create_directories(g_dir / "captures", error);
    Logf("event=lab-control-enabled commands=%s", (g_dir / (std::to_string(GetCurrentProcessId()) + ".txt")).string().c_str());
    return true;
}

void Poll() {
    if (!g_enabled) {
        return;
    }
    const uint64_t now = GetTickCount64();
    if (now - g_lastPollMs < 250) {
        return;
    }
    g_lastPollMs = now;
    const fs::path path = g_dir / (std::to_string(GetCurrentProcessId()) + ".txt");
    std::error_code error;
    if (!fs::exists(path, error)) {
        return;
    }
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line) && lines.size() < 32) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(line);
        }
    }
    fs::remove(path, error);
    for (const std::string& line : lines) {
        Run(line);
    }
}

void OnFrame(void* deviceContext) {
    if (!g_enabled) {
        return;
    }
    std::string name;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        if (g_captures.empty()) {
            return;
        }
        name = g_captures.front();
        g_captures.pop_front();
    }
    const HWND window = WindowFromDC(static_cast<HDC>(deviceContext));
    RECT client{};
    if (window == nullptr || !GetClientRect(window, &client) || wglGetCurrentContext() == nullptr) {
        Logf("event=lab-capture-failed name=%s reason=no-frame", name.c_str());
        return;
    }
    const int width = static_cast<int>(client.right - client.left);
    const int height = static_cast<int>(client.bottom - client.top);
    if (width <= 0 || height <= 0) {
        Logf("event=lab-capture-failed name=%s reason=size", name.c_str());
        return;
    }
    using BindFn = void(APIENTRY*)(GLenum, GLuint);
    static const auto bindFramebuffer = reinterpret_cast<BindFn>(wglGetProcAddress("glBindFramebuffer"));
    static const auto bindBuffer = reinterpret_cast<BindFn>(wglGetProcAddress("glBindBuffer"));
    GLint readFramebuffer = 0;
    GLint packBuffer = 0;
    GLint readBuffer = 0;
    GLint packAlignment = 4;
    glGetIntegerv(GL_READ_BUFFER, &readBuffer);
    glGetIntegerv(GL_PACK_ALIGNMENT, &packAlignment);
    if (bindFramebuffer) {
        glGetIntegerv(kGlReadFramebufferBinding, &readFramebuffer);
        bindFramebuffer(kGlReadFramebuffer, 0);
    }
    if (bindBuffer) {
        glGetIntegerv(kGlPixelPackBufferBinding, &packBuffer);
        bindBuffer(kGlPixelPackBuffer, 0);
    }
    glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    std::vector<uint8_t> rgb(static_cast<size_t>(width) * static_cast<size_t>(height) * 3);
    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
    const GLenum glError = glGetError();
    glPixelStorei(GL_PACK_ALIGNMENT, packAlignment);
    glReadBuffer(static_cast<GLenum>(readBuffer));
    if (bindBuffer) {
        bindBuffer(kGlPixelPackBuffer, static_cast<GLuint>(packBuffer));
    }
    if (bindFramebuffer) {
        bindFramebuffer(kGlReadFramebuffer, static_cast<GLuint>(readFramebuffer));
    }
    if (glError != GL_NO_ERROR) {
        Logf("event=lab-capture-failed name=%s reason=gl-error-%u", name.c_str(), static_cast<unsigned>(glError));
        return;
    }
    const fs::path path = g_dir / "captures" / (name + ".png");
    std::thread([path, rgb = std::move(rgb), width, height, name]() {
        const bool ok = WritePng(path, rgb, width, height);
        Logf("event=lab-capture-%s name=%s width=%d height=%d path=%s", ok ? "saved" : "failed", name.c_str(), width,
             height, path.string().c_str());
    }).detach();
}

} // namespace prisonmp::lab
