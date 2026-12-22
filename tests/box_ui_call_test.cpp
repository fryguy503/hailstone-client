// The display's windows acting on a shown box's character (app/box_ui_call.h): which calls go to the box, and a call's
// encoding, which round trips and refuses what is damaged.
#include <doctest/doctest.h>

#include <random>
#include <string>
#include <vector>

#include "app/box_ui_call.h"

using namespace hailstone;
using app::UiCall;
using app::UiCallArg;

namespace {
UiCallArg text(std::string s) { return {UiCallArg::Kind::String, 0.0, std::move(s)}; }
UiCallArg number(double n) { return {UiCallArg::Kind::Number, n, {}}; }
} // namespace

TEST_CASE("Box UI call: the character's clicks go to the box, the display's own do not") {
    const std::vector<UiCallArg> target{text("TargetWindow"), text("Target_HP"), text("rightup")};
    CHECK(app::box_forwarded_call("ClickChild", target));
    CHECK(app::box_forwarded_call("ListClick", std::vector{text("GroupWindow"), number(1)}));
    CHECK_FALSE(app::box_forwarded_call("ClickChild", std::vector{text("OptionsWindow"), text("OK")}));
    CHECK_FALSE(app::box_forwarded_call("ClickChild", std::vector{number(3)}));
    CHECK(app::box_forwarded_call("SpellGemClick", std::vector{text("CSPW_Spell0")}));
    CHECK(app::box_forwarded_call("WalkTo", std::vector{number(102)}));
    CHECK(app::box_forwarded_call("WalkToPoint", std::vector{number(1), number(2), number(3)}));
    CHECK_FALSE(app::box_forwarded_call("WalkToPoint", std::vector{number(1), number(2)}));
    CHECK_FALSE(app::box_forwarded_call("ChatSubmit", std::vector{text("/camp")})); // (not one: a line goes as 4a's)
    // A window shown is not one: the EQ menu is the box's, and asks the display for its own (DisplayRequest).
    CHECK_FALSE(app::box_forwarded_call("ShowWindow", std::vector{text("ChatWindowManagerWindow")}));
    // A character's UI setting set on the display (a HUD window moved), not a shared one.
    CHECK(app::box_forwarded_call("SetSetting", std::vector{text("hud.pos.GroupWindow"), text("10,10")}));
    CHECK_FALSE(app::box_forwarded_call("SetSetting", std::vector{text("palette"), text("Ember")}));
}

TEST_CASE("Box UI call: a call round trips; a damaged one is refused, never misread") {
    const UiCall call{"ClickChild", {text("BuffWindow"), text("BW_Buff3_Button"), number(1.5),
                                     {UiCallArg::Kind::Bool, 1.0, {}}, {}}};
    const std::string bytes = app::encode_ui_call(call);
    const auto back = app::decode_ui_call(bytes);
    REQUIRE(back);
    CHECK(*back == call);
    for (std::size_t n = 0; n < bytes.size(); ++n) CHECK_FALSE(app::decode_ui_call(bytes.substr(0, n)));
    CHECK_FALSE(app::decode_ui_call(bytes + "x"));
    std::mt19937 rng(11);
    for (int i = 0; i < 2000; ++i) {
        std::string damaged = bytes;
        damaged[rng() % damaged.size()] = static_cast<char>(rng() & 0xff);
        (void)app::decode_ui_call(damaged); // (refused, or read inside its bounds)
    }
}

TEST_CASE("Box UI call: Set Appearance's and Body Tint's Accept go to the box as calls, checked on the way in") {
    game::FacialFeatures f;
    f.face = 3, f.hair_color = 4, f.beard_color = 5, f.eye1 = 6, f.eye2 = 7, f.hair_style = 8, f.beard = 9;
    f.heritage = 2, f.tattoo = 11, f.details = 12;
    const UiCall face = app::face_change_call(f);
    CHECK(app::box_forwarded_call(face.name, face.args));
    const auto back = app::decode_ui_call(app::encode_ui_call(face));
    REQUIRE(back);
    REQUIRE(app::face_change_of(*back));
    CHECK(*app::face_change_of(*back) == f);
    // A feature out of its byte, a fraction, a missing one: refused.
    UiCall bad = face;
    bad.args[0] = number(256);
    CHECK_FALSE(app::box_forwarded_call(bad.name, bad.args));
    bad.args[0] = number(1.5);
    CHECK_FALSE(app::face_change_of(bad));
    bad = face;
    bad.args.pop_back();
    CHECK_FALSE(app::box_forwarded_call(bad.name, bad.args));

    app::DyeColors colors{};
    colors[0] = 0xff0000;
    colors[6] = 0x00ff00;
    const UiCall dye = app::dye_armor_call(colors);
    CHECK(app::box_forwarded_call(dye.name, dye.args));
    const auto dye_back = app::decode_ui_call(app::encode_ui_call(dye));
    REQUIRE(dye_back);
    REQUIRE(app::dye_armor_of(*dye_back));
    CHECK(*app::dye_armor_of(*dye_back) == colors);
    UiCall bad_dye = dye;
    bad_dye.args[1] = number(0x1000000); // (past 24 bits)
    CHECK_FALSE(app::box_forwarded_call(bad_dye.name, bad_dye.args));
    bad_dye.args[1] = text("red");
    CHECK_FALSE(app::box_forwarded_call(bad_dye.name, bad_dye.args));
}
