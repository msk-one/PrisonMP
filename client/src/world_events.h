#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// World fields the simulator's event watcher reads (Prison Architect64.exe
// cc460fc4). Plain reads of the world object's bytes; the caller guards them.
namespace prisonmp::world_events {

// The emergency table at World+0x44C8 has one 14-byte row per emergency
// type; 0x1F6D90 reports a type active when any of its row's bytes 2-13 is
// set. Row 1 is Freefire (0x1F7230 recomputes World+0x4614 from it), row 4
// Lockdown, row 5 Bang Up.
constexpr size_t kWorldEmergencies = 0x44C8;
constexpr size_t kEmergencyRowBytes = 14;
constexpr size_t kEmergencyWeaponsFree = 1;
constexpr size_t kEmergencyBangup = 5;
// The old weapons free flag (0x7C7B90 toggles it, 0x1F7230 copies row 1 into
// it) and UsePunishmentBySector (the save field 0x7B6AF6 writes).
constexpr size_t kWorldWeaponsFree = 0x4614;
constexpr size_t kWorldBySector = 0x4715;

inline uint8_t Byte(const uint8_t* world, size_t offset) {
    return world[offset];
}

inline bool EmergencyActive(const uint8_t* world, size_t row) {
    for (size_t i = 2; i < kEmergencyRowBytes; ++i) {
        if (Byte(world, kWorldEmergencies + row * kEmergencyRowBytes + i) != 0) {
            return true;
        }
    }
    return false;
}

// What the game's own guards read (0x48835D): with punishment by sector the
// Freefire row of the emergency table, which the "Choose which sectors?"
// dialog writes directly; otherwise the old flag.
inline bool WeaponsFree(const uint8_t* world) {
    return Byte(world, kWorldBySector) != 0 ? EmergencyActive(world, kEmergencyWeaponsFree)
                                            : Byte(world, kWorldWeaponsFree) != 0;
}

inline bool Bangup(const uint8_t* world) {
    return EmergencyActive(world, kEmergencyBangup);
}

// The world's object list (World+0x44B0, see game_view.cpp): a slot array
// with its size at +4, items at +8 and used flags at +0x10; an object keeps
// Id.u at +0x38 and Pos.x, Pos.y at +0x48, +0x4C.
constexpr size_t kWorldObjects = 0x44B0;
constexpr size_t kSlotSize = 4;
constexpr size_t kSlotItems = 8;
constexpr size_t kSlotUsed = 0x10;
constexpr size_t kObjectUnique = 0x38;
constexpr size_t kObjectPosX = 0x48;
constexpr size_t kObjectPosY = 0x4C;
constexpr int32_t kMaxObjectSlots = 1 << 22;

// Where each object in the world was at the last look. The event log keeps
// no position for releases and escapes, and by the time the watcher sees
// the entry the prisoner has left the world; this is its last real place.
class LastPositions {
public:
    // Reads every used slot. False when the list does not look like one.
    bool Update(const uint8_t* world) {
        int32_t size = 0;
        const uint8_t* const* items = nullptr;
        const uint8_t* used = nullptr;
        std::memcpy(&size, world + kWorldObjects + kSlotSize, sizeof(size));
        std::memcpy(&items, world + kWorldObjects + kSlotItems, sizeof(items));
        std::memcpy(&used, world + kWorldObjects + kSlotUsed, sizeof(used));
        if (size <= 0 || size > kMaxObjectSlots || items == nullptr || used == nullptr) {
            return false;
        }
        slots_.assign(static_cast<size_t>(size), Slot{});
        for (int32_t i = 0; i < size; ++i) {
            const uint8_t* object = used[i] != 0 ? items[i] : nullptr;
            if (object == nullptr) {
                continue;
            }
            Slot& slot = slots_[static_cast<size_t>(i)];
            std::memcpy(&slot.unique, object + kObjectUnique, sizeof(slot.unique));
            std::memcpy(&slot.x, object + kObjectPosX, sizeof(slot.x));
            std::memcpy(&slot.y, object + kObjectPosY, sizeof(slot.y));
        }
        return true;
    }

    // The object's place at the last Update; index is its slot (Id.i) when
    // known, else -1 to look through every slot.
    bool Find(int32_t unique, int32_t index, float& x, float& y) const {
        if (unique <= 0) {
            return false;
        }
        if (index >= 0 && static_cast<size_t>(index) < slots_.size() &&
            Take(slots_[static_cast<size_t>(index)], unique, x, y)) {
            return true;
        }
        for (const Slot& slot : slots_) {
            if (Take(slot, unique, x, y)) {
                return true;
            }
        }
        return false;
    }

    void Clear() {
        slots_.clear();
    }

private:
    struct Slot {
        int32_t unique = 0;
        float x = 0;
        float y = 0;
    };

    static bool Take(const Slot& slot, int32_t unique, float& x, float& y) {
        if (slot.unique != unique || !std::isfinite(slot.x) || !std::isfinite(slot.y)) {
            return false;
        }
        x = slot.x;
        y = slot.y;
        return true;
    }

    std::vector<Slot> slots_;
};

} // namespace prisonmp::world_events
