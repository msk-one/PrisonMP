#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace prisonmp {

// Bool, Integer and String are the config and legacy event values
// (EncodeScriptValue). Script events and state bags also carry Number, Nil
// and Table (EncodeScriptArgs): a table is parallel key and value lists, each
// key an Integer or a String.
enum class ScriptValueType : uint8_t { Bool = 1, Integer = 2, String = 3, Number = 4, Nil = 5, Table = 6 };

struct ScriptValue {
    ScriptValueType type = ScriptValueType::Integer;
    bool boolValue = false;
    int64_t integerValue = 0;
    std::string stringValue;
    double numberValue = 0.0;
    std::vector<ScriptValue> tableKeys;
    std::vector<ScriptValue> tableValues;
};

constexpr size_t kMaxScriptArgs = 16;
constexpr size_t kMaxScriptPayloadStringBytes = 4096;
constexpr size_t kMaxScriptPayloadDepth = 8;
constexpr size_t kMaxScriptPayloadNodes = 1024;
constexpr size_t kMaxScriptTableEntries = 256;
constexpr size_t kMaxScriptPayloadBytes = 12 * 1024;

constexpr size_t kMaxScriptValueStringBytes = 255;
constexpr size_t kMaxScriptValueBytes = 1 + 2 + kMaxScriptValueStringBytes;

bool IsValidScriptValueType(uint8_t type);
bool EncodeScriptValue(const ScriptValue& value, std::vector<uint8_t>& out);
bool DecodeScriptValue(const uint8_t* data, size_t size, ScriptValue& value);

// Script event arguments and state values: a count, then each value; nested
// tables are bounded by depth, node count, entries per table and total size.
// Number must be finite.
bool EncodeScriptArgs(const std::vector<ScriptValue>& args, std::vector<uint8_t>& out);
bool DecodeScriptArgs(const uint8_t* data, size_t size, std::vector<ScriptValue>& args);
// Writes the args after the existing bytes of out; Decode reads them from a
// position and advances it.
bool AppendScriptArgs(const std::vector<ScriptValue>& args, std::vector<uint8_t>& out);
bool ReadScriptArgs(const uint8_t* data, size_t size, size_t& offset, std::vector<ScriptValue>& args);

ScriptValue ScriptNil();
ScriptValue ScriptInteger(int64_t value);
ScriptValue ScriptString(std::string value);

} // namespace prisonmp
