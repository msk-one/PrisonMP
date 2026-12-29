#include "game_orders.h"

#include "game_view.h"
#include "world_events.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace prisonmp::game_orders {

namespace {

// EmergencyChange (0x1F7230: unused, emergency type, sector, on) is where the
// "Choose which sectors?" dialog ends up. Sector 0 is every sector, 1 none.
// For each it changes the emergency table, locks or unlocks the doors and
// plays the sound. It asks for content pack 3 at +0x173, call at +0x18E.
constexpr uint32_t kPackArgument = 0x173;
constexpr uint32_t kPackCall = 0x18E;
constexpr uint8_t kPackArgumentBytes[] = {0xB9, 0x03, 0x00, 0x00, 0x00};
constexpr int32_t kSectorPack = 3;
constexpr int32_t kEmergencyLockdown = 4;
constexpr int32_t kEverySector = 0;
constexpr int32_t kNoSector = 1;
// Without that pack, or without punishment by sector (World+0x4715), the
// button calls LockdownToggle (0x7C77E0, world), which flips DoorsLockedDown.
constexpr size_t kWorldLockdown = 0x4612;

// The thermometer (World+0x2028, update 0x73E200) has the prison's
// temperature at +0x30. A prisoner joins a riot while it is above their own
// limit, and it moves by a hundredth of the difference to its cause a second.
constexpr size_t kWorldTemperature = 0x2028 + 0x30;
// PrisonerCalmDown (0x6AED00, prisoner) is what the game calls when a
// prisoner gives up: it ends the misconduct and drops the target. Prisoners
// are type 109; +0xA2C is the misconduct going on, 6 a riot (0x73DB8B).
constexpr size_t kObjectType = 0x40;
constexpr int32_t kTypePrisoner = 109;
constexpr size_t kPrisonerMisconduct = 0xA2C;
constexpr int32_t kMisconductRiot = 6;
// The work queue (World+0xE8) holds its jobs as pointers at +0x48, how many
// at +0x54. A job has its id at +0x18 and its type at +0x20. A workman who
// has done the work calls WorkQueueFinish (0x799AD0, queue, id): the job
// takes effect (0x7A99C0) and leaves the queue. The types are the names in
// a save: 1 Construct, 2 InstallObject, 6 DismantleObject.
constexpr size_t kWorldWorkQueue = 0xE8;
// What the prison has on order from its suppliers (SupplyChain, its Order in
// a save): a std::vector<int>, one count for each object type. The game
// loads it onto trucks once a game hour.
constexpr size_t kWorldSupplyOrders = 0x600;
// The object types building is made of.
constexpr int32_t kTypeBrick = 78;
constexpr int32_t kTypeConcrete = 79;
constexpr int32_t kTypeSteel = 80;
// NumCellsX and NumCellsY of a save, as the world keeps them.
constexpr size_t kWorldCellsX = 0x60;
constexpr size_t kWorldCellsY = 0x64;
constexpr int32_t kMaxCells = 4096;
constexpr size_t kQueueJobs = 0x48;
constexpr size_t kQueueCount = 0x54;
constexpr size_t kJobId = 0x18;
constexpr size_t kJobType = 0x20;
// The object type an install job puts in place (ObjType in a save).
constexpr size_t kJobObjectType = 0x4C;
// The game's object type names, a std::string for each type number: the
// table its SupplyChain writes its Order with (0x72F3D7).
constexpr size_t kObjectTypeNames = 0xE085C0;
constexpr int32_t kJobConstruct = 1;
constexpr int32_t kJobInstall = 2;
constexpr int32_t kJobDismantle = 6;
constexpr int32_t kMaxJobs = 1000000;
// A finished job can queue the next step of the same building.
constexpr int kBuildingRounds = 16;
// The game reports every finished job to the server, three messages each, so
// one call finishes only this many. The caller asks again until none is left.
constexpr int32_t kBuildingJobsPerCall = 100;
// The game's own forced riot (ForceRiot in a save, World+0x4610) is one line
// in the prisoner's update (0x6B735D): misconduct 6 for every prisoner
// PrisonerStaysOut (0x6B0100, prisoner) does not hold back. StartRiot does
// that write for the prisoners it picks and leaves the switch alone, so no
// save ever carries it.

// World::Update (0x7BB360) adds to TimeIndex (World+0x80, minutes) and starts
// the hourly and daily work when that very step passes an hour. So the clock
// stops just short of every hour and the game itself walks over it.
constexpr size_t kWorldTimeIndex = 0x80;
constexpr size_t kWorldSpeed = 0x88;
constexpr double kShortOf = 0.02;
constexpr double kMinutesPerHour = 60;
constexpr double kMinutesPerDay = 1440;

using EmergencyChangeFn = void(__fastcall*)(void* unused, int32_t type, int32_t sector, uint8_t on);
using LockdownToggleFn = void(__fastcall*)(void* world);
using CalmDownFn = void(__fastcall*)(void* prisoner);
using IsStaffTypeFn = bool(__fastcall*)(int32_t type);
using StaysOutFn = bool(__fastcall*)(void* prisoner);
using FinishJobFn = void(__fastcall*)(void* queue, int32_t id);
using ContentActiveFn = bool(__fastcall*)(int32_t content, bool anyPlayer);

EmergencyChangeFn g_emergencyChange = nullptr;
LockdownToggleFn g_lockdownToggle = nullptr;
CalmDownFn g_calmDown = nullptr;
IsStaffTypeFn g_isStaffType = nullptr;
StaysOutFn g_staysOut = nullptr;
FinishJobFn g_finishJob = nullptr;
ContentActiveFn g_contentActive = nullptr;
LogFn g_log = nullptr;
const uint8_t* g_clockWorld = nullptr;
double g_clockTarget = 0;

template <typename T>
T Field(const uint8_t* base, size_t offset) {
    T value{};
    std::memcpy(&value, base + offset, sizeof(value));
    return value;
}

template <typename T>
void SetField(uint8_t* base, size_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof(value));
}

