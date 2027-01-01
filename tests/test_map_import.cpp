#include "test_support.h"

#include "prisonmp/map_import.h"
#include "prisonmp/world_directory.h"

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::string ReadSource(const std::string& relativePath) {
    std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/" + relativePath, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::vector<uint8_t> Binary(const prisonmp::Directory& dir) {
    std::vector<uint8_t> out;
    std::string error;
    Check(prisonmp::SerializeDirectoryBinary(dir, out, error));
    return out;
}

bool IsMapSection(const std::string& name) {
    for (const char* map : {"Cells", "Objects", "Rooms", "Electricity", "Water", "Construction", "Sectors", "Patrols",
                            "RoadDeliveryStop"}) {
        if (name == map) {
            return true;
        }
    }
    return false;
}

// A played prison in small: two cells, a room, things built, people, a
// truck, loose items, an object of a mod the server does not run, zones
// with guards posted, a patrol point, and a bank account deep in the red
// with cheats on.
const char kPlayedSave[] =
    "Version              The_Jailhouse_1.02  \n"
    "NumCellsX            40  \n"
    "NumCellsY            30  \n"
    "OriginW              40  \n"
    "OriginH              30  \n"
    "TimeIndex            99999.5  \n"
    "ObjectId.next        900  \n"
    "UnlimitedFunds       true  \n"
    "CheatsEnabled        true  \n"
    "Balance              -1170000  \n"
    "BEGIN Cells      \n"
    "    BEGIN \"0 0\"        Mat ConcreteFloor  Con 100.0000  Room.i 0  Room.u 500  END\n"
    "    BEGIN \"0 1\"        Mat BrickWall  Con 100.0000  END\n"
    "END\n"
    "BEGIN Objects    \n"
    "    Size                 12  \n"
    "    BEGIN \"[i 0]\"      Id.i 0  Id.u 100  Type Bed  Pos.x 0.5  Pos.y 0.5  Owner.i 2  Owner.u 102  END\n"
    "    BEGIN \"[i 1]\"      Id.i 1  Id.u 101  Type JailDoor  CellId.i 0  CellId.u 500  JobId 7  Door.i -1  Door.u -1  END\n"
    "    BEGIN \"[i 2]\"      \n"
    "        Id.i                 2  \n"
    "        Id.u                 102  \n"
    "        Type                 Prisoner  \n"
    "        BEGIN Bio        Forname Adam  END\n"
    "    END\n"
    "    BEGIN \"[i 3]\"      Id.i 3  Id.u 103  Type Guard  END\n"
    "    BEGIN \"[i 4]\"      Id.i 4  Id.u 104  Type SupplyTruck  END\n"
    "    BEGIN \"[i 5]\"      Id.i 5  Id.u 105  Type Stack  Contents Brick  Quantity 20  END\n"
    "    BEGIN \"[i 6]\"      Id.i 6  Id.u 106  Type Servo  Door.i 1  Door.u 101  TriggeredBy.i 3  TriggeredBy.u 103  END\n"
    "    BEGIN \"[i 7]\"      Id.i 7  Id.u 107  Pos.x 3.5  END\n"
    "    BEGIN \"[i 8]\"      Id.i 8  Id.u 108  Type ModFountain  END\n"
    "    BEGIN \"[i 9]\"      Id.i 9  Id.u 109  Type ModCrate  Loaded true  CarrierId.i 4  CarrierId.u 104  END\n"
    "    BEGIN \"[i 10]\"     \n"
    "        Id.i                 10  \n"
    "        Id.u                 110  \n"
    "        Type                 ModWarden  \n"
    "        BEGIN Bio        Forname Eve  END\n"
    "    END\n"
    "    BEGIN \"[i 11]\"     Id.i 11  Id.u 111  Type Garbage  END\n"
    "END\n"
    "BEGIN Rooms      \n"
    "    Size                 1  \n"
    "    BEGIN \"[i 0]\"      Id.i 0  Id.u 500  RoomType Cell  Entity.i 2  Entity.u 102  END\n"
    "END\n"
    "BEGIN Mods       \n"
    "    BEGIN Mod        Name Fountains  END\n"
    "END\n"
    "BEGIN SupplyChain \n"
    "    BEGIN Order      Brick 400  END\n"
    "END\n"
    "BEGIN Finance    Balance -1170000  BankLoan 50000  END\n"
    "BEGIN Patrols    \n"
    "    BEGIN \"3 4 0\"      Set true  Visit 5253.801  PatrolType 0  LastVisitor.i 3  LastVisitor.u 103  END\n"
    "    BEGIN Stations   \n"
    "        BEGIN i          Pos.x 3  Pos.y 4  EntityType Guard  Visitor.i 3  Visitor.u 103  END\n"
    "    END\n"
    "END\n"
    "BEGIN Electricity \n"
    "    BEGIN \"0 0 1\"      END\n"
    "END\n"
    "BEGIN Research   \n"
    "    BEGIN Deployment Desired true  Progress 1.000000  END\n"
    "END\n"
    "BEGIN Construction \n"
    "    nextjobId            8  \n"
    "    BEGIN Jobs       \n"
    "        Size                 1  \n"
    "        BEGIN \"[i 0]\"      Id 7  Type BuildObject  END\n"
    "    END\n"
    "    BEGIN PlanningJobs Size 0  END\n"
    "END\n"
    "BEGIN Sectors    \n"
    "    NextSectorId         3  \n"
    "    BEGIN Sectors    \n"
    "        BEGIN i          \n"
    "            id                   1  \n"
    "            ManualTargets        true  \n"
    "            Room.i               0  \n"
    "            Room.u               500  \n"
    "            Zone                 StaffOnly  \n"
    "            BEGIN Stations   \n"
    "                BEGIN i          Pos.x 0  Pos.y 0  Guard.i 3  Guard.u 103  END\n"
    "            END\n"
    "            BEGIN DogStations END\n"
    "        END\n"
    "        BEGIN i          id 2  END\n"
    "    END\n"
    "END\n"
    "BEGIN Gangs      \n"
    "    BEGIN Gang       Name Reds  END\n"
    "END\n"
    "BEGIN RoadDeliveryStop \n"
    "    BEGIN DeliveryZones \n"
    "        BEGIN i          Id.i 0  Id.u 500  END\n"
    "    END\n"
    "END\n";

