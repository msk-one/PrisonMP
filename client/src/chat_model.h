#pragma once

// What the in-game chat shows: chat lines, join and leave notices and the
// line being typed. Pure state, no window or socket; the overlay and the
// network thread call it under one lock.

#include "prisonmp/protocol.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

enum class ChatLineKind : uint8_t {
    Chat,
    Server,
    Notice,
};

struct ChatLine {
    ChatLineKind kind = ChatLineKind::Chat;
    uint16_t actorId = 0;
    std::string speaker;
    std::string text;
    uint64_t atMs = 0;
};

constexpr size_t kChatHistoryLines = 50;
constexpr size_t kChatVisibleLines = 8;
constexpr uint64_t kChatLineVisibleMs = 12000;

class ChatModel {
public:
    void SetSelfActor(uint16_t actorId);
    void OnPresence(const Presence& presence, uint64_t nowMs);
    void OnChat(const Chat& chat, uint64_t nowMs);
    // The session is gone: the roster empties and one notice says so.
    void OnSessionEnded(uint64_t nowMs);
    // A line from the game client itself, shown like a join or leave notice.
    void OnNotice(std::string text, uint64_t nowMs);

    bool InputOpen() const { return inputOpen_; }
    const std::string& Input() const { return input_; }
    void OpenInput();
    void CancelInput();
    // Appends typed text; characters chat refuses are skipped and the line
    // never grows past kMaxChatBytes.
    void Type(std::string_view utf8);
    // Removes the character before the caret.
    void Backspace();
    // Removes the character after the caret.
    void Delete();
    // Where typed text goes: a byte offset into Input(), always between two
    // characters. Typing inserts there.
    size_t Caret() const { return caret_; }
    // Moves the caret by whole characters, left when negative.
    void MoveCaret(int characters);
    void CaretHome();
    void CaretEnd();
    // Closes the input and returns the trimmed line when it is valid chat.
    std::optional<std::string> Submit();

    void Scroll(int lines);
    size_t ScrollOffset() const { return scroll_; }
    // Lines to draw, oldest first: up to kChatVisibleLines, and while the
    // input is closed only those younger than kChatLineVisibleMs.
    std::vector<ChatLine> Visible(uint64_t nowMs) const;
    const std::vector<PresencePlayer>& Players() const { return players_; }
    std::string NameFor(uint16_t actorId) const;
    // Changes whenever anything visible changes.
    uint64_t Revision() const { return revision_; }

private:
    void Add(ChatLineKind kind, uint16_t actorId, std::string speaker, std::string text, uint64_t nowMs);

    uint16_t selfActor_ = 0;
    std::vector<PresencePlayer> players_;
    std::map<uint16_t, std::string> names_;
    std::deque<ChatLine> lines_;
    size_t scroll_ = 0;
    bool inputOpen_ = false;
    bool hintShown_ = false;
    std::string input_;
    size_t caret_ = 0;
    uint64_t revision_ = 0;
};

} // namespace prisonmp
