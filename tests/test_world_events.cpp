#include "world_events.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "test_support.h"

namespace {

namespace we = prisonmp::world_events;

std::vector<uint8_t> EmptyWorld() {
    return std::vector<uint8_t>(0x4800, 0);
}

void SetRowByte(std::vector<uint8_t>& world, size_t row, size_t column, uint8_t value) {
    world[we::kWorldEmergencies + row * we::kEmergencyRowBytes + column] = value;
}

template <typename T>
void Put(uint8_t* base, size_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof(T));
}

std::string ReadSource(const std::string& relativePath) {
    std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/" + relativePath, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

// The simulating player's "Choose which sectors?" dialog turns Freefire on by
// writing row 1 of the emergency table and nothing else; the old flag only
// moves on the path a joiner's button takes. With punishment by sector the
// table is what the game itself reads.
PRISONMP_TEST(weapons_free_follows_the_emergency_table_by_sector) {
    std::vector<uint8_t> world = EmptyWorld();
    world[we::kWorldBySector] = 1;
    Check(!we::WeaponsFree(world.data()));
    SetRowByte(world, we::kEmergencyWeaponsFree, 7, 1);
    Check(we::WeaponsFree(world.data()));
    // A flag left set by an earlier joiner's press does not keep it on.
    SetRowByte(world, we::kEmergencyWeaponsFree, 7, 0);
    world[we::kWorldWeaponsFree] = 1;
    Check(!we::WeaponsFree(world.data()));
    // Bytes 0 and 1 of a row are not sectors.
    SetRowByte(world, we::kEmergencyWeaponsFree, 0, 1);
    SetRowByte(world, we::kEmergencyWeaponsFree, 1, 1);
    Check(!we::WeaponsFree(world.data()));
    SetRowByte(world, we::kEmergencyWeaponsFree, 13, 1);
    Check(we::WeaponsFree(world.data()));
    // Another emergency's row is not Freefire.
    std::vector<uint8_t> bangup = EmptyWorld();
    bangup[we::kWorldBySector] = 1;
    SetRowByte(bangup, we::kEmergencyBangup, 2, 1);
    Check(!we::WeaponsFree(bangup.data()) && we::Bangup(bangup.data()));
}

PRISONMP_TEST(weapons_free_reads_the_flag_without_sectors) {
    std::vector<uint8_t> world = EmptyWorld();
    Check(!we::WeaponsFree(world.data()));
    world[we::kWorldWeaponsFree] = 1;
    Check(we::WeaponsFree(world.data()));
}

// A prisoner who escapes or is released is gone from the world by the time
// the log entry is seen; the last look still has where it was.
PRISONMP_TEST(last_positions_remember_objects_that_left_the_world) {
    std::vector<uint8_t> world = EmptyWorld();
    std::vector<std::vector<uint8_t>> objects(3, std::vector<uint8_t>(0x60, 0));
    const uint8_t* items[3] = {objects[0].data(), nullptr, objects[2].data()};
    uint8_t used[3] = {1, 0, 1};
    Put<int32_t>(objects[0].data(), we::kObjectUnique, 7857625);
    Put<float>(objects[0].data(), we::kObjectPosX, 299.5f);
    Put<float>(objects[0].data(), we::kObjectPosY, 41.25f);
    Put<int32_t>(objects[2].data(), we::kObjectUnique, 42);
    Put<float>(objects[2].data(), we::kObjectPosX, 10.0f);
    Put<float>(objects[2].data(), we::kObjectPosY, 20.0f);
    Put<int32_t>(world.data(), we::kWorldObjects + we::kSlotSize, 3);
    Put<const uint8_t* const*>(world.data(), we::kWorldObjects + we::kSlotItems, items);
    Put<const uint8_t*>(world.data(), we::kWorldObjects + we::kSlotUsed, used);

    we::LastPositions last;
    float x = -1;
    float y = -1;
    Check(!last.Find(7857625, 0, x, y));
    Check(last.Update(world.data()));
    // The object leaves: its slot is freed and reused, the remembered place
    // stays until the next look.
    used[0] = 0;
    Put<int32_t>(objects[0].data(), we::kObjectUnique, 99);
    Check(last.Find(7857625, 0, x, y) && x == 299.5f && y == 41.25f);
    Check(last.Find(7857625, -1, x, y) && x == 299.5f && y == 41.25f);
    Check(last.Find(42, 1, x, y) && x == 10.0f && y == 20.0f);
    Check(!last.Find(5, -1, x, y) && !last.Find(0, -1, x, y));
    Check(last.Update(world.data()));
    Check(!last.Find(7857625, -1, x, y));
    last.Clear();
    Check(!last.Find(42, 2, x, y));
    // Not a slot list: nothing changes.
    Put<int32_t>(world.data(), we::kWorldObjects + we::kSlotSize, -1);
    Check(!last.Update(world.data()));
}

// The watcher reads both through world_events.h, and a log event without a
// position falls back to the last look before giving up.
PRISONMP_TEST(game_watch_reads_weapons_free_and_last_positions) {
    const std::string source = ReadSource("client/src/game_watch.cpp");
    Check(source.find("out.weaponsFree = world_events::WeaponsFree(world);") != std::string::npos);
    Check(source.find("out.bangup = world_events::Bangup(world);") != std::string::npos);
    Check(source.find("0x4614") == std::string::npos);
    const size_t queue = source.find("void QueueLogEvent(");
    const size_t live = source.find("game_view::ObjectPosition(event.entity, event.index, x, y)", queue);
    const size_t last = source.find("g_lastPositions.Find(event.entity, event.index, x, y)", queue);
    Check(queue != std::string::npos && live != std::string::npos && last != std::string::npos && live < last);
    const size_t scan = source.find("void Scan() {");
    const size_t log = source.find("ScanLog(world);", scan);
    const size_t remember = source.find("RememberPositions(world);", scan);
    Check(scan != std::string::npos && log != std::string::npos && remember != std::string::npos && log < remember);
}