prisonmp::Directory Parse(const std::string& text) {
    prisonmp::Directory root;
    std::string error;
    Check(prisonmp::ParsePlainTextDirectory(text, root, error));
    return root;
}

const prisonmp::Directory& Object(const prisonmp::Directory& world, const char* name) {
    const prisonmp::Directory* object = world.FindSubdir("Objects")->FindSubdir(name);
    Check(object != nullptr);
    return *object;
}

} // namespace

// shared/src/fresh_prison.inc is generated from worlds/default.prison: it is
// that prison without its map, section for section.
PRISONMP_TEST(fresh_prison_is_the_default_world_without_its_map) {
    const prisonmp::Directory& fresh = prisonmp::FreshPrison();
    const prisonmp::Directory world = Parse(ReadSource("worlds/default.prison"));
    Check(world.subdirs.size() > 40 && fresh.subdirs.size() == world.subdirs.size());
    Check(fresh.data.size() == world.data.size());
    for (size_t i = 0; i < fresh.subdirs.size() && i < world.subdirs.size(); ++i) {
        const prisonmp::Directory& section = fresh.subdirs[i];
        Check(section.name == world.subdirs[i].name);
        if (IsMapSection(section.name)) {
            Check(section.data.empty() && section.subdirs.empty());
        } else {
            Check(Binary(section) == Binary(world.subdirs[i]));
        }
    }
    const prisonmp::DirectoryData* balance = fresh.FindData("Balance");
    Check(balance != nullptr && world.FindData("Balance") != nullptr);
    Check(fresh.FindSubdir("Research") != nullptr && !fresh.FindSubdir("Research")->subdirs.empty());
}

