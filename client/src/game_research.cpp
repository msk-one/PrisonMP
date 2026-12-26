#include "game_research.h"

#include "game_view.h"

#include <windows.h>

#include <cmath>
#include <cstring>

namespace prisonmp::game_research {

namespace {

// ResearchAdvance (0x6ED4A0: unused, item index, seconds in xmm2) is what an
// administrator at work calls (0x4831F7), and the research window in a prison
// with cheats on (0x36E69A). It adds seconds / Time * World+0x8C to the item's
// progress. At 1 it calls ResearchUnlocked (0x6ED640, the per-item effects),
// clears Desired and plays CountdownComplete in every game. It leaves an item
// that is already done alone. The list it indexes is a pointer with its count
// at +0xC, the items are 0x80 bytes each.
constexpr uint32_t kCountCompare = 0x21;
constexpr uint32_t kItemsAdd = 0x34;
constexpr uint32_t kUnlockedCall = 0xA1;
constexpr size_t kItemBytes = 0x80;
constexpr size_t kItemNameSize = 0x10;
constexpr size_t kItemNameCapacity = 0x18;
constexpr size_t kItemRequires = 0x44;
constexpr size_t kItemDesired = 0x6C;
constexpr size_t kItemProgress = 0x70;
constexpr size_t kItemContent = 0x74;
constexpr int32_t kMaxItems = 1024;

// ResearchUnlocked asks whether content pack 10 is active (mov dl, 1; mov
// ecx, 10; call 0x1C6B50) and, when every item is done, gives the player a
// Steam achievement unless the world has CheatsEnabled (World+0x46E8).
constexpr uint32_t kContentArguments = 0x179;
constexpr uint32_t kContentCall = 0x180;
constexpr uint32_t kCheatsCompare = 0x3C7;
constexpr size_t kWorldCheatsEnabled = 0x46E8;

// The research window (0x36CAC0) leaves out items of a content pack that is
// not active, and item 41 (StaffVetting) unless World+0x4644 is 2 to 4.
constexpr uint32_t kWindowVettingCompare = 0x36D146;
constexpr uint32_t kWindowVettingRead = 0x36D15A;
constexpr int32_t kVettingItem = 41;
constexpr size_t kWorldVettingMode = 0x4644;

constexpr uint8_t kCountCompareBytes[] = {0x3B, 0x15};
constexpr uint8_t kItemsAddBytes[] = {0x48, 0x03, 0x1D};
constexpr uint8_t kContentArgumentBytes[] = {0xB2, 0x01, 0xB9, 0x0A, 0x00, 0x00, 0x00, 0xE8};
constexpr uint8_t kCheatsCompareBytes[] = {0x80, 0xB8, 0xE8, 0x46, 0x00, 0x00, 0x00};
constexpr uint8_t kVettingCompareBytes[] = {0x41, 0x83, 0xFF, 0x29};
constexpr uint8_t kVettingReadBytes[] = {0x8B, 0x81, 0x44, 0x46, 0x00, 0x00, 0x83, 0xC0, 0xFE, 0x83, 0xF8, 0x02};

// Enough for any Time in the list, whatever the prison's time scale.
constexpr float kAllTheWork = 1e12f;

using AdvanceFn = void(__fastcall*)(void* unused, int32_t index, float seconds);
using ContentActiveFn = bool(__fastcall*)(int32_t content, bool anyPlayer);

AdvanceFn g_advance = nullptr;
ContentActiveFn g_contentActive = nullptr;
uint8_t* const* g_items = nullptr;
const int32_t* g_count = nullptr;

template <size_t N>
bool Matches(const uint8_t* at, const uint8_t (&bytes)[N]) {
    return std::memcmp(at, bytes, N) == 0;
}

uint8_t* RelativeTarget(uint8_t* instruction, size_t opcodeBytes) {
    int32_t displacement = 0;
    std::memcpy(&displacement, instruction + opcodeBytes, sizeof(displacement));
    return instruction + opcodeBytes + sizeof(displacement) + displacement;
}

template <typename T>
T Field(const uint8_t* base, size_t offset) {
    T value{};
    std::memcpy(&value, base + offset, sizeof(value));
    return value;
}

uint8_t* ItemAt(int32_t index) {
    if (g_items == nullptr || *g_items == nullptr || index < 1 || index >= *g_count || *g_count > kMaxItems) {
        return nullptr;
    }
    return *g_items + static_cast<size_t>(index) * kItemBytes;
}

bool Offered(const uint8_t* world, int32_t index, const uint8_t* item) {
    const int32_t content = Field<int32_t>(item, kItemContent);
    if (content > -1 && !g_contentActive(content, true)) {
        return false;
    }
    const int32_t vetting = Field<int32_t>(world, kWorldVettingMode);
    return index != kVettingItem || (vetting >= 2 && vetting <= 4);
}

bool ReadItem(const uint8_t* world, int32_t index, Item& out) {
    __try {
        const uint8_t* item = ItemAt(index);
        if (item == nullptr) {
            return false;
        }
        const auto size = Field<uint64_t>(item, kItemNameSize);
        const char* name = Field<uint64_t>(item, kItemNameCapacity) >= 16 ? Field<const char*>(item, 0)
                                                                         : reinterpret_cast<const char*>(item);
        if (name == nullptr || size == 0 || size >= sizeof(out.name)) {
            return false;
        }
        std::memcpy(out.name, name, static_cast<size_t>(size));
        out.name[size] = '\0';
        out.progress = Field<float>(item, kItemProgress);
        out.queued = item[kItemDesired] != 0;
        out.required = Field<int32_t>(item, kItemRequires);
        out.offered = Offered(world, index, item);
        return std::isfinite(out.progress);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The achievement for finishing the tree is for playing, not for a command:
// the game holds it back in a world with cheats on, so the world says so
// while this one call runs.
void AdvanceWithoutAchievement(uint8_t* world, int32_t index) {
    const uint8_t cheats = world[kWorldCheatsEnabled];
    world[kWorldCheatsEnabled] = 1;
    __try {
        g_advance(nullptr, index, kAllTheWork);
    } __finally {
        world[kWorldCheatsEnabled] = cheats;
    }
}

} // namespace

bool Install(uint8_t* module, uint8_t* advance, LogFn log) {
    bool ok = module != nullptr && advance != nullptr && Matches(advance + kCountCompare, kCountCompareBytes) &&
              Matches(advance + kItemsAdd, kItemsAddBytes) && advance[kUnlockedCall] == 0xE8 &&
              Matches(module + kWindowVettingCompare, kVettingCompareBytes) &&
              Matches(module + kWindowVettingRead, kVettingReadBytes);
    uint8_t* unlocked = ok ? RelativeTarget(advance + kUnlockedCall, 1) : nullptr;
    ok = ok && Matches(unlocked + kContentArguments, kContentArgumentBytes) &&
         Matches(unlocked + kCheatsCompare, kCheatsCompareBytes);
    if (ok) {
        g_count = reinterpret_cast<const int32_t*>(RelativeTarget(advance + kCountCompare, 2));
        g_items = reinterpret_cast<uint8_t* const*>(RelativeTarget(advance + kItemsAdd, 3));
        g_contentActive = reinterpret_cast<ContentActiveFn>(RelativeTarget(unlocked + kContentCall, 1));
        g_advance = reinterpret_cast<AdvanceFn>(advance);
    }
    if (log != nullptr) {
        log(ok ? "event=game-research-installed ok=1" : "event=game-research-installed ok=0 reason=bytes");
    }
    return ok;
}

bool Read(int32_t index, Item& out) {
    const uint8_t* world = game_view::WorldObject();
    return g_advance != nullptr && world != nullptr && ReadItem(world, index, out);
}

bool Complete(int32_t index) {
    uint8_t* world = game_view::WorldObject();
    if (g_advance == nullptr || world == nullptr || ItemAt(index) == nullptr) {
        return false;
    }
    AdvanceWithoutAchievement(world, index);
    const uint8_t* item = ItemAt(index);
    return item != nullptr && Field<float>(item, kItemProgress) >= 1.0f;
}

} // namespace prisonmp::game_research
