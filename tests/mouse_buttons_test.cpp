// Mouse buttons beyond left and right as bindable keys: platform::dik_from_sdl_mouse_button gives the original's
// codes 0xf0..0xf5 (0x51a770), and the key map binds, names, presses and saves them like any key.
#include <doctest/doctest.h>

#include <vector>

#include "app/actions_ui.h"
#include "core/config.h"
#include "game/keymap.h"
#include "platform/window.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::game;

TEST_CASE("Click casting saves exact spells per character and ignores malformed or reserved shortcuts") {
    test::ScratchDir scratch{"click_cast_settings"};
    Config config;
    REQUIRE(config.attach_character(scratch.path() / "first.ini"));
    auto actions = std::make_unique<app::ActionsUi>(config, scratch.path() / "hailstone.ini");
    auto& model = actions->click_casting;
    CHECK_FALSE(model.enabled);
    CHECK(model.group);
    CHECK(model.raid);
    CHECK(model.bindings.empty());
    config.set("click_cast.bindings", "0:0:1,1:0:1,0:4:1,1:5:1,1:2:0,0:1:1518,0:1:999,3:2:123x,"
                                      "4:8:12,5:1:10,2:0:203,2:2:4294967296,4:7:1444");
    actions->reload_keymap();
    REQUIRE(model.bindings.size() == 3);
    REQUIRE(model.find(0, 1));
    CHECK(model.find(0, 1)->spell == 1518);
    CHECK(model.find(0, 3) == nullptr);
    CHECK(model.find(1, 2) == nullptr);
    REQUIRE(model.find(4, 7));
    model.enabled = true;
    model.raid = false;
    actions->save_click_casting();
    const auto owner = model.owner;
    REQUIRE(config.attach_character(scratch.path() / "second.ini"));
    actions->reload_keymap();
    CHECK(model.owner != owner);
    CHECK_FALSE(model.enabled);
    CHECK(model.bindings.empty());
    REQUIRE(config.attach_character(scratch.path() / "first.ini"));
    actions->reload_keymap();
    CHECK(model.enabled);
    CHECK_FALSE(model.raid);
    REQUIRE(model.find(2, 0));
    CHECK(model.find(2, 0)->spell == 203);
}

TEST_CASE("Click casting checks exact chords in both key banks including hotbars and pings") {
    KeyMap map;
    const int hot = static_cast<int>(KeyCommand::HOT1_1);
    const int ping = static_cast<int>(KeyCommand::PING_WHEEL);
    REQUIRE(map.bind(hot, 1, {0xf1, true}));
    REQUIRE(map.bind(ping, 0, {0xf2, false, true, true}));
    REQUIRE(map.bind(static_cast<int>(KeyCommand::FULLSCREEN), 0, {0xf0}));
    // Ctrl+Shift+L is a keyboard shortcut. Its modifiers alone must never reserve a mouse button.
    REQUIRE(map.bind(static_cast<int>(KeyCommand::CONSIDER), 0, {0x26, true, true}));
    const auto keys = app::ClickCasting::shortcuts(map);
    CHECK(keys[1 * 5 + 3] == hot);
    CHECK(keys[6 * 5 + 4] == ping);
    CHECK(keys[2] == static_cast<int>(KeyCommand::FULLSCREEN));
    CHECK(keys[3] == -1);
    CHECK(keys[2 * 5 + 4] == -1);
    for (int button = 0; button < 5; ++button)
        CHECK(keys[static_cast<std::size_t>(3 * 5 + button)] == -1);
    REQUIRE(map.bind(hot, 1, {}));
    CHECK(app::ClickCasting::shortcuts(map)[1 * 5 + 3] == -1);
}