// Every object in the world, as visit(object).
template <typename Visit>
void EachObject(const uint8_t* world, Visit visit) {
    const uint8_t* objects = world + world_events::kWorldObjects;
    const int32_t size = Field<int32_t>(objects, world_events::kSlotSize);
    if (size <= 0 || size > world_events::kMaxObjectSlots) {
        return;
    }
    for (int32_t i = 0; i < size; ++i) {
        const auto* items = Field<uint8_t* const*>(objects, world_events::kSlotItems);
        const auto* used = Field<const uint8_t*>(objects, world_events::kSlotUsed);
        if (items != nullptr && used != nullptr && used[i] != 0 && items[i] != nullptr) {
            visit(items[i]);
        }
    }
}

} // namespace

bool Install(uint8_t* emergencyChange, uint8_t* lockdownToggle, uint8_t* calmDown, uint8_t* isStaffType,
             uint8_t* staysOut, uint8_t* finishJob, LogFn log) {
    g_log = log;
    const bool ok = emergencyChange != nullptr && lockdownToggle != nullptr && calmDown != nullptr &&
                    isStaffType != nullptr && staysOut != nullptr && finishJob != nullptr &&
                    std::memcmp(emergencyChange + kPackArgument, kPackArgumentBytes, sizeof(kPackArgumentBytes)) == 0 &&
                    emergencyChange[kPackCall] == 0xE8;
    if (ok) {
        g_contentActive = reinterpret_cast<ContentActiveFn>(emergencyChange + kPackCall + 5 +
                                                            Field<int32_t>(emergencyChange, kPackCall + 1));
        g_lockdownToggle = reinterpret_cast<LockdownToggleFn>(lockdownToggle);
        g_calmDown = reinterpret_cast<CalmDownFn>(calmDown);
        g_isStaffType = reinterpret_cast<IsStaffTypeFn>(isStaffType);
        g_staysOut = reinterpret_cast<StaysOutFn>(staysOut);
        g_finishJob = reinterpret_cast<FinishJobFn>(finishJob);
        g_emergencyChange = reinterpret_cast<EmergencyChangeFn>(emergencyChange);
    }
    if (log != nullptr) {
        log(ok ? "event=game-orders-installed ok=1" : "event=game-orders-installed ok=0 reason=bytes");
    }
    return ok;
}

