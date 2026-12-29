#include "game_view.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace prisonmp::game_view {

namespace {

// Debug overlay in the frame render (Prison Architect64.exe cc460fc4):
// mov r15, [rip + app] at 0x185D30, then the fields it prints.
constexpr uint32_t kAppLoad = 0x185D30;
constexpr uint32_t kZoomRead = 0x18618F;
constexpr uint32_t kCameraXRead = 0x1861A4;
constexpr uint32_t kCameraYRead = 0x1861BD;
constexpr uint32_t kMouseYRead = 0x1860E2;
constexpr uint32_t kMouseXRead = 0x1860EB;
// mov rax, [rip + screen] at 0x186178; width at +0x20, height at +0x24.
constexpr uint32_t kScreenLoad = 0x186178;

constexpr uint8_t kAppLoadBytes[] = {0x4C, 0x8B, 0x3D};
constexpr uint8_t kZoomBytes[] = {0xF3, 0x41, 0x0F, 0x10, 0x8F, 0x94, 0x0C, 0x00, 0x00};
constexpr uint8_t kCameraXBytes[] = {0xF3, 0x41, 0x0F, 0x10, 0x97, 0x8C, 0x0C, 0x00, 0x00};
constexpr uint8_t kCameraYBytes[] = {0xF3, 0x41, 0x0F, 0x10, 0x8F, 0x90, 0x0C, 0x00, 0x00};
constexpr uint8_t kMouseYBytes[] = {0xF3, 0x45, 0x0F, 0x2C, 0x8F, 0x9C, 0x0C, 0x00, 0x00};
constexpr uint8_t kMouseXBytes[] = {0xF3, 0x45, 0x0F, 0x2C, 0x87, 0x98, 0x0C, 0x00, 0x00};
constexpr uint8_t kScreenLoadBytes[] = {0x48, 0x8B, 0x05};

constexpr size_t kCameraX = 0xC8C;
constexpr size_t kCameraY = 0xC90;
constexpr size_t kZoom = 0xC94;
constexpr size_t kMouseX = 0xC98;
constexpr size_t kMouseY = 0xC9C;
constexpr size_t kWorld = 0x198;
constexpr size_t kWorldTimeIndex = 0x80;
constexpr size_t kWorldBalance = 0x7F0;
// The world's object list (World+0x44B0, the save writer 0x7CA890 hands it to
// 0x7D3220): a slot array with its size at +4, items at +8 and used flags at
// +0x10, indexed by Id.i. An object keeps Id.u at +0x38, Id.i at +0x3C and
// Pos.x, Pos.y as floats at +0x48, +0x4C (read live against GetProperty).
// The game's Object functions (GetProperty 0x467CD0 and the rest) take a
// table, read its "id-index" and "id-uniqueId" fields (0x467A80) and use the
// object in that slot when both of its ids match.
constexpr size_t kWorldObjects = 0x44B0;
constexpr size_t kSlotSize = 4;
constexpr size_t kSlotItems = 8;
constexpr size_t kSlotUsed = 0x10;
constexpr size_t kObjectUnique = 0x38;
constexpr size_t kObjectIndex = 0x3C;
constexpr size_t kObjectPosX = 0x48;
constexpr size_t kObjectPosY = 0x4C;
constexpr int32_t kMaxObjectSlots = 1 << 22;
constexpr size_t kScreenWidth = 0x20;
constexpr size_t kScreenHeight = 0x24;

uint8_t** g_app = nullptr;
uint8_t** g_screen = nullptr;
std::mutex g_lock;
bool g_cameraPending = false;
float g_cameraX = 0;
float g_cameraY = 0;

template <size_t N>
bool Matches(const uint8_t* at, const uint8_t (&bytes)[N]) {
    return std::memcmp(at, bytes, N) == 0;
}

uint8_t** RipTarget(uint8_t* instruction, size_t length) {
    int32_t displacement = 0;
    std::memcpy(&displacement, instruction + 3, sizeof(displacement));
    return reinterpret_cast<uint8_t**>(instruction + length + displacement);
}

float FloatAt(const uint8_t* object, size_t offset) {
    float value = 0;
    std::memcpy(&value, object + offset, sizeof(value));
    return value;
}

} // namespace

bool Install(uint8_t* module, LogFn log) {
    const bool ok = module != nullptr && Matches(module + kAppLoad, kAppLoadBytes) &&
                    Matches(module + kZoomRead, kZoomBytes) && Matches(module + kCameraXRead, kCameraXBytes) &&
                    Matches(module + kCameraYRead, kCameraYBytes) && Matches(module + kMouseYRead, kMouseYBytes) &&
                    Matches(module + kMouseXRead, kMouseXBytes) && Matches(module + kScreenLoad, kScreenLoadBytes);
    if (ok) {
        g_app = RipTarget(module + kAppLoad, 7);
        g_screen = RipTarget(module + kScreenLoad, 7);
    }
    if (log != nullptr) {
        log(ok ? "event=game-view-installed ok=1" : "event=game-view-installed ok=0 reason=bytes");
    }
    return ok;
}

