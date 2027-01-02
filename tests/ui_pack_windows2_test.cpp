// The shipped UIs over Dear ImGui, part 2 (part 1, tests/ui_pack_windows_test.cpp, says what they cover).
#include <doctest/doctest.h>

#include <cstdlib>

#include "core/addon_switch.h"
#include "core/frame_sections.h"
#include "mq_test_world.h"
#include "platform/credentials.h"
#include "ui_pack_session.h"
#include "platform/window.h"

TEST_CASE("UI packs (modern): Hotbar Manager binds the highlighted HUD slot through the native controls") {
    constexpr int bar = 5, page = 6, slot = 3;
    const int command = static_cast<int>(game::KeyCommand::HOT1_1) + bar * game::kHotButtons + slot;
    const int forward = static_cast<int>(game::KeyCommand::FORWARD);
    const game::KeyCombo w{0x11};
    test::ScratchDir scratch("ui_pack_hotbar_binding_controls");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);

    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    const auto settings_path = dir / "hailstone.ini";
    const auto character_settings = dir / "character-hailstone.ini";
    Config config;
    REQUIRE(config.save(settings_path));
    REQUIRE(config.attach_character(character_settings));
    app::ActionsUi actions(config, settings_path);
    REQUIRE(actions.keymap().binding(forward, 0) == w);
    REQUIRE_FALSE(actions.keymap().binding(command, 1).bound());
    auto& action = actions.hot_buttons().at(bar, page, slot);
    action.type = game::HotButtonType::MenuButton;
    action.label = "Off-page test action";

    Session s(dir, "modern");
    s.host.actions = &actions;
    s.host.hot_buttons = &actions.hot_buttons();
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_setting("hud.hotbar.6.anchor", "8");
    s.api.show("HotButtonWnd6", true);
    s.lua.set_entry_scripts({"hotbar_manager.lua", "hotbuttons.lua"});
    lua_State* lua = s.lua.state();
    auto run = [&](const char* code) {
        if (luaL_dostring(lua, code) != LUA_OK) FAIL(lua_tostring(lua, -1));
    };
    run(R"lua(
        BindQA = { items = {}, outlines = {} }
        local function measure(id, x, y, right, bottom)
            BindQA.items[id] = {(x + right) / 2, (y + bottom) / 2}
        end
        for _, name in ipairs({'Button', 'InvisibleButton', 'BeginCombo', 'Selectable'}) do
            local draw = ui[name]
            ui[name] = function(id, ...)
                local result = draw(id, ...)
                measure(id, ui.GetItemRect())
                return result
            end
        end
        local wrapped = ui.TextWrapped
        ui.TextWrapped = function(text)
            if text:match('^Page %d+ ') then BindQA.readout = text end
            wrapped(text)
        end
        local rect = ui.DrawRect
        ui.DrawRect = function(x, y, right, bottom, r, g, b, a, radius, width)
            if a == 1 and width and width >= 1.9 * ui.GetIO().uiScale then
                BindQA.outlines[#BindQA.outlines + 1] = {(x + right) / 2, (y + bottom) / 2}
            end
            rect(x, y, right, bottom, r, g, b, a, radius, width)
        end
        dofile('lib/hotbar_manager_state.lua').open(6)
    )lua");

    auto draw = [&](int count = 1) {
        for (int i = 0; i < count; ++i) {
            run("BindQA.items, BindQA.outlines, BindQA.readout = {}, {}, nil");
            s.frames(1);
        }
        for (const auto& error : s.lua.load_status().errors) MESSAGE(error);
        REQUIRE(s.lua.load_status().errors.empty());
    };
    auto center = [&](const char* id) {
        CAPTURE(id);
        lua_getglobal(lua, "BindQA");
        lua_getfield(lua, -1, "items");
        lua_getfield(lua, -1, id);
        REQUIRE(lua_istable(lua, -1));
        lua_rawgeti(lua, -1, 1);
        lua_rawgeti(lua, -2, 2);
        const ImVec2 result{static_cast<float>(lua_tonumber(lua, -2)), static_cast<float>(lua_tonumber(lua, -1))};
        lua_pop(lua, 5);
        return result;
    };
    auto hover = [&](const char* id) {
        const auto p = center(id);
        io.AddMousePosEvent(p.x, p.y);
        draw(2);
    };
    auto click = [&](const char* id) {
        hover(id);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        draw();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        draw(2);
    };
    auto press = [&](std::uint8_t code) {
        platform::InputState input;
        input.key_events = {{code, true, false}};
        const auto events = actions.process_keys(input, true);
        CHECK(std::none_of(events.begin(), events.end(), [](const auto& event) { return event.down; }));
        draw(2);
    };
    auto choose_alternate = [&] {
        click("##hotbar-binding-bank");
        click("Alternate##select-bank2");
    };

    draw(4);
    click("Key bindings");
    constexpr const char* overlay = "Key bindings##HotbarManagerBindings";
    auto* binding_window = ImGui::FindWindowByName(overlay);
    REQUIRE(binding_window);
    REQUIRE(binding_window->Active);
    click("##hotbar-binding-page");
    click("7##select-page7");
    choose_alternate();
    hover("##HB_Button4");
    run(R"lua(
        local bar, slot, page, bank = dofile('lib/hotbar_manager_bindings.lua').target()
        assert(bar == 6 and slot == 4 and page == 7 and bank == 2)
        assert(BindQA.readout:find('Off-page test action', 1, true))
        local hit = BindQA.items['##HB_Button4']
        local outlined = false
        for _, item in ipairs(BindQA.outlines) do
            outlined = outlined or (math.abs(hit[1] - item[1]) < 2 and math.abs(hit[2] - item[2]) < 2)
        end
        assert(outlined, 'the HUD must outline the selected slot')
    )lua");
    CHECK(actions.hot_bar_page(bar) == 0);

    ImGui::SetFocusID(binding_window->GetID("##bind-slot-5"), binding_window);
    draw(2);
    run("assert(select(2, dofile('lib/hotbar_manager_bindings.lua').target()) == 5)");
    hover("##bind-slot-4");
    run("assert(select(2, dofile('lib/hotbar_manager_bindings.lua').target()) == 4)");
    press(w.code);
    REQUIRE(actions.hotbar_binding_capture());
    CHECK_FALSE(actions.hotbar_binding_capture()->conflicts.empty());
    click("Cancel assignment");
    CHECK_FALSE(actions.hotbar_binding(bar, slot, 1).bound());
    press(w.code);
    click("Keep both");
    CHECK(actions.hotbar_binding(bar, slot, 1) == w);
    CHECK(actions.keymap().binding(forward, 0) == w);
    click("Clear assignment");
    CHECK_FALSE(actions.hotbar_binding(bar, slot, 1).bound());
    press(w.code);
    click("Move key here");
    CHECK(actions.hotbar_binding(bar, slot, 1) == w);
    CHECK_FALSE(actions.keymap().binding(command, 1).bound());
    click("Done");
    CHECK(actions.hotbar_bindings_dirty());
    CHECK_FALSE(binding_window->Active);
    click("Apply changes");
    CHECK_FALSE(actions.hotbar_bindings_dirty());
    CHECK(actions.keymap().binding(command, 1) == w);
    CHECK_FALSE(actions.keymap().binding(forward, 0).bound());
    Config saved;
    REQUIRE(saved.load(character_settings));
    CHECK(saved.get_int(game::keymapping_key(command, 1), -1) == w.to_int());

    click("Key bindings");
    choose_alternate();
    hover("##bind-slot-4");
    click("Clear assignment");
    click("Done");
    REQUIRE(actions.hotbar_bindings_dirty());
    click("Revert");
    CHECK_FALSE(actions.hotbar_bindings_dirty());
    CHECK(actions.hotbar_binding(bar, slot, 1) == w);

    click("Key bindings");
    choose_alternate();
    hover("##bind-slot-4");
    click("Clear assignment");
    click("Cancel bindings");
    CHECK_FALSE(actions.hotbar_bindings_dirty());
    CHECK(actions.hotbar_binding(bar, slot, 1) == w);

    click("Key bindings");
    press(0x01); // Escape is consumed by the real capture before it can reach the game.
    CHECK_FALSE(binding_window->Active);
    CHECK_FALSE(actions.hotbar_binding_capture());
    CHECK_FALSE(actions.hotbar_bindings_dirty());
}

