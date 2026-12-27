#include "prisonmp/server_menu.h"

#include "prisonmp/chat.h"

namespace prisonmp {

namespace {

bool ValidText(std::string_view text, size_t maxBytes, size_t maxLines) {
    if (text.empty() || text.size() > maxBytes) {
        return false;
    }
    size_t lines = 1;
    bool visible = false;
    for (size_t at = 0; at < text.size();) {
        uint32_t codePoint = 0;
        const size_t length = DecodeUtf8(text, at, codePoint);
        if (length == 0) {
            return false;
        }
        if (codePoint == '\n') {
            if (++lines > maxLines) {
                return false;
            }
        } else if (RefusedInText(codePoint)) {
            return false;
        }
        visible = visible || (codePoint != ' ' && codePoint != '\n');
        at += length;
    }
    return visible;
}

} // namespace

bool IsServerStateKey(std::string_view key) {
    return key.substr(0, kServerStatePrefix.size()) == kServerStatePrefix;
}

bool ValidMenuName(std::string_view text) {
    return ValidText(text, kMaxMenuNameBytes, 1);
}

bool ValidMenuMessage(std::string_view text) {
    return ValidText(text, kMaxMenuMessageBytes, kMaxMenuMessageLines);
}

} // namespace prisonmp
