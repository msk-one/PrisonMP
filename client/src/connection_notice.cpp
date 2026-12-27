#include "connection_notice.h"

#include <algorithm>

namespace prisonmp {
namespace {

constexpr size_t kLineBytes = 60;
constexpr size_t kMessageLines = 6;

bool OtherVersion(DisconnectReason reason) {
    return reason == DisconnectReason::ProtocolMismatch || reason == DisconnectReason::BuildMismatch;
}

const char* Title(DisconnectReason reason) {
    switch (reason) {
    case DisconnectReason::Kicked:
        return "You were removed from the server";
    case DisconnectReason::Banned:
        return "You are banned from this server";
    case DisconnectReason::PermissionDenied:
        return "The server removed you";
    case DisconnectReason::Timeout:
        return "Lost the connection to the server";
    case DisconnectReason::ServerShutdown:
        return "The server stopped";
    case DisconnectReason::ServerFull:
        return "The server is full";
    case DisconnectReason::RateLimited:
        return "The server cut your game off";
    case DisconnectReason::ProtocolMismatch:
    case DisconnectReason::BuildMismatch:
        return "The server runs another version";
    case DisconnectReason::ModMismatch:
        return "Your mods do not match the server's";
    case DisconnectReason::MissingDlc:
        return "This server needs DLC your game does not have";
    case DisconnectReason::ResourceMismatch:
        return "The server's resources did not load";
    case DisconnectReason::AuthFailed:
        return "The server refused the password";
    default:
        return "The server ended your session";
    }
}

std::string AfterPrefix(const std::string& text, const std::string& prefix) {
    return text.compare(0, prefix.size(), prefix) == 0 ? text.substr(prefix.size()) : text;
}

// The words of an operator's kick or ban, without the server's prefix.
std::string Why(const std::string& serverMessage) {
    const std::string why = AfterPrefix(AfterPrefix(serverMessage, "kicked: "), "banned: ");
    return why.empty() || why == "kicked" || why == "banned" ? "No reason was given." : "Reason: " + why;
}

void Append(std::vector<std::string>& lines, const std::string& text) {
    for (std::string& line : WrapText(text, kLineBytes, kMessageLines)) {
        lines.push_back(std::move(line));
    }
}

} // namespace

std::string FailureSentence(DisconnectReason reason) {
    if (reason == DisconnectReason::PermissionDenied) {
        return "The server refused something your game sent";
    }
    return Title(reason);
}

std::string JoinFailureMessage(DisconnectReason reason, const std::string& serverMessage) {
    if (reason == DisconnectReason::Kicked || reason == DisconnectReason::Banned) {
        return FailureSentence(reason) + ". " + Why(serverMessage);
    }
    // The server's own words name both versions and the download page, or the
    // mods that differ.
    if (!serverMessage.empty() && (OtherVersion(reason) || reason == DisconnectReason::Malformed ||
                                   reason == DisconnectReason::ModMismatch ||
                                   reason == DisconnectReason::MissingDlc)) {
        return serverMessage;
    }
    if (reason == DisconnectReason::AuthFailed) {
        return FailureSentence(reason) + ". Press Join again to retry.";
    }
    return FailureSentence(reason) + ".";
}

std::vector<std::string> WrapText(const std::string& text, size_t width, size_t maxLines) {
    std::vector<std::string> lines;
    std::string line;
    size_t at = 0;
    while (at < text.size()) {
        const size_t start = text.find_first_not_of(" \r\n\t", at);
        if (start == std::string::npos) {
            break;
        }
        const size_t end = std::min(text.find_first_of(" \r\n\t", start), text.size());
        std::string word = text.substr(start, end - start);
        at = end;
        if (!line.empty() && line.size() + 1 + word.size() > width) {
            lines.push_back(std::move(line));
            line.clear();
        }
        while (word.size() > width) {
            size_t cut = width;
            while (cut > 1 && (static_cast<unsigned char>(word[cut]) & 0xC0) == 0x80) {
                --cut;
            }
            lines.push_back(word.substr(0, cut));
            word.erase(0, cut);
        }
        line += line.empty() ? word : " " + word;
    }
    if (!line.empty()) {
        lines.push_back(std::move(line));
    }
    if (lines.size() > maxLines) {
        lines.resize(maxLines);
        std::string& last = lines.back();
        size_t keep = std::min(last.size(), width - 3);
        while (keep > 0 && keep < last.size() && (static_cast<unsigned char>(last[keep]) & 0xC0) == 0x80) {
            --keep;
        }
        last = last.substr(0, keep) + "...";
    }
    return lines;
}

UiPanel ConnectionPanel(const ConnectionStatus& status, const std::string& serverMessage) {
    UiPanel panel;
    panel.resource = kOwnUiResource;
    panel.id = kConnectionPanelId;
    panel.anchor = UiAnchor::Center;
    const UiButton quit{kQuitButton, "Quit game"};
    if (status.state == ConnectionState::Reconnecting) {
        const bool away = status.reason == DisconnectReason::ServerShutdown ||
                          status.reason == DisconnectReason::Timeout;
        if (status.reason == DisconnectReason::ServerShutdown) {
            panel.title = "The server is restarting or has stopped";
        } else if (away) {
            panel.title = Title(status.reason);
        } else {
            panel.title = "Rejoining the server...";
        }
        if (away) {
            panel.lines.push_back("Your game joins again by itself. No need to close it.");
            panel.lines.push_back("It keeps trying for " + std::to_string(kRejoinWindowMs / 60000) + " minutes.");
        } else {
            panel.lines.push_back("This takes a few seconds.");
        }
        panel.buttons = {quit};
        return panel;
    }
    panel.title = Title(status.reason);
    if (status.reason == DisconnectReason::Kicked || status.reason == DisconnectReason::Banned) {
        Append(panel.lines, Why(serverMessage));
    } else if (status.reason == DisconnectReason::PermissionDenied) {
        panel.lines.push_back(FailureSentence(status.reason) + ".");
    } else if (status.reason == DisconnectReason::RateLimited) {
        panel.lines.push_back("Your game sent it more at once than it takes.");
    } else if (status.reason == DisconnectReason::ServerShutdown || status.reason == DisconnectReason::Timeout) {
        panel.lines.push_back("It did not come back in " + std::to_string(kRejoinWindowMs / 60000) + " minutes.");
    } else if (OtherVersion(status.reason) || status.reason == DisconnectReason::ModMismatch ||
               status.reason == DisconnectReason::MissingDlc) {
        Append(panel.lines, serverMessage);
    }
    panel.lines.push_back("This prison is no longer live.");
    if (status.canRejoin) {
        panel.buttons = {UiButton{kRejoinButton, "Rejoin"}, quit};
    } else {
        panel.buttons = {quit};
    }
    return panel;
}

} // namespace prisonmp