// Modern's hot bars keep the settings they read between frames (lib/hotbar_manager_state.lua) and read them again
// only once the host's settings revision moves (hs.UI.hotbars.SettingsRevision); shown or hidden is asked each time.
TEST_CASE("UI packs (modern): hot bar settings are read again only after a change") {
    test::ScratchDir scratch("ui_pack_hotbar_settings_revision");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    game::HotButtonStore store;
    Session s(dir, "modern");
    s.host.hot_buttons = &store;
    s.frames(1);
    lua_State* L = s.lua.state();
    auto run = [&](const char* code) {
        INFO(code);
        if (luaL_dostring(L, code) != LUA_OK) FAIL(lua_tostring(L, -1));
        const bool ok = lua_toboolean(L, -1) != 0;
        lua_settop(L, 0);
        return ok;
    };
    CHECK(run(R"lua(
        State = dofile('lib/hotbar_manager_state.lua')
        first = State.bar(1)
        return first.gap == 4
    )lua"));
    s.frames(3); // the HUD draws: nothing changes, so the record read before is the one kept
    CHECK(run("return rawequal(State.bar(1), first) and State.settings().rangeCue == 'None'"));
    CHECK(run(R"lua(
        local globals = State.settings()
        ui.SetSetting('hud.pos.CompassWindow', '500,500')
        return rawequal(State.bar(1), first) and rawequal(State.settings(), globals)
    )lua"));
    CHECK(run("ui.SetSetting('hud.hotbar.1.gap', '9') second = State.bar(1) return second.gap == 9 and not rawequal(second, first)"));
    CHECK(run("return first.gap == 4"));
    s.frames(2);
    CHECK(run("return rawequal(State.bar(1), second)"));
    CHECK(run("ui.SetSetting('hud.hotbar.global.rangeCue', 'Tint button') return State.settings().rangeCue == 'Tint button'"));
    s.api.show("HotButtonWnd", true);
    CHECK(run("return State.bar(1).enabled == true"));
    s.api.show("HotButtonWnd", false);
    CHECK(run("return State.bar(1).enabled == false"));
}

TEST_CASE("UI packs (modern): the hidden Box Set window makes no garbage each frame while the launch is unchanged") {
    // It runs each frame in the world, shown or not, to open itself while windows wait: hs.BoxLaunch with the last
    // view's revision answers true while nothing changed, so the view (a table a row) is not built again each frame.
    test::ScratchDir scratch("ui_pack_boxlaunch_revision");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ui::BoxLaunchView launch;
    launch.set = "Box set";
    for (int i = 0; i < 6; ++i)
        launch.rows.push_back({"user" + std::to_string(i), "Char" + std::to_string(i), "World", "", "inWorld", "",
                               i == 0, true, 1});
    Session s(dir, "modern");
    s.host.box_launch = &launch;
    // What the window allocated over `n` frames (frame_sections' "Lua window Box Set", as the Performance window).
    auto window_bytes = [&](int n) {
        core::frame_sections::take_bytes();
        std::size_t total = 0;
        for (int i = 0; i < n; ++i) {
            s.frames(1);
            for (const auto& [name, bytes] : core::frame_sections::take_bytes())
                if (std::string_view(name) == "Lua window Box Set") total += bytes;
        }
        return total;
    };
    s.frames(3); // the first view, and the window's own first-frame state
    CHECK_FALSE(s.api.shown("BoxLaunchWnd"));
    const std::size_t unchanged = window_bytes(10);
    s.host.box_launch = nullptr; // no launch: hs.BoxLaunch answers nil, which allocates nothing
    s.frames(2);
    const std::size_t none = window_bytes(10);
    INFO("unchanged launch: " << unchanged << " bytes, no launch: " << none << " bytes, over 10 frames");
    CHECK(unchanged <= none + 256);
}

namespace {

// The tab names of every tab bar drawn on the last frame, in their order.
std::vector<std::string> drawn_tabs() {
    std::vector<std::string> names;
    ImGuiContext& g = *ImGui::GetCurrentContext();
    for (int i = 0; i < g.TabBars.GetMapSize(); ++i) {
        ImGuiTabBar* bar = g.TabBars.TryGetMapData(i);
        if (!bar || bar->PrevFrameVisible < g.FrameCount - 1) continue;
        for (ImGuiTabItem& tab : bar->Tabs) names.emplace_back(ImGui::TabBarGetTabName(bar, &tab));
    }
    return names;
}

} // namespace

TEST_CASE("UI packs: the Box Set window shows the server's sets with their ticks, and reads them only while shown") {
    for (const char* pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch(std::string("ui_pack_boxsets_") + pack);
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ui::BoxPickView pick;
        pick.sets = {"Raid", "Duo"};
        pick.selected = 0;
        pick.rows = {{"main", "Mainchar", "World", "", false, false, true},
                     {"alt1", "Altone", "World", "healers", true, false, false},
                     {"alt2", "Alttwo", "World", "", false, true, false},
                     {"alt3", "", "World", "", true, false, false, true}};
        pick.ticked = 2;
        Session s(dir, pack);
        s.host.box_pick = &pick;
        auto no_errors = [] { return ImGui::FindWindowByName("UI errors") == nullptr; };
        s.frames(3);
        CHECK_FALSE(s.host.box_pick_asked); // hidden: the status files are not read
        s.api.show("BoxLaunchWnd", true);
        s.frames(3);
        CHECK(s.host.box_pick_asked);
        CHECK(no_errors());
        // Box before each character (this window's own and Alttwo's, online, greyed out): the second drawn is Altone's
        if (std::string_view(pack) == "modern") {
            REQUIRE(luaL_dostring(s.lua.state(), R"lua(
                BOXES = {}
                local checkbox = ui.Checkbox
                ui.Checkbox = function(label, on, ...)
                  local value, changed = checkbox(label, on, ...)
                  if label == "Box" and BOXES then
                    BOXES[#BOXES + 1] = tostring(on)
                    if #BOXES == 2 then return not on, true end
                  end
                  return value, changed
                end)lua") == LUA_OK);
            s.host.box_pick_action.reset();
            s.frames(1);
            CHECK(s.lua.run_for_test("", "local b = table.concat(BOXES, ' ') BOXES = nil return b") == "false false false true");
            REQUIRE(s.host.box_pick_action);
            CHECK(s.host.box_pick_action->first == static_cast<int>(ui::BoxPickAction::ToggleBox));
            CHECK(s.host.box_pick_action->second == 1);
            s.host.box_pick_action.reset();
        }
        // with a launch running beside the sets, and with no set to start
        ui::BoxLaunchView launch;
        launch.set = "Raid";
        launch.rows = {{"main", "Mainchar", "World", "", "inWorld", "", true, true, 1},
                       {"alt1", "Altone", "World", "", "loggingIn", "", false, true, 1}};
        // (modern: the sets alone, one tab)
        if (std::string_view(pack) == "modern")
            CHECK(drawn_tabs() == std::vector<std::string>{"Start characters"});
        s.host.box_launch = &launch;
        s.frames(3);
        CHECK(no_errors());
        // the logged in characters first, while there are any
        if (std::string_view(pack) == "modern")
            CHECK(drawn_tabs() == std::vector<std::string>{"Logged in characters", "Start characters"});
        // a box in the world, from a normal login: its Attach greyed out
        ui::BoxLaunchRow box{"alt2", "Alttwo", "World", "", "inWorld", "", false, true};
        box.headless = true;
        launch.rows.push_back(box);
        launch.can_show = false;
        s.frames(3);
        CHECK(no_errors());
        launch.can_show = true;
        s.frames(3);
        CHECK(no_errors());
        pick.rows.clear();
        pick.blocked = "This server has no box sets: make one on the login screen's Box set.";
        s.frames(3);
        CHECK(no_errors());
    }
}

TEST_CASE("UI packs (modern): warmed hot bars and the manager keep Lua allocations bounded") {
    test::ScratchDir scratch("ui_pack_hotbar_allocations");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    Config config;
    app::ActionsUi actions(config, dir / "hailstone.ini");
    Session s(dir, "modern");
    s.host.actions = &actions;
    s.host.hot_buttons = &actions.hot_buttons();
    s.lua.set_entry_scripts({"hotbar_manager.lua", "hotbuttons.lua"});
    s.api.show("HotButtonWnd", true);
    for (int bar = 2; bar <= 5; ++bar) s.api.show("HotButtonWnd" + std::to_string(bar), true);

    namespace sections = core::frame_sections;
    auto measure = [&](const char* mode, bool moving_other_window = false, bool paging = false) {
        CAPTURE(std::string_view(mode));
        constexpr int sample_frames = 60;
        s.frames(30);
        sections::take();
        sections::take_bytes();
        for (int frame = 0; frame < sample_frames; ++frame) {
            if (moving_other_window)
                REQUIRE(s.lua.set_setting("hud.pos.CompassWindow", frame % 2 ? "500,500" : "501,500"));
            if (paging) actions.hot_buttons().set_page(0, frame % 2);
            s.frames(1);
        }
        const auto rows = sections::take_bytes();
        const auto times = sections::take();
        REQUIRE(s.lua.load_status().errors.empty());
        REQUIRE(s.api.replaces("HotbarManagerWindow"));
        const auto allocation = [&](std::string_view name) {
            const auto row = std::ranges::find_if(rows, [&](const auto& value) { return value.first == name; });
            REQUIRE(row != rows.end());
            if (std::getenv("HAILSTONE_HOTBAR_BENCH")) {
                const auto time = std::ranges::find_if(times, [&](const auto& value) { return value.first == name; });
                REQUIRE(time != times.end());
                MESSAGE(std::string_view(mode), " ", name, " - ", static_cast<double>(row->second) / sample_frames, " B/frame, ",
                        time->second / sample_frames, " ms/frame");
            }
            return row->second;
        };
        CHECK(allocation("Lua window Hotbuttons") < 128 * sample_frames);
        for (int bar = 2; bar <= 5; ++bar)
            CHECK(allocation("Lua window Hotbuttons " + std::to_string(bar)) < 128 * sample_frames);
        CHECK(allocation("Lua window Hotbar Manager") < 256 * sample_frames);
    };
    measure("gameplay");
    measure("moving another HUD window", true);
    REQUIRE(s.lua.set_setting("hud.hotbar.global.fadeMode", "Custom"));
    REQUIRE(s.lua.set_setting("hud.hotbar.global.fadeDelay", "100"));
    REQUIRE(s.lua.set_setting("hud.hotbar.global.fadeDuration", "100"));
    measure("independent idle");
    measure("independent paging", false, true);
    REQUIRE(s.lua.set_setting("hud.hotbar.global.fadeTogether", "1"));
    measure("linked idle");
    measure("linked paging", false, true);
    s.api.show("HotbarManagerWindow", true);
    measure("editor");
    REQUIRE(luaL_dostring(s.lua.state(), "dofile('lib/hotbar_manager_state.lua').beginPlacement()") == LUA_OK);
    measure("placement");
    REQUIRE(luaL_dostring(s.lua.state(), R"lua(
        local state = dofile('lib/hotbar_manager_state.lua')
        state.endPlacement(true)
        assert(dofile('lib/hotbar_manager_bindings.lua').open(1))
        state.mode = 'bind'
    )lua") == LUA_OK);
    measure("bindings");
}

TEST_CASE("UI packs (modern): warmed spell gems and their manager preview reuse the gem records") {
    const char* reference = std::getenv("HAILSTONE_SPELL_BAR_BASELINE");
    const bool report = reference || std::getenv("HAILSTONE_SPELL_BAR_BENCH");
    const auto src = reference ? fs::path(reference) : fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    test::ScratchDir scratch("ui_pack_spell_bar_allocations");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Config config;
    app::ActionsUi actions(config, dir / "hailstone.ini");
    Session s(dir, "modern");
    s.host.actions = &actions;
    s.host.hot_buttons = &actions.hot_buttons();
    s.lua.set_entry_scripts({"spellgems.lua", "hotbar_manager.lua"});
    s.api.show("CastSpellWnd", false);
    s.api.show("HotbarManagerWindow", false);
    lua_pushlightuserdata(s.lua.state(), &s);
    lua_setglobal(s.lua.state(), "sampleTexture");
    REQUIRE(s.lua.run_for_test("", R"lua(
        hs.GemInfo = function(_, id, into)
            into.shown, into.tex, into.tooltip = true, sampleTexture, 'Call of the Northern Storm'
            into.u0, into.v0, into.u1, into.v1 = 0, 0, 1, 1
            into.tintR, into.tintG, into.tintB, into.tintA = 1, 0.6, 0.3, 1
            if id == 'CSPW_Spell1' and sampleCooldown then
                into.left, into.overlay, into.duration = sampleCooldown, 1 - sampleCooldown / 60000, 60000
            end
            return into
        end
        return true
    )lua") == "true");
    namespace sections = core::frame_sections;
    const int frames = report ? 600 : 60;
    auto measure = [&](std::string_view phase, bool changing = false) {
        CAPTURE(phase);
        s.frames(60);
        sections::take();
        sections::take_bytes();
        for (int frame = 0; frame < frames; ++frame) {
            if (changing) {
                lua_pushinteger(s.lua.state(), 24000 - frame * 16);
                lua_setglobal(s.lua.state(), "sampleCooldown");
            }
            s.frames(1);
        }
        const auto times = sections::take();
        const auto bytes = sections::take_bytes();
        for (const auto& error : s.lua.load_status().errors) { MESSAGE(error); }
        REQUIRE(s.lua.load_status().errors.empty());
        REQUIRE(ImGui::FindWindowByName("UI errors") == nullptr);
        for (const std::string_view name : {"Lua window Spell Gems", "Lua window Hotbar Manager"}) {
            CAPTURE(name);
            const auto time = std::ranges::find_if(times, [name](const auto& row) { return row.first == name; });
            const auto used = std::ranges::find_if(bytes, [name](const auto& row) { return row.first == name; });
            REQUIRE(time != times.end());
            REQUIRE(used != bytes.end());
            if (phase == "closed") CHECK(used->second == 0);
            else if (!reference) CHECK(used->second < 512 * static_cast<std::size_t>(frames));
            if (report)
                std::printf("SPELL_BAR_BENCH,%.*s,%.*s,KB/frame=%.6f,ms/frame=%.6f\n",
                            static_cast<int>(phase.size()), phase.data(), static_cast<int>(name.size()), name.data(),
                            static_cast<double>(used->second) / (1024.0 * frames), static_cast<double>(time->second) / frames);
        }
    };
    measure("closed");
    s.api.show("CastSpellWnd", true);
    measure("default");
    const auto* gems = ImGui::FindWindowByName("Spell Gems###modern.CastSpellWnd");
    REQUIRE(gems);
    REQUIRE(gems->WasActive);
    REQUIRE(s.lua.set_setting("hud.gemNames.CastSpellWnd", "1"));
    REQUIRE(s.lua.set_setting("hud.gemWrap.CastSpellWnd", "3"));
    measure("names and recast", true);
    if (reference) return;
    REQUIRE(s.lua.set_setting("hud.spellBar.lines", "Word wrap"));
    REQUIRE(s.lua.set_setting("hud.spellBar.fillNames", "1"));
    REQUIRE(s.lua.set_setting("hud.spellBar.barWidth", "490"));
    REQUIRE(s.lua.set_setting("hud.spellBar.timers", "1"));
    REQUIRE(s.lua.set_setting("hud.spellBar.overlay", "Sweep"));
    measure("wrapped and recast", true);
    REQUIRE(s.lua.set_setting("test.section.HotbarManagerWindow", "spell"));
    s.api.show("HotbarManagerWindow", true);
    measure("presets");
    REQUIRE(s.api.replaces("HotbarManagerWindow"));
}

TEST_CASE("UI packs: warmed spell gem HUDs reuse records as reagent stacks change") {
    namespace sections = core::frame_sections;
    const bool report = std::getenv("HAILSTONE_SPELL_BAR_BENCH") != nullptr;
    const int frames = report ? 600 : 60;
    auto spells = std::make_shared<game::SpellTable>();
    std::string lines;
    for (int i = 0; i < 8; ++i) {
        // Two spells share a reagent and need different amounts. Six have no requirements.
        lines += mq_test::spell_line({{0, std::to_string(301 + i)}, {1, "Ward " + std::to_string(i)},
                                     {58, i < 2 ? "8005" : "-1"}, {62, i == 0 ? "2" : "1"}}) + "\n";
    }
    REQUIRE(spells->parse(lines) == 8);
    net::Item stack;
    stack.id = 8005;
    stack.name = "Crystal";
    stack.slot = net::ItemSlot::possessions(net::kSlotGeneral1);
    stack.max_stack = 200;
    stack.stack_count = 40;
    const auto stocked = net::encode_item_packet(false, {net::kItemPacketCharInventory, stack, 0, {}, {}});
    stack.stack_count = 1;
    const auto short_one = net::encode_item_packet(false, {net::kItemPacketCharInventory, stack, 0, {}, {}});
    for (const std::string pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        const bool modern = pack == "modern";
        test::ScratchDir scratch("ui_pack_gem_reagents");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Session s(dir, pack);
        s.lua.set_entry_scripts({modern ? "spellgems.lua" : "spells.lua"});
        s.conn.set_spell_table_for_test(spells);
        for (std::uint32_t g = 0; g < 8; ++g)
            s.conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{g, 301 + g, net::kMemMemorize, 0}));
        REQUIRE(s.conn.spell_state().gems[0].spell == 301);
        s.conn.receive_zone_packet_for_test(short_one);
        REQUIRE(s.conn.inventory().at(stack.slot));
        REQUIRE(s.conn.inventory().at(stack.slot)->stack_count == 1);
        s.conn.receive_zone_packet_for_test(stocked);
        REQUIRE(s.conn.inventory().at(stack.slot));
        REQUIRE(s.conn.inventory().at(stack.slot)->stack_count == 40);
        // Let the real GemInfo fill each retained record. Only the icon sheet needs a stand-in without a GPU.
        auto* L = s.lua.state();
        lua_pushlightuserdata(L, &s);
        lua_setglobal(L, "sampleTexture");
        REQUIRE(luaL_dostring(L, R"lua(
            local gem = hs.GemInfo
            hs.GemInfo = function(...)
                local info = gem(...)
                if info.spellId > 0 then
                    info.tex, info.u0, info.v0, info.u1, info.v1 = sampleTexture, 0, 0, 1, 1
                end
                return info
            end
        )lua") == LUA_OK);
        const std::string_view name = modern ? "Lua window Spell Gems" : "Lua window HUD Spell Gems";
        auto measure = [&](const char* phase, bool visible, bool changing) {
            CAPTURE(phase);
            s.api.show("CastSpellWnd", visible);
            auto draw = [&](int frame) {
                if (changing) s.conn.receive_zone_packet_for_test(frame % 2 == 0 ? short_one : stocked);
                s.frames(1);
            };
            for (int frame = 0; frame < 60; ++frame) draw(frame);
            sections::take();
            sections::take_bytes();
            for (int frame = 0; frame < frames; ++frame) draw(frame);
            const auto times = sections::take();
            const auto bytes = sections::take_bytes();
            for (const auto& error : s.lua.load_status().errors) MESSAGE(error);
            REQUIRE(s.lua.load_status().errors.empty());
            REQUIRE(ImGui::FindWindowByName("UI errors") == nullptr);
            const auto* window = ImGui::FindWindowByName(modern ? "###modern.CastSpellWnd" : "HUD Spell Gems");
            REQUIRE((window && window->WasActive) == visible);
            const auto row = [name](const auto& v) { return v.first == name; };
            const auto time = std::ranges::find_if(times, row);
            const auto used = std::ranges::find_if(bytes, row);
            REQUIRE(time != times.end());
            REQUIRE(used != bytes.end());
            if (visible) CHECK(used->second < 512 * static_cast<std::size_t>(frames));
            else CHECK(used->second == 0);
            if (report)
                std::printf("SPELL_BAR_BENCH,%s,%.*s,KB/frame=%.6f,ms/frame=%.6f\n", phase,
                            static_cast<int>(name.size()), name.data(), static_cast<double>(used->second) / (1024.0 * frames),
                            static_cast<double>(time->second) / frames);
        };
        measure("hidden", false, false);
        measure("idle", true, false);
        measure("stack changes", true, true);
        // The last frame was stocked. With one left, one check stays and the other becomes a cross.
        auto drawn = [&](ImU32 rgb) {
            const auto* window = ImGui::FindWindowByName(modern ? "###modern.CastSpellWnd" : "HUD Spell Gems");
            if (!window) return false;
            for (const auto& v : window->DrawList->VtxBuffer)
                if ((v.col & 0x00ffffffu) == rgb && (v.col & IM_COL32_A_MASK)) return true;
            return false;
        };
        constexpr auto check = IM_COL32(99, 245, 168, 0), cross = IM_COL32(255, 110, 105, 0);
        CHECK(drawn(check));
        CHECK_FALSE(drawn(cross));
        s.conn.receive_zone_packet_for_test(short_one);
        s.frames(1);
        CHECK(drawn(check));
        CHECK(drawn(cross));
    }
}

TEST_CASE("UI packs (modern): warmed Discipline, Actions and their manager previews bound Lua allocations") {
    const char* reference = std::getenv("HAILSTONE_ACTION_WINDOWS_BASELINE");
    const bool report = reference || std::getenv("HAILSTONE_ACTION_WINDOWS_BENCH");
    const fs::path source = reference ? fs::path(reference) : fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    test::ScratchDir scratch("ui_pack_action_windows_allocations");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(source, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Config config;
    app::ActionsUi actions(config, dir / "hailstone.ini");
    Session s(dir, "modern");
    net::PlayerProfile profile;
    profile.class_ = 1;
    profile.level = 60;
    s.conn.set_profile_for_test(profile);
    s.host.actions = &actions;
    s.host.hot_buttons = &actions.hot_buttons();
    s.lua.set_entry_scripts({"actions.lua", "combatability.lua", "hotbar_manager.lua"});
    REQUIRE(s.lua.set_setting("hud.pos.ActionsWindow", "24,48"));
    REQUIRE(s.lua.set_setting("hud.pos.CombatAbilityWnd", "380,48"));
    s.api.show("ActionsWindow", false);
    s.api.show("CombatAbilityWnd", false);
    s.api.show("HotbarManagerWindow", false);

    namespace sections = core::frame_sections;
    const int frames = report ? 600 : 60;
    const char* discipline_name = reference ? "Lua window Combat Abilities" : "Lua window Discipline Window";
    auto measure = [&](std::string_view phase, bool changing = false) {
        CAPTURE(phase);
        s.frames(60);
        sections::take();
        sections::take_bytes();
        for (int frame = 0; frame < frames; ++frame) {
            if (changing && frame % 60 == 0) {
                lua_pushinteger(s.lua.state(), 24 - frame / 60);
                lua_setglobal(s.lua.state(), "sampleCooldown");
            }
            s.frames(1);
        }
        const auto times = sections::take();
        const auto bytes = sections::take_bytes();
        for (const std::string_view name : {std::string_view(discipline_name), std::string_view("Lua window Actions"),
                                            std::string_view("Lua window Hotbar Manager")}) {
            CAPTURE(name);
            const auto time_row = std::ranges::find_if(times, [name](const auto& item) { return item.first == name; });
            const auto byte_row = std::ranges::find_if(bytes, [name](const auto& item) { return item.first == name; });
            REQUIRE(time_row != times.end());
            REQUIRE(byte_row != bytes.end());
            if (phase == "closed") CHECK(byte_row->second == 0);
            else if (!reference) CHECK(byte_row->second < 512 * static_cast<std::size_t>(frames));
            if (report) {
                std::printf("ACTION_WINDOWS_BENCH,%.*s,%.*s,KB/frame=%.6f,ms/frame=%.6f\n",
                            static_cast<int>(phase.size()), phase.data(), static_cast<int>(name.size()), name.data(),
                            static_cast<double>(byte_row->second) / (1024.0 * frames),
                            static_cast<double>(time_row->second) / frames);
            }
        }
        for (const auto& error : s.lua.load_status().errors) { MESSAGE(error); }
        REQUIRE(s.lua.load_status().errors.empty());
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    };

    measure("closed");
    s.api.show("ActionsWindow", true);
    s.api.show("CombatAbilityWnd", true);
    measure("default HUD");
    CHECK(ImGui::FindWindowByName("Actions###modern.ActionsWindow") != nullptr);
    const auto* discipline = ImGui::FindWindowByName(reference ? "Combat Abilities###modern.CombatAbilityWnd"
                                                               : "Discipline Window###modern.CombatAbilityWnd");
    REQUIRE(discipline);
    CHECK(discipline->WasActive);
    REQUIRE(s.lua.run_for_test("", R"lua(
        sampleCooldown = 24
        local text, cooldown = hs.WindowText, hs.ButtonCoolDown
        hs.WindowText = function(window, child)
            if window == 'CombatAbilityWnd' and child == 'CAW_Button1' then return 'Defensive Discipline' end
            return text(window, child)
        end
        hs.ButtonCoolDown = function(window, child, from, to)
            if window == 'CombatAbilityWnd' and child == 'CAW_Button1' then
                return from, 0, 0, 0, 0.25, sampleCooldown * 1000, 60000
            end
            return cooldown(window, child, from, to)
        end
        return true
    )lua") == "true");
    measure("changing cooldown", true);
    s.api.show("ActionsWindow", false);
    s.api.show("CombatAbilityWnd", false);
    s.api.show("HotbarManagerWindow", true);
    measure("hotbar editor");
    if (!reference) {
        for (const char* editor : {"Discipline Window", "Actions"}) {
            lua_pushstring(s.lua.state(), editor);
            lua_setglobal(s.lua.state(), "sampleEditor");
            REQUIRE(s.lua.run_for_test("", R"lua(
                sampleSelect = ui.Selectable
                sampleSelected = false
                ui.Selectable = function(label, ...)
                    local hit = sampleSelect(label, ...)
                    if label == sampleEditor then sampleSelected = true; return true end
                    return hit
                end
                return true
            )lua") == "true");
            s.frames(1);
            REQUIRE(s.lua.run_for_test("", "ui.Selectable = sampleSelect; return sampleSelected") == "true");
            measure(editor);
        }
    }
}

TEST_CASE("UI packs: keybinding diagnostics reuse a stable review between changes") {
    namespace sections = core::frame_sections;
    for (const std::string pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch("key_review_frames");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Config config;
        app::ActionsUi actions(config, dir / "hailstone.ini");
        Session s(dir, pack);
        s.host.actions = &actions;
        s.host.hot_buttons = &actions.hot_buttons();
        s.lua.set_entry_scripts({"key_diagnostics.lua"});
        REQUIRE(actions.keymap().bind(static_cast<int>(game::KeyCommand::INVENTORY), 1, {0x11}));
        REQUIRE(actions.keymap().bind(static_cast<int>(game::KeyCommand::JUMP), 0, {}));
        auto& button = actions.hot_buttons().at(2, 3, 4);
        button.type = game::HotButtonType::Social;
        button.slot = 9;
        auto& editor = s.host.key_diagnostics;
        constexpr std::string_view section = "Lua window Keybinding diagnostics";
        auto sample = [&](bool open, bool change) {
            CAPTURE(open);
            CAPTURE(change);
            s.api.show("KeyDiagnosticsWindow", open);
            s.frames(20);
            REQUIRE(s.api.replaces("KeyDiagnosticsWindow"));
            REQUIRE(editor.view(s.host).rows.size() == 2);
            const auto initial = editor.view(s.host).revision;
            sections::take();
            sections::take_bytes();
            constexpr int frames = 60;
            for (int i = 0; i < frames; ++i) {
                if (change) {
                    const auto revision = editor.view(s.host).revision;
                    REQUIRE(editor.action(s.host, "select", i % 2 + 1, 0, revision).empty());
                }
                s.frames(1);
            }
            const auto sizes = sections::take_bytes();
            const auto times = sections::take();
            REQUIRE(s.lua.load_status().errors.empty());
            const auto size = std::ranges::find_if(sizes, [&](const auto& v) { return v.first == section; });
            const auto time = std::ranges::find_if(times, [&](const auto& v) { return v.first == section; });
            REQUIRE(size != sizes.end());
            REQUIRE(time != times.end());
            CAPTURE(size->second / frames);
            CAPTURE(time->second / frames);
            if (!change) {
                CHECK(editor.view(s.host).revision == initial);
                CHECK(size->second < 512 * frames);
            }
            CHECK(size->second < 16384 * frames);
        };
        sample(false, false);
        sample(true, false);
        sample(true, true);
    }
}

TEST_CASE("UI packs: remap a conflicting shortcut from either bank and move a key only on Apply") {
    for (const std::string pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch("key_review_capture");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Config config;
        app::ActionsUi actions(config, dir / "hailstone.ini");
        actions.enter_zone(dir / "hotbuttons.ini");
        const game::KeyCombo w{0x11}, space{0x39};
        const int jump = static_cast<int>(game::KeyCommand::JUMP);
        REQUIRE(actions.keymap().bind(static_cast<int>(game::KeyCommand::INVENTORY), 0, w));
        REQUIRE(actions.keymap().binding(jump, 0) == space);
        actions.keymap().save(config);
        REQUIRE(config.save_now(dir / "hailstone.ini"));
        Session s(dir, pack);
        s.display_size = {1600, 1000};
        s.host.actions = &actions;
        s.host.hot_buttons = &actions.hot_buttons();
        s.lua.set_entry_scripts({"key_diagnostics.lua"});
        s.api.show("KeyDiagnosticsWindow", true);
        s.frames(3);
        const auto& review = s.host.key_diagnostics.view(s.host);
        REQUIRE(review.rows.size() == 1);
        REQUIRE(review.rows[0].choices.size() == 2);
        const int command = review.rows[0].choices[0].command;
        // Measure the first action's controls in each pack. Leave hit testing and click dispatch to ImGui.
        REQUIRE(s.lua.run_for_test("", R"lua(
            local button = ui.InvisibleButton
            ui.InvisibleButton = function(id, ...)
                local clicked = button(id, ...)
                if id == measure then
                    local x, y, right, bottom = ui.GetItemRect()
                    hitX, hitY, measure = (x+right)/2, (y+bottom)/2, nil
                end
                return clicked
            end
            v = hs.UI.settings.KeyDiagnostics({})
            function refresh() return hs.UI.settings.KeyDiagnostics(v) == v end
            return true
        )lua") == "true");
        auto click = [&](const std::string& id) {
            CAPTURE(id);
            s.lua.run_for_test("", "hitX, hitY, measure = nil, nil, '" + id + "'");
            s.frames(1);
            auto* lua = s.lua.state();
            REQUIRE(lua_getglobal(lua, "hitX") == LUA_TNUMBER);
            REQUIRE(lua_getglobal(lua, "hitY") == LUA_TNUMBER);
            io.AddMousePosEvent(static_cast<float>(lua_tonumber(lua, -2)), static_cast<float>(lua_tonumber(lua, -1)));
            lua_pop(lua, 2);
            s.frames(2);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            s.frames(1);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            s.frames(2);
            REQUIRE(s.lua.load_status().errors.empty());
        };
        click("##alternate");
        REQUIRE(s.lua.run_for_test("", "return refresh() and v.captureChoice == 1 and v.captureBank == 2") == "true");
        click("##cancel");
        CHECK(s.lua.run_for_test("", "return refresh() and v.captureChoice == 0 and v.pending == 0") == "true");
        click("##primary");
        REQUIRE(actions.diagnostic_capture_active());
        REQUIRE(s.lua.run_for_test("", "return refresh() and v.captureChoice == 1 and v.captureBank == 1") == "true");
        platform::InputState input;
        input.key_events = {{space.code, true, false}, {space.code, false, false}};
        CHECK(actions.process_keys(input, true).empty());
        s.frames(2);
        REQUIRE(s.lua.run_for_test("", R"lua(
            assert(refresh() and #v.conflicts > 0 and v.captureKey ~= "")
            newKey = v.captureKey
            return type(v.conflicts[1]) == "string"
        )lua") == "true");
        click("##move");
        CHECK(s.lua.run_for_test("", R"lua(
            assert(refresh() and #v.conflicts == 0 and v.captureBank == 0 and v.remaining == 0)
            local row = v.rows[1]
            local owner = row.choices[1]
            return row.edited and row.resolved and owner.primaryChanged and owner.primary == newKey and not owner.owns
        )lua") == "true");
        CHECK(actions.keymap().binding(command, 0) == w);
        CHECK(actions.keymap().binding(jump, 0) == space);
        click("##apply");
        CHECK(actions.keymap().binding(command, 0) == space);
        CHECK_FALSE(actions.keymap().binding(jump, 0).bound());
        CHECK(s.host.key_diagnostics.view(s.host).rows.empty());
    }
}

TEST_CASE("UI packs (modern): diagnostics mark only the selected hotbutton's visible page and spell gem") {
    test::ScratchDir scratch("ui_pack_diagnostic_target");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    game::HotButtonStore store;
    Session s(dir, "modern");
    s.host.hot_buttons = &store;
    s.lua.set_entry_scripts({"hotbuttons.lua", "spellgems.lua"});
    s.api.show("HotButtonWnd", true);
    s.api.show("CastSpellWnd", true);
    REQUIRE(s.lua.run_for_test("", R"lua(
        reads, marks, page, gem = 0, 0, 1, 2
        hs.KeyDiagnosticTarget = function()
            reads = reads + 1
            if page then return 1, page, 3, gem end
        end
        hs.GemInfo = function(_, id, into)
            into.shown = id ~= 'CSPW_Spell0'
            return into
        end
        local rect = ui.DrawRect
        ui.DrawRect = function(x, y, right, bottom, r, g, b, a, ...)
            local c = modern_colors.xp
            if r == c[1] and g == c[2] and b == c[3] and a == 1 then marks = marks + 1 end
            return rect(x, y, right, bottom, r, g, b, a, ...)
        end
        return true
    )lua") == "true");
    auto check = [&](std::string_view next, int reads, int marks) {
        CAPTURE(next);
        REQUIRE(s.lua.run_for_test("", "reads, marks = 0, 0; " + std::string(next) + "; return true") == "true");
        s.frames(1);
        REQUIRE(s.lua.load_status().errors.empty());
        CHECK(s.lua.run_for_test("", "return reads") == std::to_string(reads));
        CHECK(s.lua.run_for_test("", "return marks") == std::to_string(marks));
    };
    s.frames(2);
    check("page, gem = 1, 2", 0, 0);
    s.api.show("KeyDiagnosticsWindow", true);
    check("page, gem = 1, 2", 1, 2);
    check("page = 2", 1, 1);
    check("gem = 1", 1, 0); // the hidden gem is not the first visible one
    check("page, gem = 1, 0", 1, 1);
    check("page = nil", 1, 0);
    s.api.show("KeyDiagnosticsWindow", false);
    check("page = 1", 0, 0);
    CHECK_FALSE(s.api.replaces("KeyDiagnosticsWindow"));
}

TEST_CASE("UI packs (modern): switching warmed hotbar pages keeps slot records and reads both key banks once") {
    test::ScratchDir scratch("ui_pack_hotbar_active_paging");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    game::HotButtonStore store;
    Session s(dir, "modern");
    s.host.hot_buttons = &store;
    s.lua.set_entry_scripts({"hotbuttons.lua"});
    s.api.show("HotButtonWnd", true);
    auto spells = std::make_shared<game::SpellTable>();
    std::string line = "301^Hotbar test spell";
    for (int i = 2; i < 237; ++i) line += "^0";
    REQUIRE(spells->parse(line) == 1);
    s.conn.set_spell_table_for_test(spells);
    s.conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{0, 301, net::kMemMemorize, 0}));
    REQUIRE(s.conn.spell_state().gems[0].spell == 301);
    store.social(0).name = "Alternate social";
    for (int slot = 0; slot < game::kHotButtons; ++slot) {
        store.at(0, 0, slot) = {game::HotButtonType::SpellGem, 0, -1, -1, "", 0, "Hotbar test spell"};
        store.at(0, 1, slot) = {game::HotButtonType::Social, 0, -1, -1, "", 0, "Alternate social"};
    }
    store.set_paging_rules(0, {0, {1, -1, -1, -1, -1}});
    auto* L = s.lua.state();
    REQUIRE(luaL_dostring(L, R"lua(
        keyReads, alternateLegends = 0, 0
        local text = ui.DrawText
        hs.HotbarBindings = function(op)
            if op == 'read' then
                keyReads = keyReads + 1
                return '', 'Shift+E'
            end
        end
        ui.DrawText = function(x, y, r, g, b, a, label, ...)
            if label == 'S+E' then alternateLegends = alternateLegends + 1 end
            return text(x, y, r, g, b, a, label, ...)
        end
    )lua") == LUA_OK);
    auto step = [&](int frame) {
        store.set_paging_context({frame % 2 != 0});
        s.frames(1);
    };
    for (int frame = 0; frame < 60; ++frame) step(frame);
    lua_pushinteger(L, 0);
    lua_setglobal(L, "keyReads");
    lua_pushinteger(L, 0);
    lua_setglobal(L, "alternateLegends");

    namespace sections = core::frame_sections;
    sections::take();
    sections::take_bytes();
    constexpr int samples = 60;
    for (int frame = 0; frame < samples; ++frame) step(frame);
    for (const auto& error : s.lua.load_status().errors) MESSAGE(error);
    REQUIRE(s.lua.load_status().errors.empty());
    lua_getglobal(L, "keyReads");
    CHECK(lua_tointeger(L, -1) == game::kHotButtons * samples);
    lua_getglobal(L, "alternateLegends");
    CHECK(lua_tointeger(L, -1) >= game::kHotButtons * samples);
    lua_pop(L, 2);
    const auto rows = sections::take_bytes();
    sections::take();
    const auto bar = std::ranges::find_if(rows, [](const auto& row) { return std::string_view(row.first) == "Lua window Hotbuttons"; });
    REQUIRE(bar != rows.end());
    CHECK(bar->second < 128 * samples);
}

TEST_CASE("UI packs (modern): a hotbar colour still draws without allocation after many edits") {
    test::ScratchDir scratch("ui_pack_hotbar_colour_cache");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    game::HotButtonStore store;
    Session s(dir, "modern");
    s.host.hot_buttons = &store;
    s.lua.set_entry_scripts({"hotbuttons.lua"});
    s.api.show("HotButtonWnd", true);
    auto* L = s.lua.state();
    REQUIRE(luaL_dostring(L, R"lua(
        local draw = ui.DrawText
        hs.HotbarBindings = function() return 'Shift+E', '' end
        ui.DrawText = function(x, y, r, g, b, a, label, ...)
            if label == 'S+E' and a == 1 then colourR, colourG, colourB = r, g, b end
            return draw(x, y, r, g, b, a, label, ...)
        end
    )lua") == LUA_OK);
    constexpr const char* colour = "hud.hotbar.1.text.1.textColor";
    for (unsigned i = 0; i < 140; ++i) {
        char hex[8];
        std::snprintf(hex, sizeof(hex), "#%06x", 0x800000u + i);
        REQUIRE(s.lua.set_setting(colour, hex));
        s.frames(1);
    }
    REQUIRE(s.lua.set_setting(colour, "#08d0b1"));
    s.frames(20);
    REQUIRE(luaL_dostring(L, R"lua(
        assert(math.abs(colourR - 8/255) < 0.0001)
        assert(math.abs(colourG - 208/255) < 0.0001)
        assert(math.abs(colourB - 177/255) < 0.0001)
    )lua") == LUA_OK);

    namespace sections = core::frame_sections;
    sections::take();
    sections::take_bytes();
    constexpr int samples = 60;
    s.frames(samples);
    REQUIRE(s.lua.load_status().errors.empty());
    const auto rows = sections::take_bytes();
    sections::take();
    const auto bar = std::ranges::find_if(rows, [](const auto& row) { return std::string_view(row.first) == "Lua window Hotbuttons"; });
    REQUIRE(bar != rows.end());
    CHECK(bar->second < 128 * samples);
}

TEST_CASE("UI packs: target health and hate patterns and warnings follow Color Vision independently") {
    for (const std::string_view pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch("ui_pack_target_cues");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Session s(dir, std::string(pack));
        if (pack == "modern") s.lua.set_entry_scripts({"target.lua"});
        else s.lua.set_entry_scripts({"hud.lua", "hudextras.lua"});
        lua_State* L = s.lua.state();
        auto run = [&](const char* code) {
            if (luaL_dostring(L, code) != LUA_OK) FAIL(lua_tostring(L, -1));
        };
        run(R"lua(
            local gauge, label, option, draw = hs.Gauge, hs.Label, hs.Option, ui.DrawLine
            local hp, hate, settings = 18, 92, {}
            hs.WindowShown = function(w) return w == "TargetWindow" or w == "AggroMeterWnd" end
            hs.TargetIdentity = function() return 10, true end
            hs.Gauge = function(id, ...)
              if id == 6 then return hp / 100, "Target", hp end
              if id == 149 then return hate / 100, "", hate end
              return gauge(id, ...)
            end
            hs.Label = function(id, ...)
              if id == 28 then return "Target" end
              if id == 29 then return tostring(hp) end
              if id == 305 then return tostring(hate) end
              return label(id, ...)
            end
            hs.Option = function(key) return settings[key] or option(key) end
            function sample(mode, patterns, symbols, health, share)
              settings.colour_vision, settings.vision_patterns, settings.vision_symbols = mode, patterns, symbols
              hp, hate, strokes = health, share, 0
              ui.SetSetting("test.target.cues", tostring(mode) .. patterns .. symbols)
            end
            ui.DrawLine = function(x, y, x2, y2, ...)
              if y ~= y2 then strokes = strokes + 1 end
              return draw(x, y, x2, y2, ...)
            end
            sample(0, 1, 1, 18, 92)
        )lua");
        s.frames(2);
        auto check = [&](const char* sample, const char* assertion) {
            run(sample);
            s.frames(1);
            REQUIRE(s.lua.load_status().errors.empty());
            run(assertion);
        };
        check("sample(0, 1, 1, 18, 92)", "baseline = strokes");
        check("sample(1, 0, 0, 18, 92)", "assert(strokes == baseline)");
        check("sample(1, 1, 0, 18, 0)", "assert(strokes > baseline)");
        check("sample(1, 1, 0, 0, 92)", "assert(strokes > baseline)");
        check("sample(1, 0, 1, 25, 75)", "assert(strokes == baseline)");
        check("sample(1, 0, 1, 24, 75)", "assert(strokes > baseline)");
        check("sample(1, 0, 1, 25, 76)", "assert(strokes > baseline)");
        check("sample(0, 1, 1, 18, 92)", "assert(strokes == baseline)");
    }
}

TEST_CASE("UI packs: clicking the target of target health bar requests and applies the new target") {
    using namespace std::chrono_literals;

    constexpr std::uint32_t first_target = 101, second_target = 102, unknown_target = 999;
    for (const std::string_view pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch("ui_pack_target_of_target");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        fs::copy(source, dir / pack, fs::copy_options::recursive);

        std::unique_ptr<ImGuiContext, void(*)(ImGuiContext*)> context(ImGui::CreateContext(), ImGui::DestroyContext);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

        auto options = test::quick_options();
        options.servers_dir = dir / "servers";
        test::Rig rig(test::MockConfig::standard(), options);
        REQUIRE(rig.to_zone());
        REQUIRE(rig.conn.world().spawns.contains(first_target));
        REQUIRE(rig.conn.world().spawns.contains(second_target));
        rig.conn.set_target(first_target);

        auto saw_target = [&](net::Op op, std::uint32_t id) {
            return std::any_of(rig.server.zone_log.begin(), rig.server.zone_log.end(), [&](const net::AppPacket& packet) {
                return net::is_op(packet, op) && net::decode_target(packet) == id;
            });
        };
        REQUIRE(rig.until([&] { return saw_target(net::Op::TargetMouse, first_target); }));

        Session s(dir, std::string(pack));
        s.host.conn = &rig.conn;
        s.api.show("TargetWindow", true);
        s.lua.set_entry_scripts({pack == "modern" ? "target.lua" : "hud.lua"});
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, R"lua(
local invisible = ui.InvisibleButton
ui.InvisibleButton = function(id, ...)
  local pressed = invisible(id, ...)
  if id == "##tot" then
    local x0, y0, x1, y1 = ui.GetItemRect()
    targetOfTargetCenter = { (x0 + x1) / 2, (y0 + y1) / 2 }
  end
  return pressed
end
)lua") == LUA_OK);

        auto frame = [&]() -> std::optional<ImVec2> {
            lua_pushnil(L);
            lua_setglobal(L, "targetOfTargetCenter");
            s.frames(1);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            lua_getglobal(L, "targetOfTargetCenter");
            std::optional<ImVec2> center;
            if (lua_istable(L, -1)) {
                lua_rawgeti(L, -1, 1);
                lua_rawgeti(L, -2, 2);
                center.emplace(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
                lua_pop(L, 2);
            }
            lua_pop(L, 1);
            return center;
        };
        auto click = [&](ImVec2 center, ImGuiMouseButton button) {
            io.AddMousePosEvent(center.x, center.y);
            frame();
            io.AddMouseButtonEvent(button, true);
            frame();
            io.AddMouseButtonEvent(button, false);
            frame();
        };
        auto target_of_target = [&](std::uint32_t id) {
            ByteWriter payload;
            payload.le(id);
            rig.server.zone.send_reliable(net::make_packet(net::Op::TargetHoTT, std::move(payload)));
            REQUIRE(rig.until([&] { return rig.conn.target_of_target() == id; }));
        };

        CHECK_FALSE(frame());
        target_of_target(second_target);
        const auto visible_center = frame();
        REQUIRE(visible_center);
        const char* window = pack == "modern" ? "###modern.TargetWindow" : "HUD Target of Target";
        REQUIRE(ImGui::FindWindowByName(window));

        target_of_target(unknown_target);
        CHECK_FALSE(frame());
        click(*visible_center, ImGuiMouseButton_Left);
        target_of_target(0);
        CHECK_FALSE(frame());
        rig.run_for(15ms);
        CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::TargetCommand) == 0);
        CHECK(rig.conn.world().target_id == first_target);

        target_of_target(second_target);
        const auto center = frame();
        REQUIRE(center);
        click(*center, ImGuiMouseButton_Left);
        REQUIRE(rig.until([&] { return saw_target(net::Op::TargetCommand, second_target); }));
        CHECK(rig.conn.world().target_id == first_target);
        CHECK_FALSE(saw_target(net::Op::TargetMouse, second_target));

        rig.server.zone.send_reliable(net::encode_target(true, second_target));
        REQUIRE(rig.until([&] { return saw_target(net::Op::TargetMouse, second_target); }));
        CHECK(rig.conn.world().target_id == second_target);

        target_of_target(first_target);
        const auto next_center = frame();
        REQUIRE(next_center);
        click(*next_center, ImGuiMouseButton_Right);
        rig.run_for(15ms);
        CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::TargetCommand) == 1);
        CHECK(rig.conn.world().target_id == second_target);
    }
}

TEST_CASE("UI packs: each draws the login, server select and character select screens in the client's place") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_pregame_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            s.host.in_game = s.host.ui_ready = false;
            REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame") == LUA_OK);

            // The login screen: saved servers with accounts and characters (no keyring), then a new server, then a
            // test login's.
            ui::LoginView login;
            login.servers_dir = dir / "servers";
            login.ui_packs = {{"modern", "Modern", "", "mouse", false, {}}, {"gamepad", "Gamepad", "", "gamepad", false, {}}};
            login.ui = login.default_ui = pack;
            ServerProfile p;
            p.id = "alpha";
            p.name = "Alpha";
            p.host = "127.0.0.1";
            p.username = "first";
            p.accounts = {{"first", "Bob", "World One", {{"Bob", "World One", 12, "WAR"}}, false, false},
                          {"second", "", "", {{"Cid", "World Two", 50, "SHD/CLR"}}, false, false}};
            login.profiles = {p};
            ui::select_profile(login, 0);
            login.game_folders = {{"/games/rof2", false, true}};
            login.status = {"Could not connect.", true};
            login.version = "0.2.0-alpha (abc1234)"; // the small version line at the foot
            s.host.login = &login;
            // the modern pack's box set card open from the first frame (test.login = boxset)
            REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('test.login', 'boxset')") == LUA_OK);
            s.frames(3);
            CHECK(s.api.replaces("LoginScreen"));
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            if (std::string(pack) == "modern") CHECK(ImGui::FindWindowByName("###modern.pregame.login.boxset") != nullptr);
            // the box set takes the sign-in card's (the gamepad pack: the main page's) place: the screen appearing
            // again shows the way in
            s.host.login = nullptr;
            s.frames(2);
            s.host.login = &login;
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            if (std::string(pack) == "gamepad") {
                // An unavailable installed descriptor remains in the list, while controller cycling skips it.
                ui::UiPack unavailable;
                unavailable.id = "addon.example.unavailable";
                unavailable.name = "Unavailable interface";
                unavailable.available = false;
                unavailable.unavailable_reason = "No native runtime";
                login.ui_packs.insert(login.ui_packs.begin() + 1, unavailable);
                login.ui = "modern";
                REQUIRE(luaL_dostring(s.lua.state(), R"lua(
local original = ui.InvisibleButton
INTERFACE_PICKED, INTERFACE_SEEN = false, 0
ui.InvisibleButton = function(id, ...)
  local hit = original(id, ...)
  if id == '##ui' then
    INTERFACE_SEEN = INTERFACE_SEEN + 1
    if not INTERFACE_PICKED then INTERFACE_PICKED = true; return true end
  end
  return hit
end
RESTORE_INTERFACE_BUTTON = function() ui.InvisibleButton = original end
)lua") == LUA_OK);
                s.frames(2);
                CHECK(login.ui == "gamepad");
                CHECK(s.lua.run_for_test("", "return INTERFACE_SEEN > 0") == "true");
                REQUIRE(luaL_dostring(s.lua.state(), "RESTORE_INTERFACE_BUTTON()") == LUA_OK);
                login.ui_packs.erase(login.ui_packs.begin() + 1);
                CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            }
            // A returned ticket is an optional action, usable without a password, and hidden while busy.
            lua_State* login_lua = s.lua.state();
            REQUIRE(luaL_dostring(login_lua, R"lua(
sessionButtons, clickSession = 0, false
local button, invisible = ui.Button, ui.InvisibleButton
ui.Button = function(label, ...)
  local hit = button(label, ...)
  if label == "Sign in with session" then
    sessionButtons = sessionButtons + 1
    return clickSession or hit
  end
  return hit
end
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  if id == "##resume_token" then
    sessionButtons = sessionButtons + 1
    return clickSession or hit
  end
  return hit
end
)lua") == LUA_OK);
            auto session_buttons = [&] {
                lua_getglobal(login_lua, "sessionButtons");
                const auto n = lua_tointeger(login_lua, -1);
                lua_pop(login_lua, 1);
                return n;
            };
            s.frames(2);
            CHECK(session_buttons() == 0);
            login.session_ticket_available = true;
            REQUIRE(luaL_dostring(login_lua, "clickSession = true") == LUA_OK);
            s.frames(2);
            CHECK(session_buttons() > 0);
            CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::ResumeToken));
            s.host.login_action.reset();
            login.busy = true;
            REQUIRE(luaL_dostring(login_lua, "sessionButtons = 0") == LUA_OK);
            s.frames(2);
            CHECK(session_buttons() == 0);
            CHECK_FALSE(s.host.login_action);
            login.busy = false;
            login.session_ticket_available = false;
            s.frames(2);
            CHECK(session_buttons() == 0);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            // The updater's notice in each of its states (docs/updater.md).
            login.update.version = "9.0.0";
            login.update.current = "0.1.0-alpha";
            login.update.notes = "https://example.invalid/r";
            login.update.has_package = true;
            login.update.can_restart = true;
            for (const char* state : {"available", "downloading", "ready", "failed", ""}) {
                login.update.state = state;
                login.update.progress = 0.4f;
                login.update.error = "no network";
                login.update.message = *state ? "" : "The update was cut off, so 0.1.0-alpha was put back.";
                s.frames(2);
                CHECK_MESSAGE(ImGui::FindWindowByName("UI errors") == nullptr, state);
            }
            login.update = {};
            // The corner: this build, each of the updater's words on it, What's new and the GitHub page.
            login.release_notes = {"A thing that changed", "Another, long enough to wrap over more than one line of the "
                                                            "popup that shows the release notes"};
            login.project_page = "https://example.invalid/hailstone";
            // What's new open (test.whatsnew opens it once in the modern pack; the gamepad pack's page is below)
            REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('test.whatsnew', '1')") == LUA_OK);
            for (const char* check : {"off", "checking", "uptodate", "unknown", "newer", "behind"}) {
                login.update.check = check;
                login.update.off_reason = "a development build";
                s.frames(2);
                CHECK_MESSAGE(ImGui::FindWindowByName("UI errors") == nullptr, check);
            }
            if (std::string(pack) == "gamepad") {
                // What's new is a page of its own there (test.login = notes, as the screen appears again)
                REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('test.login', 'notes')") == LUA_OK);
                s.host.login = nullptr;
                s.frames(2);
                s.host.login = &login;
                s.frames(3);
                CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            }
            login.update = {};
            login.release_notes.clear();
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            // The add-on manager's panel (docs/addons.md): an install card, and rows of each group and state.
            login.addons.open = true;
            login.addons.available = true;
            login.addons.link = "https://github.com/owner/autoloot";
            login.addons.status = {"Looking at https://github.com/owner/autoloot...", false};
            login.addons.server = "Alpha";
            ui::AddonOfferView offer;
            offer.name = "autoloot";
            offer.kind = "plugin";
            offer.version = "1.3.0";
            offer.author = "Some One";
            offer.description = "Loots what you tell it to.";
            offer.source = "owner/autoloot";
            offer.page = "https://github.com/owner/autoloot";
            offer.key = "0123456789abcdef";
            offer.caps = {"read the game state", "draw windows"};
            offer.blocked = "an add-on named autoloot is installed already";
            login.addons.offer = offer;
            for (const char* state : {"uptodate", "available", "downloading", "ready", "approval", "modified",
                                      "blocked", "failed"}) {
                ui::AddonRowView r;
                r.name = std::string("addon-") + state;
                r.kind = "script";
                r.group = "installed";
                r.version = "1.0.0";
                r.source = "owner/" + r.name;
                r.page = "https://github.com/owner/" + r.name;
                r.state = state;
                r.state_text = std::string("State ") + state;
                r.caps = {"read the game state"};
                if (std::string(state) == "approval") r.new_caps = {"speak for you"};
                if (std::string(state) == "modified") r.modified = {"init.lua"};
                r.can_update = r.can_remove = true;
                r.auto_update = true;
                r.folder = "/x/scripts/" + r.name;
                login.addons.rows.push_back(r);
            }
            ui::AddonRowView manual;
            manual.name = "byhand";
            manual.kind = "plugin";
            manual.group = "manual";
            manual.note = "This server runs only its own plugins: it does not run here.";
            manual.folder = "/x/plugins/byhand";
            login.addons.rows.push_back(manual);
            ui::AddonRowView server = manual;
            server.name = "hud";
            server.group = "server";
            server.note = "Provided by Alpha: you allowed it, so it runs there.";
            server.consent = "allowed";
            login.addons.rows.push_back(server);
            server.name = "map";
            server.consent = "denied";
            login.addons.rows.push_back(server);
            // An installed tool (a program of its own): Start.
            ui::AddonRowView tool;
            tool.name = "texstudio";
            tool.kind = "tool";
            tool.group = "installed";
            tool.version = "1.0.0";
            tool.source = "owner/texstudio";
            tool.state = "uptodate";
            tool.can_remove = tool.can_start = true;
            tool.folder = "/x/tools/texstudio";
            login.addons.rows.push_back(tool);
            // An installed upscaler (docs/addons.md "Upscalers").
            ui::AddonRowView upscaler = tool;
            upscaler.name = "xess";
            upscaler.kind = "upscaler";
            upscaler.source = "owner/xess";
            upscaler.can_start = false;
            upscaler.folder = "/x/upscalers/xess";
            login.addons.rows.push_back(upscaler);
            // The store (docs/addons.md "Finding add-ons"): an item in each state, then the list being fetched, then
            // an empty one.
            for (const char* state : {"install", "update", "installed", "manual", "unavailable"}) {
                ui::AddonStoreItemView it;
                it.name = std::string("store-") + state;
                it.source = "owner/" + it.name;
                it.page = "https://github.com/" + it.source;
                it.kind = std::string(state) == "unavailable" ? "" : "plugin";
                it.version = "2.0.0";
                it.author = "Some One";
                it.description = "Does a thing for you, described in a sentence long enough to wrap in the card.";
                it.worlds = std::string(state) == "install" ? "Alpha World" : "";
                it.installed_version = std::string(state) == "update" || std::string(state) == "installed" ? "1.0.0" : "";
                it.state = state;
                it.problem = std::string(state) == "unavailable" ? "store-unavailable has no build for linux-x64" : "";
                login.addons.store.push_back(it);
            }
            login.addons.browsed = true;
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            // A tool's install card: no permissions, the program's warning.
            login.addons.offer->kind = "tool";
            login.addons.offer->caps.clear();
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            // An upscaler's: no permissions, its own warning.
            login.addons.offer->kind = "upscaler";
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            login.addons.offer->kind = "plugin";
            login.addons.offer->caps = {"read the game state", "draw windows"};
            // An older version than the one installed: its warning and the button that says so.
            login.addons.offer->installed_version = "1.4.0";
            login.addons.offer->older = true;
            login.addons.offer->blocked.clear();
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            login.addons.offer->older = false;
            login.addons.offer->installed_version.clear();
            login.addons.offer->blocked = "an add-on named autoloot is installed already";
            if (std::string(pack) == "modern") {
                // the list of their own, then back to the store
                REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('test.addontab', 'mine')") == LUA_OK);
                s.frames(3);
                CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
                REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('test.addontab', 'store')") == LUA_OK);
            }
            login.addons.store.clear();
            login.addons.browsing = true;
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            login.addons.browsing = false;
            login.addons.store_error = "The list of add-ons could not be fetched.";
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            login.addons.offer.reset();
            login.addons.available = false;
            login.addons.why_off = "Add-ons cannot be fetched here.";
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            login.addons = {};
            // Suggested add-ons (docs/addons.md "Suggested add-ons"): the index's and a server's.
            login.addons.suggestions = {
                {"servplug", "owner/servplug", "Alpha World has a Hailstone add-on for its own features: servplug.", false},
                {"", "owner/extra", "Alpha suggests a Hailstone add-on: owner/extra.", true}};
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            login.addons.suggestions.front().required = true;
            login.addons.suggestions.front().text = "Required to play on this server: servplug.";
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            REQUIRE(luaL_dostring(s.lua.state(), "assert(hs.UI.pregame.LoginScreen().addons.suggestions[1].required); "
                                 "assert(not hs.UI.pregame.LoginDo('addonSuggestLater', 'owner/servplug')); "
                                 "assert(not hs.UI.pregame.LoginDo('addonSuggestNever', 'owner/servplug')); "
                                 "assert(hs.UI.pregame.LoginDo('addonSuggestLook', 'owner/servplug'))") == LUA_OK);
            // Installed but switched off: the same card offers the switch instead of the install card.
            login.addons.suggestions.front().switch_on = "servplug";
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            REQUIRE(luaL_dostring(s.lua.state(),
                                  "assert(hs.UI.pregame.LoginScreen().addons.suggestions[1].switchOn == 'servplug')") ==
                    LUA_OK);
            login.addons.suggestions.front().switch_on.clear();
            login.addons = {};
            s.frames(2);
            ui::new_profile(login);
            s.frames(2);
            login.transient = true;
            login.busy = true;
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            s.host.login = nullptr;

            ui::ServerSelectView worlds;
            worlds.servers = {{"Open World", "Up", true, true}, {"Locked World", "Locked", true},
                             {"Down World", "Down", false}};
            worlds.selected = 0;
            s.host.server_select = &worlds;
            s.host.last_server = "Open World";
            s.host.login_server = "Alpha";
            s.frames(3);
            CHECK(s.api.replaces("serverselect"));
            REQUIRE(luaL_dostring(s.lua.state(), "local v=hs.ServerSelect(); assert(v.servers[2].status=='Locked' and v.servers[2].canJoin); "
                                     "assert(hs.ServerSelectDo('play',2)); assert(not hs.ServerSelectDo('play',3))") == LUA_OK);
            CHECK(s.host.server_select_action == static_cast<int>(ui::ServerSelectAction::Play));
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            worlds.addon_hint = "Open World has a Hailstone add-on: go Back and open Add-ons to look at it.";
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            s.host.server_select = nullptr;

            // Character select, with characters and without; with the scene and without.
            ui::CharacterSelectView chars;
            chars.server_name = "World One";
            chars.characters = {{"Bob", 12, 1, {1}, "North Qeynos"}, {"Cid", 50, 2, {5, 2}, "Kaladim"}};
            chars.selected = 1;
            chars.scene = true;
            s.host.ui_ready = true;
            s.host.game_state = 1;
            s.host.char_select = &chars;
            s.frames(3);
            CHECK(s.api.replaces("CharacterListWnd"));
            chars.characters.clear();
            chars.selected = -1;
            chars.scene = false;
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            s.host.char_select = nullptr;

            // Character creation, with the scene and without, waiting on the world, and while customizing.
            ui::CharacterCreateView create;
            auto opt = [](std::uint32_t race, std::uint32_t cls, std::uint32_t deity, std::uint32_t zone) {
                ui::CreateOption o{race, cls, deity, zone, {}, {}};
                o.base = {75, 75, 75, 75, 75, 75, 75};
                o.points = {10, 0, 0, 10, 0, 0, 5};
                return o;
            };
            for (std::uint32_t race : {1u, 2u, 3u, 128u})
                for (std::uint32_t cls : {1u, 2u, 3u, 11u}) create.options.push_back(opt(race, cls, 201, 2));
            create.options.push_back(opt(1, 1, 202, 9));
            create.scene = true;
            s.host.game_state = 2;
            s.host.char_create_view = &create;
            s.frames(3);
            CHECK(s.api.replaces("CharacterCreateScreen"));
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            create.name = "Bobby";
            create.scene = false;
            create.status = {"That name is taken.", true};
            s.frames(2);
            create.busy = true;
            s.frames(2);
            s.host.customization_shown = true;
            s.frames(2);
            s.host.customization_shown = false;
            create.options.clear(); // no tables from the server
            create.option = -1;
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            s.host.char_create_view = nullptr;
        }
        ImGui::DestroyContext(ctx);
    }
}

// The login screen's ways in (both packs): the first start's steps, the account form, the server, settings and box
// set cards or pages, and the fix offered beside each kind of error. Each draws without a script error, and the
// buttons that act ask the client for their actions.
TEST_CASE("UI packs: the login screen's setup, account, box set and each error's fix, in each pack") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        const bool modern = std::string(pack) == "modern";
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_login_ways_in_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            s.host.in_game = s.host.ui_ready = false;
            REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame") == LUA_OK);
            platform::MemoryCredentials keyring;
            ui::LoginView login;
            login.servers_dir = dir / "servers";
            login.ui_packs = {{"modern", "Modern", "", "mouse", false, {}}, {"gamepad", "Gamepad", "", "gamepad", false, {}}};
            login.ui = login.default_ui = pack;
            login.credentials = &keyring;
            ServerProfile p;
            p.id = "alpha";
            p.name = "Alpha";
            p.host = "127.0.0.1";
            p.username = "first";
            p.accounts = {{"first", "Bob", "World One", {{"Bob", "World One", 12, "WAR"}, {"Al", "World Two", 3, "WIZ"}}, true, true},
                          {"second", "", "", {{"Cid", "World Two", 50, "SHD/CLR"}}, false, false}};
            login.profiles = {p};
            ui::select_profile(login, 0);
            login.worlds = {"World One", "World Two"};
            login.game_folders = {{"/games/rof2", false, true}, {"/games/gone", true, false}};
            login.first_start = true;
            s.host.login = &login;
            lua_State* L = s.lua.state();
            // A button whose label (or id) is CLICK reports a click; every label and id drawn goes in SEEN.
            REQUIRE(luaL_dostring(L, R"lua(
CLICK, SEEN = nil, {}
local button, invisible = ui.Button, ui.InvisibleButton
ui.Button = function(label, ...)
  local hit = button(label, ...)
  SEEN[label] = true
  if label == CLICK then CLICK = nil; return true end
  return hit
end
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  SEEN[id] = true
  if id == CLICK then CLICK = nil; return true end
  return hit
end
)lua") == LUA_OK);
            auto no_errors = [] { return ImGui::FindWindowByName("UI errors") == nullptr; };
            auto shown = [](const char* key) {
                ImGuiWindow* w = ImGui::FindWindowByName(key);
                return w && w->Active;
            };
            auto seen = [&](const char* label) {
                return s.lua.run_for_test("", std::string("return SEEN[ [[") + label + "]] ] == true") == "true";
            };
            auto click = [&](const char* label) {
                REQUIRE(luaL_dostring(L, (std::string("CLICK = [[") + label + "]]").c_str()) == LUA_OK);
                s.frames(2);
                CHECK_MESSAGE(s.lua.run_for_test("", "return CLICK == nil") == "true", label);
            };
            // The screen appearing (again) with test.login set to `test`.
            auto appear = [&](const char* test) {
                REQUIRE(luaL_dostring(L, (std::string("ui.SetSetting('test.login', '") + test + "') SEEN = {}").c_str()) == LUA_OK);
                s.host.login = nullptr;
                s.frames(2);
                s.host.login = &login;
                s.frames(3);
                CHECK_MESSAGE(no_errors(), test);
            };

            // The first start opens on the setup's first step; each step draws.
            s.frames(3);
            CHECK(no_errors());
            CHECK(seen(modern ? "Next" : "##setupnext"));
            for (const char* step : {"setup", "setup2", "setup3"}) appear(step);
            // The server step's Next saves the server (its folder is made with it).
            appear("setup2");
            s.host.login_action.reset();
            click(modern ? "Next" : "##setupnext");
            CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::Save));
            s.host.login_action.reset();

            // Past the first start: the account form, the servers, the settings and the box set.
            login.first_start = false;
            for (const char* test : {"account", "servers", "settings", "more", "boxset"}) appear(test);
            if (modern) {
                appear("servers");
                CHECK(shown("###modern.pregame.login.servers"));
                appear("settings");
                CHECK(shown("###modern.pregame.login.settings"));
            }
            // A UCS-only edit enables Save, with no change to the stored server until the client handles it.
            // Modern has a slider, Gamepad a numeric editor. Both must distinguish automatic from an explicit 3.
            appear(modern ? "servers" : "server");
            CHECK_FALSE(login.addon_ucs.per_minute.has_value());
            CHECK_FALSE(login.addon_ucs.locked);
            REQUIRE(luaL_dostring(L, R"lua(
local slider, input, checkbox = ui.SliderInt, ui.InputText, ui.Checkbox
ui.SliderInt = function(id, value, low, high, ...)
  local n, edited = slider(id, value, low, high, ...)
  if id == "##addonUcsPerMinute" and UCS_EDIT then
    assert(low == 0 and high == 1000)
    return UCS_EDIT, true
  end
  return n, edited
end
ui.InputText = function(id, ...)
  local text, enter = input(id, ...)
  if id == "##loginedit" and UCS_EDIT then return tostring(UCS_EDIT), true end
  return text, enter
end
ui.Checkbox = function(label, value)
  local checked, changed = checkbox(label, value)
  if label == CLICK then CLICK = nil; return not value, true end
  return checked, changed
end
RESTORE_UCS_FIELDS = function() ui.SliderInt, ui.InputText, ui.Checkbox = slider, input, checkbox end
)lua") == LUA_OK);
            const auto save_ucs = [&] {
                CHECK_FALSE(login.profiles.front().addon_ucs.per_minute.has_value());
                CHECK_FALSE(login.profiles.front().addon_ucs.locked);
                CHECK_FALSE(s.host.login_action);
                click(modern ? "Save changes" : "##save");
                CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::Save));
                s.host.login_action.reset();
            };
            const char* use_default = modern ? "Use default" : "##addonUcsDefault";
            const char* lock = modern ? "Do not allow add-ons to override" : "##addonUcsLocked";
            click(lock);
            CHECK(login.addon_ucs.locked);
            CHECK_FALSE(login.addon_ucs.per_minute.has_value());
            save_ucs(); // only the lock changed
            click(lock);
            CHECK_FALSE(login.addon_ucs.locked);
            click(use_default);
            CHECK(login.addon_ucs.per_minute == 3);
            save_ucs(); // only the mode changed
            click(use_default);
            CHECK_FALSE(login.addon_ucs.per_minute.has_value());
            if (!modern) {
                // A typo must keep the numeric editor open instead of truncating 10000 to 1000.
                REQUIRE(luaL_dostring(L, "UCS_EDIT = 10000") == LUA_OK);
                click("##addonUcsPerMinute");
                CHECK_FALSE(login.addon_ucs.per_minute.has_value());
            }
            for (int rate : {1000, 30, 0, 3}) {
                lua_pushinteger(L, rate);
                lua_setglobal(L, "UCS_EDIT");
                if (modern || rate == 1000) s.frames(2);
                else click("##addonUcsPerMinute");
                REQUIRE(luaL_dostring(L, "UCS_EDIT = nil") == LUA_OK);
                CHECK(login.addon_ucs.per_minute == rate);
                save_ucs();
            }
            click(lock);
            click(use_default);
            CHECK_FALSE(login.addon_ucs.per_minute.has_value());
            CHECK(login.addon_ucs.locked);
            click(lock);
            REQUIRE(luaL_dostring(L, "RESTORE_UCS_FIELDS()") == LUA_OK);
            CHECK(no_errors());
            // The box set: the old ticks made the first set; its account (its password saved, a keyring there) is
            // ready to play. Each tab draws, and so does a launch's.
            appear("none");
            appear("boxset");
            if (modern) CHECK(shown("###modern.pregame.login.boxset"));
            REQUIRE(login.box.sets.sets.size() == 1);
            CHECK(login.box.sets.sets[0].name == "Box set");
            CHECK(ui::box_ready(login));
            click(modern ? "Play Box set (1)###loginbox" : "##loginbox");
            CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::BoxPlay));
            s.host.login_action.reset();
            if (modern)
                for (const char* tab : {"boxoptions", "boxcopy"}) {
                    appear("none");
                    appear(tab);
                    CHECK(shown("###modern.pregame.login.boxset"));
                }
            ui::BoxLaunchView launch;
            launch.set = "Box set";
            launch.queued = true;
            launch.rows = {{"first", "Bob", "World One", "", "inWorld", "", true, true, 1},
                           {"second", "Cid", "World Two", "tanks", "crashed", "Closed with error 3", false, false, 1},
                           {"third", "", "", "", "waiting", "", false, false, 0}};
            s.host.box_launch = &launch;
            appear("none");
            appear(modern ? "boxset" : "boxlaunch");
            CHECK(seen(modern ? "Stop" : "##blstop"));
            click(modern ? "Stop" : "##blstop");
            REQUIRE(s.host.box_launch_action);
            CHECK(s.host.box_launch_action->first == static_cast<int>(ui::BoxLaunchAction::Stop));
            s.host.box_launch_action.reset();
            s.host.box_launch = nullptr;

            // An error offers its fix: no server answered, the server's settings.
            appear("none");
            login.status = {"No login server could be reached.", true, "connect"};
            s.frames(2);
            click(modern ? "Check the server's address" : "##statusfix");
            s.frames(2);
            CHECK(no_errors());
            if (modern) CHECK(shown("###modern.pregame.login.servers"));
            else CHECK(seen("##save")); // the server settings page
            // The password refused: the password field again, emptied.
            appear("none");
            login.password = "wrong";
            login.status = {"The password is not valid.", true, "account"};
            s.frames(2);
            click(modern ? "Type the password again" : "##statusfix");
            CHECK(login.password.empty());
            s.frames(2);
            CHECK(no_errors());
            // An error of no known kind offers nothing.
            appear("none");
            login.status = {"Something else went wrong.", true, ""};
            s.frames(2);
            REQUIRE(luaL_dostring(L, "SEEN = {}") == LUA_OK);
            s.frames(2);
            CHECK_FALSE(seen(modern ? "Check the server's address" : "##statusfix"));
            CHECK_FALSE(seen("Type the password again"));
            login.status = {};

            // A completed background check offers Review and Dismiss in both login packs.
            login.addons.available = true;
            login.addons.browsed = true;
            login.addons.pending_notice = "1 add-on update and 1 removal request.";
            ui::AddonRowView retired;
            retired.name = "readiness";
            retired.source = "owner/readiness";
            retired.kind = "script";
            retired.group = "installed";
            retired.version = "1.0.0";
            retired.can_remove = true;
            retired.removal_reason = "Integrated into Hailstone.";
            login.addons.rows.push_back(retired);
            s.host.login_action.reset();
            click(modern ? "Dismiss" : "##addonpendingdismiss");
            CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::AddonDismissPending));
            login.addons.pending_notice.clear();
            REQUIRE(luaL_dostring(L, "SEEN = {}") == LUA_OK);
            s.frames(2);
            CHECK_FALSE(seen(modern ? "Review add-ons" : "##addonpendingreview"));

            login.addons.pending_notice = "1 removal request.";
            s.host.login_action.reset();
            click(modern ? "Review add-ons" : "##addonpendingreview");
            CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::AddonReviewPending));
            login.addons.open = true; // ClientApp handles the queued action in the client.
            s.frames(3);
            if (!modern) click("##row"); // The installed add-on opens its controller action list.
            s.host.login_action.reset();
            click(modern ? "Keep add-on" : "##row"); // Keep is the first controller action.
            CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::AddonKeep));
            CHECK(login.addons.choice == retired.name);
            CHECK(no_errors());
        }
        ImGui::DestroyContext(ctx);
    }
}

