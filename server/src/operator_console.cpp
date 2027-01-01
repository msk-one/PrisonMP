#include "operator_console.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <conio.h>
#else
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "prisonmp/chat.h"
#include "prisonmp/protocol.h"

#include <algorithm>

namespace prisonmp {

namespace {

std::string_view Trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\r')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

bool ValidResourceName(std::string_view name) {
    if (name.empty() || name.size() > kMaxResourceNameBytes) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

} // namespace

bool ParseOperatorCommand(std::string_view line, OperatorCommand& out, std::string& error) {
    const std::string_view text = Trim(line);
    out.resource.clear();
    out.text.clear();
    if (text == "world") {
        out.kind = OperatorCommandKind::World;
        return true;
    }
    if (text == "world reset") {
        out.kind = OperatorCommandKind::WorldReset;
        return true;
    }
    if (text == "world list") {
        out.kind = OperatorCommandKind::WorldList;
        return true;
    }
    if (text.rfind("world load", 0) == 0 || text.rfind("world map", 0) == 0) {
        // "world load NAME" changes to the prison NAME as it was saved, "world
        // map NAME" to what was built in it, as a new prison.
        const bool map = text.rfind("world map", 0) == 0;
        const size_t verb = map ? 9 : 10;
        const std::string_view name =
            text.size() > verb + 1 && text[verb] == ' ' ? text.substr(verb + 1) : std::string_view();
        const bool plain = std::all_of(name.begin(), name.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '.' ||
                   c == '_' || c == '-';
        });
        if (name.empty() || name.size() > 64 || !plain || name.front() == '.' || name.front() == ' ' ||
            name.find("..") != std::string_view::npos) {
            error = std::string(map ? "world map" : "world load") +
                    " needs the name of a prison in the worlds folder: 1-64 letters, digits, spaces, dots, _ or -";
            return false;
        }
        out.kind = map ? OperatorCommandKind::WorldMap : OperatorCommandKind::WorldLoad;
        out.text = std::string(name);
        return true;
    }
    if (text == "checkpoint") {
        out.kind = OperatorCommandKind::Checkpoint;
        return true;
    }
    if (text.rfind("world save", 0) == 0) {
        const std::string_view path = text.size() > 11 && text[10] == ' ' ? text.substr(11) : std::string_view();
        const bool printable = std::all_of(path.begin(), path.end(), [](char c) {
            return static_cast<unsigned char>(c) >= 0x20 && c != 0x7f;
        });
        if (path.empty() || path.size() > 260 || !printable) {
            error = "world save needs a path of 1-260 printable bytes";
            return false;
        }
        out.kind = OperatorCommandKind::WorldSave;
        out.text = std::string(path);
        return true;
    }
    if (text == "bans" || text == "aces") {
        out.kind = text == "bans" ? OperatorCommandKind::Bans : OperatorCommandKind::Aces;
        return true;
    }
    {
        bool isAceVerb = false;
        if (ParseAceCommand(text, out.ace, error, isAceVerb)) {
            out.kind = OperatorCommandKind::Ace;
            return true;
        }
        if (isAceVerb) {
            return false;
        }
    }
    if (text.rfind("kick ", 0) == 0 || text.rfind("ban ", 0) == 0 || text == "kick" || text == "ban") {
        const bool ban = text[0] == 'b';
        const std::string_view rest = text.size() > (ban ? 4u : 5u) ? text.substr(ban ? 4 : 5) : std::string_view();
        const size_t space = rest.find(' ');
        const std::string_view number = rest.substr(0, space);
        const std::string_view reason = space == std::string_view::npos ? std::string_view() : Trim(rest.substr(space + 1));
        const bool identifier = ban && ValidIdentifier(number);
        if (!identifier &&
            (number.size() != 1 || number[0] < '1' || number[0] > static_cast<char>('0' + kMaxActorId))) {
            error = std::string(ban ? "ban" : "kick") + " needs an actor 1-" + std::to_string(kMaxActorId) +
                    (ban ? " or an identifier" : "") + " (see players) and an optional reason";
            return false;
        }
        if (!reason.empty() && !ValidReason(reason)) {
            error = "a reason is 1-200 bytes of printable text";
            return false;
        }
        out.kind = ban ? OperatorCommandKind::Ban : OperatorCommandKind::Kick;
        out.actor = identifier ? uint16_t{0} : static_cast<uint16_t>(number[0] - '0');
        out.identifier = identifier ? std::string(number) : std::string();
        out.text = reason.empty() ? std::string(ban ? "banned by the operator" : "kicked by the operator")
                                  : std::string(reason);
        return true;
    }
    if (text.rfind("unban ", 0) == 0 || text == "unban") {
        const std::string_view identifier = text.size() > 6 ? Trim(text.substr(6)) : std::string_view();
        if (!ValidIdentifier(identifier)) {
            error = "unban needs an identifier (license:..., ip:... or steam:..., see bans)";
            return false;
        }
        out.kind = OperatorCommandKind::Unban;
        out.text = std::string(identifier);
        return true;
    }
    if (text.rfind("op ", 0) == 0 || text.rfind("deop ", 0) == 0 || text == "op" || text == "deop") {
        const bool grant = text[0] == 'o';
        const size_t verbBytes = grant ? 2 : 4;
        const std::string_view target = Trim(text.substr(verbBytes));
        const bool number = !target.empty() && std::all_of(target.begin(), target.end(),
                                                           [](char c) { return c >= '0' && c <= '9'; });
        const bool actor = target.size() == 1 && target[0] >= '1' && target[0] <= static_cast<char>('0' + kMaxActorId);
        if (number ? !actor : !ValidLicense(target) && (target.size() > kMaxPlayerNameBytes || !ValidChatText(target))) {
            error = std::string(grant ? "op" : "deop") + " needs a player number 1-" + std::to_string(kMaxActorId) +
                    " (see players), a player's exact name or a license: identifier";
            return false;
        }
        out.kind = grant ? OperatorCommandKind::Op : OperatorCommandKind::Deop;
        out.text = std::string(target);
        return true;
    }
    if (text.rfind("speed", 0) == 0 && (text.size() == 5 || text[5] == ' ')) {
        if (text.size() != 7 || !IsRoomSpeed(text[6] - '0')) {
            error = "speed needs " + RoomSpeedChoices();
            return false;
        }
        out.kind = OperatorCommandKind::Speed;
        out.speed = text[6] - '0';
        return true;
    }
    if (text == "restart") {
        out.kind = OperatorCommandKind::RestartServer;
        return true;
    }
    if (text == "status" || text == "quit" || text == "players") {
        out.kind = text == "status" ? OperatorCommandKind::Status
                   : text == "quit" ? OperatorCommandKind::Quit
                                    : OperatorCommandKind::Players;
        return true;
    }
    const size_t space = text.find(' ');
    const std::string_view verb = text.substr(0, space);
    if (verb == "say") {
        const std::string_view message = space == std::string_view::npos ? std::string_view() : text.substr(space + 1);
        if (!ValidChatText(message)) {
            error = "say needs 1-200 bytes of printable text";
            return false;
        }
        out.kind = OperatorCommandKind::Say;
        out.text = std::string(message);
        return true;
    }
    OperatorCommandKind kind;
    if (verb == "start") {
        kind = OperatorCommandKind::Start;
    } else if (verb == "stop") {
        kind = OperatorCommandKind::Stop;
    } else if (verb == "restart") {
        kind = OperatorCommandKind::Restart;
    } else {
        error = "unknown command (expected status, players, world, world save PATH, world reset, world list, world load NAME, world map NAME, checkpoint, say TEXT, start NAME, "
                "stop NAME, restart NAME, restart, kick ACTOR, ban ACTOR or IDENTIFIER, unban IDENTIFIER, bans, op PLAYER, deop PLAYER, aces, "
                "add_ace, add_principal, speed N or quit)";
        return false;
    }
    if (space == std::string_view::npos) {
        error = "missing resource name";
        return false;
    }
    const std::string_view name = text.substr(space + 1);
    if (!ValidResourceName(name)) {
        error = "invalid resource name";
        return false;
    }
    out.kind = kind;
    out.resource = std::string(name);
    return true;
}

void OperatorLineBuffer::Feed(std::string_view bytes, std::vector<OperatorInput>& out) {
    for (const char c : bytes) {
        if (c == '\n') {
            OperatorInput input;
            input.overlong = discarding_;
            if (!discarding_) {
                input.line = std::move(pending_);
            }
            firstLine_ = false;
            pending_.clear();
            discarding_ = false;
            out.push_back(std::move(input));
            continue;
        }
        if (discarding_) {
            continue;
        }
        if (pending_.size() >= kMaxOperatorLineBytes) {
            pending_.clear();
            discarding_ = true;
            continue;
        }
        pending_.push_back(c);
        if (firstLine_ && pending_.size() == 3 && pending_ == "\xEF\xBB\xBF") {
            pending_.clear();
            firstLine_ = false;
        }
    }
}

#ifdef _WIN32
OperatorConsole::OperatorConsole() {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (input == nullptr || input == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD consoleMode = 0;
    if (GetConsoleMode(input, &consoleMode)) {
        mode_ = Mode::Console;
    } else if (GetFileType(input) == FILE_TYPE_PIPE) {
        mode_ = Mode::Pipe;
    }
    handle_ = input;
}

const char* OperatorConsole::ModeName() const {
    switch (mode_) {
    case Mode::Console:
        return "console";
    case Mode::Pipe:
        return "pipe";
    default:
        return "disabled";
    }
}

std::vector<OperatorInput> OperatorConsole::Poll() {
    std::vector<OperatorInput> out;
    if (mode_ == Mode::Console) {
        std::string typed;
        while (_kbhit() != 0 && typed.size() < 4096) {
            const int c = _getch();
            if (c == 0 || c == 0xE0) {
                (void)_getch();
                continue;
            }
            if (c == '\r') {
                _putch('\r');
                _putch('\n');
                typed.push_back('\n');
            } else {
                _putch(c);
                typed.push_back(static_cast<char>(c));
            }
        }
        buffer_.Feed(typed, out);
    } else if (mode_ == Mode::Pipe) {
        DWORD available = 0;
        if (!PeekNamedPipe(static_cast<HANDLE>(handle_), nullptr, 0, nullptr, &available, nullptr)) {
            mode_ = Mode::Disabled;
            return out;
        }
        if (available == 0) {
            return out;
        }
        char bytes[4096];
        DWORD read = 0;
        const DWORD wanted = std::min<DWORD>(available, static_cast<DWORD>(sizeof(bytes)));
        if (!ReadFile(static_cast<HANDLE>(handle_), bytes, wanted, &read, nullptr)) {
            mode_ = Mode::Disabled;
            return out;
        }
        buffer_.Feed(std::string_view(bytes, read), out);
    }
    return out;
}
#else
// POSIX: a terminal (line-buffered by the tty) or a pipe, polled without
// blocking; end of input disables the console.
OperatorConsole::OperatorConsole() {
    struct stat info {};
    if (isatty(STDIN_FILENO)) {
        mode_ = Mode::Console;
    } else if (fstat(STDIN_FILENO, &info) == 0 && S_ISFIFO(info.st_mode)) {
        mode_ = Mode::Pipe;
    }
}

const char* OperatorConsole::ModeName() const {
    switch (mode_) {
    case Mode::Console:
        return "console";
    case Mode::Pipe:
        return "pipe";
    default:
        return "disabled";
    }
}

std::vector<OperatorInput> OperatorConsole::Poll() {
    std::vector<OperatorInput> out;
    if (mode_ == Mode::Disabled) {
        return out;
    }
    pollfd input{STDIN_FILENO, POLLIN, 0};
    if (poll(&input, 1, 0) <= 0 || !(input.revents & (POLLIN | POLLHUP))) {
        return out;
    }
    char bytes[4096];
    const ssize_t read = ::read(STDIN_FILENO, bytes, sizeof(bytes));
    if (read <= 0) {
        mode_ = Mode::Disabled;
        return out;
    }
    std::string text(bytes, static_cast<size_t>(read));
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    buffer_.Feed(text, out);
    return out;
}
#endif

} // namespace prisonmp
