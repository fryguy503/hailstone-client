#include <doctest/doctest.h>

#include <memory>

#include "app/actions_ui.h"
#include "app/lua_ui.h"
#include "core/config.h"
#include "platform/window.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {

constexpr int jump = static_cast<int>(game::KeyCommand::JUMP);
constexpr int forward = static_cast<int>(game::KeyCommand::FORWARD);
constexpr int inventory = static_cast<int>(game::KeyCommand::INVENTORY);
constexpr int target = static_cast<int>(game::KeyCommand::TARGETNPC);
constexpr game::KeyCombo w{0x11}, space{0x39};

struct Editor {
    test::ScratchDir files{"key_diagnostics"};
    const std::filesystem::path path = files.path() / "hailstone.ini";
    Config config;
    std::unique_ptr<app::ActionsUi> actions = std::make_unique<app::ActionsUi>(config, path);
    game::KeyMap& map = actions->keymap();
    app::UiHost host;
    app::KeyDiagnostics& diag = host.key_diagnostics;

    Editor() {
        host.actions = actions.get();
        host.in_game = host.ui_ready = true;
        actions->enter_zone(files.path() / "hotbuttons.ini");
        host.hot_buttons = &actions->hot_buttons();
    }
    const app::KeyDiagnosticView& view() { return diag.view(host); }
    int find(std::string_view kind, int code = 0) {
        const auto& rows = view().rows;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].kind == kind && rows[i].key_code == code) return static_cast<int>(i + 1);
        return 0;
    }
    void stage(int index, int choice) {
        REQUIRE(index > 0);
        const auto error = diag.action(host, "stage", index, choice, view().revision);
        REQUIRE(error.empty());
    }
    void edit(std::string_view op, int command = inventory, int code = w.code) {
        const int row = find("conflict", code);
        REQUIRE(row > 0);
        int index = 0;
        for (const auto& choice : view().rows.at(static_cast<std::size_t>(row - 1)).choices) {
            ++index;
            if (choice.command != command) continue;
            const auto error = diag.action(host, op, row, index, view().revision);
            REQUIRE(error.empty());
            return;
        }
        FAIL("Action not found");
    }
    void press(game::KeyCombo key) {
        platform::InputState input;
        input.key_down[0x2a] = key.shift;
        input.key_down[0x1d] = key.ctrl;
        input.key_down[0x38] = key.alt;
        input.key_events = {{key.code, true, false}, {key.code, false, false}};
        CHECK(actions->process_keys(input, true).empty());
        view();
    }
    void save() {
        map.save(config);
        config.set_int("OtherSetting", 42);
        REQUIRE(config.save_now(path));
    }
};

} // namespace

TEST_CASE("Keybinding diagnostics: distinct owners across both banks and exact modifier chords") {
    Editor f;
    const auto initial = f.view().rows.size();
    const game::KeyCombo chord{0x43, true, true, true};
    REQUIRE(f.map.bind(jump, 0, chord));
    REQUIRE(f.map.bind(jump, 1, chord));
    REQUIRE(f.map.bind(inventory, 1, {0x43, true}));
    CHECK(f.view().rows.size() == initial);
    REQUIRE(f.map.bind(inventory, 1, chord));
    REQUIRE(f.map.bind(forward, 1, chord));
    const auto i = f.find("conflict", chord.code);
    REQUIRE(i > 0);
    const auto& options = f.view().rows.at(static_cast<std::size_t>(i - 1)).choices;
    REQUIRE(options.size() == 3);
    int choice = 0;
    for (const auto& option : options) {
        ++choice;
        if (option.command == inventory) break;
    }
    f.save();
    const auto old = f.view().revision;
    f.stage(i, choice);
    CHECK_FALSE(f.diag.action(f.host, "stage", i, 0, old).empty());
    CHECK(f.view().pending == 1);
    CHECK_FALSE(f.diag.action(f.host, "rescan").empty());
    CHECK(f.map.binding(jump, 0) == chord);
    REQUIRE(f.diag.action(f.host, "apply").empty());
    CHECK_FALSE(f.map.binding(jump, 0).bound());
    CHECK_FALSE(f.map.binding(jump, 1).bound());
    CHECK_FALSE(f.map.binding(forward, 1).bound());
    CHECK(f.map.binding(forward, 0) == w);
    CHECK(f.map.binding(inventory, 1) == chord);
    CHECK(f.view().rows.size() == initial);
    Config saved;
    REQUIRE(saved.load(f.path));
    CHECK(saved.get_int("OtherSetting", 0) == 42);
    game::KeyMap disk;
    disk.load(saved);
    CHECK(disk.same_bindings(f.map));
}

