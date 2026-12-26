#include "test_support.h"

#include "ui_model.h"

#include <string>
#include <utility>
#include <vector>

namespace {

using prisonmp::ScriptString;
using prisonmp::ScriptValue;
using prisonmp::ScriptValueType;
using prisonmp::UiHit;
using prisonmp::UiLayout;
using prisonmp::UiModel;

ScriptValue Table(std::vector<std::pair<ScriptValue, ScriptValue>> entries) {
    ScriptValue table;
    table.type = ScriptValueType::Table;
    for (auto& [key, value] : entries) {
        table.tableKeys.push_back(std::move(key));
        table.tableValues.push_back(std::move(value));
    }
    return table;
}

ScriptValue Int(int64_t value) {
    return prisonmp::ScriptInteger(value);
}

ScriptValue Str(const char* text) {
    return ScriptString(text);
}

ScriptValue List(std::vector<ScriptValue> items) {
    std::vector<std::pair<ScriptValue, ScriptValue>> entries;
    for (size_t i = 0; i < items.size(); ++i) {
        entries.emplace_back(Int(static_cast<int64_t>(i + 1)), std::move(items[i]));
    }
    return Table(std::move(entries));
}

ScriptValue ShopPanel() {
    return Table({{Str("title"), Str("Shop")},
                  {Str("anchor"), Str("top-right")},
                  {Str("x"), Int(10)},
                  {Str("y"), Int(20)},
                  {Str("lines"), List({Str("Balance: 100"), Str("Pick one")})},
                  {Str("buttons"), List({Table({{Str("id"), Str("buy")}, {Str("label"), Str("Buy")}}),
                                         Table({{Str("id"), Str("close")}, {Str("label"), Str("Close")}})})},
                  {Str("event"), Str("shop:clicked")}});
}

int32_t Measure(const std::string& text) {
    return static_cast<int32_t>(text.size()) * 8;
}

} // namespace

PRISONMP_TEST(ui_model_validates_panels_and_limits) {
    UiModel model;
    std::string error;
    Check(model.SetPanel("shop", "main", ShopPanel(), error));
    const uint64_t revision = model.Revision();
    Check(model.Panels().size() == 1 && model.Panels()[0].buttons.size() == 2);
    Check(model.SetPanel("shop", "main", ShopPanel(), error));
    Check(model.Panels().size() == 1 && model.Revision() > revision);

    Check(!model.SetPanel("shop", "bad id", ShopPanel(), error));
    Check(!model.SetPanel("shop", "x", Str("nope"), error));
    Check(!model.SetPanel("shop", "x", Table({{Str("title"), Str("t")}, {Str("anchor"), Str("middle")}}), error));
    Check(!model.SetPanel("shop", "x", Table({{Str("title"), Int(3)}}), error));
    Check(!model.SetPanel("shop", "x", Table({}), error));
    Check(error.find("title, lines or buttons") != std::string::npos);
    Check(!model.SetPanel("shop", "x", Table({{Str("lines"), Table({{Int(2), Str("gap")}})}}), error));
    // Buttons need the resource's own event.
    ScriptValue foreign = ShopPanel();
    foreign.tableValues.back() = Str("other:clicked");
    Check(!model.SetPanel("shop", "x", foreign, error));
    Check(error.find("shop:<event>") != std::string::npos);
    ScriptValue duplicate = Table({{Str("buttons"), List({Table({{Str("id"), Str("a")}, {Str("label"), Str("A")}}),
                                                         Table({{Str("id"), Str("a")}, {Str("label"), Str("B")}})})},
                                   {Str("event"), Str("shop:e")}});
    Check(!model.SetPanel("shop", "x", duplicate, error));
    Check(!model.SetPanel("shop", "x", Table({{Str("title"), Str("line\nbreak")}}), error));

    for (int i = 0; i < 7; ++i) {
        Check(model.SetPanel("shop", "p" + std::to_string(i), Table({{Str("title"), Str("t")}}), error));
    }
    Check(!model.SetPanel("shop", "one-too-many", Table({{Str("title"), Str("t")}}), error));
    Check(model.SetPanel("other", "p", Table({{Str("title"), Str("t")}}), error));
    Check(model.RemovePanel("shop", "p0"));
    Check(!model.RemovePanel("shop", "p0"));
    model.RemoveResource("shop");
    Check(model.Panels().size() == 1 && model.Panels()[0].resource == "other");
}