TEST_CASE("Click casting gives global commands priority except while recording a shortcut") {
    test::ScratchDir scratch{"click_cast_mouse"};
    Config config;
    auto actions = std::make_unique<app::ActionsUi>(config, scratch.path() / "hailstone.ini");
    const int hot = static_cast<int>(KeyCommand::HOT1_1);
    REQUIRE(actions->keymap().bind(hot, 0, KeyCombo{0xf1}));
    auto& model = actions->click_casting;
    model.enabled = true;
    model.bindings.push_back({3, 0, 1518});
    platform::InputState in;
    in.focused = true;
    in.key_events = {{0xf1, true, false}, {0xf1, false, false}};
    platform::InputState idle;
    idle.focused = true;
    const auto events = actions->process_keys(in, true, true);
    REQUIRE(events.size() == 2);
    CHECK(events[0].down);
    CHECK(events[0].command == hot);
    CHECK_FALSE(events[1].down);
    CHECK_FALSE(actions->keymap().held(hot));
    CHECK(actions->process_keys(in, true, false).size() == 2);
    model.enabled = false;
    CHECK(actions->process_keys(in, true, true).size() == 2);
    model.recording = true;
    CHECK(actions->process_keys(in, true, true).empty());
    model.take(3);
    CHECK(actions->process_keys(idle, true).empty());
    model.recording = true;
    CHECK(actions->process_keys(in, true, true).empty());
    CHECK(actions->process_keys(idle, true).size() == 2); // a press outside the field

    // A deferred press still belongs to the keyboard context that received it.
    CHECK(actions->process_keys(in, false, true).empty());
    CHECK(actions->process_keys(idle, true).empty()); // leaving chat does not fire the hotbar
    const int toggle = static_cast<int>(KeyCommand::FULLSCREEN);
    REQUIRE(actions->keymap().bind(toggle, 1, KeyCombo{0xf2}));
    auto toggle_input = in;
    toggle_input.key_events = {{0xf2, true, false}, {0xf2, false, false}};
    CHECK(actions->process_keys(toggle_input, false, true).empty());
    const auto toggles = actions->process_keys(idle, false);
    REQUIRE(toggles.size() == 1);
    CHECK(toggles[0].command == toggle);
    CHECK(toggles[0].down);

    actions->capture_key(hot, 1);
    CHECK(actions->process_keys(in, true, true).empty());
    CHECK(model.capturing_keys);
    CHECK(actions->process_keys(idle, true).empty());
    CHECK_FALSE(model.capturing_keys);

    model.enabled = true;
    const app::ClickCasting::Press held{{3, 0, 1518}, false, "Rowan", 501, 1, 1.0};
    model.press = held;
    idle.focused = false;
    CHECK(actions->process_keys(idle, true).empty());
    REQUIRE(model.press);
    CHECK(model.press->spawn == 0); // cancelled, but still consumes a release
    model.press = held;
    CHECK(actions->process_keys(idle, true).empty()); // a hidden window can still get scripted input
    REQUIRE(model.press);
    CHECK(model.press->spawn == held.spawn);
    model.recording = true;
    REQUIRE(model.defer(KeyCombo{0xf1}, true, true, true));
    actions->enter_zone(scratch.path() / "hotbuttons.ini");
    CHECK_FALSE(model.press.has_value());
    CHECK_FALSE(model.recording);
    idle.focused = true;
    CHECK(actions->process_keys(idle, true).empty());
}

TEST_CASE("Extra mouse buttons map to the original's MOUS codes") {
    // SDL: 1 left, 2 middle, 3 right, 4 X1, 5 X2, then the buttons past X2.
    CHECK(platform::dik_from_sdl_mouse_button(1) == 0);
    CHECK(platform::dik_from_sdl_mouse_button(3) == 0);
    CHECK(platform::dik_from_sdl_mouse_button(2) == 0xf0);
    CHECK(platform::dik_from_sdl_mouse_button(4) == 0xf1);
    CHECK(platform::dik_from_sdl_mouse_button(5) == 0xf2);
    CHECK(platform::dik_from_sdl_mouse_button(6) == 0xf3);
    CHECK(platform::dik_from_sdl_mouse_button(7) == 0xf4);
    CHECK(platform::dik_from_sdl_mouse_button(8) == 0xf5);
    CHECK(platform::dik_from_sdl_mouse_button(9) == 0); // DirectInput's DIMOUSESTATE2 has eight buttons
    CHECK(platform::dik_from_sdl_mouse_button(0) == 0);

    CHECK(key_text(KeyCombo{0xf0}) == "MOUS MID");
    CHECK(key_text(KeyCombo{0xf1}) == "MOUS AUX1");
    CHECK(key_text(KeyCombo{0xf5}) == "MOUS AUX5");
    CHECK(key_text(KeyCombo{0xf2, true, false, false}) == "Shift MOUS AUX2");
    CHECK_FALSE(is_reserved_key(KeyCombo{0xf1}));
}

TEST_CASE("A mouse button binds, runs its command with its modifiers and survives a save") {
    KeyMap km;
    const int hot = static_cast<int>(KeyCommand::HOT1_1);
    const int consider = static_cast<int>(KeyCommand::CONSIDER);
    REQUIRE(km.bind(hot, 0, KeyCombo{0xf1}));
    REQUIRE(km.bind(consider, 1, KeyCombo{0xf1, true, false, false}));

    std::vector<KeyMap::Event> ev;
    km.key_down(KeyCombo{0xf1}, ev);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].command == hot);
    CHECK(ev[0].down);
    CHECK(km.held(hot));
    ev.clear();
    km.key_up(0xf1, ev);
    REQUIRE(ev.size() == 1);
    CHECK_FALSE(ev[0].down);
    CHECK_FALSE(km.held(hot));

    ev.clear();
    km.key_down(KeyCombo{0xf1, true, false, false}, ev); // Shift + the button is its own binding
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].command == consider);
    km.key_up(0xf1, ev);

    Config cfg;
    km.save(cfg);
    CHECK(cfg.get_int("KEYMAPPING_HOT1_1_1", 0) == 0xf1);
    CHECK(cfg.get_int("KEYMAPPING_CONSIDER_2", 0) == 0x400000f1);
    KeyMap back;
    back.load(cfg);
    CHECK(back.binding(hot, 0) == KeyCombo{0xf1});
    CHECK(back.binding(consider, 1) == KeyCombo{0xf1, true, false, false});
}