PRISONMP_TEST(map_only_world_keeps_what_was_built_in_a_new_prison) {
    const prisonmp::Directory played = Parse(kPlayedSave);
    const prisonmp::Directory& fresh = prisonmp::FreshPrison();
    prisonmp::Directory made;
    made.name = "FullSave";
    prisonmp::MapImportReport report;
    std::string error;
    Check(prisonmp::MakeMapOnlyWorld(played, made, report, error));
    Check(made.name == "FullSave");

    // What was built stays in its slot; people, the truck, loose and carried
    // things and the object without a type are left behind.
    const prisonmp::Directory* objects = made.FindSubdir("Objects");
    Check(objects != nullptr && objects->subdirs.size() == 4);
    Check(objects->FindData("Size") != nullptr && objects->FindData("Size")->intValue == 12);
    for (const char* kept : {"[i 0]", "[i 1]", "[i 6]", "[i 8]"}) {
        Check(objects->FindSubdir(kept) != nullptr);
    }
    Check(report.objectsKept == 4 && report.people == 3 && report.vehicles == 1 && report.items == 3 &&
          report.untyped == 1);

    // A reference to something left behind goes, both halves; one to what
    // stayed, and the empty one, stay.
    const prisonmp::Directory& bed = Object(made, "[i 0]");
    Check(bed.FindData("Owner.i") == nullptr && bed.FindData("Owner.u") == nullptr && bed.FindData("Pos.x") != nullptr);
    const prisonmp::Directory& door = Object(made, "[i 1]");
    Check(door.FindData("CellId.u") != nullptr && door.FindData("CellId.u")->intValue == 500);
    Check(door.FindData("JobId") == nullptr);
    Check(door.FindData("Door.u") != nullptr && door.FindData("Door.u")->intValue == -1);
    const prisonmp::Directory& servo = Object(made, "[i 6]");
    Check(servo.FindData("Door.u") != nullptr && servo.FindData("TriggeredBy.i") == nullptr &&
          servo.FindData("TriggeredBy.u") == nullptr);
    const prisonmp::Directory* room = made.FindSubdir("Rooms")->FindSubdir("[i 0]");
    Check(room != nullptr && room->FindData("Entity.i") == nullptr && room->FindData("RoomType") != nullptr);
    Check(report.rooms == 1 && report.references == 3);

    // The map's own sections are the save's.
    Check(Binary(*made.FindSubdir("Cells")) == Binary(*played.FindSubdir("Cells")));
    Check(Binary(*made.FindSubdir("Electricity")) == Binary(*played.FindSubdir("Electricity")));
    Check(Binary(*made.FindSubdir("RoadDeliveryStop")) == Binary(*played.FindSubdir("RoadDeliveryStop")));
    Check(made.FindSubdir("Water") == nullptr); // the save had no pipes, and the new prison's are not its own
    Check(made.FindData("NumCellsX")->intValue == 40 && made.FindData("NumCellsY")->intValue == 30);
    Check(made.FindData("ObjectId.next")->intValue == 900);
    // The save did not say how positions are written, which means the old way.
    Check(fresh.FindData("ObjectsCentreAligned") != nullptr && made.FindData("ObjectsCentreAligned") == nullptr);

    // Zones stay, the guards posted to them do not. The same for patrols.
    const prisonmp::Directory* sectors = made.FindSubdir("Sectors")->FindSubdir("Sectors");
    Check(sectors != nullptr && sectors->subdirs.size() == 2);
    const prisonmp::Directory& zone = sectors->subdirs[0];
    Check(zone.FindData("Zone") != nullptr && zone.FindData("Zone")->stringValue == "StaffOnly");
    Check(zone.FindData("ManualTargets") == nullptr && zone.FindData("Room.u") != nullptr);
    Check(zone.FindSubdir("Stations") != nullptr && zone.FindSubdir("Stations")->subdirs.empty());
    Check(made.FindSubdir("Sectors")->FindData("NextSectorId")->intValue == 3);
    const prisonmp::Directory* patrols = made.FindSubdir("Patrols");
    const prisonmp::Directory* point = patrols->FindSubdir("3 4 0");
    Check(point != nullptr && point->data.size() == 2 && point->FindData("Set") != nullptr &&
          point->FindData("PatrolType") != nullptr);
    Check(patrols->FindSubdir("Stations") != nullptr && patrols->FindSubdir("Stations")->subdirs.empty());
    Check(report.zonedSectors == 1 && report.patrolPoints == 1 && report.guardPosts == 2);

    // Work that was ordered is not ordered any more; the planning stays.
    const prisonmp::Directory* construction = made.FindSubdir("Construction");
    Check(construction->FindSubdir("Jobs")->subdirs.empty() && construction->FindSubdir("Jobs")->FindData("Size")->intValue == 0);
    Check(construction->FindData("nextjobId")->intValue == 0 && construction->FindSubdir("PlanningJobs") != nullptr);
    Check(report.jobs == 1);

    // Everything else is a new prison's: money, research, no cheats, no
    // unlimited funds, no mods and no gangs of the save, and the first truck
    // of a new prison with its bricks and its power station.
    Check(made.FindData("UnlimitedFunds") == nullptr && made.FindData("CheatsEnabled") == nullptr);
    Check(Binary(*made.FindSubdir("Finance")) == Binary(*fresh.FindSubdir("Finance")));
    Check(Binary(*made.FindSubdir("Research")) == Binary(*fresh.FindSubdir("Research")));
    Check(Binary(*made.FindSubdir("Intake")) == Binary(*fresh.FindSubdir("Intake")));
    Check(made.FindData("Balance") != nullptr && made.FindData("Balance")->intValue != -1170000 &&
          Binary(made).size() > 0);
    Check(made.FindData("TimeIndex") != nullptr && fresh.FindData("TimeIndex") != nullptr);
    Check(made.FindSubdir("Mods") == nullptr && made.FindSubdir("Gangs") == nullptr);
    Check(Binary(*made.FindSubdir("SupplyChain")) == Binary(*fresh.FindSubdir("SupplyChain")));
    Check(made.FindSubdir("SupplyChain")->FindSubdir("Order")->FindData("PowerStation") != nullptr);

    // The result is a save the game's formats carry: text and snapshot.
    size_t skipped = 0;
    const std::string text = prisonmp::WritePlainTextDirectory(made, &skipped);
    Check(skipped == 0);
    prisonmp::Directory again = Parse(text);
    again.name = made.name;
    Check(Binary(again) == Binary(made));
    prisonmp::WorldSnapshot snapshot;
    Check(prisonmp::BuildWorldSnapshot(made, snapshot, error) && !snapshot.chunks.empty());
    Check(prisonmp::DescribeMapImport(report) ==
          "objects=4 rooms=1 zones=1 patrol-points=1 left-people=3 left-vehicles=1 left-items=3 left-unknown=1 "
          "left-posts=2 left-jobs=1 references=3");
}

