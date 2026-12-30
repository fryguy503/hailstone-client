// Adapted from Beacon 0.2.3, Copyright (c) 2026 Fryguy, MIT. See THIRD_PARTY.md.
#include <doctest/doctest.h>

#include <vector>

#include "app/ping_control.h"
#include "game/gamepad_bindings.h"
#include "game/keymap.h"

using namespace hailstone;
using game::pings::Kind;

TEST_CASE("ping controls follow the roster and never appear solo") {
    app::PingControl p;
    CHECK_FALSE(p.show_bar(false));
    p.set_roster(true, false);
    CHECK(p.show_bar(false));
    CHECK_FALSE(p.show_bar(true));
    p.gesture = app::PingGesture{{100, 200}, 120};
    p.set_roster(true, false);
    CHECK(p.active());
    p.set_roster(true, true);
    CHECK_FALSE(p.active());
    CHECK(p.show_bar(false));
    p.set_roster(false, true);
    CHECK(p.show_bar(false));
    CHECK_FALSE(p.show_bar(true));
    p.placing = Kind::Camp;
    p.set_roster(false, false);
    CHECK_FALSE(p.active());
    CHECK_FALSE(p.show_bar(false));
}

TEST_CASE("ping wheel keeps the press target and defaults Low mana to self") {
    using app::PingAim;
    using app::PingControl;
    PingControl p;
    p.wheel = true;
    p.target = {45, 12, {}};
    CHECK(p.selection({45, 13, {}}).incarnation == 12);
    CHECK(p.selection({78, 2, {}}).id == 45);
    CHECK(PingControl::resolve(PingAim::Auto, Kind::Assist, true) == PingAim::Target);
    CHECK(PingControl::resolve(PingAim::Auto, Kind::Assist, false) == PingAim::Ground);
    CHECK(PingControl::resolve(PingAim::Auto, Kind::Mana, true) == PingAim::Self);
    CHECK(PingControl::resolve(PingAim::Cursor, Kind::Mana, true) == PingAim::Self);
    CHECK(PingControl::resolve(PingAim::Target, Kind::Mana, true) == PingAim::Target);
    CHECK(PingControl::resolve(PingAim::Ground, Kind::Mana, true) == PingAim::Ground);
    p.cancel();
    CHECK(p.selection({45, 13, {}}).incarnation == 13);
}

TEST_CASE("suspending pings clears input and visuals without buying an extra call or chime") {
    app::PingControl p;
    p.wheel = true;
    p.player = 123;
    p.feed_until = 10000;
    for (int i = 0; i < 3; ++i) REQUIRE(p.state.local.take(150));
    REQUIRE(p.state.chime(150));
    p.suspend();
    CHECK_FALSE(p.active());
    CHECK_FALSE(p.player);
    CHECK_FALSE(p.feed_until);
    CHECK_FALSE(p.state.local.take(160));
    CHECK_FALSE(p.state.chime(160));
    CHECK(p.state.local.take(8150));
    CHECK(p.state.chime(8150));
}

TEST_CASE("a short ping tap alerts once and a stationary hold cancels") {
    app::PingGesture gesture{{800, 450}, 1000};
    gesture.update({812, 450});
    CHECK_FALSE(gesture.visible(1179));
    CHECK(gesture.release(1179) == Kind::Danger);
    CHECK(gesture.visible(1180));
    CHECK_FALSE(gesture.release(1180));
    CHECK_FALSE(gesture.release(2000));
}

