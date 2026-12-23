#include "game_watch.h"

#include "game_view.h"
#include "world_events.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace prisonmp::game_watch {

namespace {

// World layout (Prison Architect64.exe cc460fc4), from the save writer
// (0x7CA890 calls the misconduct writer 0x6140B0 with World+0xED0) and the
// report constructor (0x6153C0) and writers (0x6179B0, 0x6165F0):
// misconduct +0x38 reports (slot array: size at +4, items at +8, used flags
// at +0x10), +0x6C TotalDeathCount; a report has its entries at +0x28
// (items) and +0x34 (count) and PrisonerId at +0x18 (.u, then .i at +0x1C);
// an entry has its type at +0 and its quantity at +4.
constexpr size_t kWorldMisconduct = 0xED0;
constexpr size_t kReports = 0x38;
constexpr size_t kDeaths = 0x6C;
constexpr size_t kSlotSize = 4;
constexpr size_t kSlotItems = 8;
constexpr size_t kSlotUsed = 0x10;
constexpr size_t kReportPrisonerUnique = 0x18;
constexpr size_t kReportPrisonerIndex = 0x1C;
constexpr size_t kReportEntries = 0x28;
constexpr size_t kReportEntryCount = 0x34;
constexpr size_t kEntryType = 0;
constexpr size_t kEntryQuantity = 4;
// Prison state flags: lockdown at World+0x4612 (saved as DoorsLockedDown,
// recomputed each update by 0x7BC6F9 from the emergency table at
// World+0x44C8 that 0x1F7230 sets); weapons free and bang up from the
// emergency table itself (world_events.h). The riot banner (0x73EEE0) draws from
// World+0x2028: +0xBC set while a riot is underway, +0x54 the rioting
// prisoners as a float.
constexpr size_t kWorldLockdown = 0x4612;
constexpr size_t kWorldRiot = 0x2028;
constexpr size_t kRiotActive = 0xBC;
constexpr size_t kRiotPrisoners = 0x54;
// The event log (EventLoggingSystem at World+0x4100, writer 0x5802A0):
// LoggedEvents is a vector at World+0x4148 (begin, end) of 80-byte events,
// written by 0x57FAF0: type +0, gID +4, gID2 +8, tIdx (double) +0x10,
// loc +0x18/+0x1C, en1.u +0x20, en1.i +0x24. The save keeps the last 100;
// the live list grows. Each type has its own logger: 0 and 1 (0x580420,
// prisoner or staff death, called by 0x542FE0), 14 (0x580D50, called by the
// release handler 0x754110 that counts ReleasedPrisoners), 16 (0x580EB0,
// called by 0x6AB400 next to the PrisonerEscaped handler 0x754820).
constexpr size_t kWorldLogBegin = 0x4148;
constexpr size_t kWorldLogEnd = 0x4150;
constexpr size_t kLogEventBytes = 80;
constexpr size_t kLogType = 0;
constexpr size_t kLogTime = 0x10;
constexpr size_t kLogX = 0x18;
constexpr size_t kLogY = 0x1C;
constexpr size_t kLogEntity = 0x20;
constexpr size_t kLogEntityIndex = 0x24;
constexpr size_t kMaxLogEvents = 4096;
constexpr int32_t kLogPrisonerDied = 0;
constexpr int32_t kLogStaffDied = 1;
constexpr int32_t kLogPrisonerReleased = 14;
constexpr int32_t kLogPrisonerEscaped = 16;
constexpr int32_t kMaxReports = 1 << 20;
constexpr int32_t kMaxEntries = 1 << 16;
constexpr int kScanFrames = 30;
constexpr size_t kMaxEventsPerScan = 16;
constexpr size_t kMaxQueued = 256;

constexpr const char* kTypes[] = {
    "None",           "Complaint",         "Destruction",     "EscapeAttempt",       "InjuredPrisoner",
    "InjuredStaff",   "SeriousInjury",     "Intoxicated",     "Murder",              "ContrabandWeapons",
    "ContrabandTools", "ContrabandNarcotics", "ProducedNarcotics", "ContrabandLuxuries",
};

struct Slot {
    int32_t prisoner;
    int32_t index;
    int32_t entries;
    const uint8_t* const* items;
};

struct Seen {
    int32_t prisoner = -1;
    int32_t entries = 0;
};

struct Found {
    int32_t prisoner;
    int32_t index;
    int32_t type;
    float quantity;
};

struct LogEvent {
    int32_t type;
    double time;
    float x;
    float y;
    int32_t entity;
    int32_t index;
};

struct State {
    bool lockdown;
    bool weaponsFree;
    bool bangup;
    bool riot;
    int32_t rioters;
};

std::vector<Seen> g_seen;
bool g_baseline = false;
int32_t g_deaths = -1;
State g_state{};
double g_logTime = -1;
size_t g_logAtTime = 0;
int g_frames = 0;
std::mutex g_lock;
std::vector<GameEvent> g_queue;
world_events::LastPositions g_lastPositions;

template <typename T>
T At(const uint8_t* base, size_t offset) {
    T value{};
    std::memcpy(&value, base + offset, sizeof(T));
    return value;
}

// Reads the report slots (prisoner, entry count, pointer to the entries)
// under SEH; false on any fault.
bool ReadSlots(const uint8_t* misconduct, Slot* slots, int32_t capacity, int32_t& size, int32_t& deaths) {
    __try {
        const uint8_t* reports = misconduct + kReports;
        size = At<int32_t>(reports, kSlotSize);
        deaths = At<int32_t>(misconduct, kDeaths);
        if (size < 0 || size > kMaxReports || size > capacity) {
            return false;
        }
        const auto* items = At<const uint8_t* const*>(reports, kSlotItems);
        const auto* used = At<const uint8_t*>(reports, kSlotUsed);
        for (int32_t i = 0; i < size; ++i) {
            slots[i] = Slot{-1, -1, 0, nullptr};
            const uint8_t* report = used != nullptr && used[i] != 0 && items != nullptr ? items[i] : nullptr;
            if (report == nullptr) {
                continue;
            }
            const int32_t count = At<int32_t>(report, kReportEntryCount);
            slots[i].prisoner = At<int32_t>(report, kReportPrisonerUnique);
            slots[i].index = At<int32_t>(report, kReportPrisonerIndex);
            slots[i].entries = count >= 0 && count <= kMaxEntries ? count : 0;
            slots[i].items = At<const uint8_t* const*>(report, kReportEntries);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadEntry(const uint8_t* const* items, int32_t index, int32_t& type, float& quantity) {
    __try {
        const uint8_t* entry = items != nullptr ? items[index] : nullptr;
        if (entry == nullptr) {
            return false;
        }
        type = At<int32_t>(entry, kEntryType);
        quantity = At<float>(entry, kEntryQuantity);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void Queue(GameEvent event) {
    std::lock_guard<std::mutex> guard(g_lock);
    if (g_queue.size() < kMaxQueued) {
        g_queue.push_back(std::move(event));
    }
}

ScriptValue Number(double value) {
    ScriptValue out;
    out.type = ScriptValueType::Number;
    out.numberValue = value;
    return out;
}

ScriptValue Bool(bool value) {
    ScriptValue out;
    out.type = ScriptValueType::Bool;
    out.boolValue = value;
    return out;
}

bool ReadState(const uint8_t* world, State& out) {
    __try {
        const uint8_t* riot = world + kWorldRiot;
        const float rioters = At<float>(riot, kRiotPrisoners);
        out.lockdown = At<uint8_t>(world, kWorldLockdown) != 0;
        out.weaponsFree = world_events::WeaponsFree(world);
        out.bangup = world_events::Bangup(world);
        out.riot = At<uint8_t>(riot, kRiotActive) != 0;
        out.rioters = std::isfinite(rioters) && rioters >= 0 && rioters < 100000 ? static_cast<int32_t>(rioters) : 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void ScanState(const uint8_t* world) {
    State now{};
    if (!ReadState(world, now)) {
        return;
    }
    if (g_baseline) {
        if (now.lockdown != g_state.lockdown) {
            Queue(GameEvent{"lockdown_changed", {Bool(now.lockdown)}});
        }
        if (now.weaponsFree != g_state.weaponsFree) {
            Queue(GameEvent{"weapons_free_changed", {Bool(now.weaponsFree)}});
        }
        if (now.bangup != g_state.bangup) {
            Queue(GameEvent{"bangup_changed", {Bool(now.bangup)}});
        }
        if (now.riot != g_state.riot || (now.riot && now.rioters != g_state.rioters)) {
            Queue(GameEvent{"riot_changed", {Bool(now.riot), ScriptInteger(now.riot ? now.rioters : 0)}});
        }
    }
    g_state = now;
}

bool ReadLog(const uint8_t* world, LogEvent* events, size_t capacity, size_t& count) {
    __try {
        const uint8_t* begin = At<const uint8_t*>(world, kWorldLogBegin);
        const uint8_t* end = At<const uint8_t*>(world, kWorldLogEnd);
        if (begin == nullptr || end < begin || static_cast<size_t>(end - begin) % kLogEventBytes != 0) {
            return false;
        }
        const size_t total = static_cast<size_t>(end - begin) / kLogEventBytes;
        count = total < capacity ? total : capacity;
        begin += (total - count) * kLogEventBytes;
        for (size_t i = 0; i < count; ++i) {
            const uint8_t* event = begin + i * kLogEventBytes;
            events[i] = LogEvent{At<int32_t>(event, kLogType),   At<double>(event, kLogTime),
                                 At<float>(event, kLogX),        At<float>(event, kLogY),
                                 At<int32_t>(event, kLogEntity), At<int32_t>(event, kLogEntityIndex)};
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void QueueLogEvent(const LogEvent& event) {
    const char* name = nullptr;
    switch (event.type) {
    case kLogPrisonerDied:
        name = "prisoner_died";
        break;
    case kLogStaffDied:
        name = "staff_died";
        break;
    case kLogPrisonerReleased:
        name = "prisoner_released";
        break;
    case kLogPrisonerEscaped:
        name = "prisoner_escaped";
        break;
    default:
        return;
    }
    if (event.entity <= 0) {
        return;
    }
    float x = event.x;
    float y = event.y;
    if (!std::isfinite(x) || !std::isfinite(y) || (x == 0 && y == 0)) {
        if (!game_view::ObjectPosition(event.entity, event.index, x, y) &&
            !g_lastPositions.Find(event.entity, event.index, x, y)) {
            x = -1;
            y = -1;
        }
    }
    Queue(GameEvent{name,
                    {ScriptInteger(event.entity), Number(static_cast<double>(x)), Number(static_cast<double>(y))}});
}

// The log is appended in time order and trimmed from the front, so the new
// events are the tail past the last time seen (and past the events already
// seen at that same time).
void ScanLog(const uint8_t* world) {
    static std::vector<LogEvent> events(kMaxLogEvents);
    size_t count = 0;
    if (!ReadLog(world, events.data(), events.size(), count) || count == 0) {
        return;
    }
    size_t start = count;
    while (start > 0 && events[start - 1].time > g_logTime) {
        --start;
    }
    size_t atTime = 0;
    while (start - atTime > 0 && events[start - atTime - 1].time == g_logTime) {
        ++atTime;
    }
    if (atTime > g_logAtTime) {
        start -= atTime - g_logAtTime;
    }
    if (g_baseline) {
        for (size_t i = start, sent = 0; i < count && sent < kMaxEventsPerScan; ++i, ++sent) {
            QueueLogEvent(events[i]);
        }
    }
    g_logTime = events[count - 1].time;
    g_logAtTime = 0;
    for (size_t i = count; i > 0 && events[i - 1].time == g_logTime; --i) {
        ++g_logAtTime;
    }
}

// After the log: the next scan's releases and escapes look up where the
// prisoner was in this one.
void RememberPositions(const uint8_t* world) {
    __try {
        if (!g_lastPositions.Update(world)) {
            g_lastPositions.Clear();
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_lastPositions.Clear();
    }
}

void ScanMisconduct(const uint8_t* world) {
    static std::vector<Slot> slots(4096);
    int32_t size = 0;
    int32_t deaths = 0;
    if (!ReadSlots(world + kWorldMisconduct, slots.data(), static_cast<int32_t>(slots.size()), size, deaths)) {
        if (size > static_cast<int32_t>(slots.size()) && size <= kMaxReports) {
            slots.resize(static_cast<size_t>(size) * 2);
        }
        return;
    }
    if (g_seen.size() < static_cast<size_t>(size)) {
        g_seen.resize(static_cast<size_t>(size));
    }
    std::vector<Found> found;
    for (int32_t i = 0; i < size; ++i) {
        Seen& seen = g_seen[static_cast<size_t>(i)];
        const Slot& slot = slots[static_cast<size_t>(i)];
        if (slot.prisoner != seen.prisoner) {
            seen.prisoner = slot.prisoner;
            seen.entries = g_baseline ? 0 : slot.entries;
        }
        if (slot.entries < seen.entries) {
            seen.entries = slot.entries;
        }
        while (seen.entries < slot.entries) {
            int32_t type = 0;
            float quantity = 0;
            const int32_t index = seen.entries++;
            if (g_baseline && found.size() < kMaxEventsPerScan && ReadEntry(slot.items, index, type, quantity)) {
                found.push_back(Found{slot.prisoner, slot.index, type, quantity});
            }
        }
    }
    for (const Found& item : found) {
        const bool known = item.type >= 0 && item.type < static_cast<int32_t>(std::size(kTypes));
        float x = -1;
        float y = -1;
        if (!game_view::ObjectPosition(item.prisoner, item.index, x, y)) {
            x = -1;
            y = -1;
        }
        Queue(GameEvent{"misconduct",
                        {ScriptInteger(item.prisoner), ScriptString(known ? kTypes[item.type] : "Unknown"),
                         Number(static_cast<double>(item.quantity)), Number(static_cast<double>(x)),
                         Number(static_cast<double>(y))}});
    }
    if (g_baseline && deaths != g_deaths && deaths >= 0) {
        Queue(GameEvent{"deaths_changed", {ScriptInteger(deaths)}});
    }
    g_deaths = deaths;
}

void Scan() {
    const uint8_t* world = game_view::WorldObject();
    if (world == nullptr) {
        g_baseline = false;
        return;
    }
    ScanMisconduct(world);
    ScanState(world);
    ScanLog(world);
    RememberPositions(world);
    g_baseline = true;
}

} // namespace

void OnFrame(bool active) {
    if (!active) {
        g_baseline = false;
        g_seen.clear();
        g_frames = 0;
        g_logTime = -1;
        g_logAtTime = 0;
        g_lastPositions.Clear();
        return;
    }
    if (++g_frames < kScanFrames) {
        return;
    }
    g_frames = 0;
    Scan();
}

std::vector<GameEvent> Drain() {
    std::lock_guard<std::mutex> guard(g_lock);
    std::vector<GameEvent> out;
    out.swap(g_queue);
    return out;
}

} // namespace prisonmp::game_watch
