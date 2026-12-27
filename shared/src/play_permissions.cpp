#include "prisonmp/play_permissions.h"

#include "prisonmp/world_directory.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>

namespace prisonmp {

namespace {

// Every order placed with the building tools, and every hire, travels in
// stock RPC 9 (DirectoryData): a name and a zlib block, each behind a tag
// and its length. Under the name "Construction" the block
// is a directory with one entry per order in "Jobs", and an order's "Type"
// says which tool it came from: "Staff" a hire, "Objects" an object,
// "Designation" a room, and so on.
constexpr uint16_t kDirectoryDataRpc = 9;
constexpr uint8_t kFieldTag = 0x12;
constexpr size_t kMaxOrderBytes = 1024 * 1024;

struct NamedObject {
    uint16_t rpc;
    const char* object;
};

// The rest by RPC (docs/rpc-catalog.md has the names).
constexpr NamedObject kNamedObjects[] = {
    {24, "play.deployment"}, {25, "play.deployment"}, {26, "play.deployment"}, {27, "play.deployment"},
    {28, "play.deployment"}, {29, "play.deployment"}, {30, "play.deployment"}, {31, "play.deployment"},
    {111, "play.deployment"}, {112, "play.deployment"},
    {32, "play.build.planning"}, {120, "play.build.planning"},
    {33, "play.orders"}, {35, "play.orders"}, {56, "play.orders"}, {140, "play.orders"}, {141, "play.orders"},
    {34, "play.wiring"}, {92, "play.wiring"}, {93, "play.wiring"}, {107, "play.wiring"}, {108, "play.wiring"},
    {36, "play.research"}, {37, "play.research"},
    {38, "play.prisoners"}, {39, "play.prisoners"}, {40, "play.prisoners"}, {41, "play.prisoners"},
    {42, "play.prisoners"}, {46, "play.prisoners"}, {54, "play.prisoners"}, {57, "play.prisoners"},
    {126, "play.prisoners"}, {127, "play.prisoners"}, {128, "play.prisoners"}, {131, "play.prisoners"},
    {132, "play.prisoners"}, {135, "play.prisoners"}, {142, "play.prisoners"},
    {43, "play.emergency"}, {44, "play.emergency"}, {55, "play.emergency"}, {133, "play.emergency"},
    {134, "play.emergency"},
    {45, "play.staff.fire"}, {66, "play.staff.pay"}, {67, "play.staff.pay"}, {136, "play.staff.rank"},
    {137, "play.staff.rules"}, {139, "play.staff.rules"},
    {47, "play.finance"}, {48, "play.finance"}, {49, "play.finance"}, {50, "play.finance"}, {51, "play.finance"},
    {52, "play.finance"},
    {53, "play.regime"},
    {58, "play.policy"}, {59, "play.policy"}, {60, "play.policy"}, {61, "play.policy"}, {62, "play.policy"},
    {63, "play.policy"}, {64, "play.policy"}, {65, "play.policy"}, {68, "play.policy"}, {69, "play.policy"},
    {70, "play.policy"}, {71, "play.policy"}, {72, "play.policy"}, {73, "play.policy"}, {74, "play.policy"},
    {75, "play.policy"}, {102, "play.policy"}, {116, "play.policy"}, {121, "play.policy"},
    {77, "play.intake"}, {78, "play.intake"}, {79, "play.intake"}, {80, "play.intake"}, {81, "play.intake"},
    {122, "play.intake"}, {125, "play.intake"},
    {82, "play.programs"}, {83, "play.programs"}, {84, "play.programs"}, {85, "play.programs"}, {86, "play.programs"},
    {87, "play.land"},
    {98, "play.logistics"}, {99, "play.logistics"}, {100, "play.logistics"}, {101, "play.logistics"},
    {103, "play.logistics"}, {104, "play.logistics"}, {105, "play.logistics"}, {106, "play.logistics"},
    {109, "play.logistics"}, {129, "play.logistics"}, {130, "play.logistics"},
    {110, "play.spawn"},
};

struct ObjectText {
    const char* object;
    const char* text;
};

constexpr ObjectText kObjectTexts[] = {
    {"play.staff.hire", "hire staff"},
    {"play.staff.fire", "dismiss staff"},
    {"play.staff", "manage staff"},
    {"play.build.objects", "place objects"},
    {"play.build.rooms", "set rooms"},
    {"play.build.planning", "plan"},
    {"play.build", "build"},
    {"play", "do that"},
    {"play.deployment", "change the deployment"},
    {"play.orders", "give orders"},
    {"play.wiring", "change the wiring"},
    {"play.research", "change the research"},
    {"play.prisoners", "decide about prisoners"},
    {"play.emergency", "call or dismiss emergency services"},
    {"play.finance", "change the finances"},
    {"play.regime", "change the regime"},
    {"play.policy", "change the policy"},
    {"play.intake", "change the intake"},
    {"play.programs", "change the programs"},
    {"play.land", "buy land"},
    {"play.logistics", "change the logistics"},
    {"play.spawn", "spawn objects"},
};

// A field: the tag says how many bytes its length takes (0x12 one, 0x13 two,
// 0x14 four, low byte first), then the bytes.
bool ReadField(const std::vector<uint8_t>& bytes, size_t& at, size_t& begin, size_t& length) {
    if (at >= bytes.size() || bytes[at] < kFieldTag || bytes[at] > kFieldTag + 2) {
        return false;
    }
    const size_t width = size_t{1} << (bytes[at] - kFieldTag);
    ++at;
    if (width > bytes.size() - at) {
        return false;
    }
    length = 0;
    for (size_t i = 0; i < width; ++i) {
        length |= static_cast<size_t>(bytes[at + i]) << (8 * i);
    }
    at += width;
    if (length > bytes.size() - at) {
        return false;
    }
    begin = at;
    at += length;
    return true;
}

bool Inflate(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) {
        return false;
    }
    stream.next_in = const_cast<Bytef*>(data);
    stream.avail_in = static_cast<uInt>(size);
    uint8_t buffer[16384];
    int status = Z_OK;
    while (status == Z_OK) {
        stream.next_out = buffer;
        stream.avail_out = sizeof(buffer);
        status = inflate(&stream, Z_NO_FLUSH);
        const size_t made = sizeof(buffer) - stream.avail_out;
        if ((status != Z_OK && status != Z_STREAM_END) || out.size() + made > kMaxOrderBytes) {
            inflateEnd(&stream);
            return false;
        }
        out.insert(out.end(), buffer, buffer + made);
        if (made == 0 && stream.avail_in == 0 && status == Z_OK) {
            break;
        }
    }
    inflateEnd(&stream);
    return status == Z_STREAM_END;
}

// "Designation" is the game's word for a room; the rest is the type in
// small letters, so a type this list does not know still gets a name.
std::string BuildObject(const std::string& type) {
    if (type == "Staff") {
        return "play.staff.hire";
    }
    if (type == "Designation") {
        return "play.build.rooms";
    }
    std::string word;
    for (const char c : type) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return word.empty() || word.size() > 24 ? std::string(kPlayRoot) : "play.build." + word;
}

void Add(std::vector<std::string>& objects, std::string object) {
    if (std::find(objects.begin(), objects.end(), object) == objects.end()) {
        objects.push_back(std::move(object));
    }
}

const Directory* FindJobs(const Directory& root) {
    if (const Directory* jobs = root.FindSubdir("Jobs")) {
        return jobs;
    }
    for (const Directory& child : root.subdirs) {
        if (const Directory* jobs = child.FindSubdir("Jobs")) {
            return jobs;
        }
    }
    return nullptr;
}

// A message that cannot be read could hold any order, a hire as well as a
// wall, so it needs the right to everything: only a game that was tampered
// with sends one.
std::vector<std::string> BuildObjects(const std::vector<uint8_t>& payload) {
    const std::vector<std::string> whole = {kPlayRoot};
    size_t at = 0;
    size_t begin = 0;
    size_t length = 0;
    if (!ReadField(payload, at, begin, length)) {
        return whole;
    }
    const std::string name(payload.begin() + static_cast<std::ptrdiff_t>(begin),
                           payload.begin() + static_cast<std::ptrdiff_t>(begin + length));
    if (name != "Construction") {
        return {};
    }
    std::vector<uint8_t> raw;
    Directory root;
    std::string error;
    if (!ReadField(payload, at, begin, length) || !Inflate(payload.data() + begin, length, raw) ||
        !DeserializeDirectoryBinary(raw.data(), raw.size(), root, error)) {
        return whole;
    }
    const Directory* jobs = FindJobs(root);
    if (jobs == nullptr) {
        return whole;
    }
    std::vector<std::string> objects;
    for (const Directory& job : jobs->subdirs) {
        const DirectoryData* type = job.FindData("Type");
        Add(objects, type != nullptr && type->type == DirectoryType::String ? BuildObject(type->stringValue)
                                                                              : std::string(kPlayRoot));
    }
    return objects;
}

} // namespace

std::vector<std::string> PlayObjectsFor(uint16_t rpcId, const std::vector<uint8_t>& payload) {
    if (rpcId == kDirectoryDataRpc) {
        return BuildObjects(payload);
    }
    for (const NamedObject& named : kNamedObjects) {
        if (named.rpc == rpcId) {
            return {named.object};
        }
    }
    return {};
}

std::string PlayObjectText(std::string_view object) {
    std::string current(object);
    while (true) {
        for (const ObjectText& known : kObjectTexts) {
            if (current == known.object) {
                return known.text;
            }
        }
        const size_t dot = current.rfind('.');
        if (dot == std::string::npos) {
            return "do that";
        }
        current.resize(dot);
    }
}

} // namespace prisonmp
