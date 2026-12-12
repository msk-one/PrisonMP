#include "prisonmp/world_directory.h"

#include "prisonmp/crypto.h"

#include <zlib.h>

#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace prisonmp {

const DirectoryData* Directory::FindData(std::string_view key) const {
    for (const DirectoryData& item : data) {
        if (item.name == key) {
            return &item;
        }
    }
    return nullptr;
}

const Directory* Directory::FindSubdir(std::string_view key) const {
    for (const Directory& sub : subdirs) {
        if (sub.name == key) {
            return &sub;
        }
    }
    return nullptr;
}

Directory* Directory::FindSubdir(std::string_view key) {
    for (Directory& sub : subdirs) {
        if (sub.name == key) {
            return &sub;
        }
    }
    return nullptr;
}

namespace {

void CountInto(const Directory& dir, size_t depth, DirectoryStats& stats) {
    ++stats.directories;
    stats.data += dir.data.size();
    if (depth > stats.maxDepth) {
        stats.maxDepth = depth;
    }
    for (const Directory& sub : dir.subdirs) {
        CountInto(sub, depth + 1, stats);
    }
}

bool IsSeparator(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool IsAsciiDigit(char c) {
    return c >= '0' && c <= '9';
}

char AsciiLower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// strncmp(token, literal, token.size()) == 0 for a token that holds no NUL:
// the token is a (possibly empty) prefix of the literal.
bool IsPrefixOf(std::string_view token, std::string_view literal) {
    return token.size() <= literal.size() && literal.compare(0, token.size(), token) == 0;
}

// _strnicmp(token, literal, token.size()) == 0.
bool IsPrefixOfIgnoreCase(std::string_view token, std::string_view literal) {
    if (token.size() > literal.size()) {
        return false;
    }
    for (size_t i = 0; i < token.size(); ++i) {
        if (AsciiLower(token[i]) != AsciiLower(literal[i])) {
            return false;
        }
    }
    return true;
}

// The game's text reader (0x1178C0 constructor, 0x117ED0 line, 0x117B30
// token): lines end at '\n', a line starting with '#' reads as empty,
// separators are " \t\n\r", and a token is either a run of non-separators or
// a double-quoted run in which a backslash protects the next character.
class PlainTextReader {
public:
    explicit PlainTextReader(std::string_view text) : text_(text) {}

    bool NextLine() {
        if (offset_ >= text_.size()) {
            return false;
        }
        const size_t end = text_.find('\n', offset_);
        std::string_view line = end == std::string_view::npos ? text_.substr(offset_) : text_.substr(offset_, end - offset_);
        offset_ = end == std::string_view::npos ? text_.size() : end + 1;
        line_ = (!line.empty() && line[0] == '#') ? std::string_view() : line;
        pos_ = 0;
        return true;
    }

    bool HasToken() const {
        return pos_ != kNoPosition && FirstNonSeparator(pos_) != kNoPosition;
    }

    bool NextToken(std::string_view& token) {
        token = std::string_view();
        if (pos_ == kNoPosition || pos_ >= line_.size()) {
            pos_ = kNoPosition;
            return false;
        }
        const size_t start = FirstNonSeparator(pos_);
        if (start == kNoPosition) {
            pos_ = kNoPosition;
            return false;
        }
        if (line_[start] == '"') {
            size_t i = start + 1;
            while (i < line_.size()) {
                if (line_[i] == '\\') {
                    i += 2;
                    continue;
                }
                if (line_[i] == '"') {
                    token = line_.substr(start + 1, i - start - 1);
                    pos_ = i + 1;
                    return true;
                }
                ++i;
            }
            pos_ = kNoPosition;
            return false;
        }
        size_t end = start;
        while (end < line_.size() && !IsSeparator(line_[end])) {
            ++end;
        }
        token = line_.substr(start, end - start);
        pos_ = end < line_.size() ? end : kNoPosition;
        return true;
    }

private:
    static constexpr size_t kNoPosition = static_cast<size_t>(-1);

    size_t FirstNonSeparator(size_t from) const {
        for (size_t i = from; i < line_.size(); ++i) {
            if (!IsSeparator(line_[i])) {
                return i;
            }
        }
        return kNoPosition;
    }

    std::string_view text_;
    size_t offset_ = 0;
    std::string_view line_;
    size_t pos_ = kNoPosition;
};

// 0x1648E0: the game's type inference for a value token.
DirectoryType ClassifyToken(std::string_view token) {
    if (token.empty() || (!IsAsciiDigit(token[0]) && token[0] != '-')) {
        if (IsPrefixOfIgnoreCase(token, "true") || IsPrefixOfIgnoreCase(token, "false")) {
            return DirectoryType::Bool;
        }
        return DirectoryType::String;
    }
    int dots = 0;
    int digits = 0;
    int significant = 0;
    bool nonZero = false;
    for (size_t i = 0; i < token.size(); ++i) {
        if (i == 0 && token[0] == '-') {
            continue;
        }
        const char c = token[i];
        if (c == '.') {
            ++dots;
            continue;
        }
        if (IsAsciiDigit(c)) {
            ++digits;
            if (c != '0') {
                nonZero = true;
                ++significant;
            } else if (nonZero) {
                ++significant;
            }
            continue;
        }
        if (dots != 1 || (c != 'E' && c != 'e') || i == token.size() - 1) {
            return DirectoryType::String;
        }
        const char sign = token[i + 1];
        if (sign != '+' && sign != '-' && !IsAsciiDigit(sign)) {
            return DirectoryType::String;
        }
        for (size_t j = i + 2; j < token.size(); ++j) {
            if (!IsAsciiDigit(token[j])) {
                return DirectoryType::String;
            }
        }
        dots = 1;
        break;
    }
    if (dots > 1) {
        return DirectoryType::String;
    }
    if (dots == 0) {
        return DirectoryType::Int;
    }
    if (significant >= 10 || (!nonZero && digits >= 10)) {
        return DirectoryType::Double;
    }
    return DirectoryType::Float;
}

// 0x1713C0: leading [+-0-9] characters (at most 127) through atoi, which
// saturates on overflow.
int32_t ParseStockInt(std::string_view token) {
    std::string prefix;
    for (size_t i = 0; i < token.size() && i < 127; ++i) {
        const char c = token[i];
        if (c != '+' && c != '-' && !IsAsciiDigit(c)) {
            break;
        }
        prefix.push_back(c);
    }
    errno = 0;
    const long long value = std::strtoll(prefix.c_str(), nullptr, 10);
    if (value > INT32_MAX) {
        return INT32_MAX;
    }
    if (value < INT32_MIN) {
        return INT32_MIN;
    }
    return static_cast<int32_t>(value);
}

// 0x171450: leading [+-.e0-9] characters (at most 127; not 'E') through atof,
// narrowed to float.
float ParseStockFloat(std::string_view token) {
    std::string prefix;
    for (size_t i = 0; i < token.size() && i < 127; ++i) {
        const char c = token[i];
        if (c != '+' && c != '-' && c != '.' && c != 'e' && !IsAsciiDigit(c)) {
            break;
        }
        prefix.push_back(c);
    }
    return static_cast<float>(std::strtod(prefix.c_str(), nullptr));
}

// 0x164B60 / 0x164A90: "(empty)" (or any prefix of it) is the empty string;
// a backslash escapes the next character, with \n and \r as line breaks.
std::string ParseStockString(std::string_view token) {
    if (IsPrefixOf(token, "(empty)")) {
        return std::string();
    }
    if (token.find('\\') == std::string_view::npos) {
        return std::string(token);
    }
    std::string out;
    out.reserve(token.size());
    for (size_t i = 0; i < token.size(); ++i) {
        char c = token[i];
        if (c == '\\') {
            ++i;
            if (i >= token.size()) {
                c = '\\';
            } else if (token[i] == 'n') {
                c = '\n';
            } else if (token[i] == 'r') {
                c = '\r';
            } else {
                c = token[i];
            }
        }
        out.push_back(c);
    }
    return out;
}

void AssignToken(DirectoryData& item, std::string_view token) {
    item.type = ClassifyToken(token);
    switch (item.type) {
    case DirectoryType::Int:
        item.intValue = ParseStockInt(token);
        break;
    case DirectoryType::Float:
        item.floatValue = ParseStockFloat(token);
        break;
    case DirectoryType::Double:
        item.doubleValue = static_cast<double>(ParseStockFloat(token));
        break;
    case DirectoryType::Bool:
        item.boolValue = token.size() <= 4 && IsPrefixOf(token, "true");
        break;
    default:
        item.type = DirectoryType::String;
        item.stringValue = ParseStockString(token);
        break;
    }
}

// 0x164C50. A directory ends at END (or any prefix of it), at end of input,
// or at a BEGIN whose name is missing; a key without a value on its line is
// dropped.
bool ReadPlainText(PlainTextReader& reader, Directory& dir, size_t depth, std::string& error) {
    for (;;) {
        if (!reader.HasToken()) {
            if (!reader.NextLine()) {
                return true;
            }
            continue;
        }
        std::string_view token;
        reader.NextToken(token);
        if (IsPrefixOf(token, "BEGIN")) {
            std::string_view name;
            reader.NextToken(name);
            if (name.empty()) {
                return true;
            }
            if (depth + 1 >= kDirectoryMaxDepth) {
                error = "directory nesting deeper than " + std::to_string(kDirectoryMaxDepth);
                return false;
            }
            dir.subdirs.emplace_back();
            dir.subdirs.back().name = std::string(name);
            if (!ReadPlainText(reader, dir.subdirs.back(), depth + 1, error)) {
                return false;
            }
            continue;
        }
        if (IsPrefixOf(token, "END")) {
            return true;
        }
        DirectoryData item;
        item.name = std::string(token);
        std::string_view value;
        if (!reader.NextToken(value)) {
            continue;
        }
        AssignToken(item, value);
        dir.data.push_back(std::move(item));
    }
}

// 0x165220: names and string values; empty is "(empty)", and anything with a
// separator, quote or backslash is quoted with \n \r \" \\ escapes.
void AppendTextName(std::string& out, const std::string& value) {
    if (value.empty()) {
        out += "(empty)";
        return;
    }
    if (value.find_first_of(" \t\n\r\\\"") == std::string::npos) {
        out += value;
        return;
    }
    out.push_back('"');
    for (const char c : value) {
        switch (c) {
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    out.push_back('"');
}

// The stream writes float and double with showpoint at precision 7 and 17
// (general notation). The game's CRT prints zero with the full precision of
// zeros after the point ("0.0000000"), as its own saves show.
void AppendGeneral(std::string& out, double value, int precision) {
    if (value == 0.0) {
        out += std::signbit(value) ? "-0." : "0.";
        out.append(static_cast<size_t>(precision), '0');
        return;
    }
    char buffer[64];
    const int written = std::snprintf(buffer, sizeof(buffer), "%#.*g", precision, value);
    if (written > 0) {
        out.append(buffer, static_cast<size_t>(written) < sizeof(buffer) ? static_cast<size_t>(written) : sizeof(buffer) - 1);
    }
}

bool AppendTextValue(std::string& out, const DirectoryData& item) {
    switch (item.type) {
    case DirectoryType::Int:
        out += std::to_string(item.intValue);
        return true;
    case DirectoryType::Float:
        AppendGeneral(out, static_cast<double>(item.floatValue), 7);
        return true;
    case DirectoryType::String:
        AppendTextName(out, item.stringValue);
        return true;
    case DirectoryType::Bool:
        out += item.boolValue ? "true" : "false";
        return true;
    case DirectoryType::Double:
        AppendGeneral(out, item.doubleValue, 17);
        return true;
    default:
        return false;
    }
}

void AppendIndent(std::string& out, int depth) {
    for (int i = 0; i < depth; ++i) {
        out += "    ";
    }
}

void AppendPadding(std::string& out, size_t used, size_t width) {
    if (used < width) {
        out.append(width - used, ' ');
    }
}

// 0x165350, called for the root with depth -1: a directory with no
// subdirectories and at most 12 data items is written on one line.
void WritePlainText(std::string& out, const Directory& dir, int depth, size_t& skipped) {
    const bool inlineDir = dir.subdirs.empty() && dir.data.size() <= 12;
    if (depth >= 0) {
        AppendIndent(out, depth);
        out += "BEGIN ";
        AppendTextName(out, dir.name);
        AppendPadding(out, dir.name.size(), 10);
        out.push_back(' ');
        if (!inlineDir) {
            out.push_back('\n');
        }
    }
    for (const DirectoryData& item : dir.data) {
        std::string value;
        if (!AppendTextValue(value, item)) {
            ++skipped;
            continue;
        }
        if (!inlineDir) {
            AppendIndent(out, depth + 1);
        }
        AppendTextName(out, item.name);
        out.push_back(' ');
        if (!inlineDir) {
            AppendPadding(out, item.name.size(), 20);
        }
        out += value;
        out += "  ";
        if (!inlineDir) {
            out.push_back('\n');
        }
    }
    for (const Directory& sub : dir.subdirs) {
        WritePlainText(out, sub, depth + 1, skipped);
    }
    if (depth >= 0) {
        if (!inlineDir) {
            AppendIndent(out, depth);
        }
        out += "END\n";
    }
}

// Binary form (0x164430 writer, 0x164210 reader). Counts and lengths are one
// byte, or 0xFF and an int32; an empty string is written as length -1.
void AppendPackedLength(std::vector<uint8_t>& out, int32_t value) {
    if (value >= 0 && value <= 0xfe) {
        out.push_back(static_cast<uint8_t>(value));
        return;
    }
    out.push_back(0xff);
    const uint32_t bits = static_cast<uint32_t>(value);
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<uint8_t>((bits >> (8 * i)) & 0xffu));
    }
}

template <typename T>
void AppendLittleEndian(std::vector<uint8_t>& out, T value) {
    uint8_t bytes[sizeof(T)];
    std::memcpy(bytes, &value, sizeof(T));
    out.insert(out.end(), bytes, bytes + sizeof(T));
}

bool AppendBinaryString(std::vector<uint8_t>& out, const std::string& value, std::string& error) {
    if (value.empty()) {
        AppendPackedLength(out, -1);
        return true;
    }
    if (value.size() > kDirectoryMaxStringBytes) {
        error = "string of " + std::to_string(value.size()) + " bytes exceeds the stock limit";
        return false;
    }
    AppendPackedLength(out, static_cast<int32_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
    return true;
}

bool AppendBinaryData(std::vector<uint8_t>& out, const DirectoryData& item, std::string& error) {
    if (!AppendBinaryString(out, item.name, error)) {
        return false;
    }
    out.push_back(static_cast<uint8_t>(item.type));
    switch (item.type) {
    case DirectoryType::Int:
        AppendLittleEndian(out, item.intValue);
        return true;
    case DirectoryType::Float:
        AppendLittleEndian(out, item.floatValue);
        return true;
    case DirectoryType::Char:
        out.push_back(item.charValue);
        return true;
    case DirectoryType::String:
        return AppendBinaryString(out, item.stringValue, error);
    case DirectoryType::Bool:
        out.push_back(static_cast<uint8_t>(item.boolValue ? 1 : 0));
        return true;
    case DirectoryType::Raw:
        if (item.rawValue.size() > static_cast<size_t>(INT32_MAX)) {
            error = "raw data too large";
            return false;
        }
        AppendLittleEndian(out, static_cast<int32_t>(item.rawValue.size()));
        out.insert(out.end(), item.rawValue.begin(), item.rawValue.end());
        return true;
    case DirectoryType::Double:
        AppendLittleEndian(out, item.doubleValue);
        return true;
    case DirectoryType::UInt16:
        AppendLittleEndian(out, item.uint16Value);
        return true;
    case DirectoryType::UInt64:
        AppendLittleEndian(out, item.uint64Value);
        return true;
    }
    error = "unknown data type";
    return false;
}

bool AppendBinaryDirectory(std::vector<uint8_t>& out, const Directory& dir, size_t depth, std::string& error) {
    if (depth >= kDirectoryMaxDepth) {
        error = "directory nesting too deep";
        return false;
    }
    if (dir.data.size() > static_cast<size_t>(INT32_MAX) || dir.subdirs.size() > static_cast<size_t>(INT32_MAX)) {
        error = "directory too large";
        return false;
    }
    out.push_back('<');
    if (!AppendBinaryString(out, dir.name, error)) {
        return false;
    }
    AppendPackedLength(out, static_cast<int32_t>(dir.data.size()));
    for (const DirectoryData& item : dir.data) {
        if (!AppendBinaryData(out, item, error)) {
            return false;
        }
    }
    AppendPackedLength(out, static_cast<int32_t>(dir.subdirs.size()));
    for (const Directory& sub : dir.subdirs) {
        if (!AppendBinaryDirectory(out, sub, depth + 1, error)) {
            return false;
        }
    }
    out.push_back('>');
    return true;
}

class BinaryReader {
public:
    BinaryReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    bool Bytes(void* out, size_t count) {
        if (size_ - offset_ < count) {
            return false;
        }
        if (count != 0) {
            std::memcpy(out, data_ + offset_, count);
        }
        offset_ += count;
        return true;
    }

    bool Byte(uint8_t& out) {
        return Bytes(&out, 1);
    }

    bool PackedLength(int32_t& out) {
        uint8_t first = 0;
        if (!Byte(first)) {
            return false;
        }
        if (first != 0xff) {
            out = first;
            return true;
        }
        return Bytes(&out, sizeof(out));
    }

    // 0x164760: -1 is the empty string; anything above the stock limit is
    // refused here (stock would desynchronize the stream).
    bool String(std::string& out) {
        int32_t length = 0;
        if (!PackedLength(length)) {
            return false;
        }
        out.clear();
        if (length == -1) {
            return true;
        }
        if (length < 0 || static_cast<size_t>(length) > kDirectoryMaxStringBytes) {
            return false;
        }
        out.resize(static_cast<size_t>(length));
        return Bytes(out.data(), out.size());
    }

    size_t Remaining() const {
        return size_ - offset_;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t offset_ = 0;
};

bool ReadBinaryData(BinaryReader& reader, DirectoryData& item) {
    uint8_t type = 0;
    if (!reader.String(item.name) || !reader.Byte(type)) {
        return false;
    }
    if (type < 1 || type > 9) {
        return false;
    }
    item.type = static_cast<DirectoryType>(type);
    switch (item.type) {
    case DirectoryType::Int:
        return reader.Bytes(&item.intValue, sizeof(item.intValue));
    case DirectoryType::Float:
        return reader.Bytes(&item.floatValue, sizeof(item.floatValue));
    case DirectoryType::Char:
        return reader.Byte(item.charValue);
    case DirectoryType::String:
        return reader.String(item.stringValue);
    case DirectoryType::Bool: {
        uint8_t value = 0;
        if (!reader.Byte(value)) {
            return false;
        }
        item.boolValue = value != 0;
        return true;
    }
    case DirectoryType::Raw: {
        int32_t length = 0;
        if (!reader.Bytes(&length, sizeof(length)) || length < 0 || static_cast<size_t>(length) > reader.Remaining()) {
            return false;
        }
        item.rawValue.resize(static_cast<size_t>(length));
        return reader.Bytes(item.rawValue.data(), item.rawValue.size());
    }
    case DirectoryType::Double:
        return reader.Bytes(&item.doubleValue, sizeof(item.doubleValue));
    case DirectoryType::UInt16:
        return reader.Bytes(&item.uint16Value, sizeof(item.uint16Value));
    case DirectoryType::UInt64:
        return reader.Bytes(&item.uint64Value, sizeof(item.uint64Value));
    }
    return false;
}

bool ReadBinaryDirectory(BinaryReader& reader, Directory& dir, size_t depth) {
    if (depth >= kDirectoryMaxDepth) {
        return false;
    }
    uint8_t marker = 0;
    if (!reader.Byte(marker) || marker != '<' || !reader.String(dir.name)) {
        return false;
    }
    int32_t dataCount = 0;
    if (!reader.PackedLength(dataCount) || dataCount < 0 || static_cast<size_t>(dataCount) > reader.Remaining()) {
        return false;
    }
    dir.data.clear();
    dir.data.reserve(static_cast<size_t>(dataCount));
    for (int32_t i = 0; i < dataCount; ++i) {
        dir.data.emplace_back();
        if (!ReadBinaryData(reader, dir.data.back())) {
            return false;
        }
    }
    int32_t subdirCount = 0;
    if (!reader.PackedLength(subdirCount) || subdirCount < 0 || static_cast<size_t>(subdirCount) > reader.Remaining()) {
        return false;
    }
    dir.subdirs.clear();
    dir.subdirs.reserve(static_cast<size_t>(subdirCount));
    for (int32_t i = 0; i < subdirCount; ++i) {
        dir.subdirs.emplace_back();
        if (!ReadBinaryDirectory(reader, dir.subdirs.back(), depth + 1)) {
            return false;
        }
    }
    return reader.Byte(marker) && marker == '>';
}

// The stock integer used for the trailer (0x120260): 0 and 1 are one byte;
// otherwise a tag of byte count + 1 (positive) or + 9 (negative) and the
// little-endian magnitude.
std::vector<uint8_t> EncodeTrailerInt(int64_t value) {
    std::vector<uint8_t> out;
    if (value == 0 || value == 1) {
        out.push_back(static_cast<uint8_t>(value));
        return out;
    }
    const bool negative = value < 0;
    uint64_t magnitude = negative ? (0u - static_cast<uint64_t>(value)) : static_cast<uint64_t>(value);
    uint8_t count = 0;
    for (uint64_t rest = magnitude; rest != 0; rest >>= 8) {
        ++count;
    }
    out.push_back(static_cast<uint8_t>((negative ? 9u : 1u) + count));
    for (uint8_t i = 0; i < count; ++i) {
        out.push_back(static_cast<uint8_t>(magnitude & 0xffu));
        magnitude >>= 8;
    }
    return out;
}

bool DecodeTrailerInt(const uint8_t* data, size_t size, int64_t& value) {
    if (size == 0) {
        return false;
    }
    const uint8_t tag = data[0];
    if (tag < 2) {
        value = tag;
        return true;
    }
    if (tag > 0x11) {
        return false;
    }
    const bool negative = tag >= 0x0a;
    const size_t count = negative ? static_cast<size_t>(tag - 9u) : static_cast<size_t>(tag - 1u);
    if (count > 8 || size - 1 < count) {
        return false;
    }
    uint64_t magnitude = 0;
    for (size_t i = 0; i < count; ++i) {
        magnitude |= static_cast<uint64_t>(data[1 + i]) << (8u * i);
    }
    if (magnitude > static_cast<uint64_t>(INT64_MAX)) {
        return false;
    }
    value = negative ? -static_cast<int64_t>(magnitude) : static_cast<int64_t>(magnitude);
    return true;
}

} // namespace

DirectoryStats CountDirectory(const Directory& root) {
    DirectoryStats stats;
    CountInto(root, 0, stats);
    return stats;
}

bool ParsePlainTextDirectory(std::string_view text, Directory& root, std::string& error) {
    PlainTextReader reader(text);
    return ReadPlainText(reader, root, 0, error);
}

std::string WritePlainTextDirectory(const Directory& root, size_t* skippedData) {
    std::string out;
    size_t skipped = 0;
    WritePlainText(out, root, -1, skipped);
    if (skippedData != nullptr) {
        *skippedData = skipped;
    }
    return out;
}

bool SerializeDirectoryBinary(const Directory& root, std::vector<uint8_t>& out, std::string& error) {
    std::vector<uint8_t> bytes;
    if (!AppendBinaryDirectory(bytes, root, 0, error)) {
        return false;
    }
    out = std::move(bytes);
    return true;
}

bool DeserializeDirectoryBinary(const uint8_t* data, size_t size, Directory& root, std::string& error) {
    BinaryReader reader(data, size);
    Directory parsed;
    if (!ReadBinaryDirectory(reader, parsed, 0)) {
        error = "malformed binary directory";
        return false;
    }
    if (reader.Remaining() != 0) {
        error = "trailing bytes after binary directory";
        return false;
    }
    root = std::move(parsed);
    return true;
}

bool CompressStockBlock(const std::vector<uint8_t>& raw, std::vector<uint8_t>& out, std::string& error) {
    if (raw.size() > kWorldMaxUncompressedBytes) {
        error = "world too large to compress";
        return false;
    }
    uLongf compressedSize = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> block(static_cast<size_t>(compressedSize));
    const int status = compress(block.data(), &compressedSize, raw.data(), static_cast<uLong>(raw.size()));
    if (status != Z_OK) {
        error = "zlib compress failed: " + std::to_string(status);
        return false;
    }
    block.resize(static_cast<size_t>(compressedSize));
    const std::vector<uint8_t> trailer = EncodeTrailerInt(static_cast<int64_t>(raw.size()));
    block.insert(block.end(), trailer.rbegin(), trailer.rend());
    out = std::move(block);
    return true;
}

bool DecompressStockBlock(const std::vector<uint8_t>& block, std::vector<uint8_t>& out, std::string& error) {
    uint8_t reversed[9] = {};
    const size_t take = block.size() < sizeof(reversed) ? block.size() : sizeof(reversed);
    for (size_t i = 0; i < take; ++i) {
        reversed[i] = block[block.size() - 1 - i];
    }
    int64_t length = 0;
    if (!DecodeTrailerInt(reversed, take, length) || length < 0 ||
        static_cast<uint64_t>(length) > kWorldMaxUncompressedBytes) {
        error = "bad uncompressed length trailer";
        return false;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(length));
    uLongf rawSize = static_cast<uLongf>(raw.size());
    uLong sourceSize = static_cast<uLong>(block.size());
    const int status = uncompress2(raw.data(), &rawSize, block.data(), &sourceSize);
    if (status != Z_OK || rawSize != raw.size()) {
        error = "zlib uncompress failed: " + std::to_string(status);
        return false;
    }
    out = std::move(raw);
    return true;
}

int32_t EncodeSaveContentToken(int32_t chunkCount, uint32_t contentMask, int32_t size30, int32_t size50) {
    const uint32_t sum = static_cast<uint32_t>(size30 + size50);
    const uint32_t mixed = static_cast<uint32_t>(size50) * sum * sum + static_cast<uint32_t>(chunkCount);
    const uint32_t scaled = ((contentMask & kStockContentMaskBits) + 0x1650u) * sum;
    return static_cast<int32_t>(scaled ^ mixed ^ sum);
}

uint32_t DecodeSaveContentToken(int32_t chunkCount, int32_t token, int32_t size30, int32_t size50) {
    const int32_t sum = size30 + size50;
    if (sum == 0) {
        return 0;
    }
    const uint32_t mixed = static_cast<uint32_t>(sum) * static_cast<uint32_t>(sum) * static_cast<uint32_t>(size50) +
                           static_cast<uint32_t>(chunkCount);
    const int32_t value = static_cast<int32_t>(mixed ^ static_cast<uint32_t>(sum) ^ static_cast<uint32_t>(token));
    return static_cast<uint32_t>(value / sum - 0x1650) & kStockContentMaskBits;
}

bool BuildWorldSnapshot(const Directory& root, WorldSnapshot& out, std::string& error) {
    Directory fullSave;
    fullSave.name = "FullSave";
    fullSave.data = root.data;
    fullSave.subdirs = root.subdirs;
    std::vector<uint8_t> raw;
    if (!SerializeDirectoryBinary(fullSave, raw, error)) {
        return false;
    }
    WorldSnapshot snapshot;
    if (!CompressStockBlock(raw, snapshot.block, error)) {
        return false;
    }
    snapshot.uncompressedBytes = raw.size();
    for (size_t offset = 0; offset < snapshot.block.size(); offset += kStockSaveChunkBytes) {
        const size_t count = (snapshot.block.size() - offset) < kStockSaveChunkBytes ? (snapshot.block.size() - offset) : kStockSaveChunkBytes;
        snapshot.chunks.emplace_back(snapshot.block.begin() + static_cast<std::ptrdiff_t>(offset),
                                     snapshot.block.begin() + static_cast<std::ptrdiff_t>(offset + count));
    }
    snapshot.sha256 = Sha256Hex(snapshot.block.data(), snapshot.block.size());
    out = std::move(snapshot);
    return true;
}

} // namespace prisonmp