// Find servers (docs/server-index.md): each pack lists the server index, adds a listing (its required add-ons
// offered), picks a saved one and gives a moved one its new address; the setup's server step offers the list.
TEST_CASE("UI packs: Find servers lists the server index and adds a server, in each pack") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        const bool modern = std::string(pack) == "modern";
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_find_servers_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        {
            Session s(dir, pack);
            s.host.in_game = s.host.ui_ready = false;
            REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame") == LUA_OK);
            ui::LoginView login;
            login.servers_dir = dir / "servers";
            login.ui_packs = {{"modern", "Modern", "", "mouse", false, {}}, {"gamepad", "Gamepad", "", "gamepad", false, {}}};
            login.ui = login.default_ui = pack;
            login.game_folders = {{"/games/rof2", false, true}};
            ServerProfile p;
            p.id = "beta";
            p.name = "Beta";
            p.host = "old.beta.example";
            p.index_id = "beta";
            login.profiles = {p};
            ui::select_profile(login, 0);
            ui::ServerIndexView& si = login.server_index;
            si.available = true;
            si.loaded = true;
            ui::ServerIndexItemView alpha;
            alpha.id = "alpha";
            alpha.name = "Alpha Custom";
            alpha.host = "login.alpha.example";
            alpha.port = 5998;
            alpha.description = "Custom content, boxing allowed";
            alpha.discord = "https://discord.gg/abc";
            alpha.website = "https://alpha.example";
            alpha.addons = {{"alphaui", true, "missing", "The server's own windows"},
                            {"meter", false, "missing", "Damage per second"},
                            {"other", false, "unlisted", ""}};
            alpha.missing_required = 1;
            ui::ServerIndexItemView beta;
            beta.id = "beta";
            beta.name = "Beta";
            beta.host = "new.beta.example";
            beta.port = 5999;
            beta.description = "Classic";
            beta.profile = "beta";
            beta.moved = true;
            si.servers = {alpha, beta};
            s.host.login = &login;
            lua_State* L = s.lua.state();
            REQUIRE(luaL_dostring(L, R"lua(
CLICK, SEEN = nil, {}
local button, invisible = ui.Button, ui.InvisibleButton
ui.Button = function(label, ...)
  local hit = button(label, ...)
  SEEN[label] = true
  if label == CLICK then CLICK = nil; return true end
  return hit
end
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  SEEN[id] = true
  if id == CLICK then CLICK = nil; return true end
  return hit
end
)lua") == LUA_OK);
            auto no_errors = [] { return ImGui::FindWindowByName("UI errors") == nullptr; };
            auto seen = [&](const char* label) {
                return s.lua.run_for_test("", std::string("return SEEN[ [[") + label + "]] ] == true") == "true";
            };
            auto click = [&](const char* label) {
                REQUIRE(luaL_dostring(L, (std::string("CLICK = [[") + label + "]]").c_str()) == LUA_OK);
                s.frames(2);
                CHECK_MESSAGE(s.lua.run_for_test("", "return CLICK == nil") == "true", label);
            };
            auto appear = [&](const char* test) {
                REQUIRE(luaL_dostring(L, (std::string("ui.SetSetting('test.login', '") + test + "') SEEN = {}").c_str()) == LUA_OK);
                s.host.login = nullptr;
                s.frames(2);
                s.host.login = &login;
                s.frames(3);
                CHECK_MESSAGE(no_errors(), test);
            };

            login.addons.available = true;
            login.addons.browsed = true; // (else the page asks for the store's list, which is not fetched here)
            appear("find");
            if (modern) {
                // Each listing is a compact card: its buttons show once it is opened (test.findopen: as a click on
                // its row does).
                auto setting = [&](const char* key, const char* value) {
                    REQUIRE(luaL_dostring(L, (std::string("ui.SetSetting('") + key + "', '" + value + "')").c_str()) ==
                            LUA_OK);
                    s.frames(2);
                    REQUIRE(luaL_dostring(L, "SEEN = {}") == LUA_OK);
                    s.frames(2);
                    CHECK(no_errors());
                };
                CHECK_FALSE(seen("Add and install add-ons"));
                CHECK_FALSE(seen("Pick"));
                setting("test.findopen", "alpha");
                CHECK(seen("Add and install add-ons")); // alpha needs an add-on it can install
                CHECK(seen("Install all"));             // and has two it can install
                CHECK_FALSE(seen("Pick"));              // beta is still closed
                s.host.login_action.reset();
                click("Install all");
                CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::ServerIndexAddonAll));
                CHECK(si.choice == "alpha");
                s.host.login_action.reset();
                click("Add and install add-ons");
                CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::ServerIndexAdd));
                CHECK(si.choice == "alpha");
                // The search, in any case: only beta's description says classic.
                setting("test.findopen", "beta");
                setting("test.findsearch", "CLASSIC");
                CHECK(seen("Pick"));                          // beta is saved
                CHECK(seen("Use the new address"));           // and moved
                CHECK_FALSE(seen("Add and install add-ons")); // alpha, open, is not listed
                s.host.login_action.reset();
                click("Use the new address");
                CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::ServerIndexMove));
                CHECK(si.choice == "beta");
                setting("test.findsearch", "nothing like it");
                CHECK_FALSE(seen("Pick"));
                CHECK_FALSE(seen("Add and install add-ons"));
                setting("test.findsearch", "");
                setting("test.findopen", "");
                CHECK(seen("Add and install add-ons")); // (alpha and beta stay open)
            } else {
                CHECK(seen("##findsearch")); // the search button (the on-screen keys)
                click("##findsearch");
                CHECK(no_errors());
                appear("none");
                appear("find");
            }
            // An add-on's install card shows on the Find servers page itself, in the list's place.
            {
                ui::AddonOfferView offer;
                offer.name = "alphaui";
                offer.kind = "script";
                offer.version = "1.0.0";
                offer.source = "owner/alphaui";
                offer.caps = {"read the game state"};
                offer.needed_by = "Alpha Custom";
                offer.needed_by_server = true;
                login.addons.offer = offer;
                appear("none");
                appear("find");
                CHECK(seen(modern ? "Cancel" : "##addoncancel"));
                CHECK_FALSE(seen(modern ? "Pick" : "##findsearch"));
                s.host.login_action.reset();
                click(modern ? "Cancel" : "##addoncancel");
                CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::AddonCancel));
                CHECK(login.addons.open == false); // the page stays Find servers
                login.addons.offer.reset();
                appear("none");
                appear("find");
                CHECK(seen(modern ? "Pick" : "##findsearch"));
            }
            if (!modern) { // (Modern's Refresh is a link)
                s.host.login_action.reset();
                click("##findrefresh");
                CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::ServerIndexRefresh));
            }
            // Nothing listed, fetching, failed or unavailable: each says so and draws.
            for (int state = 0; state < 3; ++state) {
                si.servers.clear();
                si.fetching = state == 0;
                si.error = state == 1 ? "The list of servers could not be fetched." : "";
                si.available = state != 2;
                si.why_off = "The list of servers is not fetched on a test run.";
                appear("none");
                appear("find");
            }
            // The first start's server step offers the list.
            si = {};
            si.available = true;
            si.servers = {alpha, beta};
            login.first_start = true;
            appear("setup2");
            if (!modern) {
                CHECK(seen("##setupfind"));
                click("##setupfind");
                CHECK(seen("##findrefresh")); // the Find servers page
            }
            CHECK(no_errors());
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: login settings preserve an unlisted renderer until the player picks one for next start") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        test::ScratchDir scratch("ui_pack_login_renderer");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ui::LoginView login;
        login.servers_dir = dir / "servers";
        login.ui = login.default_ui = pack;
        login.game_folders = {{"/games/rof2", false, true}};
        std::optional<int> renderer;
        std::vector<int> writes;
        Session s(dir, pack, {}, false);
        s.host.login = &login;
        s.host.find_option = [&](std::string_view key) { return key == "renderer" ? renderer : std::nullopt; };
        s.host.option_choices = [](std::string_view key) {
            return key == "renderer" ? std::vector<std::string>{"Vulkan", "DX12", "OpenGL"} : std::vector<std::string>{};
        };
        s.host.set_option = [&](std::string_view key, int value) {
            if (key != "renderer") return;
            writes.push_back(value);
            renderer = value;
        };
        lua_State* L = s.lua.state();
        // Open the modern combo in place, or the gamepad field and its list on the next frame.
        REQUIRE(luaL_dostring(L, R"lua(
ui.SetSetting('test.login', 'more')
local begin, finish, select = ui.BeginCombo, ui.EndCombo, ui.Selectable
local button, text = ui.InvisibleButton, ui.DrawText
local opened, row = false, 0
ui.BeginCombo = function(id, preview, ...)
  if id == "##renderer" then
    rendererSeen, rendererLabel = true, preview
    if pickRenderer then opened = true; return true end
  end
  return begin(id, preview, ...)
end
ui.EndCombo = function()
  if opened then opened = false; return end
  return finish()
end
ui.Selectable = function(label, ...)
  return select(label, ...) or (opened and label == "DX12")
end
ui.InvisibleButton = function(id, ...)
  local hit = button(id, ...)
  if id == "##renderer" then rendererSeen = true; return hit or pickRenderer end
  if pickRenderer and id == "##row" then row = row + 1; return hit or row == 2 end
  return hit
end
ui.DrawText = function(x, y, r, g, b, a, label, ...)
  if label == "Not listed" or label == "DX12" then rendererLabel = label end
  return text(x, y, r, g, b, a, label, ...)
end
)lua") == LUA_OK);
        s.frames(3);
        CHECK(s.api.replaces("LoginScreen"));
        CHECK(luaL_dostring(L, "assert(not rendererSeen)") == LUA_OK); // No renderer option supplied by the host.
        renderer = -1; // the saved module is outside this install's list
        s.frames(2);
        REQUIRE(luaL_dostring(L, "assert(rendererSeen and rendererLabel == 'Not listed')") == LUA_OK);
        CHECK(writes.empty());
        REQUIRE(luaL_dostring(L, "pickRenderer = true") == LUA_OK);
        s.frames(std::string_view(pack) == "modern" ? 1 : 2);
        REQUIRE(luaL_dostring(L, "pickRenderer = false; rendererLabel = nil") == LUA_OK);
        s.frames(2);
        CHECK(writes == std::vector<int>{1});
        CHECK(luaL_dostring(L, "assert(rendererLabel == 'DX12')") == LUA_OK);
        CHECK_FALSE(s.host.login_action);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}

