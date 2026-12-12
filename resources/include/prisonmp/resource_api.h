#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

enum class ResourceSide : uint8_t { Server, Client };

// One entry of the resource API surface. Names that start with
// kResourceApiFunctionPrefix are functions on the Lua `prisonmp` table; every
// other name is a lifecycle event a script may register with prisonmp.on.
// permission is empty when the entry needs no declared permission.
struct ResourceFunctionSpec {
    const char* name;
    ResourceSide side;
    const char* arguments;
    const char* permission;
};

constexpr std::string_view kResourceApiFunctionPrefix = "prisonmp.";

// The single source of truth for the Lua runtime and the generated contract.
const std::vector<ResourceFunctionSpec>& ResourceFunctionRegistry();

bool IsResourceApiFunction(const ResourceFunctionSpec& spec);
const char* ResourceSideName(ResourceSide side);

// Comment-only Lua text with one "--@api" line per registry entry.
std::string GenerateLuaContract();

} // namespace prisonmp
