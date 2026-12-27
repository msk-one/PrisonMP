#include "ui_model.h"

#include "prisonmp/protocol.h"

#include <algorithm>

namespace prisonmp {

namespace {

const ScriptValue* Field(const ScriptValue& table, const char* key) {
    for (size_t i = 0; i < table.tableKeys.size(); ++i) {
        const ScriptValue& k = table.tableKeys[i];
        if (k.type == ScriptValueType::String && k.stringValue == key) {
            return &table.tableValues[i];
        }
    }
    return nullptr;
}

// A Lua sequence: integer keys 1..n in any order.
bool Sequence(const ScriptValue& table, std::vector<const ScriptValue*>& out) {
    out.assign(table.tableKeys.size(), nullptr);
    for (size_t i = 0; i < table.tableKeys.size(); ++i) {
        const ScriptValue& k = table.tableKeys[i];
        if (k.type != ScriptValueType::Integer || k.integerValue < 1 ||
            k.integerValue > static_cast<int64_t>(out.size()) || out[static_cast<size_t>(k.integerValue - 1)]) {
            return false;
        }
        out[static_cast<size_t>(k.integerValue - 1)] = &table.tableValues[i];
    }
    return true;
}

bool Text(const ScriptValue* value, size_t limit, std::string& out, bool required = false) {
    if (value == nullptr || value->type == ScriptValueType::Nil) {
        out.clear();
        return !required;
    }
    if (value->type != ScriptValueType::String || value->stringValue.size() > limit) {
        return false;
    }
    for (const char ch : value->stringValue) {
        if (static_cast<unsigned char>(ch) < 0x20) {
            return false;
        }
    }
    out = value->stringValue;
    return !required || !out.empty();
}

bool Integer(const ScriptValue* value, int32_t low, int32_t high, int32_t& out) {
    if (value == nullptr || value->type == ScriptValueType::Nil) {
        return true;
    }
    if (value->type != ScriptValueType::Integer || value->integerValue < low || value->integerValue > high) {
        return false;
    }
    out = static_cast<int32_t>(value->integerValue);
    return true;
}

bool Anchor(const ScriptValue* value, UiAnchor& out) {
    if (value == nullptr || value->type == ScriptValueType::Nil) {
        return true;
    }
    static const std::pair<const char*, UiAnchor> kAnchors[] = {
        {"top-left", UiAnchor::TopLeft},       {"top", UiAnchor::Top},       {"top-right", UiAnchor::TopRight},
        {"left", UiAnchor::Left},              {"center", UiAnchor::Center}, {"right", UiAnchor::Right},
        {"bottom-left", UiAnchor::BottomLeft}, {"bottom", UiAnchor::Bottom}, {"bottom-right", UiAnchor::BottomRight},
    };
    if (value->type != ScriptValueType::String) {
        return false;
    }
    for (const auto& [name, anchor] : kAnchors) {
        if (value->stringValue == name) {
            out = anchor;
            return true;
        }
    }
    return false;
}

bool Fail(std::string& error, const char* reason) {
    error = reason;
    return false;
}

} // namespace

bool IsValidUiId(const std::string& id) {
    if (id.empty() || id.size() > kMaxUiIdBytes) {
        return false;
    }
    return std::all_of(id.begin(), id.end(), [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' ||
               ch == '-';
    });
}

bool UiModel::SetPanel(const std::string& resource, const std::string& id, const ScriptValue& spec,
                       std::string& error) {
    if (!IsValidUiId(id)) {
        return Fail(error, "panel id must be 1-32 letters, digits, '_' or '-'");
    }
    if (spec.type != ScriptValueType::Table) {
        return Fail(error, "panel spec must be a table");
    }
    UiPanel panel;
    panel.resource = resource;
    panel.id = id;
    if (!Anchor(Field(spec, "anchor"), panel.anchor)) {
        return Fail(error, "anchor must be top-left, top, top-right, left, center, right, bottom-left, bottom or "
                           "bottom-right");
    }
    if (!Integer(Field(spec, "x"), -4096, 4096, panel.x) || !Integer(Field(spec, "y"), -4096, 4096, panel.y)) {
        return Fail(error, "x and y must be integers from -4096 to 4096");
    }
    if (!Integer(Field(spec, "width"), 0, 4096, panel.width)) {
        return Fail(error, "width must be an integer from 0 to 4096");
    }
    if (!Text(Field(spec, "title"), kMaxUiTitleBytes, panel.title)) {
        return Fail(error, "title must be a string of at most 80 bytes");
    }
    if (const ScriptValue* lines = Field(spec, "lines"); lines && lines->type != ScriptValueType::Nil) {
        std::vector<const ScriptValue*> items;
        if (lines->type != ScriptValueType::Table || !Sequence(*lines, items) || items.size() > kMaxUiLines) {
            return Fail(error, "lines must be a list of at most 24 strings");
        }
        for (const ScriptValue* item : items) {
            std::string line;
            if (!Text(item, kMaxUiLineBytes, line)) {
                return Fail(error, "each line must be a string of at most 200 bytes");
            }
            panel.lines.push_back(std::move(line));
        }
    }
    if (const ScriptValue* buttons = Field(spec, "buttons"); buttons && buttons->type != ScriptValueType::Nil) {
        std::vector<const ScriptValue*> items;
        if (buttons->type != ScriptValueType::Table || !Sequence(*buttons, items) || items.size() > kMaxUiButtons) {
            return Fail(error, "buttons must be a list of at most 8 tables");
        }
        for (const ScriptValue* item : items) {
            UiButton button;
            if (item->type != ScriptValueType::Table || !Text(Field(*item, "id"), kMaxUiIdBytes, button.id, true) ||
                !IsValidUiId(button.id) || !Text(Field(*item, "label"), kMaxUiLabelBytes, button.label, true)) {
                return Fail(error, "each button needs an id (like a panel id) and a label of 1-40 bytes");
            }
            for (const UiButton& other : panel.buttons) {
                if (other.id == button.id) {
                    return Fail(error, "button ids must be unique in a panel");
                }
            }
            panel.buttons.push_back(std::move(button));
        }
    }
    if (!Text(Field(spec, "event"), kMaxEventNameBytes, panel.event)) {
        return Fail(error, "event must be a string");
    }
    if (!panel.buttons.empty() &&
        (!IsScriptEventName(panel.event) || panel.event.compare(0, resource.size() + 1, resource + ":") != 0)) {
        error = "a panel with buttons needs event = '" + resource + ":<event>'";
        return false;
    }
    if (panel.title.empty() && panel.lines.empty() && panel.buttons.empty()) {
        return Fail(error, "a panel needs a title, lines or buttons");
    }
    const auto key = std::make_pair(resource, id);
    if (panels_.find(key) == panels_.end()) {
        size_t own = 0;
        for (const auto& [k, existing] : panels_) {
            own += k.first == resource ? 1 : 0;
        }
        if (own >= kMaxUiPanelsPerResource) {
            return Fail(error, "a resource may show at most 8 panels");
        }
        if (panels_.size() >= kMaxUiPanels) {
            return Fail(error, "too many panels");
        }
    }
    panels_[key] = std::move(panel);
    ++revision_;
    return true;
}

bool UiModel::RemovePanel(const std::string& resource, const std::string& id) {
    if (panels_.erase(std::make_pair(resource, id)) == 0) {
        return false;
    }
    ++revision_;
    return true;
}

void UiModel::RemoveResource(const std::string& resource) {
    bool changed = false;
    for (auto it = panels_.begin(); it != panels_.end();) {
        if (it->first.first == resource) {
            it = panels_.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    const size_t before = notices_.size();
    notices_.erase(std::remove_if(notices_.begin(), notices_.end(),
                                  [&](const UiNotice& notice) { return notice.resource == resource; }),
                   notices_.end());
    if (changed || notices_.size() != before) {
        ++revision_;
    }
}

void UiModel::SetOwnPanel(UiPanel panel) {
    auto key = std::make_pair(panel.resource, panel.id);
    panels_[std::move(key)] = std::move(panel);
    ++revision_;
}

bool UiModel::Notify(const std::string& resource, const std::string& text, int32_t seconds, uint64_t nowMs,
                     std::string& error) {
    ScriptValue value = ScriptString(text);
    std::string checked;
    if (!Text(&value, kMaxUiNoticeBytes, checked, true)) {
        return Fail(error, "a notification is 1-200 bytes of text");
    }
    if (seconds < 1 || seconds > kMaxUiNoticeSeconds) {
        return Fail(error, "a notification shows for 1-30 seconds");
    }
    notices_.erase(std::remove_if(notices_.begin(), notices_.end(),
                                  [&](const UiNotice& notice) { return notice.expiresMs <= nowMs; }),
                   notices_.end());
    if (notices_.size() >= kMaxUiNotices) {
        notices_.erase(notices_.begin());
    }
    notices_.push_back(UiNotice{resource, checked, nowMs + static_cast<uint64_t>(seconds) * 1000});
    ++revision_;
    return true;
}

std::vector<UiPanel> UiModel::Panels() const {
    std::vector<UiPanel> out;
    out.reserve(panels_.size());
    for (const auto& [key, panel] : panels_) {
        out.push_back(panel);
    }
    return out;
}

std::vector<UiNotice> UiModel::Notices(uint64_t nowMs) const {
    std::vector<UiNotice> out;
    for (const UiNotice& notice : notices_) {
        if (notice.expiresMs > nowMs) {
            out.push_back(notice);
        }
    }
    return out;
}

UiLayout LayoutUi(std::vector<UiPanel> panels, std::vector<UiNotice> notices, int32_t clientWidth,
                  int32_t clientHeight, int32_t fontHeight, const std::function<int32_t(const std::string&)>& textWidth,
                  const std::function<int32_t(const std::string&)>& titleWidth) {
    UiLayout layout;
    layout.fontHeight = fontHeight;
    const int32_t padding = (std::max)(fontHeight / 2, 2);
    layout.padding = padding;
    const int32_t lineHeight = fontHeight + fontHeight / 3;
    const int32_t buttonHeight = lineHeight + padding / 2;
    const int32_t gap = (std::max)(padding / 2, 1);
    const int32_t maxWidth = (std::max)(clientWidth * 3 / 5, fontHeight * 8);
    const int32_t minWidth = fontHeight * 8;
    for (UiPanel& panel : panels) {
        int32_t inner = 0;
        if (panel.width > 0) {
            inner = panel.width - 2 * padding;
        } else {
            inner = titleWidth ? titleWidth(panel.title) : textWidth(panel.title);
            for (const std::string& line : panel.lines) {
                inner = (std::max)(inner, textWidth(line));
            }
            int32_t row = 0;
            for (const UiButton& button : panel.buttons) {
                row += textWidth(button.label) + 2 * padding + (row > 0 ? gap : 0);
            }
            inner = (std::max)(inner, row);
        }
        const int32_t width = std::clamp(inner + 2 * padding, minWidth, maxWidth);
        inner = width - 2 * padding;
        UiPanelLayout boxes;
        int32_t y = padding;
        if (!panel.title.empty()) {
            boxes.title = UiBox{padding, y, inner, lineHeight};
            y += lineHeight + gap;
        }
        for (size_t i = 0; i < panel.lines.size(); ++i) {
            boxes.lines.push_back(UiBox{padding, y, inner, lineHeight});
            y += lineHeight;
        }
        if (!panel.buttons.empty()) {
            y += gap;
            int32_t x = padding;
            for (const UiButton& button : panel.buttons) {
                const int32_t w = (std::min)(textWidth(button.label) + 2 * padding, inner);
                if (x > padding && x + w > padding + inner) {
                    x = padding;
                    y += buttonHeight + gap;
                }
                boxes.buttons.push_back(UiBox{x, y, w, buttonHeight});
                x += w + gap;
            }
            y += buttonHeight;
        }
        const int32_t height = y + padding;
        int32_t left = 0;
        int32_t top = 0;
        switch (panel.anchor) {
        case UiAnchor::TopLeft: case UiAnchor::Left: case UiAnchor::BottomLeft:
            left = panel.x;
            break;
        case UiAnchor::Top: case UiAnchor::Center: case UiAnchor::Bottom:
            left = (clientWidth - width) / 2 + panel.x;
            break;
        default:
            left = clientWidth - width - panel.x;
            break;
        }
        switch (panel.anchor) {
        case UiAnchor::TopLeft: case UiAnchor::Top: case UiAnchor::TopRight:
            top = panel.y;
            break;
        case UiAnchor::Left: case UiAnchor::Center: case UiAnchor::Right:
            top = (clientHeight - height) / 2 + panel.y;
            break;
        default:
            top = clientHeight - height - panel.y;
            break;
        }
        left = std::clamp(left, 0, (std::max)(clientWidth - width, 0));
        top = std::clamp(top, 0, (std::max)(clientHeight - height, 0));
        boxes.box = UiBox{left, top, width, height};
        auto shift = [&](UiBox& box) {
            box.x += left;
            box.y += top;
        };
        shift(boxes.title);
        for (UiBox& box : boxes.lines) {
            shift(box);
        }
        for (UiBox& box : boxes.buttons) {
            shift(box);
        }
        layout.boxes.push_back(std::move(boxes));
    }
    layout.panels = std::move(panels);
    int32_t y = fontHeight * 3;
    for (const UiNotice& notice : notices) {
        const int32_t width = std::clamp(textWidth(notice.text) + 2 * padding, minWidth, (std::max)(clientWidth / 2, minWidth));
        const int32_t height = lineHeight + padding;
        layout.noticeBoxes.push_back(UiBox{(clientWidth - width) / 2, y, width, height});
        y += height + gap;
    }
    layout.notices = std::move(notices);
    return layout;
}

bool HitTestUi(const UiLayout& layout, int32_t x, int32_t y, UiHit& hit) {
    for (size_t i = layout.boxes.size(); i-- > 0;) {
        const UiPanelLayout& boxes = layout.boxes[i];
        if (!boxes.box.Contains(x, y)) {
            continue;
        }
        const UiPanel& panel = layout.panels[i];
        hit = UiHit{panel.resource, panel.id, std::string(), panel.event};
        for (size_t b = 0; b < boxes.buttons.size() && b < panel.buttons.size(); ++b) {
            if (boxes.buttons[b].Contains(x, y)) {
                hit.button = panel.buttons[b].id;
            }
        }
        return true;
    }
    return false;
}

} // namespace prisonmp