TEST_CASE("UI packs: the login screen's More options pick the texture pack (hs.Option texture_pack)") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_login_texture_pack_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            s.host.in_game = s.host.ui_ready = false;
            REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end") == LUA_OK);
            // A new server (no saved accounts, so the gamepad pack's More page has no box set list above).
            ui::LoginView login;
            login.servers_dir = dir / "servers";
            login.ui_packs = {{"modern", "Modern", "", "mouse", false, {}}, {"gamepad", "Gamepad", "", "gamepad", false, {}}};
            login.ui = login.default_ui = pack;
            login.game_folders = {{"/games/rof2", false, true}};
            s.host.login = &login;
            int chosen = 0; // Off
            bool asked = false;
            std::vector<int> set;
            s.host.find_option = [&](std::string_view o) -> std::optional<int> {
                if (o != "texture_pack") return std::nullopt;
                asked = true;
                return chosen;
            };
            s.host.option_choices = [](std::string_view o) {
                return o == "texture_pack" ? std::vector<std::string>{"Off", "classic", "default"} : std::vector<std::string>{};
            };
            s.host.set_option = [&](std::string_view o, int v) {
                if (o != "texture_pack") return;
                set.push_back(v);
                chosen = v;
            };
            lua_State* L = s.lua.state();
            // More options open from the first frame; a click on the pack "classic": the modern pack's list entry,
            // the gamepad pack's field and then the second row of its list.
            REQUIRE(luaL_dostring(L, R"lua(
ui.SetSetting('test.login', 'more')
clickPack, rows = false, 0
local selectable, invisible = ui.Selectable, ui.InvisibleButton
ui.Selectable = function(label, ...)
  local hit = selectable(label, ...)
  return hit or (clickPack and label == "classic")
end
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  if not clickPack then return hit end
  if id == "##texpack" then return true end
  if id == "##row" then
    rows = rows + 1
    return hit or rows == 2
  end
  return hit
end
)lua") == LUA_OK);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            CHECK(asked);
            CHECK(set.empty());
            if (std::string(pack) == "modern") {
                // the list drawn as an open combo would draw it (its entries in the row itself: no popup to end)
                REQUIRE(luaL_dostring(L, R"lua(
local begin, finish, faked = ui.BeginCombo, ui.EndCombo, false
ui.BeginCombo = function(id, ...)
  if id == "##texture_pack" and clickPack then faked = true; return true end
  return begin(id, ...)
end
ui.EndCombo = function()
  if faked then faked = false; return end
  return finish()
end
clickPack = true
)lua") == LUA_OK);
                s.frames(1);
            } else {
                REQUIRE(luaL_dostring(L, "clickPack = true") == LUA_OK);
                s.frames(1); // the field opens the list
                REQUIRE(luaL_dostring(L, "rows = 0") == LUA_OK);
                s.frames(1); // its second row
            }
            REQUIRE(luaL_dostring(L, "clickPack = false") == LUA_OK);
            CHECK(set == std::vector<int>{1});
            CHECK(chosen == 1);
            s.frames(2); // the note that it is used from the next start
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: the login screen's More options pick the animation pack (hs.Option animation_pack)") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_login_animation_pack_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            s.host.in_game = s.host.ui_ready = false;
            REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end") == LUA_OK);
            // A new server (no saved accounts, so the gamepad pack's More page has no box set list above).
            ui::LoginView login;
            login.servers_dir = dir / "servers";
            login.ui_packs = {{"modern", "Modern", "", "mouse", false, {}}, {"gamepad", "Gamepad", "", "gamepad", false, {}}};
            login.ui = login.default_ui = pack;
            login.game_folders = {{"/games/rof2", false, true}};
            s.host.login = &login;
            int chosen = 0; // Off
            bool asked = false;
            std::vector<int> set;
            s.host.find_option = [&](std::string_view o) -> std::optional<int> {
                if (o != "animation_pack") return std::nullopt;
                asked = true;
                return chosen;
            };
            s.host.option_choices = [](std::string_view o) {
                return o == "animation_pack" ? std::vector<std::string>{"Off", "classic", "default"} : std::vector<std::string>{};
            };
            s.host.set_option = [&](std::string_view o, int v) {
                if (o != "animation_pack") return;
                set.push_back(v);
                chosen = v;
            };
            lua_State* L = s.lua.state();
            // More options open from the first frame; a click on the pack "classic": the modern pack's list entry,
            // the gamepad pack's field and then the second row of its list.
            REQUIRE(luaL_dostring(L, R"lua(
ui.SetSetting('test.login', 'more')
clickPack, rows = false, 0
local selectable, invisible = ui.Selectable, ui.InvisibleButton
ui.Selectable = function(label, ...)
  local hit = selectable(label, ...)
  return hit or (clickPack and label == "classic")
end
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  if not clickPack then return hit end
  if id == "##animpack" then return true end
  if id == "##row" then
    rows = rows + 1
    return hit or rows == 2
  end
  return hit
end
)lua") == LUA_OK);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            CHECK(asked);
            CHECK(set.empty());
            if (std::string(pack) == "modern") {
                // the list drawn as an open combo would draw it (its entries in the row itself: no popup to end)
                REQUIRE(luaL_dostring(L, R"lua(
local begin, finish, faked = ui.BeginCombo, ui.EndCombo, false
ui.BeginCombo = function(id, ...)
  if id == "##animation_pack" and clickPack then faked = true; return true end
  return begin(id, ...)
end
ui.EndCombo = function()
  if faked then faked = false; return end
  return finish()
end
clickPack = true
)lua") == LUA_OK);
                s.frames(1);
            } else {
                REQUIRE(luaL_dostring(L, "clickPack = true") == LUA_OK);
                s.frames(1); // the field opens the list
                REQUIRE(luaL_dostring(L, "rows = 0") == LUA_OK);
                s.frames(1); // its second row
            }
            REQUIRE(luaL_dostring(L, "clickPack = false") == LUA_OK);
            CHECK(set == std::vector<int>{1});
            CHECK(chosen == 1);
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: the login screen's More options pick the character select scene (hs.Option select_scene)") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_login_select_scene_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            s.host.in_game = s.host.ui_ready = false;
            REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end") == LUA_OK);
            // A new server (no saved accounts, so the gamepad pack's More page has no box set list above).
            ui::LoginView login;
            login.servers_dir = dir / "servers";
            login.ui_packs = {{"modern", "Modern", "", "mouse", false, {}}, {"gamepad", "Gamepad", "", "gamepad", false, {}}};
            login.ui = login.default_ui = pack;
            login.game_folders = {{"/games/rof2", false, true}};
            s.host.login = &login;
            int chosen = 0; // Hailstone's
            bool asked = false;
            std::vector<int> set;
            s.host.find_option = [&](std::string_view o) -> std::optional<int> {
                if (o != "select_scene") return std::nullopt;
                asked = true;
                return chosen;
            };
            s.host.option_choices = [](std::string_view o) {
                return o == "select_scene" ? std::vector<std::string>{"Hailstone", "classic", "default"} : std::vector<std::string>{};
            };
            s.host.set_option = [&](std::string_view o, int v) {
                if (o != "select_scene") return;
                set.push_back(v);
                chosen = v;
            };
            lua_State* L = s.lua.state();
            // More options open from the first frame; a click on the scene "classic": the modern pack's list entry,
            // the gamepad pack's field and then the second row of its list.
            REQUIRE(luaL_dostring(L, R"lua(
ui.SetSetting('test.login', 'more')
clickPack, rows = false, 0
local selectable, invisible = ui.Selectable, ui.InvisibleButton
ui.Selectable = function(label, ...)
  local hit = selectable(label, ...)
  return hit or (clickPack and label == "classic")
end
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  if not clickPack then return hit end
  if id == "##selectscene" then return true end
  if id == "##row" then
    rows = rows + 1
    return hit or rows == 2
  end
  return hit
end
)lua") == LUA_OK);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            CHECK(asked);
            CHECK(set.empty());
            if (std::string(pack) == "modern") {
                // the list drawn as an open combo would draw it (its entries in the row itself: no popup to end)
                REQUIRE(luaL_dostring(L, R"lua(
local begin, finish, faked = ui.BeginCombo, ui.EndCombo, false
ui.BeginCombo = function(id, ...)
  if id == "##select_scene" and clickPack then faked = true; return true end
  return begin(id, ...)
end
ui.EndCombo = function()
  if faked then faked = false; return end
  return finish()
end
clickPack = true
)lua") == LUA_OK);
                s.frames(1);
            } else {
                REQUIRE(luaL_dostring(L, "clickPack = true") == LUA_OK);
                s.frames(1); // the field opens the list
                REQUIRE(luaL_dostring(L, "rows = 0") == LUA_OK);
                s.frames(1); // its second row
            }
            REQUIRE(luaL_dostring(L, "clickPack = false") == LUA_OK);
            CHECK(set == std::vector<int>{1});
            CHECK(chosen == 1);
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: the login screen's settings change the display mode and resolution (hs.Option window_mode)") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_login_window_mode_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        {
            Session s(dir, pack);
            s.host.in_game = s.host.ui_ready = false;
            REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end") == LUA_OK);
            ui::LoginView login;
            login.servers_dir = dir / "servers";
            login.ui_packs = {{"modern", "Modern", "", "mouse", false, {}}, {"gamepad", "Gamepad", "", "gamepad", false, {}}};
            login.ui = login.default_ui = pack;
            login.game_folders = {{"/games/rof2", false, true}};
            s.host.login = &login;
            int mode = 0, resolution = 1; // windowed, the second size
            std::vector<std::pair<std::string, int>> set;
            bool asked_mode = false, asked_resolution = false;
            s.host.find_option = [&](std::string_view o) -> std::optional<int> {
                if (o == "window_mode") {
                    asked_mode = true;
                    return mode;
                }
                if (o == "resolution") {
                    asked_resolution = true;
                    return resolution;
                }
                return std::nullopt;
            };
            s.host.option_choices = [](std::string_view o) {
                return o == "resolution" ? std::vector<std::string>{"1280 x 720", "1920 x 1080"} : std::vector<std::string>{};
            };
            s.host.set_option = [&](std::string_view o, int v) {
                set.emplace_back(std::string(o), v);
                if (o == "window_mode") mode = v;
            };
            lua_State* L = s.lua.state();
            // The settings open from the first frame; then a click on Borderless: the modern pack's list entry, the
            // gamepad pack's field and then the second row of its list.
            REQUIRE(luaL_dostring(L, R"lua(
ui.SetSetting('test.login', 'more')
clickMode, rows = false, 0
local selectable, invisible = ui.Selectable, ui.InvisibleButton
ui.Selectable = function(label, ...)
  local hit = selectable(label, ...)
  return hit or (clickMode and label == "Borderless Fullscreen")
end
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  if not clickMode then return hit end
  if id == "##windowmode" then return true end
  if id == "##row" then
    rows = rows + 1
    return hit or rows == 2
  end
  return hit
end
)lua") == LUA_OK);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            CHECK(asked_mode);
            CHECK(asked_resolution);
            CHECK(set.empty());
            if (std::string(pack) == "modern") {
                REQUIRE(luaL_dostring(L, R"lua(
local begin, finish, faked = ui.BeginCombo, ui.EndCombo, false
ui.BeginCombo = function(id, ...)
  if id == "##window_mode" and clickMode then faked = true; return true end
  return begin(id, ...)
end
ui.EndCombo = function()
  if faked then faked = false; return end
  return finish()
end
clickMode = true
)lua") == LUA_OK);
                s.frames(1);
            } else {
                REQUIRE(luaL_dostring(L, "clickMode = true") == LUA_OK);
                s.frames(1); // the field opens the list
                REQUIRE(luaL_dostring(L, "rows = 0") == LUA_OK);
                s.frames(1); // its second row
            }
            REQUIRE(luaL_dostring(L, "clickMode = false") == LUA_OK);
            CHECK(set == std::vector<std::pair<std::string, int>>{{"window_mode", 1}});
            CHECK(mode == 1);
            s.frames(2); // (borderless: the resolution shown as the desktop's)
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: the marketplace draws its shelves, details and pages from a filled store") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_marketplace_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            auto& m = s.conn.marketplace();
            for (std::uint32_t i = 0; i < 6; ++i) {
                net::MarketplaceEntry e;
                e.id = 100 + i;
                e.name = "Item " + std::to_string(i);
                e.category = i < 3 ? "Gear/Head" : "Fun";
                e.price = 10 * (i + 1);
                e.description = "Line one<BR>marketid=101";
                e.is_new = i == 0;
                e.is_featured = i == 4;
                e.was_price = i == 2 ? 99 : 0;
                e.available_until = i == 1 ? 4102444800 : -1;
                e.item_of_week = i == 4;
                m.catalog.push_back(e);
            }
            m.window.populate(m.catalog, true);
            for (std::uint32_t i = 0; i < 6; ++i) m.window.apply_state(m.catalog, {100 + i, 0, i == 0 ? 1001u : 0u, 0, i == 3 ? "Maker" : ""});
            m.window.rebuild_tree(true);
            m.window.refilter(m.catalog);
            m.wallet = 25;
            m.open = true;
            lua_State* L = s.lua.state();
            // The landing page, the grid, the list, then the confirmation and result pages.
            for (int step = 0; step < 6; ++step) {
                INFO(step);
                if (step == 1) m.window.click_category(m.catalog, 1);
                if (step == 2) m.window.set_view(game::MarketplaceView::List);
                if (step == 3) m.window.page = game::MarketplacePage::TaxInfo;
                if (step == 4) m.window.page = game::MarketplacePage::Confirm;
                if (step == 5) {
                    m.window.page = game::MarketplacePage::Results;
                    m.result_text = "Done.";
                    m.window.preview_tab = true;
                }
                s.frames(2);
                CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            }
            REQUIRE(luaL_dostring(L, "local n = hs.ListInfo('MarketplaceWnd', 'MKPW_CategoriesTree') return n") == LUA_OK);
            CHECK(lua_tointeger(L, -1) >= 4);
            lua_settop(L, 0);
        }
        ImGui::DestroyContext(ctx);
    }
}

namespace {

// spells_us.txt lines: id and name (the rest 0).
std::shared_ptr<game::SpellTable> book_spells() {
    auto line = [](const char* id, const char* name) {
        std::vector<std::string> f(237, "0");
        f[0] = id;
        f[1] = name;
        std::string out;
        for (std::size_t i = 0; i < f.size(); ++i) out += (i ? "^" : "") + f[i];
        return out;
    };
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(line("200", "Minor Healing") + "\n" + line("201", "Courage") + "\n" + line("202", "Strike")) == 3);
    return table;
}

} // namespace

TEST_CASE("UI packs: the spell book's sets and set editor draw; hs.SaveSpellSet / EditSpellSet save, memorizing nothing") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_spellsets_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            // the book opens only in a zone (CSpellBookWnd::AboutToShow): the mock EQEmu's connection in place of
            // the session's own
            hailstone::test::Rig rig;
            REQUIRE(rig.to_zone());
            auto& conn = rig.conn;
            s.host.conn = &conn;
            conn.set_spell_table_for_test(book_spells());
            REQUIRE(conn.profile());
            net::PlayerProfile pp = *conn.profile();
            pp.class_ = 2; // a cleric: the book opens
            conn.set_profile_for_test(pp);
            for (std::uint32_t i = 0; i < 3; ++i)
                conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{i, 200 + i, net::kMemScribe, 0}));
            REQUIRE(conn.spell_state().book[2] == 202);
            lua_State* L = s.lua.state();
            auto run = [&](const char* code) {
                INFO(code);
                REQUIRE(luaL_dostring(L, code) == LUA_OK);
            };
            auto number = [&](const char* code) -> lua_Integer {
                run(code);
                lua_Integer v = lua_isinteger(L, -1) ? lua_tointeger(L, -1) : -100;
                lua_settop(L, 0);
                return v;
            };
            const auto& sets = conn.spell_loadouts();
            const auto gems_before = conn.spell_state().gems;
            // Saved from a table, not the gems: a spell not in the book (999) is kept; nil, -1, negatives and
            // non-numbers are empty gems.
            CHECK(number("return hs.SaveSpellSet('Heals', { 200, -1, 201, nil, 999 })") == 1);
            CHECK(sets.at(0).name == "Heals");
            CHECK(sets.at(0).spells[0] == 200);
            CHECK(sets.at(0).spells[1] == -1);
            CHECK(sets.at(0).spells[2] == 201);
            CHECK(sets.at(0).spells[3] == -1);
            CHECK(sets.at(0).spells[4] == 999);
            CHECK(number("return hs.SaveSpellSet('', { 200 }) or -1") == -1);
            CHECK(number("return hs.EditSpellSet(1, 'Alpha', { 'x', 202, -5 })") == 1);
            CHECK(sets.at(0).name == "Alpha");
            CHECK(sets.at(0).spells[0] == -1);
            CHECK(sets.at(0).spells[1] == 202);
            CHECK(sets.at(0).spells[2] == -1);
            CHECK(number("return hs.EditSpellSet(2, 'Beta', {}) or -1") == -1); // set 2 is not in use
            CHECK(number("return hs.SaveSpellSet('Pulls', { 202, 201 })") == 2);
            // nothing was memorized: no gem, no memorize, no set being memorized
            for (int g = 0; g < game::kSpellGems; ++g)
                CHECK(conn.spell_state().gems[static_cast<std::size_t>(g)].spell ==
                      gems_before[static_cast<std::size_t>(g)].spell);
            CHECK_FALSE(conn.spell_state().memorizing.has_value());
            CHECK_FALSE(conn.memorizing_set());
            run("local t = hs.SpellSets() assert(t[1].name == 'Alpha' and t[1].spells[2] == 202 and t[2].name == 'Pulls')");

            // The views: the list of sets, the editor of set 1, a new set, a new set from the gems, back.
            run("hs.ShowWindow('SpellBookWnd', true)");
            REQUIRE(conn.spell_book_open());
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            const bool modern = std::string(pack) == "modern";
            const char* views[] = {"sets", "1", "new", "gems", "2"};
            const char* gamepad_views[] = {"sets", "edit1", "editnew", "edit2", "book"};
            for (int v = 0; v < 5; ++v) {
                std::string code = modern ? std::string("ui.SetSetting('test.book.edit', '") + views[v] + "')"
                                          : std::string("ui.SetSetting('test.book.view', '") + gamepad_views[v] + "')";
                if (modern && v == 0) code = "ui.SetSetting('test.book.tab', 'sets')";
                INFO(code);
                run(code.c_str());
                s.frames(3);
                CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            }
            CHECK(ImGui::FindWindowByName(modern ? "###modern.SpellBookWnd" : "Spell Book") != nullptr);
            // all ten in use: a new name is refused, an existing one still saves
            for (int i = 0; i < 8; ++i) {
                std::string code = "return hs.SaveSpellSet('Set" + std::to_string(i) + "', { 200 })";
                CHECK(number(code.c_str()) > 0);
            }
            CHECK(number("return hs.SaveSpellSet('Eleventh', { 200 }) or -1") == -1);
            CHECK(number("return hs.SaveSpellSet('pulls', { 201 })") > 0);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

// Two widgets of one window with the same ID make ImGui's "conflicting ID" popup show when either is hovered: the
// Memorized filter and the details pane's Memorize button were both "##mem". The mouse crosses the whole book (in
// the details view, a spell selected) and no hovered item may share its ID.
// A row's Remove in the add-ons card asks first, then removes: the question must open (it was opened from inside the
// row's ID scope while drawn at the window's, so it never showed and nothing was removed), for a script and a plugin.
TEST_CASE("UI packs (modern): an add-on's Remove asks, and its answer removes that add-on") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_addon_remove_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        s.host.in_game = s.host.ui_ready = false;
        lua_State* L = s.lua.state();
        // The pane shows the picked row's Remove only, so each row is picked first (its ui.Selectable "##row"). A
        // button or row labelled `press` reports a click at its `press_at`th drawing in a frame; the texts drawn are kept.
        REQUIRE(luaL_dostring(L, R"(
            hs.InGame = function() return false end
            press, press_at, seen, texts = nil, 0, 0, {}
            local b, t, sel = ui.Button, ui.Text, ui.Selectable
            ui.Selectable = function(l, ...)
              local r = sel(l, ...)
              if l == press then
                seen = seen + 1
                if seen == press_at then return true end
              end
              return r
            end
            ui.Button = function(l, ...)
              local r = b(l, ...)
              if l == press then
                seen = seen + 1
                if seen == press_at then return true end
              end
              return r
            end
            ui.Text = function(x, ...) texts[#texts + 1] = tostring(x) return t(x, ...) end
            -- P.Muted (a question's note) draws its text with TextColored, the whole text in one call
            local tc = ui.TextColored
            ui.TextColored = function(r, g, b, a, x, ...) texts[#texts + 1] = tostring(x) return tc(r, g, b, a, x, ...) end
            ui.SetSetting('test.addontab', 'mine')
        )") == LUA_OK);
        ui::LoginView login;
        login.servers_dir = dir / "servers";
        login.ui = login.default_ui = "modern";
        login.addons.open = true;
        for (const char* kind : {"script", "plugin"}) {
            ui::AddonRowView r;
            r.name = std::string("my") + kind;
            r.kind = kind;
            r.group = "installed";
            r.version = "1.0.0";
            r.can_remove = true;
            login.addons.rows.push_back(r);
        }
        // A hand-placed script (row 3, drawn after the installed ones): its Remove asks with its warning, and the
        // question's button is Delete; the key that goes is the manual one.
        ui::AddonRowView byhand;
        byhand.name = "byhand";
        byhand.kind = "script";
        byhand.group = "manual";
        byhand.can_remove = true;
        byhand.remove_warning = "byhand.lua is deleted for good. This cannot be undone.";
        login.addons.rows.push_back(byhand);
        s.host.login = &login;
        s.frames(3);
        REQUIRE(ImGui::FindWindowByName("UI errors") == nullptr);
        auto asked = [&](const std::string& q) {
            REQUIRE(luaL_dostring(L, "return table.concat(texts, '|')") == LUA_OK);
            const std::string all = lua_tostring(L, -1);
            lua_settop(L, 0);
            return all.find(q) != std::string::npos;
        };
        int row = 0;
        for (const char* name : {"myscript", "myplugin"}) {
            INFO(name);
            ++row;
            s.host.login_action.reset();
            // Pick the row, then its Remove in the pane (the question's Remove is drawn after it).
            REQUIRE(luaL_dostring(L, ("press, press_at, seen, texts = '##row', " + std::to_string(row) + ", 0, {}").c_str())
                    == LUA_OK);
            s.frames(1);
            REQUIRE(luaL_dostring(L, "press, press_at, seen, texts = 'Remove', 1, 0, {}") == LUA_OK);
            s.frames(1);
            REQUIRE(luaL_dostring(L, "press, seen, texts = nil, 0, {}") == LUA_OK);
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            CHECK(asked(std::string("Remove ") + name + "?"));
            CHECK_FALSE(s.host.login_action);
            // The question's Remove: the second Remove drawn in the frame.
            REQUIRE(luaL_dostring(L, "press, press_at, seen, texts = 'Remove', 2, 0, {}") == LUA_OK);
            s.frames(1);
            REQUIRE(luaL_dostring(L, "press, seen = nil, 0") == LUA_OK);
            CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::AddonRemove));
            CHECK(login.addons.choice == name);
            s.frames(2);
        }
        {
            INFO("byhand");
            s.host.login_action.reset();
            REQUIRE(luaL_dostring(L, "press, press_at, seen, texts = '##row', 3, 0, {}") == LUA_OK);
            s.frames(1);
            REQUIRE(luaL_dostring(L, "press, press_at, seen, texts = 'Remove', 1, 0, {}") == LUA_OK);
            s.frames(1);
            REQUIRE(luaL_dostring(L, "press, seen, texts = nil, 0, {}") == LUA_OK);
            s.frames(2);
            CHECK(asked("Remove byhand?"));
            CHECK(asked("byhand.lua is deleted for good. This cannot be undone."));
            CHECK_FALSE(s.host.login_action);
            REQUIRE(luaL_dostring(L, "press, press_at, seen, texts = 'Delete', 1, 0, {}") == LUA_OK);
            s.frames(1);
            REQUIRE(luaL_dostring(L, "press, seen = nil, 0") == LUA_OK);
            CHECK(s.host.login_action == static_cast<int>(ui::LoginAction::AddonRemove));
            CHECK(login.addons.choice == "manual:script:byhand");
            s.frames(2);
        }
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): no two of the spell book's widgets share an ID") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_spellbook_ids_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().ConfigDebugHighlightIdConflicts = true;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        hailstone::test::Rig rig;
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        s.host.conn = &conn;
        conn.set_spell_table_for_test(book_spells());
        REQUIRE(conn.profile());
        net::PlayerProfile pp = *conn.profile();
        pp.class_ = 2; // a cleric: the book opens
        conn.set_profile_for_test(pp);
        for (std::uint32_t i = 0; i < 3; ++i)
            conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{i, 200 + i, net::kMemScribe, 0}));
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, "hs.ShowWindow('SpellBookWnd', true) ui.SetSetting('test.book.tab', 'details')"
                                 " ui.SetSetting('test.book.select', '200')") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        ImGuiWindow* book = ImGui::FindWindowByName("###modern.SpellBookWnd");
        REQUIRE(book != nullptr);
        const ImVec2 at = book->Pos, size = book->Size;
        ImGuiContext& g = *ImGui::GetCurrentContext();
        int conflicts = 0;
        for (float y = at.y + 4; y < at.y + size.y; y += 12) { // widgets here are 24 px tall or more
            for (float x = at.x + 4; x < at.x + size.x; x += 16) {
                ImGui::GetIO().AddMousePosEvent(x, y);
                s.frames(1);
                if (g.DebugDrawIdConflictsId != 0) {
                    ++conflicts;
                    MESSAGE("conflicting ID hovered at " << x - at.x << ", " << y - at.y);
                }
            }
        }
        CHECK(conflicts == 0);
    }
    ImGui::DestroyContext(ctx);
}

