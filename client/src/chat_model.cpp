#include "chat_model.h"

#include "prisonmp/chat.h"

#include <algorithm>

namespace prisonmp {

void ChatModel::SetSelfActor(uint16_t actorId) {
    selfActor_ = actorId;
}

void ChatModel::Add(ChatLineKind kind, uint16_t actorId, std::string speaker, std::string text, uint64_t nowMs) {
    ChatLine line;
    line.kind = kind;
    line.actorId = actorId;
    line.speaker = std::move(speaker);
    line.text = std::move(text);
    line.atMs = nowMs;
    lines_.push_back(std::move(line));
    while (lines_.size() > kChatHistoryLines) {
        lines_.pop_front();
    }
    if (scroll_) {
        Scroll(1);
    }
    ++revision_;
}

std::string ChatModel::NameFor(uint16_t actorId) const {
    if (actorId == 0) {
        return "Server";
    }
    const auto it = names_.find(actorId);
    return it != names_.end() ? it->second : "Player " + std::to_string(actorId);
}

void ChatModel::OnPresence(const Presence& presence, uint64_t nowMs) {
    players_ = presence.players;
    for (const PresencePlayer& player : players_) {
        names_[player.actorId] = player.name;
    }
    ++revision_;
    const std::string name = NameFor(presence.actorId);
    const bool self = presence.actorId != 0 && presence.actorId == selfActor_;
    switch (presence.change) {
    case PresenceChange::Joined:
        if (self) {
            if (!hintShown_) {
                hintShown_ = true;
                Add(ChatLineKind::Notice, 0, {}, "Press Enter to chat", nowMs);
            }
        } else {
            Add(ChatLineKind::Notice, presence.actorId, {}, name + " joined", nowMs);
        }
        break;
    case PresenceChange::Ready:
        if (!self) {
            Add(ChatLineKind::Notice, presence.actorId, {}, name + " is in the prison", nowMs);
        }
        break;
    case PresenceChange::Left:
        if (!self) {
            Add(ChatLineKind::Notice, presence.actorId, {},
                name + (presence.reason == DisconnectReason::Timeout ? " lost connection" : " left"), nowMs);
        }
        break;
    case PresenceChange::Roster:
        break;
    }
}

void ChatModel::OnChat(const Chat& chat, uint64_t nowMs) {
    if (!ValidChatText(chat.text)) {
        return;
    }
    Add(chat.actorId == 0 ? ChatLineKind::Server : ChatLineKind::Chat, chat.actorId, NameFor(chat.actorId), chat.text,
        nowMs);
}

void ChatModel::OnSessionEnded(uint64_t nowMs) {
    if (players_.empty()) {
        return;
    }
    players_.clear();
    Add(ChatLineKind::Notice, 0, {}, "Disconnected from the server", nowMs);
}

void ChatModel::OnNotice(std::string text, uint64_t nowMs) {
    Add(ChatLineKind::Notice, 0, {}, std::move(text), nowMs);
}

void ChatModel::OpenInput() {
    if (!inputOpen_) {
        inputOpen_ = true;
        input_.clear();
        caret_ = 0;
        ++revision_;
    }
}

void ChatModel::CancelInput() {
    if (inputOpen_) {
        inputOpen_ = false;
        scroll_ = 0;
        input_.clear();
        caret_ = 0;
        ++revision_;
    }
}

void ChatModel::Type(std::string_view utf8) {
    if (!inputOpen_) {
        return;
    }
    // Feed one character at a time so a refused one is skipped alone.
    for (size_t at = 0; at < utf8.size();) {
        const auto lead = static_cast<uint8_t>(utf8[at]);
        const size_t length = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 4;
        const std::string_view piece = utf8.substr(at, length);
        at += length;
        const bool allowed = piece == " " || ValidChatText(piece);
        if (allowed && input_.size() + piece.size() <= kMaxChatBytes) {
            input_.insert(caret_, piece);
            caret_ += piece.size();
            ++revision_;
        }
    }
}

namespace {

// The start of the character before, or after, a byte offset that sits
// between two characters of valid UTF-8.
size_t CharacterBefore(const std::string& text, size_t at) {
    if (at == 0) {
        return 0;
    }
    --at;
    while (at > 0 && (static_cast<uint8_t>(text[at]) & 0xC0) == 0x80) {
        --at;
    }
    return at;
}

size_t CharacterAfter(const std::string& text, size_t at) {
    if (at >= text.size()) {
        return text.size();
    }
    ++at;
    while (at < text.size() && (static_cast<uint8_t>(text[at]) & 0xC0) == 0x80) {
        ++at;
    }
    return at;
}

} // namespace

void ChatModel::Backspace() {
    if (!inputOpen_ || caret_ == 0) {
        return;
    }
    const size_t start = CharacterBefore(input_, caret_);
    input_.erase(start, caret_ - start);
    caret_ = start;
    ++revision_;
}

void ChatModel::Delete() {
    if (!inputOpen_ || caret_ >= input_.size()) {
        return;
    }
    input_.erase(caret_, CharacterAfter(input_, caret_) - caret_);
    ++revision_;
}

void ChatModel::MoveCaret(int characters) {
    if (!inputOpen_) {
        return;
    }
    size_t at = caret_;
    for (; characters < 0 && at > 0; ++characters) {
        at = CharacterBefore(input_, at);
    }
    for (; characters > 0 && at < input_.size(); --characters) {
        at = CharacterAfter(input_, at);
    }
    if (at != caret_) {
        caret_ = at;
        ++revision_;
    }
}

void ChatModel::CaretHome() {
    if (inputOpen_ && caret_ != 0) {
        caret_ = 0;
        ++revision_;
    }
}

void ChatModel::CaretEnd() {
    if (inputOpen_ && caret_ != input_.size()) {
        caret_ = input_.size();
        ++revision_;
    }
}

std::optional<std::string> ChatModel::Submit() {
    if (!inputOpen_) {
        return std::nullopt;
    }
    std::string text = input_;
    CancelInput();
    const size_t first = text.find_first_not_of(' ');
    if (first == std::string::npos) {
        return std::nullopt;
    }
    text = text.substr(first, text.find_last_not_of(' ') - first + 1);
    if (!ValidChatText(text)) {
        return std::nullopt;
    }
    return text;
}

void ChatModel::Scroll(int lines) {
    if (!inputOpen_ || lines_.empty()) {
        return;
    }
    const auto limit = static_cast<int64_t>(lines_.size() - 1);
    scroll_ = static_cast<size_t>(std::clamp<int64_t>(static_cast<int64_t>(scroll_) + lines, 0, limit));
    ++revision_;
}

std::vector<ChatLine> ChatModel::Visible(uint64_t nowMs) const {
    std::vector<ChatLine> visible;
    const size_t end = lines_.size() - scroll_;
    const size_t start = end > kChatVisibleLines ? end - kChatVisibleLines : 0;
    for (size_t i = start; i < end; ++i) {
        if (inputOpen_ || nowMs < lines_[i].atMs + kChatLineVisibleMs) {
            visible.push_back(lines_[i]);
        }
    }
    return visible;
}

} // namespace prisonmp
