// ui::keyboard_for_ui (ui/imgui_layer.h): a press the windows take leaves the keys the game's, so held movement keys
// stay held; an edit box, a modal dialog and an explicit request still take them.
#include <doctest/doctest.h>

#include <functional>
#include <algorithm>

#include <imgui.h>
#include <imgui_internal.h>

#include "ui/imgui_layer.h"
#include "app/ui_visibility.h"
#include "app/actions_ui.h"
#include "core/config.h"
#include "platform/window.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {

struct Rects {
    ImVec2 button, edit; // centres
};

class Ui {
public:
    Ui() {
        ctx_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    }
    ~Ui() { ImGui::DestroyContext(ctx_); }
    Ui(const Ui&) = delete;
    Ui& operator=(const Ui&) = delete;

    // One frame with the mouse there; returns whether the keys were the UI's in it (as ImGuiLayer::wants_keyboard).
    bool frame(ImVec2 mouse, bool down, const std::function<void()>& extra = {}) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280, 800);
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        const int requested = GImGui->WantCaptureKeyboardNextFrame;
        ui::keep_tab_from_windows(); // (as ImGuiLayer::begin_frame)
        ImGui::NewFrame();
        const bool keys = ui::keyboard_for_ui(requested);
        imgui_captured = io.WantCaptureKeyboard;
        ImGui::SetNextWindowPos(ImVec2(100, 100));
        ImGui::SetNextWindowSize(ImVec2(300, 200));
        ImGui::Begin("Window", nullptr, ImGuiWindowFlags_NoSavedSettings);
        ImGui::Button("Go", ImVec2(120, 30));
        rects.button = centre();
        ImGui::InputText("##edit", text_, sizeof(text_));
        rects.edit = centre();
        edit_active = ImGui::IsItemActive();
        if (extra) extra();
        ImGui::End();
        ImGui::Render();
        return keys;
    }
    // Pressed for two frames (the item is active from the press's frame on), then released.
    bool hold(ImVec2 at) {
        frame(at, false);
        frame(at, true);
        bool keys = frame(at, true);
        frame(at, false);
        return keys;
    }

    Rects rects;
    bool imgui_captured = false;
    bool edit_active = false; // the edit box being typed in, in the last frame

private:
    static ImVec2 centre() {
        ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        return ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    }
    ImGuiContext* ctx_ = nullptr;
    char text_[32] = {};
};

const ImVec2 kAway{900, 700};

} // namespace

TEST_CASE("UI keyboard: a button or window held by the mouse leaves the keys the game's") {
    Ui ui;
    CHECK_FALSE(ui.frame(kAway, false));
    // A button held down: ImGui would take the keyboard (its active item), the game keeps it.
    ui.frame(ui.rects.button, false);
    ui.frame(ui.rects.button, true);
    CHECK_FALSE(ui.frame(ui.rects.button, true));
    CHECK(ui.imgui_captured);
    ui.frame(ui.rects.button, false);
    CHECK_FALSE(ui.frame(kAway, false));
    // The title bar (a window drag) and the window's background.
    CHECK_FALSE(ui.hold(ImVec2(250, 105)));
    CHECK_FALSE(ui.hold(ImVec2(350, 280)));
}

