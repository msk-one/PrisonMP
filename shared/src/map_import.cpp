#include "prisonmp/map_import.h"

#include <algorithm>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace prisonmp {

namespace {

const char* const kFreshPrisonText[] = {
#include "fresh_prison.inc"
};

// The sections that describe the map. tools/gen_fresh_prison.py empties the
// same ones in the new prison.
constexpr std::string_view kMapSections[] = {
    "Cells", "Objects", "Rooms", "Electricity", "Water", "Construction", "Sectors", "Patrols", "RoadDeliveryStop",
};

// Values of the top level that belong to the map: its size, the plot, how
// object positions are written and the next free object id. A save without
// one of them means the game's default, so the new prison's goes then.
constexpr std::string_view kMapValues[] = {
    "NumCellsX", "NumCellsY", "OriginX", "OriginY", "OriginW", "OriginH", "ObjectId.next", "ObjectsCentreAligned",
};

// What the game's materials (materials.txt and materials_dlc.txt of the
// supported build) call an Entity, a Vehicle, or a Material or Rubbish, and
// a few loose things without such a property (fire, opened mail, droppings).
// A type that is not listed is something built, or comes from a mod: it
// stays unless the save says that it is a person or that somebody carries it.
constexpr std::string_view kPeople[] = {
    "Accountant", "Actor", "AnimalTherapist", "AppealsLawyer", "AppealsMagistrate", "ArmedGuard", "Avatar",
    "BountyHunter", "Chief", "CivilianChild", "Cook", "Doctor", "Dog", "DogHandler", "EliteOps",
    "EntityDeliveryMan", "ExecutionWitness", "Farmer", "FireSafetyTeacher", "Fireman", "Foreman", "Gardener",
    "GritterDriver", "Guard", "GymInstructor", "Janitor", "Lawyer", "Orderly", "Paramedic", "ParoleLawyer",
    "ParoleOfficer", "PestControlTeacher", "PestControlWorker", "Prisoner", "Psychiatrist", "Psychologist",
    "RehabilitatedPrisoner", "Repairman", "RestaurantCustomer", "RiotGuard", "Sniper", "Soldier",
    "SpiritualLeader", "Teacher", "TherapyAnimal", "TruckDriver", "Visitor", "Warden", "Waterman", "Workman",
    "Zombie"
};

constexpr std::string_view kVehicles[] = {
    "AirPestControlHeli", "Ambulance", "BountyHunterTrike", "ConstructionHeli", "ConstructionVan",
    "DrainageHeli", "DrainageVan", "EliteOpsHeli", "FerryBoat", "FireEngine", "FireHeli", "Hearse",
    "HearseBoat", "HearseHeli", "Limo", "ParamedicsHeli", "PestControlTruck", "PrisonBoat", "PrisonHeli",
    "PrisonerBus", "RiotVan", "RoadMaintenanceVehicle", "SoldiersHeli", "SupplyBoat", "SupplyHeli",
    "SupplyTruck", "TroopTruck", "VisitorBoat", "VisitorHeli"
};

constexpr std::string_view kItems[] = {
    "BakeryCookedProduct", "BakeryRawProduct", "Barley", "BirthdayPresent", "Bleach", "Box", "Brick",
    "Collectable", "CompostFertilizer", "Concrete", "Corn", "CrumpledPrisonerUniform", "DirtyPrisonerUniform",
    "DogDoo", "EbonyLog", "EbonyWood", "ElectricalCable", "Fire", "Flour", "FoodTray", "FoodTrayDirty",
    "FoodWaste", "GangGraffiti", "Garbage", "GrassTurf", "HeavyDutyElectricalCable", "HighQualityFertilizer",
    "Ingredients", "IngredientsCooked", "IngredientsCooking", "IngredientsSpoiled", "LibraryBookSorted",
    "LibraryBookUnsorted", "LicensePlate", "LicensePlateBlank", "Log", "LoveLetter", "LoveLetterOpened",
    "MailSatchel", "MailSorted", "MailUnsorted", "Meal", "Newspaper", "OrganicWaste", "PipeHotLagged",
    "PipeHotWater", "PipeLarge", "PipeSmall", "PipeSmallLagged", "Polaroid", "PrisonerLetter", "PrisonerMail",
    "PrisonerMailOpened", "PrisonerUniform", "Rat", "RatDroppings", "RecyclingBag",
    "RestaurantIngredientsCooking", "RestaurantMeal", "RestaurantPlateDirty", "RobotDogDoo", "Rubble",
    "RuinedBook", "SheetMetal", "ShopGoods", "Stack", "StaffFood", "StaffFoodBoxed", "Steel", "Wheat",
    "WillBeDamagedElectricalCable", "Wood"
};

template <size_t N> bool Listed(const std::string_view (&list)[N], std::string_view name) {
    return std::find(std::begin(list), std::end(list), name) != std::end(list);
}

template <size_t N> std::unordered_set<std::string_view> SetOf(const std::string_view (&list)[N]) {
    return std::unordered_set<std::string_view>(std::begin(list), std::end(list));
}

enum class ObjectKind { Built, Person, Vehicle, Item, Untyped };

ObjectKind KindOf(const Directory& object) {
    static const std::unordered_set<std::string_view> people = SetOf(kPeople);
    static const std::unordered_set<std::string_view> vehicles = SetOf(kVehicles);
    static const std::unordered_set<std::string_view> items = SetOf(kItems);
    const DirectoryData* type = object.FindData("Type");
    if (type == nullptr || type->type != DirectoryType::String || type->stringValue.empty()) {
        return ObjectKind::Untyped;
    }
    if (people.count(type->stringValue) != 0 || object.FindSubdir("Bio") != nullptr) {
        return ObjectKind::Person;
    }
    if (vehicles.count(type->stringValue) != 0) {
        return ObjectKind::Vehicle;
    }
    if (items.count(type->stringValue) != 0 || object.FindData("CarrierId.i") != nullptr ||
        object.FindData("Loaded") != nullptr || object.FindData("Carried") != nullptr) {
        return ObjectKind::Item;
    }
    return ObjectKind::Built;
}

// One text for a value whatever type the parser gave it, to compare ids.
std::string IdText(const DirectoryData& value) {
    switch (value.type) {
    case DirectoryType::Int:
        return std::to_string(value.intValue);
    case DirectoryType::UInt64:
        return std::to_string(value.uint64Value);
    case DirectoryType::String:
        return value.stringValue;
    case DirectoryType::Double:
        return std::to_string(static_cast<long long>(value.doubleValue));
    case DirectoryType::Float:
        return std::to_string(static_cast<long long>(value.floatValue));
    default:
        return std::string();
    }
}

bool EndsWith(std::string_view text, std::string_view tail) {
    return text.size() > tail.size() && text.substr(text.size() - tail.size()) == tail;
}

// The game writes a reference to an object or a room as NAME.i (its slot)
// and NAME.u (its unique id). One that names something left behind goes,
// both halves, which the game reads as no reference. An entry's own Id and
// the empty reference (-1) stay. Work on an object was done by somebody who
// is not here any more, so with jobs its JobId goes too.
void DropDeadReferences(Directory& dir, const std::unordered_set<std::string>& alive, bool jobs, size_t& dropped) {
    std::vector<std::string> gone;
    for (const DirectoryData& item : dir.data) {
        if (!EndsWith(item.name, ".u") || item.name == "Id.u") {
            continue;
        }
        const std::string base = item.name.substr(0, item.name.size() - 2);
        if (dir.FindData(base + ".i") == nullptr || (item.type == DirectoryType::Int && item.intValue < 0)) {
            continue;
        }
        if (alive.count(IdText(item)) == 0) {
            gone.push_back(base);
        }
    }
    if (!gone.empty() || jobs) {
        dropped += gone.size();
        dir.data.erase(std::remove_if(dir.data.begin(), dir.data.end(),
                                      [&gone, jobs](const DirectoryData& item) {
                                          if (jobs && item.name == "JobId") {
                                              return true;
                                          }
                                          return std::any_of(gone.begin(), gone.end(), [&item](const std::string& base) {
                                              return item.name.size() == base.size() + 2 &&
                                                     item.name.compare(0, base.size(), base) == 0 &&
                                                     (EndsWith(item.name, ".i") || EndsWith(item.name, ".u"));
                                          });
                                      }),
                       dir.data.end());
    }
    for (Directory& sub : dir.subdirs) {
        DropDeadReferences(sub, alive, jobs, dropped);
    }
}

// A list the game counts in Size: empty, with the count at zero.
size_t EmptyList(Directory& list) {
    const size_t had = list.subdirs.size();
    list.subdirs.clear();
    for (DirectoryData& item : list.data) {
        if (item.name == "Size" && item.type == DirectoryType::Int) {
            item.intValue = 0;
        }
    }
    return had;
}

void DropData(Directory& dir, std::string_view name) {
    dir.data.erase(std::remove_if(dir.data.begin(), dir.data.end(),
                                  [name](const DirectoryData& item) { return item.name == name; }),
                   dir.data.end());
}

Directory BuiltObjects(const Directory& source, std::unordered_set<std::string>& alive, MapImportReport& report) {
    Directory objects;
    objects.name = source.name;
    // Size counts the slots, and a slot's number is in the object's name and
    // its Id.i: the objects that stay keep their slots.
    objects.data = source.data;
    for (const Directory& object : source.subdirs) {
        switch (KindOf(object)) {
        case ObjectKind::Person:
            ++report.people;
            continue;
        case ObjectKind::Vehicle:
            ++report.vehicles;
            continue;
        case ObjectKind::Item:
            ++report.items;
            continue;
        case ObjectKind::Untyped:
            ++report.untyped;
            continue;
        case ObjectKind::Built:
            break;
        }
        if (const DirectoryData* id = object.FindData("Id.u")) {
            alive.insert(IdText(*id));
        }
        objects.subdirs.push_back(object);
    }
    report.objectsKept = objects.subdirs.size();
    return objects;
}

// The zones stay as they were drawn, Staff Only and the rest. The guards,
// dogs and staff posted to them were people of the old prison.
void ClearSectorPosts(Directory& section, MapImportReport& report) {
    Directory* sectors = section.FindSubdir("Sectors");
    if (sectors == nullptr) {
        return;
    }
    for (Directory& sector : sectors->subdirs) {
        for (Directory& list : sector.subdirs) {
            if (list.name == "Stations" || EndsWith(list.name, "Stations") || list.name == "Jobs") {
                report.guardPosts += EmptyList(list);
            }
        }
        DropData(sector, "ManualTargets");
        if (sector.FindData("Zone") != nullptr) {
            ++report.zonedSectors;
        }
    }
}

// A patrol point is named by its cell. Who walked it last and the guards
// assigned to the route stay behind.
void ClearPatrolVisits(Directory& section, MapImportReport& report) {
    for (Directory& point : section.subdirs) {
        if (point.name == "Stations") {
            report.guardPosts += EmptyList(point);
            continue;
        }
        point.data.erase(std::remove_if(point.data.begin(), point.data.end(),
                                        [](const DirectoryData& item) {
                                            return item.name != "Set" && item.name != "PatrolType";
                                        }),
                         point.data.end());
        ++report.patrolPoints;
    }
}

} // namespace