// With every usable gem full, the details pane's Memorize button (and a double-click, which takes the same gem) has
// no empty gem to use. A gem picked in the strip takes the spell in place of its own when Hailstone's
// replace_gem_spell is on ("Replace gem N"); off, the button stays "No free gem" and does nothing, as the original
// memorizes only into an empty gem. (A bug report: a bard with twelve full gems could only memorize after forgetting
// one.)
TEST_CASE("UI packs (modern): the spell book's Memorize replaces the spell of a picked full gem") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    for (bool replace : {true, false}) {
        INFO("replace_gem_spell " << replace);
        hailstone::test::ScratchDir dir_scratch("ui_pack_spellbook_replace_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / "modern", fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, "modern");
            hailstone::test::Rig rig;
            REQUIRE(rig.to_zone());
            auto& conn = rig.conn;
            s.host.conn = &conn;
            s.host.get_option = [replace](std::string_view o) { return o == "replace_gem_spell" ? (replace ? 1 : 0) : 0; };
            s.host.find_option = [replace](std::string_view o) -> std::optional<int> {
                if (o == "replace_gem_spell") return replace ? 1 : 0;
                return std::nullopt;
            };
            // spells 200..212 scribed into book slots 0..12; 200.. memorized into every usable gem, 212 left over
            std::string lines;
            for (int i = 0; i <= 12; ++i) {
                std::vector<std::string> f(237, "0");
                f[0] = std::to_string(200 + i);
                f[1] = "Spell " + std::to_string(i);
                for (std::size_t k = 0; k < f.size(); ++k) lines += (k ? "^" : "") + f[k];
                lines += "\n";
            }
            auto table = std::make_shared<game::SpellTable>();
            REQUIRE(table->parse(lines) == 13);
            conn.set_spell_table_for_test(table);
            REQUIRE(conn.profile());
            net::PlayerProfile pp = *conn.profile();
            pp.class_ = 2; // a cleric: the book opens
            conn.set_profile_for_test(pp);
            for (std::uint32_t i = 0; i <= 12; ++i)
                conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{i, 200 + i, net::kMemScribe, 0}));
            const int usable = conn.usable_gems();
            REQUIRE(usable >= 3);
            for (int g = 0; g < usable; ++g)
                conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{
                    static_cast<std::uint32_t>(g), 200 + static_cast<std::uint32_t>(g), net::kMemMemorize, 0}));
            conn.set_sitting(true);
            lua_State* L = s.lua.state();
            REQUIRE(luaL_dostring(L, "hs.ShowWindow('SpellBookWnd', true) ui.SetSetting('test.book.tab', 'details')"
                                     " ui.SetSetting('test.book.select', '212') ui.SetSetting('test.book.gem', '3')") ==
                    LUA_OK);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            ImGuiWindow* book = ImGui::FindWindowByName("###modern.SpellBookWnd");
            REQUIRE(book != nullptr);
            // the mouse over the Memorize button, found by its ID
            ImGuiContext& g = *ImGui::GetCurrentContext();
            const ImGuiID button = book->GetID("##memorize");
            bool over = false;
            const ImVec2 at = book->Pos, size = book->Size;
            for (float y = at.y + 4; y < at.y + size.y && !over; y += 12) {
                for (float x = at.x + 4; x < at.x + size.x && !over; x += 16) {
                    ImGui::GetIO().AddMousePosEvent(x, y);
                    s.frames(1);
                    over = g.HoveredId == button;
                }
            }
            REQUIRE(over);
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            s.frames(1);
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            if (replace) {
                REQUIRE(conn.spell_state().memorizing.has_value());
                CHECK(conn.spell_state().memorizing->gem == 2);
                CHECK(conn.spell_state().memorizing->spell == 212);
                CHECK(conn.spell_state().gems[2].spell == 202); // kept until the server answers
            } else {
                CHECK_FALSE(conn.spell_state().memorizing.has_value());
            }
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: inventory buttons open appearance and armor dye") {
    struct Control {
        const char* modern_id;
        const char* gamepad_id;
        const char* screen;
        const char* modern_window;
        const char* gamepad_window;
    };
    constexpr Control appearance{"##IW_FacePick", "##facepick", "PlayerCustomizationWnd",
                                 "###modern.PlayerCustomizationWnd", "Set Appearance"};
    constexpr Control dye{"##IW_Tinting", "##IW_Tinting", "BodyTintWnd", "###modern.BodyTintWnd", "Armor Dye"};
    auto check_control = [](std::string_view pack, const Control& control) {
        INFO(pack);
        INFO(control.screen);
        const bool gamepad = pack == "gamepad";
        hailstone::test::ScratchDir scratch("ui_pack_inventory_customization");
        const auto dir = scratch.path();
        const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui";
        fs::create_directories(dir / "game");
        fs::copy(source / pack, dir / pack, fs::copy_options::recursive);
        std::ofstream(dir / "UI_Test_Server.ini") << "[Tips]\nShowTips=0\nShowTOTD=0\n";

        ImGuiContext* ctx = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad | ImGuiBackendFlags_RendererHasTextures;
        {
            hailstone::test::Rig rig;
            REQUIRE(rig.to_zone());
            Session s(dir, std::string(pack));
            s.host.conn = &rig.conn;
            int preview_requests = 0;
            s.host.item_preview_image = [&](int width, int height, int view) -> void* {
                CHECK(view == app::UiHost::kArmorDyePreviewView);
                CHECK(width > 0);
                CHECK(height > 0);
                ++preview_requests;
                return nullptr; // the headless UI has no GPU texture
            };
            auto* L = s.lua.state();
            lua_pushstring(L, gamepad ? control.gamepad_id : control.modern_id);
            lua_setglobal(L, "inventoryControlId");
            REQUIRE(luaL_dostring(L, R"lua(
local invisible = ui.InvisibleButton
ui.InvisibleButton = function(id, ...)
  local clicked = invisible(id, ...)
  if id == inventoryControlId then
    local x0, y0, x1, y1 = ui.GetItemRect()
    inventoryControl = {ui.GetItemID(), (x0 + x1) / 2, (y0 + y1) / 2}
  end
  return clicked
end
)lua") == LUA_OK);
            s.api.show("TipWindow", false);
            s.api.show("InventoryWindow", true);
            s.frames(30); // past the gamepad's settling time after inventory takes focus
            CHECK_FALSE(s.api.shown(control.screen));
            CHECK(preview_requests == 0);
            REQUIRE(luaL_dostring(L, "return table.unpack(assert(inventoryControl))") == LUA_OK);
            const auto button_id = static_cast<ImGuiID>(lua_tointeger(L, -3));
            const auto x = static_cast<float>(lua_tonumber(L, -2));
            const auto y = static_cast<float>(lua_tonumber(L, -1));
            lua_settop(L, 0);
            REQUIRE(button_id != 0);

            if (gamepad) {
                auto* inventory = ImGui::FindWindowByName("Inventory");
                REQUIRE(inventory);
                ImGui::FocusWindow(inventory);
                ImGui::SetFocusID(button_id, inventory);
                ImGui::SetNavCursorVisible(true);
                s.frames(1);
                io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
                s.frames(1);
                io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
            } else {
                io.AddMousePosEvent(x, y);
                s.frames(1);
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                s.frames(1);
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            }
            s.frames(2);
            CHECK(s.api.shown("InventoryWindow"));
            CHECK(s.api.shown(control.screen));
            auto* dialog = ImGui::FindWindowByName(gamepad ? control.gamepad_window : control.modern_window);
            CHECK((dialog && dialog->Active));
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            if (std::string_view(control.screen) == "BodyTintWnd") {
                CHECK(preview_requests > 0);
                CHECK(s.api.click_child("InventoryWindow", "IW_Tinting"));
                CHECK(s.api.shown(control.screen));
                s.api.show("InventoryWindow", false);
                CHECK(s.api.shown(control.screen));
                s.api.show(control.screen, false);
                const int previous_requests = preview_requests;
                s.frames(2);
                CHECK(preview_requests == previous_requests);
            } else {
                CHECK(preview_requests == 0);
            }
        }
        ImGui::DestroyContext(ctx);
    };
    for (const std::string_view pack : {"modern", "gamepad"}) {
        check_control(pack, appearance);
        check_control(pack, dye);
    }
}