TEST_CASE("UI keyboard: an edit box being typed in, a modal dialog and an explicit request take the keys") {
    Ui ui;
    ui.frame(kAway, false);
    // A click into the edit box: it keeps the keys after the button is let go.
    ui.hold(ui.rects.edit);
    CHECK(ui.frame(kAway, false));
    // A click elsewhere ends the typing.
    ui.hold(kAway);
    CHECK_FALSE(ui.frame(kAway, false));

    // A frame that asks for the keys (ui.CaptureKeyboard) has them in the next.
    ui.frame(kAway, false, [] { ImGui::SetNextFrameWantCaptureKeyboard(true); });
    CHECK(ui.frame(kAway, false));
    CHECK_FALSE(ui.frame(kAway, false));

    // A modal dialog open.
    auto modal = [] {
        if (!ImGui::IsPopupOpen("Ask")) ImGui::OpenPopup("Ask");
        if (ImGui::BeginPopupModal("Ask", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::TextUnformatted("?");
            ImGui::EndPopup();
        }
    };
    ui.frame(kAway, false, modal);
    CHECK(ui.frame(kAway, false, modal));
}

TEST_CASE("UI keys: Ctrl is Ctrl in the windows on every system (no macOS Cmd swap)") {
    Ui ui;
    ui::configure_keys();
    ImGuiIO& io = ImGui::GetIO();
    CHECK_FALSE(io.ConfigMacOSXBehaviors);
    io.DisplaySize = ImVec2(640, 480);
    io.DeltaTime = 1.0f / 60.0f;
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    ImGui::NewFrame();
    CHECK(io.KeyCtrl);
    CHECK_FALSE(io.KeySuper);
    ImGui::EndFrame();
}

TEST_CASE("UI gamepad: opening a combo keeps focus within the tracked window") {
    Ui ui;
    CHECK_FALSE(ui::detail::pad_window_has_focus("Window"));
    ui.frame(kAway, false, [] {
        ImGui::SetWindowFocus();
        CHECK(ui::detail::pad_window_has_focus("Window"));

        // Open the native combo so its real popup window takes navigation focus.
        ImGui::OpenPopupEx(ImHashStr("##ComboPopup", 0, ImGui::GetID("Map Pack")), ImGuiPopupFlags_None);
        const bool open = ImGui::BeginCombo("Map Pack", "Default");
        CHECK(open);
        if (open) {
            CHECK(GImGui->NavWindow == ImGui::GetCurrentWindow());
            CHECK(GImGui->NavWindow->RootWindow != ImGui::FindWindowByName("Window"));
            CHECK(ui::detail::pad_window_has_focus("Window"));
            ImGui::Selectable("Default", true);
            ImGui::EndCombo();
        }

        ImGui::Begin("Other window", nullptr, ImGuiWindowFlags_NoSavedSettings);
        ImGui::SetWindowFocus();
        CHECK_FALSE(ui::detail::pad_window_has_focus("Window"));
        CHECK(ui::detail::pad_window_has_focus("Other window"));
        ImGui::End();
    });
}

TEST_CASE("UI keys: Tab with nothing typed in stays the game's; in an edit box it moves to the next field") {
    Ui ui;
    ImGuiIO& io = ImGui::GetIO();
    bool second_active = false;
    auto second = [&] {
        static char more[16] = {};
        ImGui::InputText("##more", more, sizeof(more));
        second_active = ImGui::IsItemActive();
    };
    auto tap_tab = [&] {
        io.AddKeyEvent(ImGuiKey_Tab, true);
        ui.frame(kAway, false, second);
        io.AddKeyEvent(ImGuiKey_Tab, false);
        for (int i = 0; i < 3; ++i) ui.frame(kAway, false, second);
    };
    // The window focused by a click on its background, nothing active: the Tab does not open the edit box (the chat
    // input took the keys this way).
    ui.frame(kAway, false, second);
    ui.hold(ImVec2(350, 280));
    REQUIRE(GImGui->NavWindow != nullptr);
    tap_tab();
    CHECK_FALSE(ui.edit_active);
    CHECK_FALSE(second_active);
    CHECK(GImGui->ActiveId == 0);

    // Typing in the edit box: Tab goes on to the next field, as before.
    ui.hold(ui.rects.edit);
    ui.frame(kAway, false, second);
    REQUIRE(ui.edit_active);
    tap_tab();
    CHECK_FALSE(ui.edit_active);
    CHECK(second_active);
}

TEST_CASE("Beacon keys: quick chords, real wheel releases and keyboard capture") {
    test::ScratchDir dir("beacon_keyboard");
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    platform::InputState input;
    const int wheel = static_cast<int>(game::KeyCommand::PING_WHEEL);
    CHECK_FALSE(game::is_ping_command(499)); // the last chat slot
    CHECK_FALSE(game::is_ping_command(game::kKeySlots));
    CHECK(game::command_by_key_name("ping_wheel") == wheel);
    CHECK_FALSE(actions.keymap().binding(static_cast<int>(game::KeyCommand::TOGGLE_PETITION), 0).bound());
    input.key_events = {{0x22, true, false}, {0x22, true, true}, {0x22, false, false}}; // G with a repeat
    auto events = actions.process_keys(input, true);
    REQUIRE(events.size() == 2);
    CHECK(events.front().command == wheel);
    CHECK(events.front().down);
    CHECK(events.back().command == wheel);
    CHECK_FALSE(events.back().down);
    CHECK(events.front().key.code == 0x22);
    CHECK_FALSE(events.back().cancelled);
    CHECK(actions.process_keys(input, false).empty());
    input.key_events = {{0x22, true, false}};
    REQUIRE(actions.process_keys(input, true).size() == 1);
    input.key_events.clear();
    events = actions.process_keys(input, false); // a chat edit took the keyboard mid-gesture
    REQUIRE(events.size() == 1);
    CHECK(events.front().command == wheel);
    CHECK_FALSE(events.front().down);
    CHECK(events.front().cancelled);

    for (int i = 0; i < 6; ++i) {
        CAPTURE(i);
        const auto code = static_cast<std::uint8_t>(0x02 + i);
        input.key_events = {{0x1d, true, false}, {0x2a, true, false}, {code, true, false},
                            {0x2a, false, false}, {0x1d, false, false}, {code, false, false}};
        events = actions.process_keys(input, true);
        REQUIRE(events.size() == 2);
        const auto& press = events.front();
        CHECK(press.command == wheel + i + 1);
        CHECK(press.down);
        CHECK(press.key == game::KeyCombo{code, true, true});
        CHECK_FALSE(events.back().down);
        CHECK(events.back().command == press.command);
        CHECK(game::is_ping_command(press.command));
        CHECK(game::command_category(press.command) == 0x2);
    }
}

TEST_CASE("Beacon keys: saved bindings take priority over new defaults, explicit sharing survives reload") {
    Config config;
    config.set_int("KEYMAPPING_INVENTORY_2", 0x22);
    config.set_int("KEYMAPPING_HOT1_2_1", 0x60000002);
    constexpr int wheel = static_cast<int>(game::KeyCommand::PING_WHEEL);
    constexpr int alert = static_cast<int>(game::KeyCommand::PING_ALERT);
    game::KeyMap map;
    map.load(config);
    CHECK_FALSE(map.binding(wheel, 0).bound());
    CHECK_FALSE(map.binding(alert, 0).bound());
    CHECK(map.binding(static_cast<int>(game::KeyCommand::INVENTORY), 1).code == 0x22);
    REQUIRE(map.bind(wheel, 0, {0x22}));
    REQUIRE(map.bind(wheel, 1, {0x57, false, true}));
    CHECK(std::ranges::binary_search(map.shared_combos(), 0x22));
    map.save(config);
    game::KeyMap restored;
    restored.load(config);
    CHECK(restored.binding(wheel, 0) == map.binding(wheel, 0));
    CHECK(restored.binding(wheel, 1) == map.binding(wheel, 1));
    CHECK_FALSE(restored.binding(alert, 0).bound());
    restored.reset_defaults(false);
    CHECK(restored.binding(wheel, 0).code == 0x22);
    CHECK_FALSE(restored.binding(wheel, 1).bound());
    CHECK(restored.binding(alert, 0).to_int() == 0x60000002);
}

TEST_CASE("UI visibility key: F10 remains available during keyboard capture without starting game actions") {
    test::ScratchDir dir("ui_visibility_key");
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    const int toggle = static_cast<int>(game::KeyCommand::FULLSCREEN);
    REQUIRE(actions.keymap().binding(toggle, 0) == game::KeyCombo{0x44});
    CHECK_FALSE(actions.keymap().binding(toggle, 1).bound());
    CHECK(game::command_label_eqstr(toggle) == 3153u); // Toggle UI Display
    CHECK(game::command_category(toggle) == 0x40u); // Options > Keys > Windows
    CHECK(std::find(game::listed_commands().begin(), game::listed_commands().end(), toggle) != game::listed_commands().end());
    platform::InputState input;
    input.key_events = {{0x11, true, false}}; // held W before an edit box takes the keyboard
    const auto movement = actions.process_keys(input, true);
    REQUIRE(std::any_of(movement.begin(), movement.end(), [](const auto& event) {
        return event.command == static_cast<int>(game::KeyCommand::FORWARD) && event.down;
    }));
    input.key_events = {{0x44, true, false}, {0x44, true, true}, {0x10, true, false}}; // F10, repeat, Q
    auto events = actions.process_keys(input, false);
    CHECK(std::count_if(events.begin(), events.end(), [&](const auto& event) { return event.command == toggle && event.down; }) == 1);
    CHECK(std::none_of(events.begin(), events.end(), [&](const auto& event) { return event.down && event.command != toggle; }));
    CHECK(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.command == static_cast<int>(game::KeyCommand::FORWARD) && !event.down;
    }));
    CHECK_FALSE(actions.keymap().held(game::KeyCommand::FORWARD));
    input.key_events = {{0x44, true, true}, {0x44, false, false}};
    CHECK(actions.process_keys(input, false).empty()); // neither holding nor releasing toggles again
    input.key_events = {{0x44, true, false}};
    events = actions.process_keys(input, true);
    REQUIRE(events.size() == 1);
    CHECK(events.front().command == toggle); CHECK(events.front().down);
    input.key_events = {{0x44, false, false}};
    events = actions.process_keys(input, true);
    REQUIRE(events.size() == 1);
    CHECK(events.front().command == toggle); CHECK_FALSE(events.front().down);
    input.key_events = {{0x44, true, false}};
    events = actions.process_keys(input, true);
    REQUIRE(events.size() == 1);
    CHECK(events.front().command == toggle); CHECK(events.front().down); // a second press can restore the UI
}

