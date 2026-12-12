#include "prisonmp/script_json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace prisonmp {
namespace {

void AppendEscaped(const std::string& text, std::string& out) {
    out.push_back('"');
    for (const char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char escaped[8];
                std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                out += escaped;
            } else {
                out.push_back(c);
            }
        }
    }
    out.push_back('"');
}

bool IsArray(const ScriptValue& table, std::vector<size_t>& order) {
    const size_t count = (std::min)(table.tableKeys.size(), table.tableValues.size());
    order.assign(count, 0);
    std::vector<bool> seen(count, false);
    for (size_t i = 0; i < count; ++i) {
        const ScriptValue& key = table.tableKeys[i];
        if (key.type != ScriptValueType::Integer || key.integerValue < 1 ||
            static_cast<uint64_t>(key.integerValue) > count || seen[static_cast<size_t>(key.integerValue - 1)]) {
            return false;
        }
        seen[static_cast<size_t>(key.integerValue - 1)] = true;
        order[static_cast<size_t>(key.integerValue - 1)] = i;
    }
    return count > 0;
}

bool Write(const ScriptValue& value, size_t depth, std::string& out) {
    if (depth > kMaxScriptPayloadDepth || out.size() > kMaxNuiJsonBytes) {
        return false;
    }
    switch (value.type) {
    case ScriptValueType::Nil:
        out += "null";
        return true;
    case ScriptValueType::Bool:
        out += value.boolValue ? "true" : "false";
        return true;
    case ScriptValueType::Integer:
        out += std::to_string(value.integerValue);
        return true;
    case ScriptValueType::Number: {
        if (!std::isfinite(value.numberValue)) {
            return false;
        }
        char number[32];
        std::snprintf(number, sizeof(number), "%.17g", value.numberValue);
        out += number;
        return true;
    }
    case ScriptValueType::String:
        AppendEscaped(value.stringValue, out);
        return true;
    case ScriptValueType::Table: {
        std::vector<size_t> order;
        if (IsArray(value, order)) {
            out.push_back('[');
            for (size_t i = 0; i < order.size(); ++i) {
                if (i > 0) {
                    out.push_back(',');
                }
                if (!Write(value.tableValues[order[i]], depth + 1, out)) {
                    return false;
                }
            }
            out.push_back(']');
            return true;
        }
        out.push_back('{');
        const size_t count = (std::min)(value.tableKeys.size(), value.tableValues.size());
        for (size_t i = 0; i < count; ++i) {
            const ScriptValue& key = value.tableKeys[i];
            if (i > 0) {
                out.push_back(',');
            }
            if (key.type == ScriptValueType::String) {
                AppendEscaped(key.stringValue, out);
            } else if (key.type == ScriptValueType::Integer) {
                AppendEscaped(std::to_string(key.integerValue), out);
            } else {
                return false;
            }
            out.push_back(':');
            if (!Write(value.tableValues[i], depth + 1, out)) {
                return false;
            }
        }
        out.push_back('}');
        return true;
    }
    }
    return false;
}

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    bool Document(ScriptValue& out) {
        Space();
        if (!Value(0, out)) {
            return false;
        }
        Space();
        return at_ == text_.size();
    }