TEST_CASE("UI packs: the inventory's alternate currencies draw, and a row selects the stock list's row") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_currency_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);

        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            std::vector<net::AltCurrencyEntry> entries{{31, 22000, 1500, 1000, true}, {32, 22001, 1501, 500, true}};
            s.conn.receive_zone_packet_for_test(net::encode_alt_currency_populate(entries));
            s.conn.receive_zone_packet_for_test(net::encode_alt_currency_update({31, 7}));
            lua_State* L = s.lua.state();
            REQUIRE(luaL_dostring(L, "ui.SetSetting('test.inv.page', 'currency') hs.ShowWindow('InventoryWindow', true)") ==
                    LUA_OK);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            // the page keeps the stock Display Missing off with nothing held (modern: Show all off)
            REQUIRE(luaL_dostring(L, "return (select(2, hs.ChildState('InventoryWindow', 'AltCurr_DisplayMissingButton')))") ==
                    LUA_OK);
            CHECK_FALSE(lua_toboolean(L, -1));
            lua_settop(L, 0);
            REQUIRE(luaL_dostring(L, "hs.ListClick('InventoryWindow', 'AltCurr_PointList', 0, 'left') "
                                     "return (hs.ChildState('InventoryWindow', 'AltCurr_CreateItemButton'))") == LUA_OK);
            CHECK(lua_toboolean(L, -1)); // 31, held: Claim is on
            lua_settop(L, 0);
            // Reclaim is on for a currency with an item, none of it carried (CInventoryWnd 0x690100)
            REQUIRE(luaL_dostring(L, "return (hs.ChildState('InventoryWindow', 'AltCurr_ReclaimButton'))") == LUA_OK);
            CHECK(lua_toboolean(L, -1));
            lua_settop(L, 0);
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

// Hailstone's Find window (app/lua_ui_find.cpp): the find key's state opens it (modern: the map on its Find page;
// gamepad: a window of its own), it draws the zone's NPCs, and the map closing closes it.
TEST_CASE("UI packs: the Find window draws the zone's NPCs and follows hs.FindOpen") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_find_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);

        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            auto& world = s.conn.world_for_test();
            auto add = [&](std::uint32_t id, const char* name, std::uint8_t cls, float x) {
                game::Spawn sp;
                sp.id = id;
                sp.name = name;
                sp.class_id = cls;
                sp.is_npc = true;
                sp.position = {x, 0, 0};
                world.spawns[id] = sp;
            };
            add(2, "Arms_Dealer01", 41, 10);
            add(3, "Banker_Bob00", 40, 20);
            add(4, "Wilt00", 20, 30);
            ++world.spawn_set_serial;
            lua_State* L = s.lua.state();
            REQUIRE(luaL_dostring(L, "ui.SetSetting('map.npcMarks', '1') hs.FindOpen(true)") == LUA_OK);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            if (std::string(pack) == "modern") {
                CHECK(s.api.shown("MapViewWnd")); // the map opened on its Find page
                REQUIRE(luaL_dostring(L, "hs.ShowWindow('MapViewWnd', false)") == LUA_OK);
                s.frames(2);
                CHECK_FALSE(s.host.find_open); // the map closing closed Find
                REQUIRE(luaL_dostring(L, "hs.FindOpen(true)") == LUA_OK);
                s.frames(2);
                CHECK(s.api.shown("MapViewWnd"));
                s.host.find_open = false; // the find key again: the map goes
                s.frames(2);
                CHECK_FALSE(s.api.shown("MapViewWnd"));
            } else {
                REQUIRE(luaL_dostring(L, "hs.FindOpen(false)") == LUA_OK);
                s.frames(2);
            }
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

// The modern extended target window as a library (ui/modern/lib/xtarget.lua): a window of the same name that calls
// it with a row part gets its style and draw called for each filled slot, with the slot number, and draws cleanly.
TEST_CASE("UI packs (modern): lib/xtarget.lua takes a plugin's part on each extended target row") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_xtarget_lib_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    // The test's window, a plugin's (its own folder of windows), takes the pack's place.
    fs::create_directories(dir / "plug");
    std::ofstream(dir / "plug" / "xtarget_cover.lua") << R"lua(
local xtarget = dofile("lib/xtarget.lua")
drawn, styled = {}, {}
ui.window("Extended Target", function()
  xtarget.window({ width = 262, row = { width = 52,
    style = function(r) styled[#styled + 1] = r.n return r.n == 1 and { alpha = 0.45, strike = true, tag = { "IGNORED" } } or nil end,
    draw = function(r, x0, y0, x1, y1, s) drawn[#drawn + 1] = string.format("%d:%s:%d", r.n, r.name, math.floor(x1 - x0 + 0.5)) end,
  } })
end)
)lua";
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        for (auto [slot, id, name] : {std::tuple{0u, 101u, std::string("a gnoll")}, std::tuple{1u, 102u, std::string("a pup")}}) {
            ByteWriter b;
            b.le<std::uint32_t>(5);
            b.le<std::uint32_t>(1);
            b.le<std::uint32_t>(slot);
            b.le<std::uint8_t>(1);
            b.le<std::uint32_t>(id);
            b.fixed_string(name, name.size() + 1);
            s.conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::XTargetResponse), b.take()));
            game::Spawn& m = s.conn.world_for_test().spawns[id];
            m.id = id;
            m.name = name;
            m.is_npc = true;
            m.hp_percent = 80;
        }
        s.lua.set_folders({{"plug", dir / "plug"}});
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, "hs.ShowWindow('ExtendedTargetWnd', true)") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        // (the plugin's globals are its own: run in them)
        REQUIRE(luaL_loadstring(L, "return table.concat(drawn, ','), #styled") == LUA_OK);
        s.lua.push_folder_env_for_test("plug");
        lua_setupvalue(L, -2, 1);
        REQUIRE(lua_pcall(L, 0, 2, 0) == LUA_OK);
        std::string out = lua_tostring(L, -2) ? lua_tostring(L, -2) : "";
        INFO(out);
        CHECK(out.find("0:a gnoll:") != std::string::npos);
        CHECK(out.find("1:a pup:") != std::string::npos);
        CHECK(out.find("0:a gnoll:52") != std::string::npos); // the part's width, at UI scale 1
        CHECK(out.find("2:") == std::string::npos);          // an empty slot gets no part
        CHECK(lua_tointeger(L, -1) >= 2);
        lua_settop(L, 0);
    }
    ImGui::DestroyContext(ctx);
}

// The modern pet window as a library (ui/modern/lib/pet.lua): a window of the same name that calls it with new options
// each frame, as a plugin's does, gets its part measured and drawn every frame, and the window draws cleanly.
TEST_CASE("UI packs (modern): lib/pet.lua takes a plugin's part with new options each frame") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_pet_lib_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    fs::create_directories(dir / "plug");
    std::ofstream(dir / "plug" / "pet_cover.lua") << R"lua(
local pet = dofile("lib/pet.lua")
measured, drawn = 0, 0
ui.window("Pet", function()
  pet.window({ width = 300, fold = "test.pet.commandsOpen", extra = {
    height = function() measured = measured + 1 return 20 end,
    draw = function(x, y, w, s) drawn = drawn + 1 return y + 20 * s end,
  } })
end)
)lua";
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        s.lua.set_folders({{"plug", dir / "plug"}});
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, "hs.ShowWindow('PetInfoWindow', true)") == LUA_OK);
        constexpr int kFrames = 3;
        s.frames(kFrames);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        // (the plugin's globals are its own: run in them)
        REQUIRE(luaL_loadstring(L, "return measured, drawn") == LUA_OK);
        s.lua.push_folder_env_for_test("plug");
        lua_setupvalue(L, -2, 1);
        REQUIRE(lua_pcall(L, 0, 2, 0) == LUA_OK);
        CHECK(lua_tointeger(L, -2) >= kFrames - 1);
        CHECK(lua_tointeger(L, -1) >= kFrames - 1);
        lua_settop(L, 0);
    }
    ImGui::DestroyContext(ctx);
}

