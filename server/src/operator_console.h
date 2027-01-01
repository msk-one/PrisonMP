#pragma once

#include "prisonmp/access_control.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

constexpr size_t kMaxOperatorLineBytes = 1024;

// What start-server.bat, start-server.sh and a service unit take as "start me
// again". 75 is the temporary-failure code of sysexits.h.
constexpr int kServerRestartExitCode = 75;

enum class OperatorCommandKind {
    Status,
    Start,
    Stop,
    Restart,
    Quit,
    // "restart" without a resource name: stop as quit does and leave with
    // kServerRestartExitCode, which asks whoever started the server to start
    // it again.
    RestartServer,
    Players,
    Say,
    World,
    WorldSave,
    WorldReset,
    WorldLoad,
    WorldMap,
    WorldList,
    Checkpoint,
    Kick,
    Ban,
    Unban,
    Bans,
    Aces,
    Ace,
    Speed,
    Op,
    Deop,
};

struct OperatorCommand {
    OperatorCommandKind kind = OperatorCommandKind::Status;
    std::string resource;
    std::string text;
    // kick and ban: the actor; text holds the reason (a default when none).
    uint16_t actor = 0;
    // ban: an identifier instead of an actor, for someone not in the room.
    std::string identifier;
    // add_ace, remove_ace, add_principal, remove_principal.
    AceCommand ace;
    // op and deop: text holds the player number, name or license: identifier.
    // speed: IsRoomSpeed.
    int32_t speed = 0;
};

// Exact grammar: "status", "players", "quit", "world", "checkpoint", "start|stop|restart
// NAME" with single spaces, "say TEXT" where TEXT follows the chat text
// rules, "world reset", "world list", "world load NAME" and "world map NAME"
// (NAME in text: a prison in the worlds folder, 1-64 letters, digits, spaces,
// dots, _ or -), or "world save PATH" (PATH in text, 1-260 printable bytes). Admin:
// "kick ACTOR [REASON]", "ban ACTOR|IDENTIFIER [REASON]", "unban IDENTIFIER", "bans",
// "aces", "op|deop ACTOR|NAME|LICENSE", "speed N" and the ACE lines of
// access_control.h.
// Surrounding whitespace and a trailing CR are ignored.
bool ParseOperatorCommand(std::string_view line, OperatorCommand& out, std::string& error);

struct OperatorInput {
    std::string line;
    bool overlong = false;
};

// Splits raw input on LF. A line longer than kMaxOperatorLineBytes is
// discarded up to its LF and reported once as an overlong input. A UTF-8
// byte order mark at the very start of the input is dropped (wrappers that
// pipe stdin may write one).
class OperatorLineBuffer {
public:
    void Feed(std::string_view bytes, std::vector<OperatorInput>& out);

private:
    std::string pending_;
    bool discarding_ = false;
    bool firstLine_ = true;
};

// Nonblocking local operator input for the server loop. An interactive console
// is polled with _kbhit/_getch; a pipe is polled with PeekNamedPipe and only
// the available bytes are read. Any other stdin (file, NUL, closed pipe)
// disables the console. No thread ever blocks on stdin.
class OperatorConsole {
public:
    OperatorConsole();
    std::vector<OperatorInput> Poll();
    bool Enabled() const { return mode_ != Mode::Disabled; }
    const char* ModeName() const;

private:
    enum class Mode { Disabled, Console, Pipe };
    Mode mode_ = Mode::Disabled;
    void* handle_ = nullptr;
    OperatorLineBuffer buffer_;
};

} // namespace prisonmp