TEST_CASE("Keybinding diagnostics: unbound actions are intentional even when a default exists") {
    Editor f;
    // The edit box uses Tab for cycle reply. It does not compete with gameplay bindings.
    CHECK(f.find("conflict", 0x0f) == 0);
    REQUIRE(f.map.bind(target, 0, {}));
    CHECK(f.view().rows.empty());
    REQUIRE(f.map.bind(target, 1, {}));
    REQUIRE(f.map.bind(jump, 0, {}));
    CHECK(f.view().rows.empty());
    REQUIRE(f.map.bind(inventory, 1, {0x0f}));
    REQUIRE(f.map.bind(forward, 1, space));
    CHECK(f.view().rows.empty());
    f.save();
    f.actions->reload_keymap();
    REQUIRE(f.diag.action(f.host, "rescan").empty());
    CHECK(f.view().rows.empty());
    CHECK(f.view().selected == 0);
    CHECK(f.view().pending == 0);
    CHECK_FALSE(f.map.binding(target, 0).bound());
    CHECK_FALSE(f.map.binding(target, 1).bound());
    CHECK_FALSE(f.map.binding(jump, 0).bound());
    for (int cmd : game::listed_commands())
        for (int bank = 0; bank < 2; ++bank) REQUIRE(f.map.bind(cmd, bank, {}));
    CHECK(f.view().rows.empty());
}

TEST_CASE("Keybinding diagnostics: keep, close, revert and character change do not write bindings") {
    Editor f;
    REQUIRE(f.map.bind(inventory, 1, w));
    const int i = f.find("conflict", w.code);
    REQUIRE(i > 0);
    CHECK_FALSE(f.diag.action(f.host, "stage", i, 3, f.view().revision).empty());
    f.stage(i, 1);
    f.stage(i, -1);
    CHECK(f.view().pending == 0);
    f.stage(i, 1);
    f.diag.close();
    CHECK(f.view().pending == 0);
    f.stage(i, 1);
    REQUIRE(f.diag.action(f.host, "revert").empty());
    CHECK(f.view().pending == 0);
    f.stage(i, 0);
    REQUIRE(f.diag.action(f.host, "apply").empty());
    f.diag.close();
    CHECK(f.find("conflict", w.code) == 0);
    REQUIRE(f.diag.action(f.host, "rescan").empty());
    CHECK(f.find("conflict", w.code) == i);
    f.stage(i, 1);
    f.actions->enter_zone(f.files.path() / "other.ini");
    CHECK(f.view().pending == 0);
    CHECK(f.map.binding(inventory, 1) == w);
    CHECK_FALSE(std::filesystem::exists(f.path));
}