TEST_CASE("UI visibility key: Options capture, both remapped banks and reset persist through the real key map") {
    test::ScratchDir dir("ui_visibility_remap");
    const auto path = dir.path() / "hailstone.ini";
    Config config;
    app::ActionsUi actions(config, path);
    const int toggle = static_cast<int>(game::KeyCommand::FULLSCREEN);
    platform::InputState input;
    // Changing another action to F10 consumes it rather than hiding the key-binding editor.
    actions.capture_key(static_cast<int>(game::KeyCommand::INVENTORY), 1, true);
    input.key_events = {{0x44, true, false}};
    CHECK(actions.process_keys(input, false).empty());
    CHECK(actions.keymap().binding(static_cast<int>(game::KeyCommand::INVENTORY), 1) == game::KeyCombo{0x44});
    CHECK(actions.key_capture().first == -1);
    actions.capture_key(toggle, 0, true);
    input.key_down[0x1d] = true; input.key_events = {{0x57, true, false}}; // Ctrl+F11
    CHECK(actions.process_keys(input, false).empty());
    actions.capture_key(toggle, 1, true);
    input.key_down[0x1d] = false; input.key_down[0x2a] = true; input.key_events = {{0x58, true, false}}; // Shift+F12
    CHECK(actions.process_keys(input, false).empty());
    Config saved;
    REQUIRE(saved.load(path));
    CHECK(saved.get_int("KEYMAPPING_FULLSCREEN_1", 0) == 0x20000057);
    CHECK(saved.get_int("KEYMAPPING_FULLSCREEN_2", 0) == 0x40000058);
    app::ActionsUi restored(saved, path);
    input.key_down.fill(false); input.key_events = {{0x44, true, false}};
    CHECK(restored.process_keys(input, false).empty()); // no hardcoded F10 escape after remapping
    input.key_down[0x1d] = true; input.key_events = {{0x57, true, false}};
    auto events = restored.process_keys(input, false);
    REQUIRE(events.size() == 1);
    CHECK(events.front().command == toggle); CHECK(events.front().down);
    input.key_down[0x1d] = false; input.key_events = {{0x57, true, false}};
    CHECK(restored.process_keys(input, false).empty()); // modifiers remain part of the binding
    input.key_down[0x2a] = true; input.key_events = {{0x58, true, false}};
    events = restored.process_keys(input, false);
    REQUIRE(events.size() == 1);
    CHECK(events.front().command == toggle); CHECK(events.front().down);
    restored.capture_key(toggle, 0, true);
    input.key_down.fill(false); input.key_events = {{0x01, true, false}};
    CHECK(restored.process_keys(input, false).empty());
    CHECK_FALSE(restored.keymap().binding(toggle, 0).bound());
    Config cleared;
    REQUIRE(cleared.load(path));
    CHECK(cleared.get_int("KEYMAPPING_FULLSCREEN_1", -1) == 0);
    restored.reset_keys();
    CHECK(restored.keymap().binding(toggle, 0) == game::KeyCombo{0x44});
    CHECK_FALSE(restored.keymap().binding(toggle, 1).bound());
    Config defaults;
    REQUIRE(defaults.load(path));
    CHECK_FALSE(defaults.get("KEYMAPPING_FULLSCREEN_1"));
    CHECK_FALSE(defaults.get("KEYMAPPING_FULLSCREEN_2"));
}

