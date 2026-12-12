#include "prisonmp/script_value.h"

#include <cmath>
#include <cstring>
#include <utility>

namespace prisonmp {
namespace {

void AppendU8(std::vector<uint8_t>& out, uint8_t value) {
    out.push_back(value);
}

void AppendU16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

void AppendU64(std::vector<uint8_t>& out, uint64_t value) {
    for (uint32_t shift = 0; shift < 64; shift += 8) {
        out.push_back(static_cast<uint8_t>(value >> shift));
    }
}

class Cursor {
public:
    Cursor(const uint8_t* data, size_t size) : data_(data), size_(size) {
    }

    bool U8(uint8_t& value) {
        if (offset_ + 1 > size_) {
            return false;
        }
        value = data_[offset_++];
        return true;
    }

    bool U16(uint16_t& value) {
        uint8_t low = 0;
        uint8_t high = 0;
        if (!U8(low) || !U8(high)) {
            return false;
        }
        value = static_cast<uint16_t>(low | (static_cast<uint16_t>(high) << 8));
        return true;
    }

    bool U64(uint64_t& value) {
        value = 0;
        for (uint32_t shift = 0; shift < 64; shift += 8) {
            uint8_t byte = 0;
            if (!U8(byte)) {
                return false;
            }
            value |= static_cast<uint64_t>(byte) << shift;
        }
        return true;
    }

    bool Bytes(std::string& value, size_t size) {
        if (offset_ + size < offset_ || offset_ + size > size_) {
            return false;
        }
        value.assign(reinterpret_cast<const char*>(data_ + offset_), size);
        offset_ += size;
        return true;
    }

