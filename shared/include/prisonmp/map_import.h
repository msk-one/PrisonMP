#pragma once

#include "prisonmp/world_directory.h"

#include <cstddef>
#include <string>

// The map of a prison without the prison that was played on it: what was
// built goes into a new prison. "world map NAME" on the server and
// "prisonmp_world map" use it. It works on the save tree and needs no game.
//
// The map is the terrain, walls and floors (Cells), the rooms, the objects
// that were built, cables and pipes (Electricity, Water), the planning and
// clone data (Construction), the security zones (Sectors), the patrol points
// (Patrols) and where trucks stop (RoadDeliveryStop). Everything else is a
// new prison's: money, research, regime, intake, policies, grants. People,
// vehicles, loose items and the guards posted to zones and patrols stay
// behind, and so do the options the save was made with.
namespace prisonmp {

struct MapImportReport {
    size_t objectsKept = 0;
    // Left behind, by what they are.
    size_t people = 0;
    size_t vehicles = 0;
    size_t items = 0;
    size_t untyped = 0;
    // References from what was kept to something left behind, taken out.
    size_t references = 0;
    size_t jobs = 0;
    size_t guardPosts = 0;
    size_t rooms = 0;
    size_t zonedSectors = 0;
    size_t patrolPoints = 0;
};

// A new prison without a map: worlds/default.prison as it was when this
// build was made, with its map sections empty. Parsed once.
const Directory& FreshPrison();

// Writes into out a new prison with the map of source. Fails when source has
// no Cells or Objects. out's name is left as it is.
bool MakeMapOnlyWorld(const Directory& source, Directory& out, MapImportReport& report, std::string& error);

// "objects=10923 people=795 ..." for a log line.
std::string DescribeMapImport(const MapImportReport& report);

} // namespace prisonmp