TEST_CASE("Keybinding diagnostics: a chord consumes the whole frame and leaves the live key map untouched") {
    test::ScratchDir dir("diagnostic_binding_press");
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    const auto before = actions.keymap();
    platform::InputState input;
    input.key_events = {{0x11, true, false}};
    REQUIRE_FALSE(actions.process_keys(input, true).empty());
    REQUIRE(actions.keymap().held(game::KeyCommand::FORWARD));
    REQUIRE(actions.begin_diagnostic_capture());
    CHECK_FALSE(actions.take_diagnostic_capture());
    // A held command is released even if chat had the keyboard. Ignore repeats and modifiers by themselves.
    input.key_events = {{0x11, true, true}, {0x36, true, false}, {0x36, false, false}};
    const auto releases = actions.process_keys(input, false);
    CHECK_FALSE(releases.empty());
    CHECK(std::ranges::none_of(releases, [](const auto& event) { return event.down; }));
    CHECK_FALSE(actions.keymap().held(game::KeyCommand::FORWARD));
    CHECK_FALSE(actions.take_diagnostic_capture());

    // The end-of-frame snapshot has all modifiers up, including the right Ctrl and Alt of this quick tap.
    input.key_events = {{0x36, true, false}, {0x9d, true, false}, {0xb8, true, false}, {0x20, true, false},
                        {0x20, false, false}, {0xb8, false, false}, {0x9d, false, false}, {0x36, false, false},
                        {0x44, true, false}, {0x11, true, false}};
    CHECK(actions.process_keys(input, true).empty());
    CHECK(actions.take_diagnostic_capture() == game::KeyCombo{0x20, true, true, true});
    CHECK_FALSE(actions.take_diagnostic_capture());
    CHECK(actions.diagnostic_capture_active());
    // A reserved binding is returned for the editor to explain, and the next key can be tried immediately.
    input.key_events = {{0x1c, true, false}};
    CHECK(actions.process_keys(input, false).empty());
    CHECK(actions.take_diagnostic_capture() == game::KeyCombo{0x1c});
    input.key_events = {{0x44, true, false}}; // F10 must not hide the UI
    CHECK(actions.process_keys(input, false).empty());
    CHECK(actions.take_diagnostic_capture() == game::KeyCombo{0x44});
    input.key_down[0x1d] = true;
    input.key_events = {{0x01, true, false}};
    CHECK(actions.process_keys(input, true).empty());
    CHECK(actions.take_diagnostic_capture() == game::KeyCombo{0x01});
    actions.cancel_diagnostic_capture();
    CHECK_FALSE(actions.diagnostic_capture_active());
    CHECK(actions.keymap().same_bindings(before));
}

