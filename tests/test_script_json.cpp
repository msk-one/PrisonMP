#include "test_support.h"

#include "prisonmp/script_json.h"

#include <limits>
#include <string>
#include <vector>

namespace {

using prisonmp::JsonToScriptValue;
using prisonmp::ScriptValue;
using prisonmp::ScriptValueToJson;
using prisonmp::ScriptValueType;

ScriptValue Table(std::vector<ScriptValue> keys, std::vector<ScriptValue> values) {
    ScriptValue table;
    table.type = ScriptValueType::Table;
    table.tableKeys = std::move(keys);
    table.tableValues = std::move(values);
    return table;
}

ScriptValue Bool(bool value) {
    ScriptValue out;
    out.type = ScriptValueType::Bool;
    out.boolValue = value;
    return out;
}

ScriptValue Number(double value) {
    ScriptValue out;
    out.type = ScriptValueType::Number;
    out.numberValue = value;
    return out;
}

} // namespace

PRISONMP_TEST(script_json_writes_arrays_objects_and_escapes) {
    using prisonmp::ScriptInteger;
    using prisonmp::ScriptString;
    std::string json;
    Check(ScriptValueToJson(Table({ScriptInteger(2), ScriptInteger(1)}, {ScriptString("b"), ScriptString("a")}), json));
    Check(json == "[\"a\",\"b\"]");
    Check(ScriptValueToJson(Table({ScriptString("type"), ScriptInteger(7)},
                                  {ScriptString("say \"hi\"\n"), Table({}, {})}),
                            json));
    Check(json == "{\"type\":\"say \\\"hi\\\"\\n\",\"7\":{}}");
    Check(ScriptValueToJson(Table({ScriptString("ok"), ScriptString("n")}, {Bool(true), Number(1.5)}), json));
    Check(json == "{\"ok\":true,\"n\":1.5}");
    Check(ScriptValueToJson(ScriptString(std::string("\x01", 1)), json) && json == "\"\\u0001\"");
    Check(!ScriptValueToJson(Number(1.0 / 0.0 * 0.0 + std::numeric_limits<double>::infinity()), json));
    ScriptValue deep = ScriptInteger(1);
    for (int i = 0; i < 20; ++i) {
        deep = Table({ScriptInteger(1)}, {deep});
    }
    Check(!ScriptValueToJson(deep, json));
}

PRISONMP_TEST(script_json_reads_page_data) {
    ScriptValue value;
    Check(JsonToScriptValue(" {\"name\":\"Ana\",\"age\":31,\"tags\":[\"a\",null,\"c\"],\"x\":-0.5e1,\"ok\":false,"
                            "\"none\":null,\"u\":\"\\u00e9\\ud83d\\ude00\"} ",
                            value));
    Check(value.type == ScriptValueType::Table && value.tableKeys.size() == 6);
    Check(value.tableKeys[0].stringValue == "name" && value.tableValues[0].stringValue == "Ana");
    Check(value.tableValues[1].type == ScriptValueType::Integer && value.tableValues[1].integerValue == 31);
    const ScriptValue& tags = value.tableValues[2];
    Check(tags.tableKeys.size() == 2 && tags.tableKeys[1].integerValue == 3 && tags.tableValues[1].stringValue == "c");
    Check(value.tableValues[3].type == ScriptValueType::Number && value.tableValues[3].numberValue == -5.0);
    Check(value.tableValues[4].type == ScriptValueType::Bool && !value.tableValues[4].boolValue);
    Check(value.tableKeys[5].stringValue == "u" && value.tableValues[5].stringValue == "\xC3\xA9\xF0\x9F\x98\x80");
    Check(JsonToScriptValue("[]", value) && value.type == ScriptValueType::Table && value.tableKeys.empty());
    Check(JsonToScriptValue("12345678901234567890", value) && value.type == ScriptValueType::Number);

    for (const char* bad : {"", "{", "[1,]", "{\"a\" 1}", "01", "1.", "\"\\x\"", "\"a\nb\"", "tru", "1 2",
                            "\"\\ud800\"", "{a:1}", "NaN", "1e999"}) {
        Check(!JsonToScriptValue(bad, value));
    }
    std::string deep;
    for (int i = 0; i < 20; ++i) {
        deep += "[";
    }
    deep += "1";
    for (int i = 0; i < 20; ++i) {
        deep += "]";
    }
    Check(!JsonToScriptValue(deep, value));
    Check(!JsonToScriptValue(std::string(prisonmp::kMaxNuiJsonBytes + 1, ' '), value));
}