TEST_CASE("Keybinding diagnostics: stale bindings or changed hotbuttons stop a mixed apply") {
    Editor f;
    REQUIRE(f.map.bind(inventory, 1, w));
    auto& button = f.host.hot_buttons->at(9, 5, 2);
    button.type = game::HotButtonType::Social;
    button.slot = 2;
    f.save();
    const int conflict = f.find("conflict", w.code);
    REQUIRE(conflict > 0);
    const auto& choices = f.view().rows.at(static_cast<std::size_t>(conflict - 1)).choices;
    REQUIRE(choices.size() == 2);
    f.stage(conflict, choices.front().command == forward ? 1 : 2);
    f.stage(f.find("broken"), 1); // No populated socials, only Clear.
    button.slot = 3;
    CHECK_FALSE(f.diag.action(f.host, "apply").empty());
    CHECK(f.map.binding(inventory, 1) == w);
    CHECK(button.slot == 3);
    button.slot = 2;
    REQUIRE(f.map.bind(inventory, 1, space));
    CHECK_FALSE(f.diag.action(f.host, "apply").empty());
    REQUIRE(f.map.bind(inventory, 1, w));
    Config external;
    REQUIRE(external.load(f.path));
    external.set_int(game::keymapping_key(inventory, 1), space.to_int());
    REQUIRE(external.save_now(f.path));
    CHECK_FALSE(f.diag.action(f.host, "apply").empty());
    CHECK_FALSE(button.empty());
    CHECK(f.view().pending == 2);
    external.set_int(game::keymapping_key(inventory, 1), w.to_int());
    REQUIRE(external.save_now(f.path));
    REQUIRE(f.diag.action(f.host, "apply").empty());
    CHECK(button.empty());
    CHECK_FALSE(f.map.binding(inventory, 1).bound());
    CHECK(f.map.binding(forward, 0) == w);
    CHECK(f.view().pending == 0);
}

TEST_CASE("Keybinding diagnostics: direct remaps are cancellable and leave both banks alone until Apply") {
    Editor f;
    REQUIRE(f.map.bind(inventory, 1, w));
    const auto primary = f.map.binding(inventory, 0);
    const game::KeyCombo chord{0x43, true, true, true};
    f.save();
    f.edit("captureAlternate");
    f.press({0x35}); // Slash is reserved.
    CHECK_FALSE(f.view().capture_message.empty());
    CHECK(f.view().capture_bank == 2);
    f.press({0x01});
    CHECK(f.view().capture_bank == 0);
    CHECK(f.view().pending == 0);
    f.edit("captureAlternate");
    f.press(w);
    CHECK(f.view().pending == 0);
    CHECK_FALSE(f.actions->diagnostic_capture_active());
    f.edit("captureAlternate");
    f.press(chord);
    CHECK(f.view().remaining == 0);
    CHECK(f.view().pending == 1);
    CHECK(f.map.binding(inventory, 1) == w);
    f.edit("capturePrimary");
    f.press(chord); // Move within this action, without creating two copies.
    CHECK(f.view().capture_bank == 0);
    CHECK(f.view().pending == 2);
    REQUIRE(f.diag.action(f.host, "revert").empty());
    CHECK(f.map.binding(inventory, 0) == primary);
    CHECK(f.map.binding(inventory, 1) == w);
    f.edit("captureAlternate");
    f.diag.close();
    CHECK_FALSE(f.actions->diagnostic_capture_active());
    f.edit("captureAlternate");
    f.press(chord);
    REQUIRE(f.diag.action(f.host, "apply").empty());
    f.actions->reload_keymap();
    CHECK(f.map.binding(inventory, 0) == primary);
    CHECK(f.map.binding(inventory, 1) == chord);
    CHECK(f.map.binding(forward, 0) == w);
    CHECK(f.view().rows.empty());
}

TEST_CASE("Keybinding diagnostics: collision decisions use the draft and keep only the approved owners") {
    Editor f;
    REQUIRE(f.map.bind(inventory, 1, w));
    REQUIRE(f.map.bind(jump, 1, space));
    f.save();
    f.edit("captureAlternate");
    f.press(space);
    REQUIRE(f.view().conflicts.size() == 1);
    CHECK(f.view().conflicts.front() == game::command_name(jump));
    CHECK_FALSE(f.diag.action(f.host, "apply").empty());
    f.press({0x01});
    CHECK(f.view().pending == 0);
    f.edit("captureAlternate");
    f.press(space);
    f.edit("share");
    CHECK(f.view().remaining == 0);
    CHECK(f.map.binding(inventory, 1) == w);
    SUBCASE("An explicit share is remembered until rescan") {
        REQUIRE(f.diag.action(f.host, "apply").empty());
        CHECK(f.view().rows.empty());
        CHECK(f.map.binding(inventory, 1) == space);
        REQUIRE(f.diag.action(f.host, "rescan").empty());
        CHECK(f.find("conflict", space.code) > 0);
    }
    SUBCASE("A second remap sees both owners, including the pending one") {
        f.edit("capturePrimary", forward);
        f.press(space);
        REQUIRE(f.view().conflicts.size() == 2);
        f.edit("move", forward);
        REQUIRE(f.diag.action(f.host, "apply").empty());
        CHECK(f.map.binding(forward, 0) == space);
        CHECK_FALSE(f.map.binding(inventory, 1).bound());
        CHECK_FALSE(f.map.binding(jump, 0).bound());
        CHECK_FALSE(f.map.binding(jump, 1).bound());
        CHECK(f.view().rows.empty());
    }
}