TEST_CASE("Keybinding diagnostics: capture is exclusive and ends on focus loss, reload or an absent editor") {
    test::ScratchDir dir("diagnostic_binding_lifetime");
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    platform::InputState input;
    input.key_events = {{0x11, true, false}};
    REQUIRE(actions.begin_diagnostic_capture());
    CHECK_FALSE(actions.begin_diagnostic_capture());
    input.focused = false;
    CHECK(actions.process_keys(input, true).empty());
    CHECK_FALSE(actions.diagnostic_capture_active());
    CHECK_FALSE(actions.take_diagnostic_capture());
    input.focused = true;
    REQUIRE(actions.begin_diagnostic_capture());
    CHECK(actions.process_keys(input, true).empty());
    CHECK(actions.process_keys(input, true).empty()); // the window failed to poll
    CHECK_FALSE(actions.diagnostic_capture_active());
    CHECK_FALSE(actions.take_diagnostic_capture());
    CHECK_FALSE(actions.process_keys(input, true).empty());
    REQUIRE(actions.begin_diagnostic_capture());
    actions.reload_keymap();
    CHECK_FALSE(actions.diagnostic_capture_active());
    REQUIRE(actions.begin_diagnostic_capture());
    actions.enter_zone(dir.path() / "hotbuttons.ini");
    CHECK_FALSE(actions.diagnostic_capture_active());

    REQUIRE(actions.begin_diagnostic_capture());
    const int forward = static_cast<int>(game::KeyCommand::FORWARD);
    actions.capture_key(forward, 1);
    CHECK_FALSE(actions.diagnostic_capture_active());
    CHECK_FALSE(actions.begin_diagnostic_capture());
    CHECK(actions.key_capture().first == forward);
    actions.cancel_key_capture();
    REQUIRE(actions.begin_diagnostic_capture());
    actions.open_hotbar_bindings();
    CHECK_FALSE(actions.diagnostic_capture_active());
    CHECK_FALSE(actions.begin_diagnostic_capture());
    CHECK(actions.hotbar_binding_capture());
    actions.finish_hotbar_bindings(false);
    REQUIRE(actions.begin_diagnostic_capture());
    actions.set_read_only(true); // display showing a box
    CHECK_FALSE(actions.diagnostic_capture_active());
    CHECK_FALSE(actions.begin_diagnostic_capture());
    app::ActionsUi box(config, dir.path() / "box.ini", false);
    CHECK_FALSE(box.begin_diagnostic_capture());
}

