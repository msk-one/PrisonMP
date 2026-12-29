#include "game_utilities.h"

#include "game_view.h"
#include "world_events.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace prisonmp::game_utilities {

namespace {

// The handler of PowerCellModified (0x3C6520): ..., add rcx, 0xB38 (the
// electricity system in the world) at +29, jmp SetWire (0x699600) at +36.
constexpr size_t kPowerAdd = 29;
constexpr size_t kPowerJump = 36;
// The handler of WaterCellModified (0x3C65C0): add rcx, 0x1628 (the water
// system) at +33, jmp SetPipe (0x76A1C0) at +44.
constexpr size_t kWaterAdd = 33;
constexpr size_t kWaterJump = 44;
constexpr uint8_t kAddRcx[] = {0x48, 0x81, 0xC1};

// Electricity keeps a cell of 40 bytes for each cell of the world, the cells
// at +0x78 (0x699C40); a cell's +3 says whether a cable lies there.
constexpr size_t kElectricityCells = 0x78;
constexpr size_t kElectricityCellBytes = 40;
constexpr size_t kCellCable = 3;
// Power reaches well beyond the cable itself, and how far is the game's own
// business: whether an object has power is asked of the object (its Powered,
// by the caller), not worked out from the cables here.
// Water starts with its grid: the cells, 0x58 bytes each, at +0, the width
// at +0x18 and the height at +0x1C (0x3C17D0). A cell has its pipe at +0
// (PipeType in a save: 1 small, 2 large) and its valve at +4.
constexpr size_t kWaterCells = 0x0;
constexpr size_t kWaterWidth = 0x18;
constexpr size_t kWaterHeight = 0x1C;
constexpr size_t kWaterCellBytes = 0x58;
constexpr int32_t kPipeSmall = 1;
constexpr int32_t kPipeLarge = 2;
// A workman who finished a pipe tells the other games through the network
// interface (application +0xF78), slot 0x118: x, y and the cell (0x769A3F).
// SetWire sends its own message.
constexpr size_t kAppNetwork = 0xF78;
constexpr size_t kSendWaterCellSlot = 0x118;
// NumCellsX and NumCellsY of a save, as the world keeps them.
constexpr size_t kWorldCellsX = 0x60;
constexpr size_t kWorldCellsY = 0x64;
constexpr int32_t kMaxSide = 1024;
// The game's object type names, a std::string for each type number, and the
// prison's order with one count for each type, which says how many there are.
constexpr size_t kObjectTypeNames = 0xE085C0;
constexpr size_t kWorldSupplyOrders = 0x600;
constexpr size_t kObjectType = 0x40;
// The last cells to an object are small pipe: water for what stands on it,
// and no large pipe under a cell for a tunnel to follow.
constexpr int32_t kSmallPipeRun = 6;

using SetWireFn = void(__fastcall*)(void* electricity, int32_t x, int32_t y, uint8_t cable);
using SetPipeFn = void(__fastcall*)(void* water, int32_t x, int32_t y, int32_t pipe, uint8_t valve);
using SendWaterCellFn = void(__fastcall*)(void* network, int32_t x, int32_t y, const void* cell);

SetWireFn g_setWire = nullptr;
SetPipeFn g_setPipe = nullptr;
size_t g_worldElectricity = 0;
size_t g_worldWater = 0;

// What uses power in the stock game. A cable under something that does not
// is harmless, so the list is wide. Objects of mods are not on it.
constexpr const char* kPowerUsers[] = {
    "Light", "LightGreen", "LightRed", "Lamp", "FloodLight", "StreetLamp", "WallLight", "Cooker", "Fridge",
    "TallFridge", "ElectricChair", "MetalDetector", "PhoneBooth", "Tv", "LargeTv", "Cctv", "CctvCamo", "CctvMonitor",
    "DoorControlSystem", "PhoneMonitor", "Servo", "LogicCircuit", "LogicBridge", "DoorTimer", "PressurePad",
    "StatusLight", "LaundryMachine", "IroningBoard", "IroningBoardShort", "WorkshopSaw", "WorkshopPress",
    "CarpenterTable", "VisitorTable", "VisitorTableSecure", "WaterPumpStation", "WaterStationLagged", "WaterBoiler",
    "WaterBoilerLagged", "PowerSwitch", "Sprinkler", "Radio", "PASystem", "ArcadeCabinet", "DrinkMachine",
    "CoffeeMachine", "SnackMachine", "WaterCooler", "ComputerStation", "Treadmill", "Fan", "ScannerMachine",
    "ScannerMonitor", "SearchLight", "AdvancedSearchLight", "TrackingMonitor", "HealthMonitor", "Router",
    "VideoCallBooth", "CinemaProjector", "CinemaScreen", "Oven", "DoughMixer", "TattooRemovalMachine", "FireAlarm",
    "WeatherMachine", "WeatherAntenna", "SonicDeterrent", "BathroomHandDryer", "Boombox", "BoomBoxRoundhouse",
    "RemoteDoor", "RemoteDoorOrange", "RemoteDoorRed", "RemoteDoorMaroon", "RemoteDoorBlack", "RemoteDoorYellow",
    "RemoteDoorWhite", "KeycardDoor", "KeycardDoorLarge", "CameraPillar", "Chandelier", "OrnateLantern"};
constexpr const char* kPowerSources[] = {"PowerStation"};
constexpr const char* kWaterUsers[] = {"Toilet",      "ShowerHead",        "ShowerPillar", "Sink",
                                       "BathroomSink", "LaundryMachine",    "WaterBoiler",  "WaterBoilerLagged",
                                       "Sprinkler",   "CropSprinkler",     "DrinkingFountain", "WaterCooler"};
constexpr const char* kWaterSources[] = {"WaterPumpStation", "WaterStationLagged"};

template <typename T>
T Field(const void* base, size_t offset) {
    T value{};
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

// The type numbers of these names in the running game.
template <size_t N>
std::unordered_set<int32_t> TypesOf(const uint8_t* world, const char* const (&names)[N]) {
    std::unordered_set<int32_t> types;
    const auto* module = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const uint8_t* table = module != nullptr ? Field<const uint8_t*>(module, kObjectTypeNames) : nullptr;
    const auto* begin = Field<const int32_t*>(world, kWorldSupplyOrders);
    const auto* end = Field<const int32_t*>(world, kWorldSupplyOrders + sizeof(void*));
    const size_t count = begin != nullptr && end > begin ? static_cast<size_t>(end - begin) : 0;
    if (table == nullptr || count == 0 || count > 4096) {
        return types;
    }
    std::unordered_map<std::string_view, int32_t> numbers;
    for (size_t type = 0; type < count; ++type) {
        // An MSVC std::string: its text in place below 16 bytes of room.
        const uint8_t* entry = table + type * 32;
        const auto size = Field<uint64_t>(entry, 0x10);
        const auto room = Field<uint64_t>(entry, 0x18);
        const char* text = room >= 16 ? Field<const char*>(entry, 0) : reinterpret_cast<const char*>(entry);
        if (text != nullptr && size > 0 && size <= 64) {
            numbers.emplace(std::string_view(text, static_cast<size_t>(size)), static_cast<int32_t>(type));
        }
    }
    for (const char* name : names) {
        if (const auto found = numbers.find(name); found != numbers.end()) {
            types.insert(found->second);
        }
    }
    return types;
}

struct Plan {
    const uint8_t* world = nullptr;
    // Cell numbers (y * width + x) in the order they are laid, and for water
    // the pipe of each.
    std::vector<int32_t> cells;
    std::vector<uint8_t> pipes;
    size_t next = 0;
    int32_t width = 0;
    int32_t sources = 0;
    int32_t wanted = 0;
    int32_t unreached = 0;
    bool made = false;
};

Plan g_wires;
Plan g_water;

struct Shape {
    int32_t width = 0;
    int32_t height = 0;
    bool Good() const { return width > 0 && height > 0 && width <= kMaxSide && height <= kMaxSide; }
    int32_t Cells() const { return width * height; }
};

Shape WorldShape(const uint8_t* world) {
    return Shape{Field<int32_t>(world, kWorldCellsX), Field<int32_t>(world, kWorldCellsY)};
}

// The cells of the objects of these types, one for each object: all of
// them, or those whose unique id is in only. ids gets their unique ids.
std::vector<int32_t> CellsOf(const uint8_t* world, const Shape& shape, const std::unordered_set<int32_t>& types,
                             const std::unordered_set<int32_t>* only = nullptr, std::vector<int32_t>* ids = nullptr) {
    std::vector<int32_t> cells;
    const uint8_t* objects = world + world_events::kWorldObjects;
    const int32_t size = Field<int32_t>(objects, world_events::kSlotSize);
    const auto* items = Field<uint8_t* const*>(objects, world_events::kSlotItems);
    const auto* used = Field<const uint8_t*>(objects, world_events::kSlotUsed);
    if (size <= 0 || size > world_events::kMaxObjectSlots || items == nullptr || used == nullptr) {
        return cells;
    }
    for (int32_t i = 0; i < size; ++i) {
        const uint8_t* object = used[i] != 0 ? items[i] : nullptr;
        if (object == nullptr || types.count(Field<int32_t>(object, kObjectType)) == 0) {
            continue;
        }
        const int32_t unique = Field<int32_t>(object, world_events::kObjectUnique);
        if (only != nullptr && only->count(unique) == 0) {
            continue;
        }
        const float x = Field<float>(object, world_events::kObjectPosX);
        const float y = Field<float>(object, world_events::kObjectPosY);
        if (!std::isfinite(x) || !std::isfinite(y)) {
            continue;
        }
        const auto cx = static_cast<int32_t>(std::floor(x));
        const auto cy = static_cast<int32_t>(std::floor(y));
        if (cx >= 0 && cy >= 0 && cx < shape.width && cy < shape.height) {
            cells.push_back(cy * shape.width + cx);
            if (ids != nullptr) {
                ids->push_back(unique);
            }
        }
    }
    return cells;
}

constexpr int32_t kNone = -1;
constexpr int kSteps[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};

// From every source outward, over what is laid already at no cost: for each
// cell the source it belongs to and the cell before it on the way there.
// separate keeps the sources apart (power); without it they are one network.
void Spread(const Shape& shape, const std::vector<uint8_t>& laid, const std::vector<int32_t>& sources, bool separate,
            std::vector<int32_t>& owner, std::vector<int32_t>& before) {
    owner.assign(static_cast<size_t>(shape.Cells()), kNone);
    before.assign(static_cast<size_t>(shape.Cells()), kNone);
    std::deque<int32_t> open;
    // What is laid and connected to a source belongs to it from the start.
    for (size_t s = 0; s < sources.size(); ++s) {
        const int32_t label = separate ? static_cast<int32_t>(s) : 0;
        if (owner[static_cast<size_t>(sources[s])] != kNone) {
            continue;
        }
        std::vector<int32_t> stack = {sources[s]};
        owner[static_cast<size_t>(sources[s])] = label;
        while (!stack.empty()) {
            const int32_t cell = stack.back();
            stack.pop_back();
            open.push_back(cell);
            const int32_t x = cell % shape.width;
            const int32_t y = cell / shape.width;
            for (const auto& step : kSteps) {
                const int32_t nx = x + step[0];
                const int32_t ny = y + step[1];
                if (nx < 0 || ny < 0 || nx >= shape.width || ny >= shape.height) {
                    continue;
                }
                const int32_t next = ny * shape.width + nx;
                if (laid[static_cast<size_t>(next)] != 0 && owner[static_cast<size_t>(next)] == kNone) {
                    owner[static_cast<size_t>(next)] = label;
                    stack.push_back(next);
                }
            }
        }
    }
    while (!open.empty()) {
        const int32_t cell = open.front();
        open.pop_front();
        const int32_t x = cell % shape.width;
        const int32_t y = cell / shape.width;
        for (const auto& step : kSteps) {
            const int32_t nx = x + step[0];
            const int32_t ny = y + step[1];
            if (nx < 0 || ny < 0 || nx >= shape.width || ny >= shape.height) {
                continue;
            }
            const int32_t next = ny * shape.width + nx;
            if (owner[static_cast<size_t>(next)] == kNone) {
                owner[static_cast<size_t>(next)] = owner[static_cast<size_t>(cell)];
                before[static_cast<size_t>(next)] = cell;
                // A stretch that lies there and hangs on no source yet goes
                // to whoever reaches it first, whole: it comes at no cost,
                // and two sources must not meet in it.
                if (laid[static_cast<size_t>(next)] != 0) {
                    open.push_front(next);
                } else {
                    open.push_back(next);
                }
            }
        }
    }
}

// The plan for one utility. pipe(cell) says what lies there now, 0 for
// nothing. Power lays 1 everywhere; water lays small pipe near what uses it
// and large pipe before that.
template <typename Laid>
void Make(Plan& plan, const uint8_t* world, const Shape& shape, const std::vector<int32_t>& sources,
          const std::vector<int32_t>& users, bool power, Laid laidAt) {
    plan = Plan{};
    plan.world = world;
    plan.width = shape.width;
    plan.sources = static_cast<int32_t>(sources.size());
    plan.wanted = static_cast<int32_t>(users.size());
    plan.made = true;
    if (sources.empty() || users.empty()) {
        return;
    }
    std::vector<uint8_t> laid(static_cast<size_t>(shape.Cells()), 0);
    for (int32_t cell = 0; cell < shape.Cells(); ++cell) {
        laid[static_cast<size_t>(cell)] = static_cast<uint8_t>(laidAt(cell));
    }
    std::vector<int32_t> owner;
    std::vector<int32_t> before;
    Spread(shape, laid, sources, power, owner, before);
    // 0 nothing, else the pipe wanted there (1 for a cable).
    std::vector<uint8_t> want(static_cast<size_t>(shape.Cells()), 0);
    for (const int32_t source : sources) {
        if (laid[static_cast<size_t>(source)] == 0) {
            want[static_cast<size_t>(source)] = power ? 1 : static_cast<uint8_t>(kPipeLarge);
        }
    }
    for (const int32_t user : users) {
        int32_t steps = 0;
        for (int32_t cell = user; cell != kNone; cell = before[static_cast<size_t>(cell)], ++steps) {
            const uint8_t pipe = power ? 1 : static_cast<uint8_t>(steps < kSmallPipeRun ? kPipeSmall : kPipeLarge);
            const uint8_t now = laid[static_cast<size_t>(cell)];
            // A cable is a cable. A pipe that is there stays unless the trunk
            // wants a large one where a small one lies.
            if (now == 0 || (!power && pipe == kPipeLarge && now == kPipeSmall)) {
                want[static_cast<size_t>(cell)] = (std::max)(want[static_cast<size_t>(cell)], pipe);
            }
        }
    }
    if (power) {
        // Two stations on one network trip each other: a cell next to the
        // cable of another station is left out.
        for (int32_t cell = 0; cell < shape.Cells(); ++cell) {
            if (want[static_cast<size_t>(cell)] == 0) {
                continue;
            }
            const int32_t x = cell % shape.width;
            const int32_t y = cell / shape.width;
            for (const auto& step : kSteps) {
                const int32_t nx = x + step[0];
                const int32_t ny = y + step[1];
                if (nx < 0 || ny < 0 || nx >= shape.width || ny >= shape.height) {
                    continue;
                }
                const int32_t next = ny * shape.width + nx;
                if (owner[static_cast<size_t>(next)] == owner[static_cast<size_t>(cell)]) {
                    continue;
                }
                // Next to a cable that lies there, this one never goes. Of
                // two that are planned, the one of the earlier station goes.
                if (laid[static_cast<size_t>(next)] != 0 ||
                    (want[static_cast<size_t>(next)] != 0 &&
                     owner[static_cast<size_t>(next)] > owner[static_cast<size_t>(cell)])) {
                    want[static_cast<size_t>(cell)] = 0;
                    break;
                }
            }
        }
    }
    // What still hangs on a source, walked from the sources so that the
    // cells are laid outward and nothing is left over that leads nowhere.
    std::vector<uint8_t> reached(static_cast<size_t>(shape.Cells()), 0);
    std::deque<int32_t> open;
    for (const int32_t source : sources) {
        if (reached[static_cast<size_t>(source)] == 0) {
            reached[static_cast<size_t>(source)] = 1;
            open.push_back(source);
        }
    }
    while (!open.empty()) {
        const int32_t cell = open.front();
        open.pop_front();
        if (want[static_cast<size_t>(cell)] != 0) {
            plan.cells.push_back(cell);
            plan.pipes.push_back(want[static_cast<size_t>(cell)]);
        }
        const int32_t x = cell % shape.width;
        const int32_t y = cell / shape.width;
        for (const auto& step : kSteps) {
            const int32_t nx = x + step[0];
            const int32_t ny = y + step[1];
            if (nx < 0 || ny < 0 || nx >= shape.width || ny >= shape.height) {
                continue;
            }
            const int32_t next = ny * shape.width + nx;
            if (reached[static_cast<size_t>(next)] == 0 &&
                (laid[static_cast<size_t>(next)] != 0 || want[static_cast<size_t>(next)] != 0)) {
                reached[static_cast<size_t>(next)] = 1;
                open.push_back(next);
            }
        }
    }
    for (const int32_t user : users) {
        if (reached[static_cast<size_t>(user)] == 0) {
            ++plan.unreached;
        }
    }
}

Result Report(const Plan& plan, int32_t placed) {
    Result result;
    result.placed = placed;
    result.left = static_cast<int32_t>(plan.cells.size() - plan.next);
    result.sources = plan.sources;
    result.wanted = plan.wanted;
    result.unreached = plan.unreached;
    return result;
}

} // namespace

bool Install(uint8_t* powerHandler, uint8_t* waterHandler, LogFn log) {
    const bool ok = powerHandler != nullptr && waterHandler != nullptr &&
                    std::memcmp(powerHandler + kPowerAdd, kAddRcx, sizeof(kAddRcx)) == 0 &&
                    powerHandler[kPowerJump] == 0xE9 &&
                    std::memcmp(waterHandler + kWaterAdd, kAddRcx, sizeof(kAddRcx)) == 0 &&
                    waterHandler[kWaterJump] == 0xE9;
    if (ok) {
        g_worldElectricity = Field<uint32_t>(powerHandler, kPowerAdd + sizeof(kAddRcx));
        g_worldWater = Field<uint32_t>(waterHandler, kWaterAdd + sizeof(kAddRcx));
        g_setWire = reinterpret_cast<SetWireFn>(powerHandler + kPowerJump + 5 + Field<int32_t>(powerHandler, kPowerJump + 1));
        g_setPipe = reinterpret_cast<SetPipeFn>(waterHandler + kWaterJump + 5 + Field<int32_t>(waterHandler, kWaterJump + 1));
    }
    if (log != nullptr) {
        log(ok ? "event=game-utilities-installed ok=1" : "event=game-utilities-installed ok=0 reason=bytes");
    }
    return ok;
}

namespace {

template <size_t N>
std::string IdsOf(const char* const (&names)[N]) {
    std::string list;
    const uint8_t* world = game_view::WorldObject();
    if (world == nullptr) {
        return list;
    }
    const Shape shape = WorldShape(world);
    if (!shape.Good()) {
        return list;
    }
    std::vector<int32_t> ids;
    CellsOf(world, shape, TypesOf(world, names), nullptr, &ids);
    for (const int32_t id : ids) {
        list += (list.empty() ? "" : ",") + std::to_string(id);
    }
    return list;
}

} // namespace

std::string PowerStations() {
    return IdsOf(kPowerSources);
}

std::string PowerUsers() {
    return IdsOf(kPowerUsers);
}

Result AutoWire(int32_t max, const std::string& without) {
    uint8_t* world = game_view::WorldObject();
    if (g_setWire == nullptr || world == nullptr || max <= 0) {
        return Result{};
    }
    const Shape shape = WorldShape(world);
    uint8_t* electricity = world + g_worldElectricity;
    const uint8_t* cells = Field<const uint8_t*>(electricity, kElectricityCells);
    if (!shape.Good() || cells == nullptr) {
        return Result{};
    }
    if (!g_wires.made || g_wires.world != world || g_wires.width != shape.width || g_wires.next >= g_wires.cells.size()) {
        std::unordered_set<int32_t> only;
        for (size_t at = 0; at < without.size();) {
            size_t end = without.find(',', at);
            end = end == std::string::npos ? without.size() : end;
            if (end > at && end - at <= 10) {
                only.insert(std::atoi(without.substr(at, end - at).c_str()));
            }
            at = end + 1;
        }
        Make(g_wires, world, shape, CellsOf(world, shape, TypesOf(world, kPowerSources)),
             CellsOf(world, shape, TypesOf(world, kPowerUsers), &only), true, [cells](int32_t cell) {
                 return cells[static_cast<size_t>(cell) * kElectricityCellBytes + kCellCable] != 0 ? 1 : 0;
             });
    }
    int32_t placed = 0;
    while (placed < max && g_wires.next < g_wires.cells.size()) {
        const int32_t cell = g_wires.cells[g_wires.next++];
        g_setWire(electricity, cell % shape.width, cell / shape.width, 1);
        ++placed;
    }
    const Result result = Report(g_wires, placed);
    if (result.left == 0) {
        g_wires.made = false;
    }
    return result;
}

Result AutoWater(int32_t max) {
    uint8_t* world = game_view::WorldObject();
    uint8_t* app = game_view::AppObject();
    if (g_setPipe == nullptr || world == nullptr || app == nullptr || max <= 0) {
        return Result{};
    }
    const Shape shape = WorldShape(world);
    uint8_t* water = world + g_worldWater;
    const uint8_t* cells = Field<const uint8_t*>(water, kWaterCells);
    void* network = Field<void*>(app, kAppNetwork);
    if (!shape.Good() || cells == nullptr || network == nullptr || Field<int32_t>(water, kWaterWidth) != shape.width ||
        Field<int32_t>(water, kWaterHeight) != shape.height) {
        return Result{};
    }
    if (!g_water.made || g_water.world != world || g_water.width != shape.width || g_water.next >= g_water.cells.size()) {
        Make(g_water, world, shape, CellsOf(world, shape, TypesOf(world, kWaterSources)),
             CellsOf(world, shape, TypesOf(world, kWaterUsers)), false, [cells](int32_t cell) {
                 const int32_t pipe = Field<int32_t>(cells, static_cast<size_t>(cell) * kWaterCellBytes);
                 return pipe == kPipeSmall || pipe == kPipeLarge ? pipe : 0;
             });
    }
    const auto send = reinterpret_cast<SendWaterCellFn>(
        Field<void*>(Field<const uint8_t*>(network, 0), kSendWaterCellSlot));
    int32_t placed = 0;
    while (placed < max && g_water.next < g_water.cells.size()) {
        const int32_t cell = g_water.cells[g_water.next];
        const uint8_t pipe = g_water.pipes[g_water.next++];
        const uint8_t* now = cells + static_cast<size_t>(cell) * kWaterCellBytes;
        // The valve of a cell stays as it is.
        g_setPipe(water, cell % shape.width, cell / shape.width, pipe, Field<uint8_t>(now, 4));
        send(network, cell % shape.width, cell / shape.width, now);
        ++placed;
    }
    const Result result = Report(g_water, placed);
    if (result.left == 0) {
        g_water.made = false;
    }
    return result;
}

} // namespace prisonmp::game_utilities