TEST_CASE("Keybinding diagnostics: a remap preserves the other removals in a staged quick fix") {
    Editor f;
    REQUIRE(f.map.bind(inventory, 1, w));
    REQUIRE(f.map.bind(target, 1, space));
    REQUIRE(f.map.bind(forward, 1, space));
    f.save();
    const int row = f.find("conflict", space.code);
    REQUIRE(row > 0);
    f.stage(row, 1);
    f.edit("captureAlternate");
    f.press(space);
    REQUIRE(f.view().conflicts.size() == 1);
    f.edit("move");
    CHECK(f.view().remaining == 0);
    REQUIRE(f.diag.action(f.host, "apply").empty());
    CHECK(f.map.binding(inventory, 1) == space);
    CHECK(f.map.binding(forward, 0) == w);
    CHECK_FALSE(f.map.binding(forward, 1).bound());
    CHECK_FALSE(f.map.binding(target, 1).bound());
    CHECK_FALSE(f.map.binding(jump, 0).bound());
}

TEST_CASE("Keybinding diagnostics: capture checks chat starters and actions missing from Options") {
    Editor f;
    REQUIRE(f.map.bind(inventory, 1, w));
    f.save();
    f.edit("captureAlternate");
    f.press({0x1a}); // '[' starts chat in a slot with no saved bank.
    CHECK(f.view().capture_message.find("chat") != std::string::npos);
    CHECK(f.view().pending == 0);
    constexpr int mail = static_cast<int>(game::KeyCommand::TOGGLE_MAILCOMPWIN);
    constexpr game::KeyCombo ctrl_n{0x31, false, true};
    REQUIRE(f.map.binding(mail, 0) == ctrl_n);
    f.press(ctrl_n);
    REQUIRE(f.view().conflicts.size() == 1);
    CHECK(f.view().conflicts.front() == "Compose mail");
    f.edit("move");
    REQUIRE(f.diag.action(f.host, "apply").empty());
    f.actions->reload_keymap();
    CHECK(f.map.binding(inventory, 1) == ctrl_n);
    CHECK_FALSE(f.map.binding(mail, 0).bound());
}

TEST_CASE("Keybinding diagnostics: a shared ping wheel shortcut can move to its alternate bank") {
    Editor f;
    constexpr int wheel = static_cast<int>(game::KeyCommand::PING_WHEEL);
    constexpr game::KeyCombo chord{0x43, true, true, true};
    REQUIRE(f.map.bind(wheel, 0, chord));
    REQUIRE(f.map.bind(inventory, 1, chord));
    f.save();
    const int row = f.find("conflict", chord.code);
    REQUIRE(row > 0);
    const auto& issue = f.view().rows.at(static_cast<std::size_t>(row - 1));
    CHECK(issue.title.find("Ping wheel") != std::string::npos);
    f.edit("captureAlternate", wheel, chord.code);
    f.press(chord);
    REQUIRE(f.view().conflicts.size() == 1);
    CHECK(f.view().conflicts.front() == game::command_name(inventory));
    f.edit("move", wheel, chord.code);
    CHECK(f.view().remaining == 0);
    CHECK(f.map.binding(wheel, 0) == chord);
    REQUIRE(f.diag.action(f.host, "apply").empty());
    f.actions->reload_keymap();
    CHECK_FALSE(f.map.binding(wheel, 0).bound());
    CHECK(f.map.binding(wheel, 1) == chord);
    CHECK_FALSE(f.map.binding(inventory, 1).bound());
    CHECK(f.view().rows.empty());
}