TEST_CASE("Hotbar Manager: moving a chord stages every conflict until Apply and preserves unrelated live edits") {
    test::ScratchDir dir("hotbar_binding_move");
    const auto path = dir.path() / "hailstone.ini";
    Config config;
    app::ActionsUi actions(config, path);
    const int forward = static_cast<int>(game::KeyCommand::FORWARD);
    const int inventory = static_cast<int>(game::KeyCommand::INVENTORY);
    const int slot = static_cast<int>(game::KeyCommand::HOT1_1) + 3;
    const game::KeyCombo w{0x11};
    const game::KeyCombo f12{0x58};
    REQUIRE(actions.keymap().bind(inventory, 1, w));
    const auto old_slot = actions.keymap().binding(slot, 0);
    platform::InputState input;
    input.key_events = {{w.code, true, false}};
    REQUIRE_FALSE(actions.process_keys(input, true).empty());
    REQUIRE(actions.keymap().held(forward));

    actions.open_hotbar_bindings();
    REQUIRE(actions.target_hotbar_binding(0, 3, 0));
    const auto events = actions.process_keys(input, true);
    CHECK(std::none_of(events.begin(), events.end(), [](const auto& event) { return event.down; }));
    CHECK_FALSE(actions.keymap().held(forward));
    const auto* capture = actions.hotbar_binding_capture();
    REQUIRE(capture);
    CHECK(capture->key == w);
    CHECK(std::ranges::find(capture->conflicts, app::ActionsUi::BindingBank{forward, 0}) != capture->conflicts.end());
    CHECK(std::ranges::find(capture->conflicts, app::ActionsUi::BindingBank{inventory, 1}) != capture->conflicts.end());
    CHECK(actions.hotbar_binding(0, 3, 0) == old_slot);
    actions.resolve_hotbar_binding(app::ActionsUi::BindingDecision::Move);
    CHECK(actions.hotbar_binding(0, 3, 0) == w);
    CHECK(actions.keymap().binding(slot, 0) == old_slot);
    CHECK(actions.keymap().binding(inventory, 1) == w);
    CHECK_FALSE(std::filesystem::exists(path));
    actions.finish_hotbar_bindings(true);
    REQUIRE(actions.hotbar_bindings_dirty());
    REQUIRE(actions.keymap().bind(inventory, 0, f12));

    std::string error;
    REQUIRE(actions.apply_hotbar_bindings(error));
    CHECK_FALSE(actions.hotbar_bindings_dirty());
    CHECK_FALSE(actions.keymap().binding(forward, 0).bound());
    CHECK_FALSE(actions.keymap().binding(inventory, 1).bound());
    CHECK(actions.keymap().binding(inventory, 0) == f12);
    CHECK(actions.keymap().binding(slot, 0) == w);
    Config saved;
    REQUIRE(saved.load(path));
    app::ActionsUi restored(saved, path);
    CHECK(restored.keymap().binding(slot, 0) == w);
    CHECK_FALSE(restored.keymap().binding(forward, 0).bound());
}

TEST_CASE("Hotbar Manager: physical modifiers, explicit clear, reserved key and capture teardown") {
    test::ScratchDir dir("hotbar_binding_capture");
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    const auto old = actions.hotbar_binding(0, 0, 0);
    REQUIRE(old.bound());
    actions.open_hotbar_bindings();
    CHECK_FALSE(actions.target_hotbar_binding(-1, 0, 0));
    CHECK_FALSE(actions.target_hotbar_binding(0, game::kHotButtons, 0));
    REQUIRE(actions.target_hotbar_binding(0, 0, 1));
    platform::InputState input;
    input.key_events = {{0x2a, true, false}, {0x58, true, false}, {0x58, false, false}, {0x2a, false, false}};
    CHECK(actions.process_keys(input, true).empty());
    CHECK(actions.hotbar_binding(0, 0, 1) == game::KeyCombo{0x58, true, false, false});
    CHECK(actions.hotbar_binding(0, 0, 0) == old);

    REQUIRE(actions.target_hotbar_binding(0, 0, 0));
    REQUIRE(actions.refresh_hotbar_binding_capture(true));
    input.key_events = {{0x0f, true, false}, {0x58, true, true}, {0x1c, true, false}};
    CHECK(actions.process_keys(input, true).empty());
    REQUIRE(actions.hotbar_binding_capture());
    CHECK(actions.hotbar_binding_capture()->message == "That key is reserved.");
    CHECK(actions.hotbar_binding(0, 0, 0) == old);
    actions.clear_hotbar_binding();
    CHECK_FALSE(actions.hotbar_binding(0, 0, 0).bound());
    actions.finish_hotbar_bindings(false);
    CHECK(actions.hotbar_binding(0, 0, 0) == old);
    CHECK_FALSE(actions.hotbar_binding(0, 0, 1).bound());

    actions.open_hotbar_bindings();
    REQUIRE(actions.target_hotbar_binding(0, 0, 0));
    input.key_events = {{0x01, true, false}};
    CHECK(actions.process_keys(input, true).empty());
    REQUIRE(actions.hotbar_binding_capture());
    CHECK(actions.hotbar_binding_capture()->escape);
    CHECK(actions.hotbar_binding(0, 0, 0) == old);
    REQUIRE(actions.refresh_hotbar_binding_capture(true));
    input.focused = false;
    input.key_events = {{0x11, true, false}};
    CHECK(actions.process_keys(input, true).empty());
    CHECK_FALSE(actions.hotbar_binding_capture());
    CHECK_FALSE(actions.hotbar_bindings_dirty());

    input.focused = true;
    actions.open_hotbar_bindings();
    REQUIRE(actions.target_hotbar_binding(0, 0, 0));
    REQUIRE(actions.refresh_hotbar_binding_capture(false));
    CHECK(actions.process_keys(input, true).empty());
    CHECK(actions.hotbar_binding(0, 0, 0) == old);
    CHECK(actions.process_keys(input, true).empty()); // the overlay did not renew its lease
    CHECK_FALSE(actions.hotbar_binding_capture());
    CHECK_FALSE(actions.process_keys(input, true).empty());
}