// The modern extended target window: a row for every slot the server gives, an empty one too (its right click is how
// an empty slot gets a type, Current Target among them), sized to its rows until the player sizes the frame; a frame
// shorter than its rows scrolls them.
TEST_CASE("UI packs (modern): the extended target window shows empty slots and scrolls when sized short") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_xtarget_rows_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        // Five slots, the first holding a gnoll; the other four empty.
        ByteWriter b;
        b.le<std::uint32_t>(5);
        b.le<std::uint32_t>(1);
        b.le<std::uint32_t>(0);
        b.le<std::uint8_t>(1);
        b.le<std::uint32_t>(101);
        b.fixed_string("a gnoll", 8);
        s.conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::XTargetResponse), b.take()));
        game::Spawn& m = s.conn.world_for_test().spawns[101];
        m.id = 101;
        m.name = "a gnoll";
        m.is_npc = true;
        m.hp_percent = 80;
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, "hs.ShowWindow('ExtendedTargetWnd', true)") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        auto rows = []() -> ImGuiWindow* {
            for (ImGuiWindow* win : GImGui->Windows)
                if (std::string_view(win->Name).find("/##xtrows") != std::string_view::npos) return win;
            return nullptr;
        };
        ImGuiWindow* area = rows();
        REQUIRE(area != nullptr);
        // Five rows of 30 + 3 pixels at scale 1: the four empty slots are drawn too, and the frame fits them.
        CHECK(area->ContentSize.y >= 5 * 33 - 4);
        CHECK(area->ScrollMax.y == doctest::Approx(0.0f));
        // A frame the player made short: the same rows, scrolling.
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.size.ExtendedTargetWnd', '210,90')") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        area = rows();
        REQUIRE(area != nullptr);
        CHECK(area->ContentSize.y >= 5 * 33 - 4);
        CHECK(area->ScrollMax.y > 0.0f);
    }
    ImGui::DestroyContext(ctx);
}

// The modern extended target window with the most slots (20): six rows tall by default, the rest scrolling; Auto
// expand (hud.expand.ExtendedTargetWnd, the slot menu's row and the frame's) grows it down to the last filled slot.
TEST_CASE("UI packs (modern): the extended target window starts six rows tall and Auto expand grows it to its targets") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_xtarget_expand_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        // Twenty slots: slot 0 and slot 15 hold a spawn.
        ByteWriter b;
        b.le<std::uint32_t>(20);
        b.le<std::uint32_t>(2);
        for (auto [slot, id, name] : {std::tuple{0u, 101u, std::string("a gnoll")}, std::tuple{15u, 102u, std::string("a pup")}}) {
            b.le<std::uint32_t>(slot);
            b.le<std::uint8_t>(1);
            b.le<std::uint32_t>(id);
            b.fixed_string(name, name.size() + 1);
            game::Spawn& m = s.conn.world_for_test().spawns[id];
            m.id = id;
            m.name = name;
            m.is_npc = true;
            m.hp_percent = 80;
        }
        s.conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::XTargetResponse), b.take()));
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, "hs.UI.windows.Show('ExtendedTargetWnd', true)") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        auto rows = []() -> ImGuiWindow* {
            for (ImGuiWindow* win : GImGui->Windows)
                if (std::string_view(win->Name).find("/##xtrows") != std::string_view::npos) return win;
            return nullptr;
        };
        ImGuiWindow* area = rows();
        REQUIRE(area != nullptr);
        // Every slot is a row (30 + 3 pixels at scale 1); the frame shows about six of them and scrolls the rest.
        CHECK(area->ContentSize.y >= 20 * 33 - 4);
        CHECK(area->Size.y >= 6 * 33 - 4);
        CHECK(area->Size.y < 7 * 33);
        CHECK(area->ScrollMax.y > 0.0f);
        // Auto expand: tall enough for the rows down to slot 15 (16 rows); the four after it still scroll.
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.expand.ExtendedTargetWnd', '1')") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        area = rows();
        REQUIRE(area != nullptr);
        CHECK(area->Size.y >= 16 * 33 - 4);
        CHECK(area->Size.y < 17 * 33);
        CHECK(area->ScrollMax.y > 0.0f);
        // A size of the player's own taller than the targets need is kept.
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.size.ExtendedTargetWnd', '210,800')") == LUA_OK);
        s.frames(3);
        area = rows();
        REQUIRE(area != nullptr);
        CHECK(area->Size.y > 17 * 33);
        // Off again: the player's size, here a short one, and the rows scroll.
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.size.ExtendedTargetWnd', '210,120') "
                                 "ui.SetSetting('hud.expand.ExtendedTargetWnd', '0')") == LUA_OK);
        s.frames(3);
        area = rows();
        REQUIRE(area != nullptr);
        CHECK(area->Size.y < 3 * 33);
        CHECK(area->ScrollMax.y > 0.0f);
    }
    ImGui::DestroyContext(ctx);
}

// The modern AA window as a library (ui/modern/lib/aa.lua): a window of the same name that calls it with a row part,
// a details part and a banner gets each called, the row's with the ability's name, ranks and cost, and draws cleanly.
// Its one list (AAWindow's ModernList) holds every tab's abilities, with the tab, era and activated columns.
TEST_CASE("UI packs (modern): lib/aa.lua takes a script's part on each AA row, in the details and as a banner") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_aa_lib_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    std::ofstream(dir / "game" / "dbstr_us.txt")
        << "9001^1^Innate Strength^0^\n9002^1^Mystical Shielding^0^\n5^20^The Planes of Power^0^\n7^19^Defense^0^\n";
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    fs::create_directories(dir / "plug");
    std::ofstream(dir / "plug" / "aa_cover.lua") << R"lua(
local aa = dofile("lib/aa.lua")
drawn, styled, details, banners = {}, {}, 0, 0
ui.window("Alternate Advancement", function()
  aa.window({
    row = { width = 40,
      style = function(r) styled[#styled + 1] = r.name return { ring = { 1, 0.8, 0.2, 1 }, tag = { "AUTO" } } end,
      draw = function(r, x0, y0, x1, y1, s)
        drawn[#drawn + 1] = string.format("%s:%d/%d:%s:%d", r.name, r.rank, r.max, r.cost, math.floor(x1 - x0 + 0.5))
      end },
    details = function(sel, x, y, w, s) details = details + 1 return 20 * s end,
    banner = function(x, y, w, s) banners = banners + 1 return 24 * s end,
  })
end)
)lua";
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        net::PlayerProfile pp;
        pp.class_ = 2;
        pp.level = 60;
        s.conn.set_profile_for_test(pp);
        for (auto [id, title, cost] : {std::tuple{100u, 9001, 2}, std::tuple{200u, 9002, 5}}) {
            game::AltAbility a;
            a.id = id;
            a.group = static_cast<std::int32_t>(id / 10);
            a.rank = 1;
            a.max_rank = 3;
            a.cost = cost;
            a.level_req = 10;
            a.classes = 1u << 2;
            a.type = id == 100 ? 1 : 3; // General, Class
            a.title_sid = title;
            if (id == 200) {
                a.spell = 1234; // activated
                a.refresh = 60;
                a.expansion = 5;
                a.category = 7;
            }
            a.prereq_groups = {0};
            a.prereq_ranks = {0};
            s.conn.receive_zone_packet_for_test(net::encode_send_aa_table(a));
        }
        s.lua.set_folders({{"plug", dir / "plug"}});
        lua_State* L = s.lua.state();
        // the one list: both tabs' abilities, each with its tab, era and activated
        REQUIRE(luaL_dostring(L, R"lua(
local out = {}
for _, t in ipairs(hs.WindowList('AAWindow', 'ModernList') or {}) do out[#out + 1] = table.concat(t, '|') end
return table.concat(out, ';'))lua") == LUA_OK);
        CHECK(std::string(lua_tostring(L, -1)) ==
              "Innate Strength|0/3|2||1||0|0;Mystical Shielding|0/3|5|Defense|3|The Planes of Power|1|5");
        lua_settop(L, 0);
        REQUIRE(luaL_dostring(L, "hs.ShowWindow('AAWindow', true)") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_loadstring(L, "return table.concat(drawn, ','), #styled, banners") == LUA_OK);
        s.lua.push_folder_env_for_test("plug");
        lua_setupvalue(L, -2, 1);
        REQUIRE(lua_pcall(L, 0, 3, 0) == LUA_OK);
        std::string out = lua_tostring(L, -3) ? lua_tostring(L, -3) : "";
        INFO(out);
        CHECK(out.find("Innate Strength:0/3:2:40") != std::string::npos); // the part's width, at UI scale 1
        CHECK(out.find("Mystical Shielding:0/3:5:40") != std::string::npos);
        CHECK(lua_tointeger(L, -2) >= 2);
        CHECK(lua_tointeger(L, -1) >= 1);
        lua_settop(L, 0);
        // A selected ability brings the details part; a row of the one list selects that ability (the second row:
        // the Class tab's), and the list and the stock tab's list both show it selected.
        REQUIRE(luaL_dostring(L, "hs.ListClick('AAWindow', 'ModernList', 1, 'left')") == LUA_OK);
        s.frames(2);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, "local _, _, a = hs.ListInfo('AAWindow', 'ModernList') local _, _, b = "
                                 "hs.ListInfo('AAWindow', 'List3') return a, b, (hs.WindowText('AAWindow', "
                                 "'ModernSelected'))") == LUA_OK);
        CHECK(lua_tointeger(L, -3) == 1);
        CHECK(lua_tointeger(L, -2) == 0);
        CHECK(std::string(lua_tostring(L, -1)).starts_with("200\tMystical Shielding\t"));
        lua_settop(L, 0);
        REQUIRE(luaL_loadstring(L, "return details") == LUA_OK);
        s.lua.push_folder_env_for_test("plug");
        lua_setupvalue(L, -2, 1);
        REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
        CHECK(lua_tointeger(L, -1) >= 1);
        lua_settop(L, 0);
    }
    ImGui::DestroyContext(ctx);
}

// Once the selected rank is bought, the AA window selects the ability's next rank (the one its list now shows), so
// that Train is ready for it without a click on the row again.
TEST_CASE("UI packs (modern): the AA window's selection follows its ability to the next rank once bought") {
    hailstone::test::ScratchDir dir_scratch("ui_pack_aa_follow_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Session s(dir, "modern");
        net::PlayerProfile pp;
        pp.class_ = 2;
        pp.level = 60;
        s.conn.set_profile_for_test(pp);
        for (auto [id, r, prev, next] : {std::tuple{100u, 1, -1, 101}, std::tuple{101u, 2, 100, 102},
                                         std::tuple{102u, 3, 101, -1}}) {
            game::AltAbility a;
            a.id = id;
            a.group = 10;
            a.rank = r;
            a.prev_id = prev;
            a.next_id = next;
            a.max_rank = 3;
            a.cost = 1;
            a.classes = 1u << 2;
            a.type = 1;
            a.prereq_groups = {0};
            a.prereq_ranks = {0};
            s.conn.receive_zone_packet_for_test(net::encode_send_aa_table(a));
        }
        lua_State* L = s.lua.state();
        auto selected = [&] {
            REQUIRE(luaL_dostring(L, "hs.WindowList('AAWindow', 'ModernList') "
                                     "return (hs.WindowText('AAWindow', 'ModernSelected'))") == LUA_OK);
            std::string out = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
            lua_settop(L, 0);
            return out.substr(0, out.find('\t'));
        };
        REQUIRE(luaL_dostring(L, "hs.WindowList('AAWindow', 'ModernList') "
                                 "hs.ListClick('AAWindow', 'ModernList', 0, 'left')") == LUA_OK);
        lua_settop(L, 0);
        CHECK(selected() == "100");
        auto own = [&](std::uint32_t id) {
            net::RespondAA r;
            r.owned = {{id, 1, 0}};
            s.conn.receive_zone_packet_for_test(net::encode(r));
        };
        own(100);
        CHECK(selected() == "101");
        own(101);
        CHECK(selected() == "102");
        own(102); // the last rank bought: it stays selected
        CHECK(selected() == "102");
    }
    ImGui::DestroyContext(ctx);
}

// The modern AA window's list starts sorted by name, A to Z (not the game's order); a click on a column's head sorts
// by that column and a second click the other way; dragging a head moves the column. Both are kept as settings.
TEST_CASE("UI packs (modern): the AA list sorts by name, by a clicked head, and a head drags to move its column") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_aa_sort_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    std::ofstream(dir / "game" / "dbstr_us.txt") << "9001^1^Innate Strength^0^\n9002^1^Mystical Shielding^0^\n";
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    fs::create_directories(dir / "plug");
    // the row part records the rows in the order drawn, the part's left edge and the first row's top
    std::ofstream(dir / "plug" / "aa_sort.lua") << R"lua(
local aa = dofile("lib/aa.lua")
drawn, px, top = {}, 0, 1e9
ui.window("Alternate Advancement", function()
  drawn, top = {}, 1e9
  aa.window({ row = { width = 20, draw = function(r, x0, y0)
    drawn[#drawn + 1] = r.name
    px, top = x0, math.min(top, y0)
  end } })
end)
)lua";
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        net::PlayerProfile pp;
        pp.class_ = 2;
        pp.level = 60;
        s.conn.set_profile_for_test(pp);
        // the game's order: Mystical Shielding (General) before Innate Strength (Class)
        for (auto [id, title, cost, type] : {std::tuple{100u, 9002, 2, 1}, std::tuple{200u, 9001, 5, 3}}) {
            game::AltAbility a;
            a.id = id;
            a.group = static_cast<std::int32_t>(id / 10);
            a.rank = 1;
            a.max_rank = 3;
            a.cost = cost;
            a.level_req = 10;
            a.classes = 1u << 2;
            a.type = type;
            a.title_sid = title;
            a.prereq_groups = {0};
            a.prereq_ranks = {0};
            s.conn.receive_zone_packet_for_test(net::encode_send_aa_table(a));
        }
        s.lua.set_folders({{"plug", dir / "plug"}});
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, "hs.ShowWindow('AAWindow', true)") == LUA_OK);
        s.frames(3);
        REQUIRE(ImGui::FindWindowByName("UI errors") == nullptr);
        auto read = [&](double& part_x, double& top_y) {
            REQUIRE(luaL_loadstring(L, "return table.concat(drawn, ','), px, top") == LUA_OK);
            s.lua.push_folder_env_for_test("plug");
            lua_setupvalue(L, -2, 1);
            REQUIRE(lua_pcall(L, 0, 3, 0) == LUA_OK);
            std::string out = lua_tostring(L, -3) ? lua_tostring(L, -3) : "";
            part_x = lua_tonumber(L, -2);
            top_y = lua_tonumber(L, -1);
            lua_settop(L, 0);
            return out;
        };
        // (the window is the script's, so its settings are the script's own: "plugin.<tag>.<key>")
        auto setting = [&](const char* key) {
            REQUIRE(luaL_dostring(L, (std::string("return ui.GetSetting('plugin.plug.") + key + "') or ''").c_str()) ==
                    LUA_OK);
            std::string v = lua_tostring(L, -1);
            lua_settop(L, 0);
            return v;
        };
        double part_x = 0, top_y = 0;
        CHECK(read(part_x, top_y) == "Innate Strength,Mystical Shielding");
        // the cost head: right-aligned at the rows' right (short of the part), its text over the rows' first line
        const float cost_x = static_cast<float>(part_x) - 8.0f - 19.0f;
        const float head_y = static_cast<float>(top_y) - 10.0f;
        auto click = [&](float x, float y) {
            ImGui::GetIO().AddMousePosEvent(x, y);
            s.frames(1);
            ImGui::GetIO().AddMouseButtonEvent(0, true);
            s.frames(1);
            ImGui::GetIO().AddMouseButtonEvent(0, false);
            s.frames(2);
        };
        click(cost_x, head_y);
        CHECK(setting("aa.sort") == "cost:asc");
        CHECK(read(part_x, top_y) == "Mystical Shielding,Innate Strength");
        click(cost_x, head_y);
        CHECK(setting("aa.sort") == "cost:desc");
        CHECK(read(part_x, top_y) == "Innate Strength,Mystical Shielding");
        // dragged left of every head, the cost column goes first; the drag does not sort
        ImGui::GetIO().AddMousePosEvent(cost_x, head_y);
        s.frames(1);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        s.frames(1);
        for (int i = 1; i <= 10; ++i) {
            ImGui::GetIO().AddMousePosEvent(cost_x - static_cast<float>(i) * 60.0f, head_y);
            s.frames(1);
        }
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        s.frames(2);
        CHECK(setting("aa.columns").starts_with("cost,name,"));
        CHECK(setting("aa.sort") == "cost:desc");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// Every row the EQ menu can show (RoF2's CascadeMenu.txt, other skins' and later clients' names for the same
// windows, the rows this client adds) has a line icon of its own in both packs, not the fallback dot, and draws.
TEST_CASE("UI packs: every EQ menu row has a menu icon") {
    constexpr const char* kScript = R"lua(
local icons = dofile("lib/menuicons.lua")
local rows = {
  "Navigation", "Compass", "Find", "Map", "Atlas/Map",
  "Players", "Group Status", "Group Window", "Guild", "Raid", "Friends/Ignore", "Looking for Group",
  "Looking for Guild",
  "Actions", "Actions Window", "Combat Abilities", "Ability Book", "Target", "Extended Target", "Hotkeys",
  "Hotkeys 1", "Hotkeys 10", "Bandolier", "Alarm", "Alarm Window", "Aggro Meter",
  "Quests", "Expeditions", "Instance Information", "Quest Journal", "NPC Journal", "Storyline",
  "Character", "Player Information", "Player Info Window", "Pet", "Spell Gems", "Spell Book", "Click Casting",
  "Alternate Advancement", "Buffs", "Short Duration Buffs", "Buffs (Short Duration)", "Leadership", "Skills",
  "Blocked Buffs", "Blocked Pet Buffs", "Auras",
  "Miscellaneous", "Bazaar Search", "Barter Search", "Tribute", "PvP Stats", "Mail", "Mercenaries",
  "Inventory", "Advanced Inventory", "Augment Planner", "Network Bar", "Options", "Help", "Everquest Help",
  "Box Set", "Lua Scripts", "Web Browser", "Report a Bug",
  "Game Help", "Keybinding Diagnostics", "Camp & Quit",
  "Marketplace", "Real Estate", "Manage", "Plot Search", "Real Estate Items", "Plugins",
}
if modernPack then
  for _, row in ipairs({"UI Managers", "Buff & Song Bar Manager", "Hotbar Manager", "Unit Frame Manager"}) do
    rows[#rows + 1] = row
  end
end
local missing = {}
ui.Begin("menu icons test")
for _, t in ipairs(rows) do
  if icons.Name(t) == "dot" then missing[#missing + 1] = t end
  icons.Draw(t, 40, 40, 18, { 1, 1, 1 }, 1)
end
ui.End()
return table.concat(missing, ", ")
)lua";
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_menu_icons_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            s.frames(1);
            ImGui::GetIO().DisplaySize = ImVec2(1600, 900);
            s.api.begin_frame();
            ImGui::NewFrame();
            lua_State* L = s.lua.state();
            lua_pushboolean(L, std::string_view(pack) == "modern");
            lua_setglobal(L, "modernPack");
            int rc = luaL_dostring(L, kScript);
            std::string out = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
            INFO(out);
            CHECK(rc == LUA_OK);
            CHECK(out.empty()); // (on success: the rows with no icon of their own)
            lua_settop(L, 0);
            ImGui::Render();
        }
        ImGui::DestroyContext(ctx);
    }
}