bool SetLockdown(bool on) {
    uint8_t* world = game_view::WorldObject();
    if (g_emergencyChange == nullptr || world == nullptr) {
        return false;
    }
    if (world[world_events::kWorldBySector] != 0 && g_contentActive(kSectorPack, true)) {
        const size_t everywhere = world_events::kWorldEmergencies + kEmergencyLockdown * world_events::kEmergencyRowBytes;
        if (on ? world[everywhere] == 0 : world_events::EmergencyActive(world, kEmergencyLockdown)) {
            g_emergencyChange(nullptr, kEmergencyLockdown, on ? kEverySector : kNoSector, 1);
        }
    } else if ((world[kWorldLockdown] != 0) != on) {
        g_lockdownToggle(world);
    }
    return (world[kWorldLockdown] != 0) == on;
}

int32_t CalmRiot() {
    uint8_t* world = game_view::WorldObject();
    if (g_calmDown == nullptr || world == nullptr) {
        return -1;
    }
    int32_t calmed = 0;
    EachObject(world, [&calmed](uint8_t* object) {
        if (Field<int32_t>(object, kObjectType) == kTypePrisoner &&
            Field<int32_t>(object, kPrisonerMisconduct) == kMisconductRiot) {
            g_calmDown(object);
            ++calmed;
        }
    });
    SetField<float>(world, kWorldTemperature, 0.0f);
    return calmed;
}

int32_t StartRiot(int32_t count) {
    uint8_t* world = game_view::WorldObject();
    if (g_staysOut == nullptr || world == nullptr || count < 0) {
        return -1;
    }
    std::vector<uint8_t*> ready;
    EachObject(world, [&ready](uint8_t* object) {
        if (Field<int32_t>(object, kObjectType) == kTypePrisoner &&
            Field<int32_t>(object, kPrisonerMisconduct) != kMisconductRiot && !g_staysOut(object)) {
            ready.push_back(object);
        }
    });
    const size_t started = count == 0 ? ready.size() : (std::min)(static_cast<size_t>(count), ready.size());
    for (size_t i = 0; i < started; ++i) {
        SetField<int32_t>(ready[i * ready.size() / started], kPrisonerMisconduct, kMisconductRiot);
    }
    return static_cast<int32_t>(started);
}

namespace {

// The objects /build put in place and whose own delivery is not called off
// yet, by type: each one was ordered when it was planned and now arrives for
// nothing. One of them stands for one object on the order or one box, never
// both.
std::map<int32_t, int32_t> g_installedByBuild;

}

int32_t FinishBuilding() {
    uint8_t* world = game_view::WorldObject();
    if (g_finishJob == nullptr || world == nullptr) {
        return -1;
    }
    uint8_t* queue = world + kWorldWorkQueue;
    // The building jobs in the queue now, by their ids, and what each install
    // job installs.
    std::map<int32_t, int32_t> installs;
    const auto waiting = [queue, &installs](std::vector<int32_t>& ids) {
        ids.clear();
        const int32_t count = Field<int32_t>(queue, kQueueCount);
        const auto* jobs = Field<uint8_t* const*>(queue, kQueueJobs);
        if (count <= 0 || count > kMaxJobs || jobs == nullptr) {
            return;
        }
        for (int32_t i = 0; i < count; ++i) {
            if (jobs[i] == nullptr) {
                continue;
            }
            const int32_t type = Field<int32_t>(jobs[i], kJobType);
            if (type == kJobConstruct || type == kJobInstall || type == kJobDismantle) {
                ids.push_back(Field<int32_t>(jobs[i], kJobId));
                if (type == kJobInstall) {
                    installs[ids.back()] = Field<int32_t>(jobs[i], kJobObjectType);
                }
            }
        }
    };
    // A job the game does not finish stays in the queue. It is not counted,
    // so a caller that asks until nothing is finished comes to an end, and it
    // is left out from then on, so a hundred such jobs do not keep the ones
    // behind them waiting. When nothing else is left they get another try:
    // what stood in their way may be gone.
    static std::set<int32_t> stuck;
    std::set<int32_t> tried;
    std::vector<int32_t> ids;
    int32_t finished = 0;
    for (int round = 0; round < kBuildingRounds && finished < kBuildingJobsPerCall; ++round) {
        waiting(ids);
        std::vector<int32_t> batch;
        for (const int32_t id : ids) {
            if (finished + static_cast<int32_t>(batch.size()) >= kBuildingJobsPerCall) {
                break;
            }
            if (stuck.count(id) == 0 && tried.insert(id).second) {
                batch.push_back(id);
            }
        }
        if (batch.empty()) {
            break;
        }
        for (const int32_t id : batch) {
            g_finishJob(queue, id);
        }
        waiting(ids);
        const std::set<int32_t> left(ids.begin(), ids.end());
        for (const int32_t id : batch) {
            if (left.count(id) == 0) {
                ++finished;
                if (const auto install = installs.find(id); install != installs.end() && install->second > 0) {
                    ++g_installedByBuild[install->second];
                }
            } else {
                stuck.insert(id);
            }
        }
    }
    if (tried.empty()) {
        stuck.clear();
        return 0;
    }
    // Ids of jobs that are gone mean nothing any more.
    waiting(ids);
    const std::set<int32_t> left(ids.begin(), ids.end());
    for (auto it = stuck.begin(); it != stuck.end();) {
        it = left.count(*it) == 0 ? stuck.erase(it) : std::next(it);
    }
    return finished;
}

