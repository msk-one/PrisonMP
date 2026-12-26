#include "prisonmp/player_name.h"

#include "prisonmp/chat.h"

#include <algorithm>
#include <iterator>
#include <vector>

namespace prisonmp {

namespace {

struct Range {
    uint32_t first;
    uint32_t last;
};

template <size_t N>
bool In(const Range (&ranges)[N], uint32_t codePoint) {
    return std::any_of(std::begin(ranges), std::end(ranges),
                       [codePoint](const Range& range) { return codePoint >= range.first && codePoint <= range.last; });
}

// Everything Unicode draws as empty space.
constexpr Range kBlanks[] = {{0x20, 0x20},     {0xA0, 0xA0},     {0x1680, 0x1680}, {0x2000, 0x200A},
                             {0x202F, 0x202F}, {0x205F, 0x205F}, {0x3000, 0x3000}};

// Control, invisible, reordering, private and unassigned-for-good characters,
// and the four that mean something to a command line or a web page.
constexpr Range kRefused[] = {
    {0x00, 0x1F},       {0x22, 0x22},       {0x3C, 0x3C},       {0x3E, 0x3E},       {0x5C, 0x5C},
    {0x7F, 0x9F},       {0xAD, 0xAD},       {0x34F, 0x34F},     {0x600, 0x605},     {0x61C, 0x61C},
    {0x6DD, 0x6DD},     {0x70F, 0x70F},     {0x890, 0x891},     {0x8E2, 0x8E2},     {0x115F, 0x1160},
    {0x17B4, 0x17B5},   {0x180B, 0x180F},   {0x200B, 0x200F},   {0x2028, 0x202E},   {0x2060, 0x206F},
    {0x2800, 0x2800},   {0x3164, 0x3164},   {0xE000, 0xF8FF},   {0xFDD0, 0xFDEF},   {0xFE00, 0xFE0F},
    {0xFEFF, 0xFEFF},   {0xFFA0, 0xFFA0},   {0xFFF0, 0xFFFF},   {0x110BD, 0x110BD}, {0x110CD, 0x110CD},
    {0x13430, 0x1343F}, {0x1BCA0, 0x1BCA3}, {0x1D173, 0x1D17A}, {0xE0000, 0x10FFFF}};

// Punctuation, symbols and marks. They may be in a name, but one made only of
// them, or of the ASCII ones, has no letter or number to read.
constexpr Range kNotLetters[] = {
    {0xA1, 0xA9}, {0xAB, 0xB1}, {0xB4, 0xB4}, {0xB6, 0xB8}, {0xBB, 0xBB}, {0xBF, 0xBF}, {0xD7, 0xD7}, {0xF7, 0xF7},
    {0x2C2, 0x2C5}, {0x2D2, 0x2DF}, {0x2E5, 0x2EB}, {0x2ED, 0x2ED}, {0x2EF, 0x36F}, {0x483, 0x489}, {0x591, 0x5CF},
    {0x606, 0x61F}, {0x64B, 0x65F}, {0x1AB0, 0x1AFF}, {0x1DC0, 0x1DFF}, {0x2010, 0x2027}, {0x2030, 0x205E},
    {0x207A, 0x207E}, {0x208A, 0x208E}, {0x20A0, 0x20FF}, {0x2190, 0x245F}, {0x2500, 0x2775}, {0x2794, 0x2BFF},
    {0x2E00, 0x2E2E}, {0x2E30, 0x2FFF}, {0x3001, 0x3004}, {0x3008, 0x3020}, {0x302A, 0x3030}, {0x3099, 0x309C},
    {0x30FB, 0x30FB}, {0xFE10, 0xFE6F}, {0xFF01, 0xFF0F}, {0xFF1A, 0xFF20}, {0xFF3B, 0xFF40}, {0xFF5B, 0xFF65},
    {0xFFE0, 0xFFEE}, {0x1F000, 0x1F0FF}, {0x1F10D, 0x1FAFF}};

bool AsciiAlnum(uint32_t codePoint) {
    return (codePoint >= '0' && codePoint <= '9') || (codePoint >= 'a' && codePoint <= 'z') ||
           (codePoint >= 'A' && codePoint <= 'Z');
}

struct Tidied {
    std::string name;
    bool refused = false;
    bool visible = false;
};

Tidied Tidy(std::string_view requested) {
    Tidied out;
    bool pendingBlank = false;
    for (size_t at = 0; at < requested.size();) {
        uint32_t codePoint = 0;
        const size_t length = DecodeUtf8(requested, at, codePoint);
        if (length == 0) {
            out.refused = true;
            ++at;
            continue;
        }
        if (In(kBlanks, codePoint)) {
            pendingBlank = !out.name.empty();
        } else if (In(kRefused, codePoint)) {
            out.refused = true;
            pendingBlank = pendingBlank || (codePoint == '\t' && !out.name.empty());
        } else {
            if (pendingBlank) {
                out.name.push_back(' ');
                pendingBlank = false;
            }
            out.name.append(requested.substr(at, length));
            out.visible = out.visible || AsciiAlnum(codePoint) || (codePoint >= 0x80 && !In(kNotLetters, codePoint));
        }
        at += length;
    }
    return out;
}

// Characters that pass for a letter of the words below: accents, Cyrillic,
// Greek and small capitals.
struct LookAlikes {
    char letter;
    const char32_t* characters;
};

constexpr LookAlikes kLookAlikes[] = {
    {'a', U"\u00C0\u00C1\u00C2\u00C3\u00C4\u00C5\u00E0\u00E1\u00E2\u00E3\u00E4\u00E5\u0100\u0101\u0102\u0103\u0104\u0105"
          U"\u01CD\u01CE\u0391\u03B1\u0410\u0430\u1D00"},
    {'c', U"\u00C7\u00E7\u0106\u0107\u010C\u010D\u0421\u0441\u1D04"},
    {'d', U"\u010E\u010F\u0110\u0111\u0501\u1D05"},
    {'e', U"\u00C8\u00C9\u00CA\u00CB\u00E8\u00E9\u00EA\u00EB\u0112\u0113\u0116\u0117\u0118\u0119\u011A\u011B"
          U"\u0395\u03B5\u0401\u0415\u0435\u0451\u1D07"},
    {'h', U"\u0397\u041D\u04BB\u029C"},
    {'i', U"\u00CC\u00CD\u00CE\u00CF\u00EC\u00ED\u00EE\u00EF\u012A\u012B\u012E\u012F\u0130\u0131\u0141\u0142"
          U"\u0399\u03B9\u0406\u0407\u0456\u0457\u04C0\u04CF\u026A"},
    {'m', U"\u039C\u041C\u043C\u1D0D"},
    {'n', U"\u00D1\u00F1\u0143\u0144\u0147\u0148\u039D\u03B7\u0274"},
    {'o', U"\u00D2\u00D3\u00D4\u00D5\u00D6\u00D8\u00F2\u00F3\u00F4\u00F5\u00F6\u00F8\u014C\u014D\u0150\u0151"
          U"\u039F\u03BF\u041E\u043E\u1D0F"},
    {'p', U"\u03A1\u03C1\u0420\u0440\u1D18"},
    {'r', U"\u0154\u0155\u0158\u0159\u0433\u0280"},
    {'s', U"\u015A\u015B\u015E\u015F\u0160\u0161\u0218\u0219\u0405\u0455\uA731"},
    {'t', U"\u0162\u0163\u0164\u0165\u021A\u021B\u03A4\u03C4\u0422\u0442\u1D1B"},
    {'v', U"\u03BD\u0474\u0475\u1D20"},
    {'w', U"\u0174\u0175\u03C9\u1D21"},
    {'y', U"\u00DD\u00FD\u00FF\u0176\u0177\u0178\u03A5\u03B3\u0423\u0443\u028F"},
};

// The ASCII letter (l counts as i) or digit a character reads as, else 0.
char ReadsAs(uint32_t codePoint) {
    if (codePoint >= 0xFF10 && codePoint <= 0xFF5A) {
        codePoint -= 0xFEE0; // full width
    } else if (codePoint >= 0x1D400 && codePoint <= 0x1D6A3) {
        const uint32_t letter = (codePoint - 0x1D400) % 52; // bold, italic, script and so on
        codePoint = letter < 26 ? 'A' + letter : 'a' + letter - 26;
    } else if (codePoint >= 0x1D7CE && codePoint <= 0x1D7FF) {
        codePoint = '0' + (codePoint - 0x1D7CE) % 10;
    } else if (codePoint >= 0x24B6 && codePoint <= 0x24E9) {
        codePoint = 'a' + (codePoint - 0x24B6) % 26; // circled
    }
    if (AsciiAlnum(codePoint)) {
        const char c = static_cast<char>(codePoint >= 'A' && codePoint <= 'Z' ? codePoint + 32 : codePoint);
        return c == 'l' ? 'i' : c;
    }
    for (const LookAlikes& entry : kLookAlikes) {
        for (const char32_t* c = entry.characters; *c; ++c) {
            if (static_cast<uint32_t>(*c) == codePoint) {
                return entry.letter;
            }
        }
    }
    return 0;
}

char LetterForSymbol(uint32_t symbol) {
    return symbol == '@' ? 'a' : symbol == '$' ? 's' : symbol == '!' ? 'i' : '\0';
}

std::string LettersForDigits(std::string word) {
    for (char& c : word) {
        const size_t at = std::string_view("013457").find(c);
        c = at == std::string_view::npos ? c : "oieast"[at];
    }
    return word;
}

// Refused as any word of a name. An l is an i here, as in ReadsAs.
constexpr std::string_view kReservedWords[] = {"server", "admin", "administrator", "moderator", "prisonmp"};
// Refused only as the whole name, because they are part of ordinary ones.
constexpr std::string_view kReservedNames[] = {"system", "consoie", "host", "owner", "mod", "staff", "operator"};

// word is one of the list, also with digits around it or for letters.
template <size_t N>
bool Matches(std::string_view word, const std::string_view (&list)[N]) {
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    size_t first = 0;
    while (first < word.size() && digit(word[first])) {
        ++first;
    }
    size_t last = word.size();
    while (last > first && digit(word[last - 1])) {
        --last;
    }
    for (const size_t from : {size_t{0}, first}) {
        for (const size_t to : {word.size(), last}) {
            if (std::find(std::begin(list), std::end(list), LettersForDigits(std::string(word.substr(from, to - from)))) !=
                std::end(list)) {
                return true;
            }
        }
    }
    return false;
}

bool ReadsAsServerOrAdmin(std::string_view name) {
    for (const bool symbolsAreLetters : {false, true}) {
        for (const bool splitCapitals : {false, true}) {
            std::vector<std::string> words(1);
            std::string joined;
            bool lowerBefore = false;
            for (size_t at = 0; at < name.size();) {
                uint32_t codePoint = 0;
                at += std::max<size_t>(DecodeUtf8(name, at, codePoint), 1);
                char c = ReadsAs(codePoint);
                if (c == 0 && symbolsAreLetters) {
                    c = LetterForSymbol(codePoint);
                }
                const bool capital = codePoint >= 'A' && codePoint <= 'Z';
                if (c == 0 || (splitCapitals && capital && lowerBefore)) {
                    words.emplace_back();
                }
                lowerBefore = codePoint >= 'a' && codePoint <= 'z';
                if (c != 0) {
                    words.back().push_back(c);
                    joined.push_back(c);
                }
            }
            if (Matches(joined, kReservedWords) || Matches(joined, kReservedNames) ||
                std::any_of(words.begin(), words.end(),
                            [](const std::string& word) { return Matches(word, kReservedWords); })) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

PlayerNameProblem CheckPlayerName(std::string_view name) {
    const Tidied tidied = Tidy(name);
    if (tidied.refused) {
        return PlayerNameProblem::Character;
    }
    if (!tidied.visible) {
        return PlayerNameProblem::Empty;
    }
    if (tidied.name != name) {
        return PlayerNameProblem::Blanks;
    }
    if (name.size() > kMaxPlayerNameBytes) {
        return PlayerNameProblem::TooLong;
    }
    return ReadsAsServerOrAdmin(name) ? PlayerNameProblem::Reserved : PlayerNameProblem::None;
}

const char* PlayerNameProblemText(PlayerNameProblem problem) {
    switch (problem) {
    case PlayerNameProblem::Empty:
        return "A name needs at least one letter or number.";
    case PlayerNameProblem::TooLong:
        return "That name is too long. 32 letters fit, fewer with accents or in other alphabets.";
    case PlayerNameProblem::Character:
        return "A name cannot have invisible characters or any of \" \\ < >.";
    case PlayerNameProblem::Blanks:
        return "A name cannot start or end with a blank or have two in a row.";
    case PlayerNameProblem::Reserved:
        return "That name reads like the server or an admin. Pick another one.";
    case PlayerNameProblem::None:
        break;
    }
    return "";
}

std::string AllowedPlayerName(std::string_view requested) {
    const Tidied tidied = Tidy(requested);
    if (!tidied.visible) {
        return {};
    }
    std::string name = TruncateUtf8(tidied.name, kMaxPlayerNameBytes);
    while (!name.empty() && name.back() == ' ') {
        name.pop_back();
    }
    return CheckPlayerName(name) == PlayerNameProblem::None ? name : std::string();
}

} // namespace prisonmp