const Directory& FreshPrison() {
    static const Directory fresh = [] {
        std::string text;
        for (const char* part : kFreshPrisonText) {
            text += part;
        }
        Directory root;
        std::string error;
        if (!ParsePlainTextDirectory(text, root, error)) {
            root = Directory();
        }
        return root;
    }();
    return fresh;
}

bool MakeMapOnlyWorld(const Directory& source, Directory& out, MapImportReport& report, std::string& error) {
    report = MapImportReport();
    const Directory& fresh = FreshPrison();
    const Directory* sourceObjects = source.FindSubdir("Objects");
    if (source.FindSubdir("Cells") == nullptr || sourceObjects == nullptr) {
        error = "not a Prison Architect save (no Cells or Objects)";
        return false;
    }
    if (fresh.FindSubdir("Finance") == nullptr) {
        error = "this build has no new prison to put the map into";
        return false;
    }
    Directory made;
    made.name = out.name;
    for (const DirectoryData& item : fresh.data) {
        if (!Listed(kMapValues, item.name)) {
            made.data.push_back(item);
        } else if (const DirectoryData* own = source.FindData(item.name)) {
            made.data.push_back(*own);
        }
    }
    for (const std::string_view name : kMapValues) {
        const DirectoryData* own = source.FindData(name);
        if (own != nullptr && made.FindData(name) == nullptr) {
            made.data.push_back(*own);
        }
    }

    std::unordered_set<std::string> alive;
    Directory objects = BuiltObjects(*sourceObjects, alive, report);
    if (const Directory* rooms = source.FindSubdir("Rooms")) {
        report.rooms = rooms->subdirs.size();
        for (const Directory& room : rooms->subdirs) {
            if (const DirectoryData* id = room.FindData("Id.u")) {
                alive.insert(IdText(*id));
            }
        }
    }
    DropDeadReferences(objects, alive, true, report.references);

    for (const Directory& section : fresh.subdirs) {
        if (!Listed(kMapSections, section.name)) {
            made.subdirs.push_back(section);
            continue;
        }
        if (section.name == "Objects") {
            made.subdirs.push_back(std::move(objects));
            continue;
        }
        const Directory* own = source.FindSubdir(section.name);
        if (own == nullptr) {
            continue;
        }
        made.subdirs.push_back(*own);
        Directory& copy = made.subdirs.back();
        if (section.name == "Construction") {
            // What was planned stays; what was ordered and not built yet is
            // not ordered in the new prison.
            if (Directory* jobs = copy.FindSubdir("Jobs")) {
                report.jobs += EmptyList(*jobs);
            }
            for (DirectoryData& item : copy.data) {
                if (item.name == "nextjobId" && item.type == DirectoryType::Int) {
                    item.intValue = 0;
                }
            }
        } else if (section.name == "Sectors") {
            ClearSectorPosts(copy, report);
        } else if (section.name == "Patrols") {
            ClearPatrolVisits(copy, report);
        }
        if (section.name == "Rooms" || section.name == "Construction" || section.name == "Sectors" ||
            section.name == "RoadDeliveryStop") {
            DropDeadReferences(copy, alive, false, report.references);
        }
    }
    out = std::move(made);
    return true;
}

std::string DescribeMapImport(const MapImportReport& report) {
    return "objects=" + std::to_string(report.objectsKept) + " rooms=" + std::to_string(report.rooms) +
           " zones=" + std::to_string(report.zonedSectors) + " patrol-points=" + std::to_string(report.patrolPoints) +
           " left-people=" + std::to_string(report.people) + " left-vehicles=" + std::to_string(report.vehicles) +
           " left-items=" + std::to_string(report.items) + " left-unknown=" + std::to_string(report.untyped) +
           " left-posts=" + std::to_string(report.guardPosts) + " left-jobs=" + std::to_string(report.jobs) +
           " references=" + std::to_string(report.references);
}

} // namespace prisonmp
