#pragma once

// Player names and chat text: the rules the server enforces and the client
// applies before it sends. Text is UTF-8; anything that could reorder, hide
// or fake a line on another player's screen is refused.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

constexpr size_t kMaxChatBytes = 200;
constexpr size_t kMaxPlayerNameBytes = 32;

// A character that could reorder, hide or fake a line: control characters,
// bidirectional overrides and the rest of the list below.
bool RefusedInText(uint32_t codePoint);

// 1 to kMaxChatBytes bytes of well-formed UTF-8 that is not only spaces and
// holds no control characters (C0, DEL, C1), bidirectional overrides or
// isolates, or line and paragraph separators.
bool ValidChatText(std::string_view text);

// The requested name with every refused character removed, whitespace runs
// collapsed to one space, the ends trimmed and the result cut to
// kMaxPlayerNameBytes on a character boundary. Malformed UTF-8 is dropped.
// Every game of this protocol checks the names in the player list against
// this, so it cannot change on its own; player_name.h has the stricter rules.
std::string CleanPlayerName(std::string_view requested);

// The name shown for an actor: what AllowedPlayerName leaves of the request,
// or "Player N" when that is nothing, with " (N)" appended when another player
// already shows the same name (ASCII case-insensitive).
std::string DisplayPlayerName(std::string_view requested, uint16_t actorId, const std::vector<std::string>& taken);

// Decodes one code point at text[at]; returns its length, or 0 when the
// sequence is malformed (truncated, overlong, surrogate or above U+10FFFF).
size_t DecodeUtf8(std::string_view text, size_t at, uint32_t& codePoint);

// Cuts UTF-8 text to at most maxBytes without splitting a character.
std::string TruncateUtf8(std::string_view text, size_t maxBytes);

} // namespace prisonmp