TEST_CASE("Hotbar Manager: an alt-tab keeps the visit's assignments; a key map reload drops them and says so") {
    test::ScratchDir dir("hotbar_binding_focus");
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    const game::KeyCombo f9{0x43};
    platform::InputState input;
    actions.open_hotbar_bindings();
    REQUIRE(actions.target_hotbar_binding(0, 5, 1));
    REQUIRE(actions.refresh_hotbar_binding_capture(true));
    input.key_events = {{f9.code, true, false}};
    CHECK(actions.process_keys(input, true).empty());
    REQUIRE(actions.hotbar_binding_capture());
    if (!actions.hotbar_binding_capture()->conflicts.empty())
        actions.resolve_hotbar_binding(app::ActionsUi::BindingDecision::Move);
    REQUIRE(actions.hotbar_binding(0, 5, 1) == f9);
    // The window loses the focus: the capture ends, the assignment stays staged.
    input.key_events.clear();
    input.focused = false;
    REQUIRE(actions.refresh_hotbar_binding_capture(true));
    CHECK(actions.process_keys(input, true).empty());
    CHECK_FALSE(actions.hotbar_binding_capture());
    CHECK(actions.hotbar_binding(0, 5, 1) == f9);
    CHECK(actions.hotbar_bindings_dirty());
    (void)actions.take_messages();
    // The game takes the draft away: dropped, with a line for the player.
    actions.reload_keymap();
    CHECK_FALSE(actions.hotbar_bindings_dirty());
    const auto messages = actions.take_messages();
    CHECK(std::ranges::any_of(messages, [](const auto& m) { return m.first.find("discarded") != std::string::npos; }));
    // Nothing staged: nothing to say.
    actions.reload_keymap();
    CHECK(actions.take_messages().empty());
}

TEST_CASE("Hotbar Manager: Keep both preserves shared commands and a new conflict invalidates a draft") {
    test::ScratchDir dir("hotbar_binding_keep");
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    const int forward = static_cast<int>(game::KeyCommand::FORWARD);
    const int inventory = static_cast<int>(game::KeyCommand::INVENTORY);
    const int hot = static_cast<int>(game::KeyCommand::HOT1_1);
    const game::KeyCombo w{0x11};
    platform::InputState input;
    input.key_events = {{w.code, true, false}};
    actions.open_hotbar_bindings();
    REQUIRE(actions.target_hotbar_binding(0, 0, 1));
    CHECK(actions.process_keys(input, true).empty());
    REQUIRE(actions.hotbar_binding_capture());
    REQUIRE_FALSE(actions.hotbar_binding_capture()->conflicts.empty());
    actions.resolve_hotbar_binding(app::ActionsUi::BindingDecision::Keep);
    actions.finish_hotbar_bindings(true);
    REQUIRE(actions.keymap().bind(inventory, 1, w));
    std::string error;
    CHECK_FALSE(actions.apply_hotbar_bindings(error));
    CHECK_FALSE(error.empty());
    CHECK(actions.hotbar_bindings_dirty());
    CHECK_FALSE(actions.keymap().binding(hot, 1).bound());

    actions.cancel_hotbar_bindings();
    actions.open_hotbar_bindings();
    REQUIRE(actions.target_hotbar_binding(0, 0, 1));
    CHECK(actions.process_keys(input, true).empty());
    actions.resolve_hotbar_binding(app::ActionsUi::BindingDecision::Keep);
    actions.finish_hotbar_bindings(true);
    REQUIRE(actions.apply_hotbar_bindings(error));
    CHECK(actions.keymap().binding(hot, 1) == w);
    const auto events = actions.process_keys(input, true);
    for (int command : {forward, inventory, hot}) {
        CHECK(std::any_of(events.begin(), events.end(), [=](const auto& event) {
            return event.command == command && event.down;
        }));
    }
}

