#include "prisonmp/simulator_eval.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace prisonmp {

namespace {

bool ParseId(const ScriptValue& value, uint32_t& id) {
    if (value.type != ScriptValueType::Integer || value.integerValue < 1 || value.integerValue > UINT32_MAX) {
        return false;
    }
    id = static_cast<uint32_t>(value.integerValue);
    return true;
}

size_t ValueBytes(const ScriptValue& value) {
    std::vector<uint8_t> encoded;
    return EncodeScriptArgs({value}, encoded) ? encoded.size() : SIZE_MAX;
}

} // namespace

bool MakeSimulatorEval(uint32_t id, const std::string& source, ScriptEvent& out) {
    if (id == 0 || source.empty() || source.size() > kMaxSimulatorEvalSourceBytes) {
        return false;
    }
    out = ScriptEvent{};
    out.name = kSimulatorEvalName;
    out.args.push_back(ScriptInteger(id));
    for (size_t at = 0; at < source.size(); at += kMaxScriptPayloadStringBytes) {
        out.args.push_back(ScriptString(source.substr(at, kMaxScriptPayloadStringBytes)));
    }
    return true;
}

bool ParseSimulatorEval(const ScriptEvent& event, uint32_t& id, std::string& source) {
    if (event.name != kSimulatorEvalName || event.args.size() < 2 || !ParseId(event.args[0], id)) {
        return false;
    }
    source.clear();
    for (size_t i = 1; i < event.args.size(); ++i) {
        if (event.args[i].type != ScriptValueType::String) {
            return false;
        }
        source += event.args[i].stringValue;
    }
    return !source.empty() && source.size() <= kMaxSimulatorEvalSourceBytes;
}

ScriptEvent MakeSimulatorResult(uint32_t id, const std::vector<ScriptValue>& okAndValues) {
    ScriptEvent out;
    out.name = kSimulatorResultName;
    out.args.push_back(ScriptInteger(id));
    const bool ok = !okAndValues.empty() && okAndValues[0].type == ScriptValueType::Bool && okAndValues[0].boolValue;
    ScriptValue status;
    status.type = ScriptValueType::Bool;
    status.boolValue = ok;
    out.args.push_back(status);
    size_t budget = kMaxSimulatorResultBytes;
    for (size_t i = 1; i < okAndValues.size() && out.args.size() < kMaxScriptArgs; ++i) {
        ScriptValue value = okAndValues[i];
        size_t bytes = ValueBytes(value);
        if (bytes > budget && value.type == ScriptValueType::String && budget > 16) {
            value.stringValue.resize((std::min)(value.stringValue.size(), budget - 16));
            bytes = ValueBytes(value);
        }
        if (bytes > budget) {
            break;
        }
        budget -= bytes;
        out.args.push_back(std::move(value));
    }
    return out;
}

namespace {

// One letter per value: i integer (0 to 2^31), s word (letters, up to 32),
// n finite number, b boolean.
struct GameEventSpec {
    const char* name;
    const char* values;
};

constexpr GameEventSpec kGameEvents[] = {
    {"day_changed", "i"},
    {"hour_changed", "ii"},
    {"misconduct", "isnnn"},
    {"deaths_changed", "i"},
    {"lockdown_changed", "b"},
    {"weapons_free_changed", "b"},
    {"bangup_changed", "b"},
    {"riot_changed", "bi"},
    {"prisoner_died", "inn"},
    {"staff_died", "inn"},
    {"prisoner_released", "inn"},
    {"prisoner_escaped", "inn"},
};

bool ValueMatches(char kind, const ScriptValue& value) {
    switch (kind) {
    case 'i':
        return value.type == ScriptValueType::Integer && value.integerValue >= 0 &&
               value.integerValue <= 0x7FFFFFFF;
    case 's':
        return value.type == ScriptValueType::String && !value.stringValue.empty() && value.stringValue.size() <= 32 &&
               std::all_of(value.stringValue.begin(), value.stringValue.end(),
                           [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); });
    case 'n':
        return (value.type == ScriptValueType::Number && std::isfinite(value.numberValue)) ||
               value.type == ScriptValueType::Integer;
    case 'b':
        return value.type == ScriptValueType::Bool;
    default:
        return false;
    }
}

const GameEventSpec* FindGameEvent(const std::string& name) {
    for (const GameEventSpec& spec : kGameEvents) {
        if (name == spec.name) {
            return &spec;
        }
    }
    return nullptr;
}

} // namespace

bool IsSimulatorGameEvent(const std::string& name) {
    return FindGameEvent(name) != nullptr;
}

ScriptEvent MakeObjectStateEvent(int64_t object, const std::string& key, const ScriptValue& value) {
    ScriptEvent event;
    event.actorId = 0;
    event.name = kObjectStateName;
    event.args = {ScriptInteger(object), ScriptString(key), value};
    return event;
}

bool ParseObjectStateEvent(const ScriptEvent& event, int64_t& object, std::string& key, ScriptValue& value) {
    if (event.name != kObjectStateName || event.args.size() != 3 ||
        event.args[0].type != ScriptValueType::Integer || event.args[0].integerValue <= 0 ||
        event.args[0].integerValue > kMaxStateObjectId || event.args[1].type != ScriptValueType::String ||
        event.args[1].stringValue.empty() || event.args[1].stringValue.size() > kMaxStateKeyBytes) {
        return false;
    }
    for (const char ch : event.args[1].stringValue) {
        if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) {
            return false;
        }
    }
    object = event.args[0].integerValue;
    key = event.args[1].stringValue;
    value = event.args[2];
    return true;
}

ScriptEvent MakeSimulatorGameEvent(const std::string& name, const std::vector<ScriptValue>& values) {
    ScriptEvent event;
    event.actorId = 0;
    event.name = kSimulatorGameEventName;
    event.args.push_back(ScriptString(name));
    event.args.insert(event.args.end(), values.begin(), values.end());
    return event;
}

bool ParseSimulatorGameEvent(const ScriptEvent& event, std::string& name, std::vector<ScriptValue>& values) {
    if (event.name != kSimulatorGameEventName || event.args.empty() ||
        event.args[0].type != ScriptValueType::String) {
        return false;
    }
    const GameEventSpec* spec = FindGameEvent(event.args[0].stringValue);
    if (spec == nullptr || event.args.size() != std::strlen(spec->values) + 1) {
        return false;
    }
    for (size_t i = 1; i < event.args.size(); ++i) {
        if (!ValueMatches(spec->values[i - 1], event.args[i])) {
            return false;
        }
    }
    name = spec->name;
    values.assign(event.args.begin() + 1, event.args.end());
    return true;
}

bool ParseSimulatorResult(const ScriptEvent& event, uint32_t& id, std::vector<ScriptValue>& okAndValues) {
    if (event.name != kSimulatorResultName || event.args.size() < 2 || !ParseId(event.args[0], id) ||
        event.args[1].type != ScriptValueType::Bool) {
        return false;
    }
    okAndValues.assign(event.args.begin() + 1, event.args.end());
    return true;
}

} // namespace prisonmp