TEST_CASE("Keybinding diagnostics: sharing the default G explicitly keeps the ping wheel after reload") {
    Editor f;
    constexpr int wheel = static_cast<int>(game::KeyCommand::PING_WHEEL);
    constexpr game::KeyCombo g{0x22};
    REQUIRE(f.map.binding(wheel, 0) == g);
    REQUIRE(f.map.bind(inventory, 1, w));
    f.save();
    const auto wheel_key = game::keymapping_key(wheel, 0);
    REQUIRE_FALSE(f.config.get(wheel_key)); // The default has no saved owner until the player approves sharing.
    f.edit("captureAlternate");
    f.press(g);
    REQUIRE(f.view().conflicts.size() == 1);
    CHECK(f.view().conflicts.front() == "Ping wheel");
    f.edit("share");
    REQUIRE(f.diag.action(f.host, "apply").empty());
    f.actions->reload_keymap();
    CHECK(f.map.binding(inventory, 1) == g);
    CHECK(f.map.binding(wheel, 0) == g);
    Config saved;
    REQUIRE(saved.load(f.path));
    CHECK(saved.get_int(wheel_key, -1) == g.to_int());
    game::KeyMap disk;
    disk.load(saved);
    CHECK(disk.binding(inventory, 1) == g);
    CHECK(disk.binding(wheel, 0) == g);
}

TEST_CASE("Keybinding diagnostics: capturing a ping shortcut offers Move or Share by name") {
    Editor f;
    constexpr int camp = static_cast<int>(game::KeyCommand::PING_CAMP);
    constexpr game::KeyCombo chord{0x43, true, true, true};
    const auto primary = f.map.binding(camp, 0);
    REQUIRE(f.map.bind(inventory, 1, w));
    REQUIRE(f.map.bind(camp, 1, chord));
    f.save();
    f.edit("captureAlternate");
    f.press(chord);
    REQUIRE(f.view().conflicts.size() == 1);
    CHECK(f.view().conflicts.front() == "Ping camp");
    CHECK(f.view().pending == 0);
    SUBCASE("Move removes only the conflicting binding") {
        f.edit("move");
        REQUIRE(f.diag.action(f.host, "apply").empty());
        f.actions->reload_keymap();
        CHECK_FALSE(f.map.binding(camp, 1).bound());
        CHECK(f.view().rows.empty());
    }
    SUBCASE("Share keeps both owners and rescan lists the conflict again") {
        f.edit("share");
        REQUIRE(f.diag.action(f.host, "apply").empty());
        CHECK(f.view().rows.empty());
        f.actions->reload_keymap();
        CHECK(f.map.binding(camp, 1) == chord);
        REQUIRE(f.diag.action(f.host, "rescan").empty());
        CHECK(f.find("conflict", chord.code) > 0);
    }
    CHECK(f.map.binding(camp, 0) == primary);
    CHECK(f.map.binding(inventory, 1) == chord);
}

TEST_CASE("Keybinding diagnostics: a shared shortcut stays reviewed when one of three owners leaves") {
    Editor f;
    REQUIRE(f.map.bind(inventory, 1, w));
    REQUIRE(f.map.bind(target, 1, space));
    f.save();
    f.edit("captureAlternate");
    f.press(space);
    REQUIRE(f.view().conflicts.size() == 2);
    f.edit("share");
    f.edit("clearAlternate", target, space.code);
    CHECK(f.view().remaining == 0);
    REQUIRE(f.diag.action(f.host, "apply").empty());
    CHECK(f.view().rows.empty());
    CHECK(f.map.binding(jump, 0) == space);
    CHECK(f.map.binding(inventory, 1) == space);
    CHECK_FALSE(f.map.binding(target, 1).bound());
    REQUIRE(f.diag.action(f.host, "rescan").empty());
    CHECK(f.find("conflict", space.code) > 0);
}
