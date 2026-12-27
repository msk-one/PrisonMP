#pragma once

#include <cstddef>
#include <cstdint>

// What an admin can order in the simulating game's world: a lockdown, an end
// to a riot, a later hour. Game thread only, and only on the simulating game.
namespace prisonmp::game_orders {

using LogFn = void (*)(const char* line);

struct NearObject {
    int32_t id = 0;
    // A prisoner or a member of staff.
    bool person = false;
    float distance = 0;
};

// The addresses are the EmergencyChange, LockdownToggle, PrisonerCalmDown and
// IsStaffType signatures. False (wrong bytes) leaves every order unavailable.
bool Install(uint8_t* emergencyChange, uint8_t* lockdownToggle, uint8_t* calmDown, uint8_t* isStaffType, LogFn log);
// Every door locked down, or the lockdown over in every sector. True when the
// prison is in the state asked for.
bool SetLockdown(bool on);
// Every rioting prisoner gives up and the prison's temperature starts again
// at 0. How many gave up, -1 when unavailable.
int32_t CalmRiot();
// Holds the prison's temperature at its top for this many seconds, so
// prisoners join a riot as they do when a prison boils over. False without
// a world.
bool StartRiot(int32_t seconds);
// Runs the clock ahead to the next time it shows this minute of the day
// (0-1439), over the next frames. False without a world or in a paused game.
bool RunClockTo(int32_t minuteOfDay);
// Objects within radius cells of a point, nearest first.
size_t ObjectsNear(float x, float y, float radius, NearObject* out, size_t capacity);
// Game thread, every frame.
void OnFrame(bool simulating);

} // namespace prisonmp::game_orders