TEST_CASE("Hotbar Manager: Apply validates the character file and leaves other character bindings alone") {
    test::ScratchDir dir("hotbar_binding_character");
    const auto global = dir.path() / "hailstone.ini";
    const auto first = dir.path() / "first" / "hailstone.ini";
    const auto second = dir.path() / "second" / "hailstone.ini";
    Config config;
    REQUIRE(config.save(global));
    REQUIRE(config.attach_character(first));
    app::ActionsUi actions(config, global);
    actions.open_hotbar_bindings();
    REQUIRE(actions.target_hotbar_binding(0, 0, 1));
    const game::KeyCombo chord{0x58, true, false, false};
    platform::InputState input;
    input.key_down[0x2a] = true;
    input.key_events = {{chord.code, true, false}};
    CHECK(actions.process_keys(input, true).empty());
    actions.finish_hotbar_bindings(true);
    CHECK(actions.hotbar_bindings_dirty());

    const auto other_bank = game::keymapping_key(static_cast<int>(game::KeyCommand::INVENTORY), 1);
    Config outside;
    REQUIRE(outside.load(first));
    outside.set_int(other_bank, chord.to_int());
    REQUIRE(outside.save(first));
    std::string error;
    CHECK_FALSE(actions.apply_hotbar_bindings(error));
    CHECK(actions.hotbar_bindings_dirty());

    outside.erase(other_bank);
    REQUIRE(outside.save(first));
    REQUIRE(actions.apply_hotbar_bindings(error));
    CHECK(actions.hotbar_binding(0, 0, 1) == chord);
    REQUIRE(config.attach_character(second));
    actions.reload_keymap();
    CHECK_FALSE(actions.hotbar_binding(0, 0, 1).bound());
    REQUIRE(config.attach_character(first));
    actions.reload_keymap();
    CHECK(actions.hotbar_binding(0, 0, 1) == chord);
}

TEST_CASE("Hotbar Manager: a failed binding write preserves the live map and allows retry") {
    test::ScratchDir dir("hotbar_binding_save_retry");
    const auto settings = dir.path() / "hailstone.ini";
    REQUIRE(std::filesystem::create_directory(settings)); // a file cannot atomically replace this directory
    Config config;
    app::ActionsUi actions(config, settings);
    const int hot = static_cast<int>(game::KeyCommand::HOT1_1);
    const game::KeyCombo shift_f12{0x58, true, false, false};
    actions.open_hotbar_bindings();
    REQUIRE(actions.target_hotbar_binding(0, 0, 1));
    platform::InputState input;
    input.key_down[0x2a] = true;
    input.key_events = {{shift_f12.code, true, false}};
    CHECK(actions.process_keys(input, true).empty());
    actions.finish_hotbar_bindings(true);

    std::string error;
    CHECK_FALSE(actions.apply_hotbar_bindings(error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(actions.keymap().binding(hot, 1).bound());
    CHECK(actions.hotbar_binding(0, 0, 1) == shift_f12);
    CHECK(actions.hotbar_bindings_dirty());
    REQUIRE(std::filesystem::remove(settings));
    REQUIRE(actions.apply_hotbar_bindings(error));
    CHECK(error.empty());
    CHECK(actions.keymap().binding(hot, 1) == shift_f12);
    CHECK_FALSE(actions.hotbar_bindings_dirty());
    Config saved;
    REQUIRE(saved.load(settings));
    CHECK(saved.get_int(game::keymapping_key(hot, 1), -1) == shift_f12.to_int());
}

// F10's hide is the world's only, and a question only the player may answer (the compiled-plugin consent) shows the
// interface while it waits (app/ui_visibility.h).
TEST_CASE("UI visibility: F10 hides in the world only, and a waiting consent question shows the interface") {
    using hailstone::app::ui_shown;
    CHECK(ui_shown(false, true, false, false));
    CHECK_FALSE(ui_shown(true, true, false, false));
    CHECK(ui_shown(true, false, false, false)); // pre-game and loading screens
    CHECK(ui_shown(true, true, true, false));   // a zone still settling
    CHECK(ui_shown(true, true, false, true));   // the consent question waits
}