#ifdef HAILSTONE_MOCK_WEB_HELPER
// The browser window in both packs with a browser behind it (the stand-in helper, tests/mock_web_helper.cpp, over
// real pipes): hs.Web* from the window's Lua, and the window drawing the tabs without script errors.
TEST_CASE("UI packs: the Lua Scripts window and hs.Scripts*: list, run, pause, stop, autorun") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_scripts_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::create_directories(dir / "scripts" / "other");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        std::ofstream(dir / "scripts" / "loop.lua", std::ios::binary) << "while true do require('mq').delay(10) end\n";
        std::ofstream(dir / "scripts" / "other" / "init.lua", std::ios::binary) << "print(1)\n";
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            plugin::Hooks hooks;
            plugin::Policy policy;
            mq::Registry reg;
            mq::Context mctx;
            mq::ScriptEnv se;
            se.hooks = &hooks;
            se.policy = &policy;
            se.registry = &reg;
            se.context = [&]() -> const mq::Context& { return mctx; };
            se.dirs = {dir / "scripts"};
            se.config_dir = dir / "scripts" / "config";
            mq::ScriptHost scripts(se);
            Session s(dir, pack);
            s.host.scripts = &scripts;
            lua_State* L = s.lua.state();
            auto run = [&](const char* code) {
                const bool ok = luaL_dostring(L, code) == LUA_OK;
                if (!ok) std::fprintf(stderr, "lua: %s: %s\n", code, lua_tostring(L, -1));
                REQUIRE(ok);
            };
            // Before the zone-in's rules: listed, not allowed, with the reason; no character's list yet.
            run("local l, info = hs.Scripts(true); assert(#l == 2 and l[1].name == 'loop' and l[2].name == 'other');"
                "assert(not l[1].allowed and l[1].why:find('zone%-in') and l[1].status == '' and l[1].found);"
                "assert(not info.autorun and info.folders[1]:find('scripts'));"
                "local ok, why = hs.ScriptRun('loop'); assert(not ok and why:find('may not run'))");
            run("hs.ShowWindow('ScriptsWnd', true)");
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            policy.set(plugin::Rules{}); // no hailstone.cfg: the player's scripts run
            run("local l = hs.Scripts(true); assert(l[1].allowed and l[1].caps ~= '')");
            // A plugin's code: a script of its own name alone, and no folders.
            fs::create_directories(dir / "pf" / "a");
            fs::create_directories(dir / "pf" / "b");
            std::ofstream(dir / "pf" / "a" / "w.lua") << "x = 1\n";
            std::ofstream(dir / "pf" / "b" / "w.lua") << "x = 1\n";
            s.lua.set_folders({{"loop", dir / "pf" / "a"}, {"plugin:x", dir / "pf" / "b"}});
            CHECK(s.lua.run_for_test("loop", "local l, info = hs.Scripts() return #l .. ' ' .. l[1].name .. ' ' .. "
                                             "#info.folders") == "1 loop 0");
            CHECK(s.lua.run_for_test("plugin:x", "local l, info = hs.Scripts() return #l .. ' ' .. #info.folders") ==
                  "0 0");
            s.lua.set_folders({{"script:loop", dir / "pf" / "a"}, {"plugin:loop", dir / "pf" / "b"}});
            CHECK(s.lua.run_for_test("script:loop", "return hs.Scripts()[1].name") == "loop");
            CHECK(s.lua.run_for_test("plugin:loop", "return #hs.Scripts()") == "0");
            run("local l, info = hs.Scripts(); assert(#l == 2 and #info.folders >= 1)"); // the pack: all, as before
            run("assert(hs.ScriptRun('loop', 'a \\\"b c\\\"'))");
            CHECK(scripts.running("loop"));
            run("local l = hs.Scripts(); assert(l[1].status == 'running' and not l[1].kept)");
            s.frames(2);
            bool drawn = false; // the window is there (not only free of errors)
            for (ImGuiWindow* win : ImGui::GetCurrentContext()->Windows)
                drawn |= win->Active && std::string(win->Name).find("Lua Scripts") != std::string::npos;
            CHECK(drawn);
            run("assert(hs.ScriptPause('loop')); assert(hs.Scripts()[1].status == 'paused')");
            s.frames(2);
            run("assert(hs.ScriptStop('loop')); assert(not hs.ScriptStop('nope'))");
            CHECK_FALSE(scripts.running("loop"));
            // The character's autorun list: refused before a character, kept in its scripts.ini after.
            run("assert(not hs.SetScriptAutorun('other', true))");
            scripts.set_autorun_file(dir / "chars" / "scripts.ini");
            run("local _, info = hs.Scripts(); assert(info.autorun); assert(hs.SetScriptAutorun('other', true));"
                "local l = hs.Scripts(true); assert(l[2].autorun and not l[1].autorun)");
            CHECK(scripts.autorun("other"));
            CHECK(fs::exists(dir / "chars" / "scripts.ini"));
            // Switched off in Add-ons: not listed; its Autorun is kept for the way back.
            AddonSwitches off;
            off.set_off(AddonKind::Script, "loop", true);
            off.set_off(AddonKind::Script, "other", true);
            scripts.set_addon_switches(as_off_test(off));
            run("assert(#hs.Scripts(true) == 0)");
            s.frames(2);
            scripts.set_addon_switches(as_off_test({}));
            run("local l = hs.Scripts(true); assert(#l == 2 and l[2].autorun)");
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            run("hs.ShowWindow('ScriptsWnd', false)");
            s.host.scripts = nullptr;
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: the web browser window and hs.Web* with a browser") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_browser_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            web::BrowserHost browser([] { return web::process_transport({HAILSTONE_MOCK_WEB_HELPER}); });
            Session s(dir, pack);
            int wants_text = 0;
            app::WebService web({[&] { return &browser; }, [] { return nullptr; },
                                 [&] { return (dir / "web" / "server").string(); }, [] { return std::vector<std::string>{}; },
                                 [&] { ++wants_text; }});
            s.host.web = &web;
            lua_State* L = s.lua.state();
            auto run = [&](const char* code) {
                const bool ok = luaL_dostring(L, code) == LUA_OK;
                if (!ok) std::fprintf(stderr, "lua: %s: %s\n", code, lua_tostring(L, -1));
                REQUIRE(ok);
            };
            run("assert(hs.WebAvailable())");
            run("local id, why = hs.WebOpen('file:///etc/passwd'); assert(id == nil and why:find('not an http'))");
            run("TAB = hs.WebOpen('example.org', 64, 48); assert(TAB)");
            // A script's tab is not the player's: the window does not list it.
            web::TabOptions theirs;
            theirs.owner = "somescript";
            REQUIRE(browser.open("https://example.org/", theirs) != 0);
            run("assert(#hs.WebTabs() == 1 and hs.WebTabs()[1] == TAB)");
            run("hs.ShowWindow('BrowserWnd', true)");
            const web::Tab* t = browser.tab(1);
            REQUIRE(t);
            for (int i = 0; i < 2000 && t->title.empty(); ++i) {
                browser.poll(0);
                s.frames(1);
            }
            CHECK(t->title == "Mock https://example.org");
            CHECK(t->options.profile == (dir / "web" / "server").string());
            run("local st = hs.WebState(TAB); assert(st.url == 'https://example.org' and not st.closed)");
            run("local ok, why = hs.WebNavigate(TAB, 'file:///etc/passwd'); assert(not ok and why)");
            // Typed text without a scheme gets https:// in front: "javascript:..." is a (bad) web address, no script.
            run("assert(hs.WebNavigate(TAB, 'javascript:alert(1)'))");
            CHECK(t->url == "https://javascript:alert(1)");
            run("assert(hs.WebNavigate(TAB, 'https://example.org/b'))");
            run("hs.WebNav(TAB, 'reload'); hs.WebText(TAB, 'hi')");
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            CHECK(wants_text == 0); // the page was never clicked: it has not the keyboard
            run("hs.ShowWindow('BrowserWnd', false)");
            // The page's input (hs.WebView): a click reaches the page (the stand-in paints the pixel white) and gives
            // it the keyboard; a click elsewhere takes the keyboard back.
            run("ui.window('ViewTest', function() ui.SetNextWindowPos(0, 0); ui.Begin('ViewTest');"
                " hs.WebView(TAB, 64, 48); VX, VY = ui.GetItemRect(); ui.End() end)");
            s.frames(1);
            lua_getglobal(L, "VX");
            lua_getglobal(L, "VY");
            const float vx = static_cast<float>(lua_tonumber(L, -2)), vy = static_cast<float>(lua_tonumber(L, -1));
            lua_pop(L, 2);
            ImGuiIO& io = ImGui::GetIO();
            io.AddMousePosEvent(vx + 10, vy + 5);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            io.AddMouseButtonEvent(0, false);
            s.frames(1);
            io.AddInputCharacter('z');
            s.frames(1);
            CHECK(wants_text > 0);
            // The clicked pixel (10, 5), once the page has the view's size (the browser window had it bigger).
            auto clicked = [&] {
                const std::size_t at = (5 * std::size_t{t->view.width} + 10) * 4;
                return t->view.width == 64 && t->view.bgra.size() > at && t->view.bgra[at] == std::byte{0xff};
            };
            for (int i = 0; i < 20000 && !clicked(); ++i) {
                browser.poll(0);
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            CHECK(clicked());
            io.AddMousePosEvent(vx + 400, vy + 400);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            io.AddMouseButtonEvent(0, false);
            const int before = wants_text;
            s.frames(2);
            CHECK(wants_text == before); // the keyboard is back with the game
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            run("hs.WebClose(TAB); assert(hs.WebState(TAB) == nil)");

            // A plugin's window (its folder's ui/<pack>/): hs.Web* as "plugin:<name>", with the plugin's permissions.
            std::uint32_t plug_caps = plugin::kCapAll & ~plugin::kCapWeb;
            s.host.plugin_caps = [&](std::string_view name) { return name == "plugin:Plug" ? plug_caps : 0u; };
            fs::create_directories(dir / "plug");
            std::ofstream(dir / "plug" / "pw.lua")
                << "ui.window('PlugWeb', function()\n"
                   "  if PW_DONE then return end\n"
                   "  PW_DONE = true\n"
                   "  PW_TAB, PW_WHY = hs.WebOpen('https://example.org/')\n"
                   "  PW_PLAYER_TABS = #hs.WebTabs()\n"
                   "  PW_EXTERNAL = hs.WebOpenExternal('https://example.org/')\n"
                   "end)\n";
            s.lua.set_folders({{"plugin:Plug", dir / "plug"}});
            s.frames(2);
            auto run_plug = [&](const char* code) { // in the plugin's own globals
                bool ok = luaL_loadstring(L, code) == LUA_OK;
                if (ok) {
                    s.lua.push_folder_env_for_test("plugin:Plug");
                    lua_setupvalue(L, -2, 1);
                    ok = lua_pcall(L, 0, 0, 0) == LUA_OK;
                }
                if (!ok) std::fprintf(stderr, "lua: %s: %s\n", code, lua_tostring(L, -1));
                REQUIRE(ok);
            };
            run_plug("assert(PW_TAB == nil and PW_WHY:find('web'), tostring(PW_WHY))");
            run_plug("assert(PW_EXTERNAL == false)");
            CHECK(web.tabs("plugin:Plug").empty());
            plug_caps = plugin::kCapAll;
            run_plug("PW_DONE = nil");
            s.frames(2);
            run_plug("assert(PW_TAB ~= nil and PW_PLAYER_TABS == 1)");
            CHECK(web.tabs("plugin:Plug").size() == 1);
            CHECK(web.tabs("").empty()); // the pack's own window sees none of the plugin's tabs
            s.lua.set_folders({});

            // An interface Hailstone does not ship (UiHost::trusted_ui): its code browses as "interface", not as the
            // player: no private hosts, no system browser, and none of the player's tabs.
            const std::uint32_t player_tab = web.open("", plugin::kCapAll, "https://example.org/", 64, 48);
            REQUIRE(player_tab != 0);
            s.host.trusted_ui = false;
            run("local id, why = hs.WebOpen('http://192.168.1.1/'); assert(id == nil and why:find('private'), why)");
            run("UI_TAB = hs.WebOpen('https://example.org/', 64, 48); assert(UI_TAB)");
            run("assert(#hs.WebTabs() == 1 and hs.WebTabs()[1] == UI_TAB)");
            run(("assert(not hs.WebEval(" + std::to_string(player_tab) + ", '1') and hs.WebState(" +
                 std::to_string(player_tab) + ") == nil)").c_str());
            run("assert(hs.WebOpenExternal('https://example.org/') == false)");
            CHECK(web.tabs(plugin::kInterfaceWebOwner).size() == 1);
            CHECK(web.tabs("") == std::vector<std::uint32_t>{player_tab});
            s.host.trusted_ui = true;
            run("assert(#hs.WebTabs() == 1 and hs.WebTabs()[1] ~= UI_TAB)"); // the player's again
            browser.shutdown();
        }
        ImGui::DestroyContext(ctx);
    }
}
#endif
namespace {

// The most opaque vertex a window drew last frame (0..255), or -1 when the window is not there.
int max_alpha(const char* name) {
    ImGuiWindow* w = ImGui::FindWindowByName(name);
    if (!w || !w->WasActive) return -1;
    int out = 0;
    for (const ImDrawVert& v : w->DrawList->VtxBuffer) out = std::max(out, static_cast<int>((v.col >> IM_COL32_A_SHIFT) & 0xff));
    return out;
}

} // namespace

TEST_CASE("UI packs (modern): the Options window's Window Transparency and a window's Fades") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_fade_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        lua_State* L = s.lua.state();
        const char* player = "Player###modern.PlayerWindow";
        ImGui::GetIO().MousePos = ImVec2(-1000, -1000); // away from every window
        s.frames(3);
        REQUIRE(max_alpha(player) == 255);
        // Window Transparency: every window at most that opaque (eased over the fade's half second).
        REQUIRE(luaL_dostring(L, "hs.SetUiIni('Main', 'GlobalAlpha', '128')") == LUA_OK);
        s.frames(40);
        CHECK(max_alpha(player) <= 128);
        CHECK(max_alpha(player) >= 120);
        // Fades: after the delay (2 s) and the fade (0.5 s) with the mouse away, the Fade-to Transparency.
        REQUIRE(luaL_dostring(L, "hs.SetUiIni('Main', 'GlobalAlpha', '255') hs.SetUiIni('Main', 'GlobalFadeToAlpha', '64') "
                                 "ui.SetSetting('hud.fades.PlayerWindow', '1')") == LUA_OK);
        s.frames(60); // back to full first (the mouse counts as over at the start)
        CHECK(max_alpha(player) == 255); // within the delay
        s.frames(150);
        CHECK(max_alpha(player) <= 64);
        // The mouse back over it: full again after the fade.
        ImGuiWindow* win = ImGui::FindWindowByName(player);
        REQUIRE(win);
        ImGui::GetIO().MousePos = ImVec2(win->Pos.x + 5, win->Pos.y + 5);
        s.frames(40);
        CHECK(max_alpha(player) == 255);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): idle buff and song trays wake independently for effects, hover or game states") {
    hailstone::test::ScratchDir scratch("idle_trays");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.MousePos = ImVec2(-1000, -1000);
    Session s(dir, "modern");
    s.lua.set_character_settings(dir / "modern.txt");
    s.lua.set_entry_scripts({"buffs.lua", "songs.lua"});
    s.api.show("BuffWindow", true);
    s.api.show("ShortDurationBuffWindow", true);
    s.frames(2);
    const auto run = [&](const char* code) {
        auto* L = s.lua.state();
        const int rc = luaL_dostring(L, code);
        INFO(std::string(rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
    };
    run(R"lua(
        local C = dofile("lib/buffconfig.lua")
        local buffs, songs = table.unpack(C.Windows)
        local bar = C.Default(buffs)
        assert(bar.fadeMode == "Use global" and bar.fadeHover and bar.fadeChange)
        assert(C.Restore(buffs, "fade=1;fadeOpacity=45;") and C.Restore(songs, "fade=0;"))
        assert(C.Read(buffs).fadeMode == "Custom" and C.Read(buffs).fadeOpacity == 45)
        assert(C.Read(songs).fadeMode == "Use global")
        bar.background, bar.title, bar.sort = true, true, "hits"
        bar.fadeMode, bar.fadeDuration, bar.fadeDelay, bar.fadeOpacity = "Custom", 100, 250, 0
        bar.fadeCombat, bar.fadeTarget, bar.fadePet = true, true, true
        assert(C.Write(buffs, bar))
        bar.fadeHover, bar.fadeChange, bar.fadeCombat, bar.fadePet, bar.fadeTarget = false, false, false, false, false
        assert(C.Write(songs, bar) and ui.FlushSettings())
        assert(C.Read(buffs).fadeHover and not C.Read(songs).fadeChange)
        ctx, effects, hits, ms = {}, {Buff0=11, Buff1=12}, 1, 31000
        hs.HotBarContext = function() return ctx end
        hs.BuffSlot = function(_, slot)
            local spell = effects[slot]
            if spell then
                return spell, ms, 'Guard', true, 1, tostring(hits), 1, 1, 1, slot == 'Buff1' and '3' or tostring(hits)
            end
        end
    )lua");
    const char* buffs = "###modern.BuffWindow";
    const char* songs = "###modern.ShortDurationBuffWindow";
    s.frames(3);
    REQUIRE(max_alpha(buffs) > 200);
    REQUIRE(max_alpha(songs) > 200);
    s.frames(16);
    CHECK(max_alpha(buffs) > 0);
    CHECK(max_alpha(buffs) < 230);
    s.frames(10);
    CHECK(max_alpha(buffs) == 0);
    CHECK(max_alpha(songs) == 0);
    run("hits, ms = 7, 25000"); // Reorders the effects, but neither has changed.
    s.frames(10);
    CHECK(max_alpha(buffs) == 0);
    run("effects.Buff1 = 13");
    s.frames(8);
    CHECK(max_alpha(buffs) > 200);
    CHECK(max_alpha(songs) == 0);
    s.frames(24);
    CHECK(max_alpha(buffs) == 0);
    run("effects.Buff1 = nil");
    s.frames(8);
    CHECK(max_alpha(buffs) > 200);
    s.frames(10);
    run("effects.Buff1 = 12");
    s.frames(10);
    CHECK(max_alpha(buffs) > 200); // The second change restarted the hold.
    s.frames(18);
    CHECK(max_alpha(buffs) == 0);
    const auto* tray = ImGui::FindWindowByName(buffs);
    REQUIRE(tray);
    io.MousePos = ImVec2(tray->Pos.x + 5, tray->Pos.y + 5);
    s.frames(30);
    CHECK(max_alpha(buffs) > 200);
    io.MousePos = ImVec2(-1000, -1000);
    s.frames(30);
    CHECK(max_alpha(buffs) == 0);
    for (const char* action : {"ctx.combat = true", "ctx.target = true", "ctx.combat = false",
                               "ctx.pet = true", "ctx.target = false"}) {
        run(action);
        s.frames(30);
        CHECK(max_alpha(buffs) > 200);
        CHECK(max_alpha(songs) == 0);
    }
    run("ctx.pet = false");
    s.frames(12);
    CHECK(max_alpha(buffs) > 200);
    s.frames(15);
    CHECK(max_alpha(buffs) == 0);
    run(R"lua(
        local C = dofile("lib/buffconfig.lua")
        local buffs, songs = table.unpack(C.Windows)
        local bar = C.Read(buffs)
        bar.fadeMode = "Use global"
        assert(C.Write(buffs, bar))
        bar.fadeMode = "Off"
        assert(C.Write(songs, bar))
        ui.SetSetting("hud.idleFade.fade", "1")
        ui.SetSetting("hud.idleFade.fadeDelay", "100")
        ui.SetSetting("hud.idleFade.fadeDuration", "0")
        ui.SetSetting("hud.idleFade.fadeOpacity", "0")
    )lua");
    s.frames(40);
    CHECK(max_alpha(buffs) == 0);
    CHECK(max_alpha(songs) > 200);
    run("effects.Buff0 = 14");
    s.frames(2);
    CHECK(max_alpha(buffs) > 200);
    s.frames(10);
    CHECK(max_alpha(buffs) == 0);
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): a resizable dialog's Scale zooms the whole window") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_dialog_scale_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        lua_State* L = s.lua.state();
        const char* guild = "Guild###modern.GuildManagementWnd";
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.size.GuildManagementWnd', '600,450') "
                                 "hs.ShowWindow('GuildManagementWnd', true)") == LUA_OK);
        s.frames(3);
        ImGuiWindow* win = ImGui::FindWindowByName(guild);
        REQUIRE(win);
        const ImVec2 before = win->Size;
        CHECK(before.x == doctest::Approx(600).epsilon(0.02));
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.scale.GuildManagementWnd', '1.5')") == LUA_OK);
        s.frames(3);
        CHECK(win->Size.x == doctest::Approx(before.x * 1.5f).epsilon(0.02));
        CHECK(win->Size.y == doctest::Approx(before.y * 1.5f).epsilon(0.02));
        // its size in design pixels is kept
        REQUIRE(luaL_dostring(L, "return ui.GetSetting('hud.size.GuildManagementWnd')") == LUA_OK);
        CHECK(std::string(lua_tostring(L, -1)) == "600,450");
        lua_settop(L, 0);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): an invitation to a group pops up with who sent it") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_group_invite_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        lua_State* L = s.lua.state();
        const char* popup = "Group Invite###modern.Group Invite";
        auto shown = [&] {
            ImGuiWindow* win = ImGui::FindWindowByName(popup);
            return win && win->WasActive;
        };
        s.frames(2);
        CHECK_FALSE(shown());
        net::GroupInvite inv;
        inv.invitee = "Tester";
        inv.inviter = "Bob";
        s.conn.receive_zone_packet_for_test(net::encode(inv));
        s.frames(2);
        CHECK(shown());
        CHECK(s.api.replaces("GroupInvite")); // the client's own prompt stays off: one popup, not two
        REQUIRE(luaL_dostring(L, "return (hs.WindowText('GroupWindow', 'Hailstone_Inviter'))") == LUA_OK);
        CHECK(std::string(lua_tostring(L, -1)) == "Bob");
        lua_settop(L, 0);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// A server's compiled plugins ask before they load (docs/plugins.md): each pack draws the question in the client's
// place (hs.PluginConsent; "PluginConsent" replaced), and nothing while there is none.
// A window key reaches a pack's window only while the pack claims it (hs.ReplaceWindow, each frame): the achievement
// and reward keys must work while their windows are hidden.
TEST_CASE("UI packs: each claims the achievement and reward windows while they are hidden, so their keys open them") {
    for (const char* pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch(std::string("ui_pack_progress_keys_") + pack);
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            s.frames(2);
            CHECK_FALSE(s.api.shown("AchievementsWnd"));
            CHECK_FALSE(s.api.shown("RewardSelectionWnd"));
            CHECK(s.api.replaces("AchievementsWnd"));
            CHECK(s.api.replaces("RewardSelectionWnd"));
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}


TEST_CASE("housing layouts: both Items windows draw with a bounded warmed Lua allocation") {
    namespace sections = core::frame_sections;
    const auto* reference = std::getenv("HAILSTONE_HOUSING_BASELINE");
    const auto source = reference ? fs::path(reference) : fs::path(__FILE__).parent_path().parent_path() / "ui";
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        test::ScratchDir scratch("housing_ui");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(source / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad | ImGuiBackendFlags_RendererHasTextures;
        auto options = test::quick_options();
        options.servers_dir = dir;
        test::Rig rig(test::MockConfig::standard(), options);
        REQUIRE(rig.to_zone());
        Session s(dir, pack);
        s.host.conn = &rig.conn;
        net::ReRecord plot;
        plot.id = 2;
        plot.definition = 20;
        plot.name = "Test garden";
        plot.owner = rig.conn.character_name();
        net::ReCatalog catalog;
        auto& def = catalog.definitions.emplace_back();
        def.id = 20;
        def.type = net::ReType::Plot;
        rig.conn.receive_zone_packet_for_test(net::encode(catalog));
        rig.conn.receive_zone_packet_for_test(net::encode_re_record(net::kOpReSetCurrent, plot));
        net::ReItemRow item;
        item.re = 2;
        item.item_id = 9;
        item.item = test::make_item(101, "Chair", 23);
        item.placed = true;
        rig.conn.receive_zone_packet_for_test(net::encode(net::kOpReItemSummary, net::ReItemList{2, "Yard", {item}}));
        REQUIRE(rig.until([&] { return rig.conn.housing_scope().has_value(); }));
        s.lua.set_entry_scripts({"realestate.lua"});
        s.api.show("RealEstateItemsWnd", true);
        REQUIRE(rig.until([&] { return rig.conn.housing_layouts() != nullptr; }));
        s.frames(30);
        sections::take();
        sections::take_bytes();
        constexpr int frames = 120;
        s.frames(frames);
        const auto times = sections::take();
        const auto bytes = sections::take_bytes();
        auto items = [](const auto& row) { return std::string_view(row.first) == "Lua window Real Estate Items"; };
        const auto time = std::ranges::find_if(times, items);
        const auto allocated = std::ranges::find_if(bytes, items);
        REQUIRE(time != times.end());
        REQUIRE(allocated != bytes.end());
        REQUIRE(s.lua.load_status().errors.empty());
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK(rig.conn.real_estate_ui().items_open);
        CHECK(allocated->second < 8192u * frames);
        if (reference || std::getenv("HAILSTONE_HOUSING_BENCH"))
            std::printf("HOUSING_ITEMS,%s,KB/frame=%.6f,ms/frame=%.6f\n", pack,
                        static_cast<double>(allocated->second) / (1024.0 * frames),
                        static_cast<double>(time->second) / frames);
    }
}
