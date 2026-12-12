#include "prisonmp/chat.h"

#include <algorithm>

namespace prisonmp {

namespace {

// Decodes one code point at text[at]; returns its length, or 0 when the
// sequence is malformed (truncated, overlong, surrogate or above U+10FFFF).
size_t DecodeUtf8(std::string_view text, size_t at, uint32_t& codePoint) {
    const auto byte = [&](size_t i) { return static_cast<uint8_t>(text[i]); };
    const uint8_t lead = byte(at);
    size_t length = 0;
    uint32_t value = 0;
    uint32_t minimum = 0;
    if (lead < 0x80) {
        codePoint = lead;
        return 1;
    } else if ((lead & 0xE0) == 0xC0) {
        length = 2;
        value = lead & 0x1Fu;
        minimum = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
        value = lead & 0x0Fu;
        minimum = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4;
        value = lead & 0x07u;
        minimum = 0x10000;
    } else {
        return 0;
    }
    if (at + length > text.size()) {
        return 0;
    }
    for (size_t i = 1; i < length; ++i) {
        const uint8_t next = byte(at + i);
        if ((next & 0xC0) != 0x80) {
            return 0;
        }
        value = (value << 6) | (next & 0x3Fu);
    }
    if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
        return 0;
    }
    codePoint = value;
    return length;
}

bool Refused(uint32_t codePoint) {
    return codePoint < 0x20 || (codePoint >= 0x7F && codePoint <= 0x9F) ||
           (codePoint >= 0x202A && codePoint <= 0x202E) || (codePoint >= 0x2066 && codePoint <= 0x2069) ||
           codePoint == 0x200E || codePoint == 0x200F || codePoint == 0x061C || codePoint == 0x2028 ||
           codePoint == 0x2029 || codePoint == 0xFEFF;
}

bool AsciiEqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

bool Taken(std::string_view name, const std::vector<std::string>& taken) {
    return std::any_of(taken.begin(), taken.end(),
                       [name](const std::string& other) { return AsciiEqualsIgnoreCase(name, other); });
}

} // namespace

bool ValidChatText(std::string_view text) {
    if (text.empty() || text.size() > kMaxChatBytes) {
        return false;
    }
    bool visible = false;
    for (size_t at = 0; at < text.size();) {
        uint32_t codePoint = 0;
        const size_t length = DecodeUtf8(text, at, codePoint);
        if (length == 0 || Refused(codePoint)) {
            return false;
        }
        visible = visible || codePoint != ' ';
        at += length;
    }
    return visible;
}

std::string TruncateUtf8(std::string_view text, size_t maxBytes) {
    size_t end = 0;
    for (size_t at = 0; at < text.size();) {
        uint32_t codePoint = 0;
        const size_t length = DecodeUtf8(text, at, codePoint);
        const size_t step = length == 0 ? 1 : length;
        if (at + step > maxBytes) {
            break;
        }
        at += step;
        end = at;
    }
    return std::string(text.substr(0, end));
}

std::string CleanPlayerName(std::string_view requested) {
    std::string cleaned;
    bool pendingSpace = false;
    for (size_t at = 0; at < requested.size();) {
        uint32_t codePoint = 0;
        const size_t length = DecodeUtf8(requested, at, codePoint);
        if (length == 0) {
            ++at;
            continue;
        }
        const bool space = codePoint == ' ' || codePoint == '\t' || codePoint == 0xA0 || codePoint == 0x3000;
        if (space) {
            pendingSpace = !cleaned.empty();
        } else if (!Refused(codePoint)) {
            if (pendingSpace) {
                cleaned.push_back(' ');
                pendingSpace = false;
            }
            cleaned.append(requested.substr(at, length));
        }
        at += length;
    }
    cleaned = TruncateUtf8(cleaned, kMaxPlayerNameBytes);
    while (!cleaned.empty() && cleaned.back() == ' ') {
        cleaned.pop_back();
    }
    return cleaned;
}

std::string DisplayPlayerName(std::string_view requested, uint16_t actorId, const std::vector<std::string>& taken) {
    std::string name = CleanPlayerName(requested);
    if (name.empty()) {
        name = "Player " + std::to_string(actorId);
    }
    if (!Taken(name, taken)) {
        return name;
    }
    const std::string suffix = " (" + std::to_string(actorId) + ")";
    std::string base = TruncateUtf8(name, kMaxPlayerNameBytes - suffix.size());
    while (!base.empty() && base.back() == ' ') {
        base.pop_back();
    }
    return base + suffix;
}

} // namespace prisonmp
