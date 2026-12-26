#include "speed_strip.h"

namespace prisonmp {

void SpeedStrip::OnStatus(const SpeedStatus& status) {
    if (!status_ || !(*status_ == status)) {
        pressedAtMs_ = 0;
    }
    status_ = status;
}

void SpeedStrip::OnGameSpeed(int32_t speed) {
    if (speed > 0) {
        gameSpeed_ = speed;
    }
}

SpeedStripView SpeedStrip::View(bool inSession, bool inServerWorld) const {
    SpeedStripView view;
    if (!inSession && !inServerWorld) {
        return view;
    }
    if (inSession && status_ && status_->mayChange) {
        view.mode = SpeedStripMode::Controls;
        return view;
    }
    view.mode = SpeedStripMode::Status;
    if (status_ && status_->speed == 0) {
        view.text = "Paused";
    } else if (const int32_t speed = status_ ? status_->speed : gameSpeed_; speed > 0) {
        view.text = std::to_string(speed) + "x";
    }
    if (players_ > 0) {
        view.text += (view.text.empty() ? "" : " - ") + std::to_string(players_) + (players_ == 1 ? " player" : " players");
    }
    return view;
}

std::optional<std::string> SpeedStrip::Press(int32_t speed, bool inSession, uint64_t nowMs) {
    if (!inSession || !status_ || !status_->mayChange || !IsRoomSpeed(speed) || speed == status_->speed ||
        (pressedAtMs_ != 0 && nowMs - pressedAtMs_ < kSpeedPressEveryMs)) {
        return std::nullopt;
    }
    pressedAtMs_ = nowMs;
    return "/speed " + std::to_string(speed);
}

void SpeedKeeper::OnChange(uint64_t nowMs) {
    changedAtMs_ = nowMs;
    differsSinceMs_ = 0;
}

bool SpeedKeeper::Due(bool simulator, int32_t observed, int32_t expected, uint64_t nowMs) {
    if (observed == expected) {
        differsSinceMs_ = 0;
        return false;
    }
    if (differsSinceMs_ == 0) {
        differsSinceMs_ = nowMs;
    }
    if (nowMs - changedAtMs_ < kSpeedCorrectEveryMs) {
        return false;
    }
    return simulator || (observed != 0 && nowMs - differsSinceMs_ >= kJoinerSpeedPatienceMs);
}

} // namespace prisonmp
