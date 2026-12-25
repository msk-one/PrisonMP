#pragma once

// What a player reads when their game is not connected to the server the way
// it was: the panel over the prison, and the line in the game's own popup when
// a join fails.

#include "game_session.h"
#include "ui_model.h"

#include <string>
#include <vector>

namespace prisonmp {

constexpr const char* kOwnUiResource = "prisonmp";
constexpr const char* kConnectionPanelId = "connection";
constexpr const char* kRejoinButton = "rejoin";
constexpr const char* kQuitButton = "quit";

// A sentence for a join that failed with this reason.
std::string FailureSentence(DisconnectReason reason);

// Words of text on lines of at most width bytes. A longer word is cut between
// characters. At most maxLines lines; the last one ends in "..." when text
// was left over.
std::vector<std::string> WrapText(const std::string& text, size_t width, size_t maxLines);

// The panel for a status that is not Ok. serverMessage is what the server
// said when it ended the session, empty when it said nothing.
UiPanel ConnectionPanel(const ConnectionStatus& status, const std::string& serverMessage);

} // namespace prisonmp