private:
    bool Value(size_t depth, ScriptValue& out) {
        if (depth > kMaxScriptPayloadDepth || ++nodes_ > kMaxScriptPayloadNodes || at_ >= text_.size()) {
            return false;
        }
        const char c = text_[at_];
        if (c == '{' || c == '[') {
            return Container(depth, c == '[', out);
        }
        if (c == '"') {
            out = ScriptValue{};
            out.type = ScriptValueType::String;
            return String(out.stringValue);
        }
        if (Literal("true") || Literal("false")) {
            out = ScriptValue{};
            out.type = ScriptValueType::Bool;
            out.boolValue = c == 't';
            return true;
        }
        if (Literal("null")) {
            out = ScriptNil();
            return true;
        }
        return Number(out);
    }

    bool Container(size_t depth, bool array, ScriptValue& out) {
        ++at_;
        out = ScriptValue{};
        out.type = ScriptValueType::Table;
        int64_t index = 0;
        Space();
        if (at_ < text_.size() && text_[at_] == (array ? ']' : '}')) {
            ++at_;
            return true;
        }
        while (true) {
            Space();
            ScriptValue key;
            if (array) {
                key = ScriptInteger(++index);
            } else {
                key.type = ScriptValueType::String;
                if (at_ >= text_.size() || text_[at_] != '"' || !String(key.stringValue)) {
                    return false;
                }
                Space();
                if (at_ >= text_.size() || text_[at_] != ':') {
                    return false;
                }
                ++at_;
                Space();
            }
            ScriptValue item;
            if (!Value(depth + 1, item)) {
                return false;
            }
            if (item.type != ScriptValueType::Nil) {
                if (out.tableKeys.size() >= kMaxScriptTableEntries) {
                    return false;
                }
                out.tableKeys.push_back(std::move(key));
                out.tableValues.push_back(std::move(item));
            }
            Space();
            if (at_ >= text_.size()) {
                return false;
            }
            const char next = text_[at_++];
            if (next == ',') {
                continue;
            }
            return next == (array ? ']' : '}');
        }
    }

    bool Hex(uint32_t& value) {
        if (text_.size() - at_ < 4) {
            return false;
        }
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[at_++];
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value |= static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return false;
            }
        }
        return true;
    }

    static void Utf8(uint32_t code, std::string& out) {
        if (code < 0x80) {
            out.push_back(static_cast<char>(code));
        } else if (code < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else if (code < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (code >> 18)));
            out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    }

    bool String(std::string& out) {
        ++at_;
        out.clear();
        while (at_ < text_.size()) {
            const char c = text_[at_++];
            if (c == '"') {
                return out.size() <= kMaxScriptPayloadStringBytes;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                return false;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (at_ >= text_.size()) {
                return false;
            }
            const char e = text_[at_++];
            switch (e) {
            case '"':
            case '\\':
            case '/':
                out.push_back(e);
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                uint32_t code = 0;
                if (!Hex(code)) {
                    return false;
                }
                if (code >= 0xD800 && code < 0xDC00) {
                    uint32_t low = 0;
                    if (text_.size() - at_ < 2 || text_[at_] != '\\' || text_[at_ + 1] != 'u') {
                        return false;
                    }
                    at_ += 2;
                    if (!Hex(low) || low < 0xDC00 || low >= 0xE000) {
                        return false;
                    }
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                } else if (code >= 0xDC00 && code < 0xE000) {
                    return false;
                }
                Utf8(code, out);
                break;
            }
            default:
                return false;
            }
            if (out.size() > kMaxScriptPayloadStringBytes) {
                return false;
            }
        }
        return false;
    }

    bool Number(ScriptValue& out) {
        const size_t start = at_;
        if (at_ < text_.size() && text_[at_] == '-') {
            ++at_;
        }
        const size_t digits = at_;
        while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') {
            ++at_;
        }
        if (at_ == digits || (text_[digits] == '0' && at_ - digits > 1)) {
            return false;
        }
        bool integer = true;
        if (at_ < text_.size() && text_[at_] == '.') {
            integer = false;
            const size_t fraction = ++at_;
            while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') {
                ++at_;
            }
            if (at_ == fraction) {
                return false;
            }
        }
        if (at_ < text_.size() && (text_[at_] == 'e' || text_[at_] == 'E')) {
            integer = false;
            ++at_;
            if (at_ < text_.size() && (text_[at_] == '+' || text_[at_] == '-')) {
                ++at_;
            }
            const size_t exponent = at_;
            while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') {
                ++at_;
            }
            if (at_ == exponent) {
                return false;
            }
        }
        const std::string number(text_.substr(start, at_ - start));
        if (integer && at_ - digits <= 18) {
            out = ScriptInteger(std::strtoll(number.c_str(), nullptr, 10));
            return true;
        }
        out = ScriptValue{};
        out.type = ScriptValueType::Number;
        out.numberValue = std::strtod(number.c_str(), nullptr);
        return std::isfinite(out.numberValue);
    }

    bool Literal(std::string_view word) {
        if (text_.substr(at_, word.size()) != word) {
            return false;
        }
        at_ += word.size();
        return true;
    }

    void Space() {
        while (at_ < text_.size() &&
               (text_[at_] == ' ' || text_[at_] == '\t' || text_[at_] == '\n' || text_[at_] == '\r')) {
            ++at_;
        }
    }

    std::string_view text_;
    size_t at_ = 0;
    size_t nodes_ = 0;
};

} // namespace

bool ScriptValueToJson(const ScriptValue& value, std::string& out) {
    std::string text;
    if (!Write(value, 0, text) || text.size() > kMaxNuiJsonBytes) {
        return false;
    }
    out = std::move(text);
    return true;
}

bool JsonToScriptValue(std::string_view text, ScriptValue& out) {
    if (text.size() > kMaxNuiJsonBytes) {
        return false;
    }
    ScriptValue value;
    Parser parser(text);
    if (!parser.Document(value)) {
        return false;
    }
    out = std::move(value);
    return true;
}

} // namespace prisonmp