PRISONMP_TEST(ui_model_notices_expire_and_stay_bounded) {
    UiModel model;
    std::string error;
    Check(model.Notify("shop", "Bought", 5, 1000, error));
    Check(model.Notices(5999).size() == 1);
    Check(model.Notices(6000).empty());
    Check(!model.Notify("shop", "", 5, 1000, error));
    Check(!model.Notify("shop", "x", 0, 1000, error));
    Check(!model.Notify("shop", "x", 31, 1000, error));
    for (int i = 0; i < 9; ++i) {
        Check(model.Notify("shop", "n" + std::to_string(i), 10, 2000, error));
    }
    const auto notices = model.Notices(2000);
    Check(notices.size() == prisonmp::kMaxUiNotices && notices.back().text == "n8");
    model.RemoveResource("shop");
    Check(model.Notices(2000).empty());
}

PRISONMP_TEST(ui_layout_measures_a_title_in_its_own_font) {
    UiModel model;
    std::string error;
    Check(model.SetPanel("shop", "main", Table({{Str("title"), Str("You were removed from the server")}}), error));
    const auto bold = [](const std::string& text) { return Measure(text) + 40; };
    const UiLayout layout = prisonmp::LayoutUi(model.Panels(), {}, 1920, 1080, 20, Measure, bold);
    Check(layout.boxes.size() == 1);
    Check(layout.boxes[0].title.width >= bold("You were removed from the server"));
}

PRISONMP_TEST(ui_layout_anchors_and_hit_tests_buttons) {
    UiModel model;
    std::string error;
    Check(model.SetPanel("shop", "main", ShopPanel(), error));
    Check(model.SetPanel("shop", "corner", Table({{Str("title"), Str("Corner")}, {Str("anchor"), Str("bottom-left")}}),
                         error));
    Check(model.Notify("shop", "Hello", 5, 0, error));
    const UiLayout layout = prisonmp::LayoutUi(model.Panels(), model.Notices(0), 1920, 1080, 20, Measure);
    Check(layout.boxes.size() == 2 && layout.noticeBoxes.size() == 1);
    size_t shop = layout.panels[0].id == "main" ? 0 : 1;
    const auto& main = layout.boxes[shop];
    const auto& corner = layout.boxes[1 - shop];
    Check(main.box.x + main.box.width == 1920 - 10 && main.box.y == 20);
    Check(corner.box.x == 0 && corner.box.y + corner.box.height == 1080);
    Check(main.lines.size() == 2 && main.buttons.size() == 2);
    Check(main.buttons[0].x + main.buttons[0].width <= main.buttons[1].x);
    Check(layout.noticeBoxes[0].x * 2 + layout.noticeBoxes[0].width == 1920);

    UiHit hit;
    const auto& buy = main.buttons[0];
    Check(prisonmp::HitTestUi(layout, buy.x + 1, buy.y + 1, hit));
    Check(hit.resource == "shop" && hit.panel == "main" && hit.button == "buy" && hit.event == "shop:clicked");
    Check(prisonmp::HitTestUi(layout, main.title.x + 1, main.title.y + 1, hit) && hit.button.empty());
    Check(!prisonmp::HitTestUi(layout, 900, 500, hit));

    // A panel never leaves the client area.
    Check(model.SetPanel("shop", "far", Table({{Str("title"), Str("Far")}, {Str("x"), Int(4000)}}), error));
    const UiLayout clamped = prisonmp::LayoutUi(model.Panels(), {}, 800, 600, 16, Measure);
    for (const auto& boxes : clamped.boxes) {
        Check(boxes.box.x >= 0 && boxes.box.x + boxes.box.width <= 800);
        Check(boxes.box.y >= 0 && boxes.box.y + boxes.box.height <= 600);
    }
}