bool Read(View& out) {
    if (g_app == nullptr) {
        return false;
    }
    const uint8_t* app = *g_app;
    if (app == nullptr) {
        return false;
    }
    out.cameraX = FloatAt(app, kCameraX);
    out.cameraY = FloatAt(app, kCameraY);
    out.zoom = FloatAt(app, kZoom);
    out.mouseX = FloatAt(app, kMouseX);
    out.mouseY = FloatAt(app, kMouseY);
    const uint8_t* screen = g_screen != nullptr ? *g_screen : nullptr;
    if (screen != nullptr) {
        std::memcpy(&out.screenWidth, screen + kScreenWidth, sizeof(int32_t));
        std::memcpy(&out.screenHeight, screen + kScreenHeight, sizeof(int32_t));
    }
    return std::isfinite(out.cameraX) && std::isfinite(out.cameraY) && std::isfinite(out.zoom) && out.zoom > 0;
}

uint8_t* World() {
    uint8_t* app = g_app != nullptr ? *g_app : nullptr;
    if (app == nullptr) {
        return nullptr;
    }
    uint8_t* world = nullptr;
    std::memcpy(&world, app + kWorld, sizeof(world));
    return world;
}

bool ReadWorld(double& timeIndex, float& balance) {
    const uint8_t* world = World();
    if (world == nullptr) {
        return false;
    }
    std::memcpy(&timeIndex, world + kWorldTimeIndex, sizeof(timeIndex));
    std::memcpy(&balance, world + kWorldBalance, sizeof(balance));
    return std::isfinite(timeIndex) && std::isfinite(balance);
}

uint8_t* WorldObject() {
    return World();
}

uint8_t* AppObject() {
    return g_app != nullptr ? *g_app : nullptr;
}

namespace {

template <typename T>
T Field(const uint8_t* base, size_t offset) {
    T value{};
    std::memcpy(&value, base + offset, sizeof(T));
    return value;
}

bool SlotPosition(const uint8_t* const* items, const uint8_t* used, int32_t index, int64_t unique, float& x,
                  float& y) {
    if (used[index] == 0 || items[index] == nullptr || Field<int32_t>(items[index], kObjectUnique) != unique) {
        return false;
    }
    x = Field<float>(items[index], kObjectPosX);
    y = Field<float>(items[index], kObjectPosY);
    return std::isfinite(x) && std::isfinite(y);
}

bool FindObject(const uint8_t* world, int64_t unique, int32_t index, float& x, float& y) {
    __try {
        const uint8_t* objects = world + kWorldObjects;
        const int32_t size = Field<int32_t>(objects, kSlotSize);
        const auto* items = Field<const uint8_t* const*>(objects, kSlotItems);
        const auto* used = Field<const uint8_t*>(objects, kSlotUsed);
        if (size <= 0 || size > kMaxObjectSlots || items == nullptr || used == nullptr) {
            return false;
        }
        if (index >= 0 && index < size && SlotPosition(items, used, index, unique, x, y)) {
            return true;
        }
        for (int32_t i = 0; i < size; ++i) {
            if (SlotPosition(items, used, i, unique, x, y)) {
                return true;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game's Object functions accept a slot only when the object in it
// carries that slot and the unique id, so the same is required here.
int32_t FindIndex(const uint8_t* world, int64_t unique) {
    __try {
        const uint8_t* objects = world + kWorldObjects;
        const int32_t size = Field<int32_t>(objects, kSlotSize);
        const auto* items = Field<const uint8_t* const*>(objects, kSlotItems);
        const auto* used = Field<const uint8_t*>(objects, kSlotUsed);
        if (size <= 0 || size > kMaxObjectSlots || items == nullptr || used == nullptr) {
            return -1;
        }
        for (int32_t i = 0; i < size; ++i) {
            if (used[i] != 0 && items[i] != nullptr && Field<int32_t>(items[i], kObjectUnique) == unique &&
                Field<int32_t>(items[i], kObjectIndex) == i) {
                return i;
            }
        }
        return -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

} // namespace

bool ObjectPosition(int64_t unique, int32_t index, float& x, float& y) {
    const uint8_t* world = World();
    return world != nullptr && unique > 0 && unique <= 0x7FFFFFFF && FindObject(world, unique, index, x, y);
}

int32_t ObjectIndex(int64_t unique) {
    const uint8_t* world = World();
    return world != nullptr && unique > 0 && unique <= 0x7FFFFFFF ? FindIndex(world, unique) : -1;
}

bool SetBalance(float balance) {
    uint8_t* world = World();
    if (world == nullptr || !std::isfinite(balance)) {
        return false;
    }
    std::memcpy(world + kWorldBalance, &balance, sizeof(balance));
    return true;
}

bool RequestCamera(float x, float y) {
    if (g_app == nullptr || !std::isfinite(x) || !std::isfinite(y)) {
        return false;
    }
    std::lock_guard<std::mutex> guard(g_lock);
    g_cameraPending = true;
    g_cameraX = x;
    g_cameraY = y;
    return true;
}

void OnFrame() {
    float x = 0;
    float y = 0;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        if (!g_cameraPending) {
            return;
        }
        g_cameraPending = false;
        x = g_cameraX;
        y = g_cameraY;
    }
    uint8_t* app = g_app != nullptr ? *g_app : nullptr;
    if (app != nullptr) {
        std::memcpy(app + kCameraX, &x, sizeof(x));
        std::memcpy(app + kCameraY, &y, sizeof(y));
    }
}

} // namespace prisonmp::game_view
