#pragma once

// What resource UI the game shows: panels (title, text lines, buttons) and
// short notifications, per client resource. Pure state, layout and hit
// testing, no window or GL; the UI overlay and the network thread use it
// under one lock.

#include "prisonmp/script_value.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace prisonmp {

constexpr size_t kMaxUiPanelsPerResource = 8;
constexpr size_t kMaxUiPanels = 32;
constexpr size_t kMaxUiIdBytes = 32;
constexpr size_t kMaxUiTitleBytes = 80;
constexpr size_t kMaxUiLines = 24;
constexpr size_t kMaxUiLineBytes = 200;
constexpr size_t kMaxUiButtons = 8;
constexpr size_t kMaxUiLabelBytes = 40;
constexpr size_t kMaxUiNotices = 5;
constexpr size_t kMaxUiNoticeBytes = 200;
constexpr int32_t kDefaultUiNoticeSeconds = 5;
constexpr int32_t kMaxUiNoticeSeconds = 30;

enum class UiAnchor : uint8_t {
    TopLeft,
    Top,
    TopRight,
    Left,
    Center,
    Right,
    BottomLeft,
    Bottom,
    BottomRight,
};

struct UiButton {
    std::string id;
    std::string label;
};

struct UiPanel {
    std::string resource;
    std::string id;
    UiAnchor anchor = UiAnchor::TopLeft;
    int32_t x = 0;
    int32_t y = 0;
    // 0: as wide as the widest text.
    int32_t width = 0;
    std::string title;
    std::vector<std::string> lines;
    std::vector<UiButton> buttons;
    // A click raises this local event as (panel id, button id).
    std::string event;
};

struct UiNotice {
    std::string resource;
    std::string text;
    uint64_t expiresMs = 0;
};

struct UiBox {
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
    bool Contains(int32_t px, int32_t py) const {
        return px >= x && py >= y && px < x + width && py < y + height;
    }
};

struct UiPanelLayout {
    UiBox box;
    UiBox title;
    std::vector<UiBox> lines;
    std::vector<UiBox> buttons;
};

struct UiLayout {
    // Parallel to the panels laid out, in drawing order.
    std::vector<UiPanel> panels;
    std::vector<UiPanelLayout> boxes;
    std::vector<UiNotice> notices;
    std::vector<UiBox> noticeBoxes;
    int32_t fontHeight = 0;
    int32_t padding = 0;
};

struct UiHit {
    std::string resource;
    std::string panel;
    // Empty when the point is on a panel but not on a button.
    std::string button;
    std::string event;
};

class UiModel {
public:
    // spec: a table of anchor, x, y, width, title, lines, buttons ({id,
    // label} tables) and event ("<resource>:<event>"). Replaces a panel
    // with the same id. False with a reason when the spec is invalid or
    // the resource has too many panels.
    bool SetPanel(const std::string& resource, const std::string& id, const ScriptValue& spec, std::string& error);
    bool RemovePanel(const std::string& resource, const std::string& id);
    // A panel of the proxy itself, under the reserved resource "prisonmp".
    // Unlike SetPanel it takes a built panel and checks nothing.
    void SetOwnPanel(UiPanel panel);
    void RemoveResource(const std::string& resource);
    bool Notify(const std::string& resource, const std::string& text, int32_t seconds, uint64_t nowMs,
                std::string& error);
    std::vector<UiPanel> Panels() const;
    std::vector<UiNotice> Notices(uint64_t nowMs) const;
    // Changes with every edit; notices expiring do not change it.
    uint64_t Revision() const { return revision_; }

private:
    std::map<std::pair<std::string, std::string>, UiPanel> panels_;
    std::vector<UiNotice> notices_;
    uint64_t revision_ = 0;
};

// Lays panels out in client pixels for a font height; textWidth measures one
// line of UTF-8 text in that font, titleWidth one title where titles are drawn
// in another.
UiLayout LayoutUi(std::vector<UiPanel> panels, std::vector<UiNotice> notices, int32_t clientWidth,
                  int32_t clientHeight, int32_t fontHeight, const std::function<int32_t(const std::string&)>& textWidth,
                  const std::function<int32_t(const std::string&)>& titleWidth = {});
// The topmost panel (and button) under a client point.
bool HitTestUi(const UiLayout& layout, int32_t x, int32_t y, UiHit& hit);

bool IsValidUiId(const std::string& id);

} // namespace prisonmp
