#pragma once

// JSON for NUI: script values to JSON text for a page, and a page's JSON back
// to script values, within the script payload limits (depth, nodes, entries,
// string bytes). Lua tables with keys 1..n become arrays, other tables
// objects (integer keys as strings); JSON null inside an object or array is
// dropped, since a Lua table cannot hold nil.

#include "prisonmp/script_value.h"

#include <string>
#include <string_view>

namespace prisonmp {

constexpr size_t kMaxNuiJsonBytes = 64 * 1024;

bool ScriptValueToJson(const ScriptValue& value, std::string& out);
bool JsonToScriptValue(std::string_view text, ScriptValue& out);

} // namespace prisonmp