TEST_CASE("ping wheel releases from a gamepad or /keypress work without a keyboard chord") {
    app::PingGesture gesture{{800, 450}, 100};
    game::KeyMap::Event up;
    SUBCASE("a gamepad button bound to the wheel") {
        game::GamepadBindings bindings;
        const auto action = game::parse_pad_action("PING_WHEEL");
        REQUIRE(action);
        bindings.set_binding({game::PadButton::Y}, action);
        game::GamepadState pad;
        const auto button = static_cast<std::size_t>(game::PadButton::Y);
        std::vector<game::PadEvent> edges;
        SUBCASE("a tap completed in one frame") {
            pad.pressed[button] = pad.released[button] = true;
            bindings.update(pad, edges);
        }
        SUBCASE("holding the button until a later frame") {
            pad.pressed[button] = pad.down[button] = true;
            bindings.update(pad, edges);
            REQUIRE(edges.size() == 1);
            pad = {};
            pad.released[button] = true;
            bindings.update(pad, edges);
        }
        REQUIRE(edges.size() == 2);
        CHECK(edges.front().down);
        CHECK(edges.front().action == game::PadAction::key(game::kPingKeyFirst));
        CHECK(edges.back().action == edges.front().action);
        up = {edges.back().action.command, edges.back().down};
    }
    SUBCASE("a command tap releases on the following frame") {
        const auto command = game::command_by_key_name("ping_wheel");
        REQUIRE(command);
        up = {*command, false};
    }
    CHECK(up.command == game::kPingKeyFirst);
    CHECK_FALSE(up.down);
    CHECK_FALSE(up.key.bound());
    CHECK(gesture.release(116, up.cancelled) == Kind::Danger);
    gesture.update({840, 430});
    CHECK(gesture.release(400, up.cancelled) == Kind::Assist);
}

TEST_CASE("forced ping wheel releases cancel a pending tap or flick") {
    game::KeyMap keys;
    std::vector<game::KeyMap::Event> events;
    keys.key_down({0x22}, events);
    keys.release_all(events);
    REQUIRE(events.size() == 2);
    const auto& up = events.back();
    REQUIRE(up.command == game::kPingKeyFirst);
    CHECK_FALSE(up.down);
    CHECK(up.cancelled);
    app::PingGesture gesture{{800, 450}, 100};
    CHECK_FALSE(gesture.release(116, up.cancelled));
    gesture.update({840, 430});
    CHECK_FALSE(gesture.release(400, up.cancelled));
}

TEST_CASE("a ping flick uses the press location regardless of wheel offset or hold duration") {
    app::PingControl control;
    control.target = {99, 13, {}};
    control.gesture = app::PingGesture{{980, 510}, 100};
    auto& gesture = *control.gesture;
    SUBCASE("a quick flick over the offset wheel hub") {
        gesture.update({997, 500});
        CHECK(gesture.visible(110));
        CHECK(gesture.release(110) == Kind::Assist);
    }
    SUBCASE("the direction can change after the wheel appears") {
        CHECK(gesture.visible(280));
        gesture.update({980, 550});
        CHECK(gesture.release(300) == Kind::Mana);
        gesture.update({940, 485});
        CHECK(gesture.release(320) == Kind::Camp);
    }
    SUBCASE("returning to the dead zone cancels even before the hold threshold") {
        gesture.update({992, 505}); // 13 pixels
        CHECK(gesture.release(120) == Kind::Assist);
        gesture.update({980, 510});
        CHECK(gesture.visible(130));
        CHECK_FALSE(gesture.release(130));
    }
    CHECK(control.target.id == 99);
    CHECK(control.target.incarnation == 13);
}

TEST_CASE("cancelling a ping drops all pending input and preserves previously shared markers") {
    app::PingControl control;
    CHECK_FALSE(control.active());
    const game::pings::Ping camp{Kind::Camp, game::pings::Scope::Group, 5, 9, 0, {1, 2, 3}, "Kael"};
    control.state.apply(camp, 0, 100);
    SUBCASE("a held shortcut has locked an actor") {
        control.gesture = app::PingGesture{{100, 200}, 120};
        control.target = {88, 6, {}};
    }
    SUBCASE("a click wheel has locked the ground") {
        control.wheel = true;
        control.target.ground = glm::vec3(0.0f);
    }
    SUBCASE("a ground placement has a live preview") {
        control.placing = Kind::Regroup;
        control.preview = glm::vec3(4, 5, 6);
    }
    REQUIRE(control.active());
    control.cancel();
    CHECK_FALSE(control.active());
    CHECK_FALSE(control.target);
    CHECK(control.target.incarnation == 0);
    CHECK_FALSE(control.preview);
    CHECK(control.state.camp(camp.scope).present(150));
}