int32_t CancelBuildingOrders() {
    uint8_t* world = game_view::WorldObject();
    if (world == nullptr) {
        return -1;
    }
    auto* begin = Field<int32_t*>(world, kWorldSupplyOrders);
    auto* end = Field<int32_t*>(world, kWorldSupplyOrders + sizeof(void*));
    if (begin == nullptr || end < begin) {
        return -1;
    }
    const auto types = static_cast<size_t>(end - begin);
    int32_t cancelled = 0;
    for (const int32_t type : {kTypeBrick, kTypeConcrete, kTypeSteel}) {
        if (static_cast<size_t>(type) < types && begin[type] > 0) {
            cancelled += begin[type];
            begin[type] = 0;
        }
    }
    // One for each object /build put in place, as far as it is still on
    // order. What comes off the order no longer has a box to look for.
    for (auto& [type, count] : g_installedByBuild) {
        if (static_cast<size_t>(type) < types && begin[type] > 0 && count > 0) {
            const int32_t off = (std::min)(begin[type], count);
            begin[type] -= off;
            count -= off;
            cancelled += off;
        }
    }
    return cancelled;
}

bool TakeInstalledByBuild(int32_t type) {
    const auto found = g_installedByBuild.find(type);
    if (found == g_installedByBuild.end() || found->second <= 0) {
        return false;
    }
    --found->second;
    return true;
}

std::string InstalledByBuild(bool forget) {
    std::string list;
    const auto* module = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const uint8_t* world = game_view::WorldObject();
    const uint8_t* names = module != nullptr ? Field<const uint8_t*>(module, kObjectTypeNames) : nullptr;
    if (world != nullptr && names != nullptr) {
        const auto* begin = Field<const int32_t*>(world, kWorldSupplyOrders);
        const auto* end = Field<const int32_t*>(world, kWorldSupplyOrders + sizeof(void*));
        const size_t types = begin != nullptr && end > begin ? static_cast<size_t>(end - begin) : 0;
        for (const auto& [type, count] : g_installedByBuild) {
            if (static_cast<size_t>(type) >= types || count <= 0) {
                continue;
            }
            // An MSVC std::string: its text in place below 16 bytes of room.
            const uint8_t* entry = names + static_cast<size_t>(type) * 32;
            const auto size = Field<uint64_t>(entry, 0x10);
            const auto room = Field<uint64_t>(entry, 0x18);
            const char* text = room >= 16 ? Field<const char*>(entry, 0) : reinterpret_cast<const char*>(entry);
            if (text == nullptr || size == 0 || size > 64) {
                continue;
            }
            list += (list.empty() ? "" : ",") + std::string(text, static_cast<size_t>(size)) + "=" +
                    std::to_string(count) + "=" + std::to_string(type);
        }
    }
    if (forget) {
        g_installedByBuild.clear();
    }
    return list;
}

std::string ObjectList(bool prisoners) {
    const uint8_t* world = game_view::WorldObject();
    std::string ids;
    if (g_isStaffType == nullptr || world == nullptr) {
        return ids;
    }
    EachObject(world, [&ids, prisoners](const uint8_t* object) {
        const int32_t type = Field<int32_t>(object, kObjectType);
        if (prisoners ? type == kTypePrisoner : type != kTypePrisoner && !g_isStaffType(type)) {
            if (!ids.empty()) {
                ids += ',';
            }
            ids += std::to_string(Field<int32_t>(object, world_events::kObjectUnique));
        }
    });
    return ids;
}