PRISONMP_TEST(map_only_world_needs_a_save) {
    prisonmp::Directory made;
    prisonmp::MapImportReport report;
    std::string error;
    Check(!prisonmp::MakeMapOnlyWorld(Parse("Version The_Jailhouse_1.02  \nBEGIN Finance Balance 5  END\n"), made, report,
                                      error));
    Check(error == "not a Prison Architect save (no Cells or Objects)");
}

// Every stock type the import leaves behind is a name the game knows, and
// nothing that is built is among them.
PRISONMP_TEST(map_only_world_leaves_no_built_type_behind) {
    std::string text = "BEGIN Cells      \nEND\nBEGIN Objects    \n";
    const char* built[] = {"Bed",   "Toilet",     "JailDoor", "Light",         "PowerStation", "Capacitor", "Tree",
                           "Cctv",  "GuardTower", "Servo",    "LaundryBasket", "DogCrate",     "Window",    "Drain",
                           "Chair", "ShopShelf",  "Cooker",   "WaterPumpStation"};
    int id = 0;
    for (const char* type : built) {
        text += "    BEGIN \"[i " + std::to_string(id) + "]\"      Id.i " + std::to_string(id) + "  Id.u " +
                std::to_string(1000 + id) + "  Type " + type + "  END\n";
        ++id;
    }
    text += "END\n";
    prisonmp::Directory made;
    prisonmp::MapImportReport report;
    std::string error;
    Check(prisonmp::MakeMapOnlyWorld(Parse(text), made, report, error));
    Check(report.objectsKept == std::size(built) && report.people + report.vehicles + report.items + report.untyped == 0);
}
