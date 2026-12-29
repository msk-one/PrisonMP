#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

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

// The addresses are the EmergencyChange, LockdownToggle, PrisonerCalmDown,
// IsStaffType, PrisonerStaysOut and WorkQueueFinish signatures. False (wrong
// bytes) leaves every order unavailable.
bool Install(uint8_t* emergencyChange, uint8_t* lockdownToggle, uint8_t* calmDown, uint8_t* isStaffType,
             uint8_t* staysOut, uint8_t* finishJob, LogFn log);
// Every door locked down, or the lockdown over in every sector. True when the
// prison is in the state asked for.
bool SetLockdown(bool on);
// Every rioting prisoner gives up and the prison's temperature starts again
// at 0. How many gave up, -1 when unavailable.
int32_t CalmRiot();
// Prisoners start a riot at once: this many, spread over the prison, or
// everyone for 0. Those the game keeps out of a forced riot stay out. How
// many started, -1 when unavailable.
int32_t StartRiot(int32_t count);
// What waits to be built, installed or dismantled is done at once, as if a
// workman had just finished each job, up to 100 jobs a call. How many jobs,
// -1 when unavailable.
int32_t FinishBuilding();
// Takes the concrete, bricks and steel the prison has on order off the order:
// how many, -1 when unavailable. Game thread.
int32_t CancelBuildingOrders();
// The objects FinishBuilding put in place whose own delivery is not called
// off yet, as "Bed=3=17,Toilet=3=42": the game's name, how many, the type
// number. With forget the count starts over. Game thread.
std::string InstalledByBuild(bool forget);
// One delivery of that type is being called off: false when none is left to.
bool TakeInstalledByBuild(int32_t type);
// The ids of the world's prisoners, or of every object that is neither a
// prisoner nor staff, as "ID,ID,...". Empty without a world.
std::string ObjectList(bool prisoners);
// "ID,ID,..." of the staff for kStaff, of the objects without a type for
// kTypeless: what a save's mods would have been, loaded as plain objects.
enum class ObjectKind : int32_t { Staff = 3, Typeless = 4 };
std::string ObjectsOf(ObjectKind kind);
// How many cells the world is wide and high. False without a world.
bool WorldSize(int32_t& width, int32_t& height);
// Runs the clock ahead to the next time it shows this minute of the day
// (0-1439), over the next frames. False without a world or in a paused game.
bool RunClockTo(int32_t minuteOfDay);
// Objects within radius cells of a point, nearest first.
size_t ObjectsNear(float x, float y, float radius, NearObject* out, size_t capacity);
// Game thread, every frame.
void OnFrame(bool simulating);

} // namespace prisonmp::game_orders
