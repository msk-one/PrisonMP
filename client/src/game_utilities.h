#pragma once

#include <cstdint>
#include <string>

// Cables and water pipes laid by the game that runs the prison, for /auto wire
// and /auto water. The game tells every other player about each cell itself,
// as it does when workmen finish a utility job.
namespace prisonmp::game_utilities {

using LogFn = void (*)(const char* line);

// powerHandler and waterHandler are the game's handlers for the
// PowerCellModified and WaterCellModified messages: each names where its
// system lives in the world and jumps to the function that sets a cell.
// False leaves both commands unavailable.
bool Install(uint8_t* powerHandler, uint8_t* waterHandler, LogFn log);

struct Result {
    // Cells laid by this call, -1 when unavailable (not installed, no world).
    int32_t placed = -1;
    // Cells of the plan still to lay: call again after a moment.
    int32_t left = 0;
    // Power stations or water pumps found.
    int32_t sources = 0;
    // Objects that want a cable or a pipe, and how many of them the plan
    // could not reach.
    int32_t wanted = 0;
    int32_t unreached = 0;
};

// "ID,ID,..." of the power stations, and of the objects that use power. The
// caller asks the game which of them are on and which have power.
std::string PowerStations();
std::string PowerUsers();

// The first call plans: a cable from the nearest power station to each of
// the objects in without ("ID,ID,...", those that have no power), each
// station with an area of its own because two stations on one network trip
// each other. Every call lays up to max cells of the plan; without is only
// read when a plan is made. Game thread only.
Result AutoWire(int32_t max, const std::string& without);
// The same for water: large pipe from the pump stations as the trunk, small
// pipe for the last cells to each toilet, shower, sink and the like.
Result AutoWater(int32_t max);

} // namespace prisonmp::game_utilities