std::string ObjectsOf(ObjectKind kind) {
    const uint8_t* world = game_view::WorldObject();
    std::string ids;
    if (g_isStaffType == nullptr || world == nullptr) {
        return ids;
    }
    EachObject(world, [&ids, kind](const uint8_t* object) {
        const int32_t type = Field<int32_t>(object, kObjectType);
        if (kind == ObjectKind::Staff ? type != kTypePrisoner && g_isStaffType(type) : type == 0) {
            if (!ids.empty()) {
                ids += ',';
            }
            ids += std::to_string(Field<int32_t>(object, world_events::kObjectUnique));
        }
    });
    return ids;
}

bool WorldSize(int32_t& width, int32_t& height) {
    const uint8_t* world = game_view::WorldObject();
    if (world == nullptr) {
        return false;
    }
    width = Field<int32_t>(world, kWorldCellsX);
    height = Field<int32_t>(world, kWorldCellsY);
    return width > 0 && height > 0 && width <= kMaxCells && height <= kMaxCells;
}

bool RunClockTo(int32_t minuteOfDay) {
    const uint8_t* world = game_view::WorldObject();
    if (world == nullptr || minuteOfDay < 0 || minuteOfDay >= static_cast<int32_t>(kMinutesPerDay) ||
        !(Field<float>(world, kWorldSpeed) > 0)) {
        return false;
    }
    const double now = Field<double>(world, kWorldTimeIndex);
    if (!std::isfinite(now) || now < 0) {
        return false;
    }
    double target = std::floor(now / kMinutesPerDay) * kMinutesPerDay + minuteOfDay;
    if (target <= now) {
        target += kMinutesPerDay;
    }
    g_clockWorld = world;
    g_clockTarget = target;
    return true;
}

void OnFrame(bool simulating) {
    if (g_clockWorld == nullptr) {
        return;
    }
    uint8_t* world = simulating ? game_view::WorldObject() : nullptr;
    const double now = world != nullptr ? Field<double>(world, kWorldTimeIndex) : 0;
    if (world == nullptr || world != g_clockWorld || now >= g_clockTarget) {
        if (g_log != nullptr) {
            char line[96];
            std::snprintf(line, sizeof(line), "event=game-clock-moved ok=%d minutes=%.2f",
                          world != nullptr && world == g_clockWorld ? 1 : 0, now);
            g_log(line);
        }
        g_clockWorld = nullptr;
        return;
    }
    if (!(Field<float>(world, kWorldSpeed) > 0)) {
        return; // Paused, or a world transfer: the rest follows after it.
    }
    const double hour = (std::floor(now / kMinutesPerHour) + 1) * kMinutesPerHour;
    const double stop = (std::min)(hour, g_clockTarget) - kShortOf;
    if (now < stop) {
        SetField<double>(world, kWorldTimeIndex, stop);
    }
}

size_t ObjectsNear(float x, float y, float radius, NearObject* out, size_t capacity) {
    const uint8_t* world = game_view::WorldObject();
    if (g_isStaffType == nullptr || world == nullptr || capacity == 0) {
        return 0;
    }
    size_t count = 0;
    EachObject(world, [&](const uint8_t* object) {
        const float dx = Field<float>(object, world_events::kObjectPosX) - x;
        const float dy = Field<float>(object, world_events::kObjectPosY) - y;
        const float distance = std::sqrt(dx * dx + dy * dy);
        if (!(distance <= radius) || (count == capacity && distance >= out[count - 1].distance)) {
            return;
        }
        const int32_t type = Field<int32_t>(object, kObjectType);
        NearObject found;
        found.id = Field<int32_t>(object, world_events::kObjectUnique);
        found.person = type == kTypePrisoner || g_isStaffType(type);
        found.distance = distance;
        size_t at = count < capacity ? count++ : count - 1;
        for (; at > 0 && out[at - 1].distance > distance; --at) {
            out[at] = out[at - 1];
        }
        out[at] = found;
    });
    return count;
}

} // namespace prisonmp::game_orders