    bool Finish() const {
        return offset_ == size_;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t offset_ = 0;
};

} // namespace

bool IsValidScriptValueType(uint8_t type) {
    return type >= static_cast<uint8_t>(ScriptValueType::Bool) &&
        type <= static_cast<uint8_t>(ScriptValueType::String);
}

bool EncodeScriptValue(const ScriptValue& value, std::vector<uint8_t>& out) {
    const uint8_t type = static_cast<uint8_t>(value.type);
    if (!IsValidScriptValueType(type) ||
        (value.type == ScriptValueType::String && value.stringValue.size() > kMaxScriptValueStringBytes)) {
        return false;
    }
    AppendU8(out, type);
    switch (value.type) {
    case ScriptValueType::Bool:
        AppendU8(out, value.boolValue ? 1 : 0);
        break;
    case ScriptValueType::Integer: {
        uint64_t bits = 0;
        static_assert(sizeof(bits) == sizeof(value.integerValue), "int64_t must be 64 bits");
        std::memcpy(&bits, &value.integerValue, sizeof(bits));
        AppendU64(out, bits);
        break;
    }
    case ScriptValueType::String:
        AppendU16(out, static_cast<uint16_t>(value.stringValue.size()));
        out.insert(out.end(), value.stringValue.begin(), value.stringValue.end());
        break;
    default:
        return false;
    }
    return true;
}

bool DecodeScriptValue(const uint8_t* data, size_t size, ScriptValue& value) {
    Cursor cursor(data, size);
    uint8_t type = 0;
    if (!cursor.U8(type) || !IsValidScriptValueType(type)) {
        return false;
    }
    ScriptValue decoded;
    decoded.type = static_cast<ScriptValueType>(type);
    switch (decoded.type) {
    case ScriptValueType::Bool: {
        uint8_t raw = 0;
        if (!cursor.U8(raw) || raw > 1) {
            return false;
        }
        decoded.boolValue = raw == 1;
        break;
    }
    case ScriptValueType::Integer: {
        uint64_t bits = 0;
        if (!cursor.U64(bits)) {
            return false;
        }
        static_assert(sizeof(bits) == sizeof(decoded.integerValue), "int64_t must be 64 bits");
        std::memcpy(&decoded.integerValue, &bits, sizeof(bits));
        break;
    }
    case ScriptValueType::String: {
        uint16_t length = 0;
        std::string text;
        if (!cursor.U16(length) || length > kMaxScriptValueStringBytes || !cursor.Bytes(text, length)) {
            return false;
        }
        decoded.stringValue = std::move(text);
        break;
    }
    default:
        return false;
    }
    if (!cursor.Finish()) {
        return false;
    }
    value = std::move(decoded);
    return true;
}

namespace {

struct ArgsBudget {
    size_t nodes = 0;
};

bool AppendNode(const ScriptValue& value, size_t depth, ArgsBudget& budget, std::vector<uint8_t>& out) {
    if (++budget.nodes > kMaxScriptPayloadNodes || out.size() > kMaxScriptPayloadBytes) {
        return false;
    }
    AppendU8(out, static_cast<uint8_t>(value.type));
    switch (value.type) {
    case ScriptValueType::Bool:
        AppendU8(out, value.boolValue ? 1 : 0);
        return true;
    case ScriptValueType::Integer:
        AppendU64(out, static_cast<uint64_t>(value.integerValue));
        return true;
    case ScriptValueType::Number: {
        if (!std::isfinite(value.numberValue)) {
            return false;
        }
        uint64_t bits = 0;
        std::memcpy(&bits, &value.numberValue, sizeof(bits));
        AppendU64(out, bits);
        return true;
    }
    case ScriptValueType::String:
        if (value.stringValue.size() > kMaxScriptPayloadStringBytes) {
            return false;
        }
        AppendU16(out, static_cast<uint16_t>(value.stringValue.size()));
        out.insert(out.end(), value.stringValue.begin(), value.stringValue.end());
        return true;
    case ScriptValueType::Nil:
        return true;
    case ScriptValueType::Table:
        if (depth >= kMaxScriptPayloadDepth || value.tableKeys.size() != value.tableValues.size() ||
            value.tableKeys.size() > kMaxScriptTableEntries) {
            return false;
        }
        AppendU16(out, static_cast<uint16_t>(value.tableKeys.size()));
        for (size_t i = 0; i < value.tableKeys.size(); ++i) {
            const ScriptValue& key = value.tableKeys[i];
            if (key.type != ScriptValueType::Integer && key.type != ScriptValueType::String) {
                return false;
            }
            if (!AppendNode(key, depth + 1, budget, out) || !AppendNode(value.tableValues[i], depth + 1, budget, out)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

class ArgsReader {
public:
    ArgsReader(const uint8_t* data, size_t size, size_t offset) : data_(data), size_(size), offset_(offset) {
    }
    size_t Offset() const { return offset_; }
    bool U8(uint8_t& value) {
        if (offset_ >= size_) {
            return false;
        }
        value = data_[offset_++];
        return true;
    }
    bool U16(uint16_t& value) {
        uint8_t low = 0;
        uint8_t high = 0;
        if (!U8(low) || !U8(high)) {
            return false;
        }
        value = static_cast<uint16_t>(low | (static_cast<uint16_t>(high) << 8));
        return true;
    }
    bool U64(uint64_t& value) {
        value = 0;
        for (uint32_t shift = 0; shift < 64; shift += 8) {
            uint8_t byte = 0;
            if (!U8(byte)) {
                return false;
            }
            value |= static_cast<uint64_t>(byte) << shift;
        }
        return true;
    }
    bool Text(std::string& value, size_t length) {
        if (length > size_ - offset_) {
            return false;
        }
        value.assign(reinterpret_cast<const char*>(data_ + offset_), length);
        offset_ += length;
        return true;
    }
    bool Node(ScriptValue& value, size_t depth, ArgsBudget& budget) {
        uint8_t type = 0;
        if (++budget.nodes > kMaxScriptPayloadNodes || !U8(type) || type < 1 ||
            type > static_cast<uint8_t>(ScriptValueType::Table)) {
            return false;
        }
        value = ScriptValue{};
        value.type = static_cast<ScriptValueType>(type);
        switch (value.type) {
        case ScriptValueType::Bool: {
            uint8_t raw = 0;
            if (!U8(raw) || raw > 1) {
                return false;
            }
            value.boolValue = raw == 1;
            return true;
        }
        case ScriptValueType::Integer: {
            uint64_t bits = 0;
            if (!U64(bits)) {
                return false;
            }
            value.integerValue = static_cast<int64_t>(bits);
            return true;
        }
        case ScriptValueType::Number: {
            uint64_t bits = 0;
            if (!U64(bits)) {
                return false;
            }
            std::memcpy(&value.numberValue, &bits, sizeof(bits));
            return std::isfinite(value.numberValue);
        }
        case ScriptValueType::String: {
            uint16_t length = 0;
            return U16(length) && length <= kMaxScriptPayloadStringBytes && Text(value.stringValue, length);
        }
        case ScriptValueType::Nil:
            return true;
        case ScriptValueType::Table: {
            uint16_t count = 0;
            if (depth >= kMaxScriptPayloadDepth || !U16(count) || count > kMaxScriptTableEntries) {
                return false;
            }
            value.tableKeys.resize(count);
            value.tableValues.resize(count);
            for (size_t i = 0; i < count; ++i) {
                if (!Node(value.tableKeys[i], depth + 1, budget) ||
                    (value.tableKeys[i].type != ScriptValueType::Integer &&
                     value.tableKeys[i].type != ScriptValueType::String) ||
                    !Node(value.tableValues[i], depth + 1, budget)) {
                    return false;
                }
            }
            return true;
        }
        }
        return false;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t offset_;
};

} // namespace

bool AppendScriptArgs(const std::vector<ScriptValue>& args, std::vector<uint8_t>& out) {
    if (args.size() > kMaxScriptArgs) {
        return false;
    }
    const size_t start = out.size();
    std::vector<uint8_t> encoded;
    AppendU8(encoded, static_cast<uint8_t>(args.size()));
    ArgsBudget budget;
    for (const ScriptValue& value : args) {
        if (!AppendNode(value, 0, budget, encoded)) {
            return false;
        }
    }
    if (encoded.size() > kMaxScriptPayloadBytes) {
        return false;
    }
    out.resize(start);
    out.insert(out.end(), encoded.begin(), encoded.end());
    return true;
}

bool ReadScriptArgs(const uint8_t* data, size_t size, size_t& offset, std::vector<ScriptValue>& args) {
    if (offset > size) {
        return false;
    }
    ArgsReader reader(data, size, offset);
    uint8_t count = 0;
    if (!reader.U8(count) || count > kMaxScriptArgs) {
        return false;
    }
    std::vector<ScriptValue> decoded(count);
    ArgsBudget budget;
    for (ScriptValue& value : decoded) {
        if (!reader.Node(value, 0, budget)) {
            return false;
        }
    }
    if (reader.Offset() - offset > kMaxScriptPayloadBytes) {
        return false;
    }
    offset = reader.Offset();
    args = std::move(decoded);
    return true;
}

bool EncodeScriptArgs(const std::vector<ScriptValue>& args, std::vector<uint8_t>& out) {
    out.clear();
    return AppendScriptArgs(args, out);
}

bool DecodeScriptArgs(const uint8_t* data, size_t size, std::vector<ScriptValue>& args) {
    size_t offset = 0;
    std::vector<ScriptValue> decoded;
    if (!ReadScriptArgs(data, size, offset, decoded) || offset != size) {
        return false;
    }
    args = std::move(decoded);
    return true;
}

ScriptValue ScriptNil() {
    ScriptValue value;
    value.type = ScriptValueType::Nil;
    return value;
}

ScriptValue ScriptInteger(int64_t number) {
    ScriptValue value;
    value.type = ScriptValueType::Integer;
    value.integerValue = number;
    return value;
}

ScriptValue ScriptString(std::string text) {
    ScriptValue value;
    value.type = ScriptValueType::String;
    value.stringValue = std::move(text);
    return value;
}

} // namespace prisonmp
