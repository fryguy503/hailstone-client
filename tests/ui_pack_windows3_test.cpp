// The shipped UIs over Dear ImGui, part 3 (part 1, tests/ui_pack_windows_test.cpp, says what they cover).
#include <doctest/doctest.h>

#include "ui_pack_session.h"
#include "core/frame_sections.h"
#include "core/ini_file.h"
#include "game/counter_spas.h"
#include "game/spells.h"
#include "mq/chat_text_filter.h"
#include "mq_test_world.h"

namespace {

ImVec2 captured_control_center(Session& session, const char* name) {
    INFO(name);
    auto* L = session.lua.state();
    lua_getglobal(L, "targets");
    lua_getfield(L, -1, name);
    REQUIRE(lua_istable(L, -1));
    lua_rawgeti(L, -1, 1);
    const auto x = static_cast<float>(lua_tonumber(L, -1));
    lua_rawgeti(L, -2, 2);
    const auto y = static_cast<float>(lua_tonumber(L, -1));
    lua_pop(L, 4);
    return {x, y};
}

void click_captured_control(Session& session, const char* name) {
    const auto point = captured_control_center(session, name);
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(point.x, point.y);
    session.frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    session.frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    session.frames(2);
}

} // namespace

TEST_CASE("UI packs (modern): Buff & Song Bar Manager opens from the EQ menu and keeps separate character settings") {
    test::ScratchDir scratch("ui_pack_buff_song_manager");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_entry_scripts({"menus.lua", "buffmanager.lua", "buffs.lua", "songs.lua"});
    s.lua.set_setting("hud.buffLayout.BuffWindow", "vertical");
    s.lua.set_setting("hud.buffNames.BuffWindow", "1");
    s.lua.set_setting("hud.buffHideTime.BuffWindow", "1");
    s.frames(2);
    REQUIRE(s.api.replaces("BuffSongBarManagerWindow"));
    CHECK_FALSE(s.api.shown("BuffSongBarManagerWindow"));
    REQUIRE(s.api.click_child("EQMainWnd", "EQButton", "left"));
    auto run = [&](const char* code) {
        INFO(code);
        lua_State* lua = s.lua.state();
        const int rc = luaL_dostring(lua, code);
        REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(lua, -1)));
    };
    run(R"lua(
        local menu = hs.UI.menus
        local submenu
        for row, item in ipairs(assert(menu.Cascades()[1]).items) do
          assert(item.text ~= 'Buff & Song Bar Manager')
          if item.text == 'UI Managers' then
            assert(item.kind == 'submenu')
            submenu = row
          end
        end
        menu.CascadeHover(1, assert(submenu))
        local items = assert(menu.Cascades()[2]).items
        assert(#items == 1 and items[1].text == 'Buff & Song Bar Manager')
        menu.CascadeClick(2, 1)
        assert(#menu.Cascades() == 0)
    )lua");
    CHECK(s.api.shown("BuffSongBarManagerWindow"));
    s.frames(2);
    const auto* manager = ImGui::FindWindowByName("Buff & Song Bar Manager##hailstone");
    REQUIRE(manager);
    CHECK(manager->Active);
    run(R"lua(
        local C = dofile('lib/buffconfig.lua')
        local buffs, songs = table.unpack(C.Windows)
        local legacy = C.Read(buffs)
        assert(legacy.layout == 'list' and legacy.names and legacy.timer == 'off')
        assert(not C.HasCustom(buffs) and not C.HasCustom(songs))
        local numbered = C.Preset(buffs, 'Numbered Spell List')
        assert(numbered.slotPlace == 'leading' and numbered.names and not numbered.progress and numbered.timer == 'off')
        local full = C.Preset(songs, 'Full-Width Countdown')
        assert(full.trackWidth == 'row' and full.trackPlace == 'behind' and full.trackDualContrast)
        assert(full.trackFillSource == 'status' and C.Preset(buffs, 'Full-Width Countdown').trackFillSource == 'fixed')
        assert(C.Normalize(songs, {progress = true, trackFill = '#a8edcf'}).trackFillSource == 'fixed')
        assert(#C.Presets == 13 and C.Sample(buffs, 'mixed')[4].slot == 5)
        full.trackTemplate = '{name} = 100%; {time}'
        full.trackX, full.good = -12, '#12AABB'
        assert(full.timerBgOpacity == 50) -- the on-icon timer's box, half see-through
        assert(full.hitsBgOpacity == 50)
        full.timerBgOpacity, full.hitsBgOpacity = 35, 20
        assert(C.Write(songs, full) and ui.FlushSettings())
        local saved = C.Read(songs)
        assert(saved.trackTemplate == full.trackTemplate and saved.trackX == -12 and saved.good == '#12aabb')
        assert(saved.timerBgOpacity == 35 and saved.hitsBgOpacity == 20)
        assert(saved.trackFillSource == 'status' and C.Read(buffs).trackFillSource == 'fixed')
        assert(C.Read(buffs).timer == 'off' and not C.HasCustom(buffs))
        local prior = C.Stored(songs)
        assert(C.Write(songs, C.Default(songs)) and C.Restore(songs, prior))
        assert(C.Read(songs).preset == 'Full-Width Countdown')
    )lua");
    s.frames(2);
    for (const auto& failure : s.lua.load_status().errors) { MESSAGE(failure); }
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Buff & Song Bar Manager edits the standard overlays without applying a tray") {
    test::ScratchDir scratch("ui_pack_buff_song_overlays");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    plugin::UiBridge bridge;
    Session s(dir, "modern");
    s.host.plugin_ui = &bridge;
    s.host.plugin_caps = [](std::string_view owner) {
        return owner == "plugin:tray" ? plugin::kCapUi | plugin::kCapExtend : 0u;
    };
    s.host.find_option = [&](std::string_view name) -> std::optional<int> {
        const auto option = game::find_client_option(name);
        return option ? std::optional<int>(s.conn.client_options().get(*option)) : std::nullopt;
    };
    s.host.set_option = [&](std::string_view name, int value) {
        const auto option = game::find_client_option(name);
        REQUIRE(option);
        s.conn.set_client_option_for_session(*option, value);
    };
    s.lua.set_entry_scripts({"buffmanager.lua"});
    s.frames(2);
    auto* L = s.lua.state();
    const auto run = [&](const char* code) {
        const int status = luaL_dostring(L, code);
        REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
    };
    run(R"lua(
        targets, checked = {}, {}
        local function capture(id)
          local x0, y0, x1, y1 = ui.GetItemRect()
          targets[id] = {(x0 + x1) / 2, (y0 + y1) / 2}
        end
        local button, checkbox = ui.Button, ui.Checkbox
        ui.Button = function(label, ...)
          local clicked = button(label, ...)
          if label == 'Standard Overlays##buff-mode' or label == 'Design##buff-mode'
              or label == 'Counters##buff-page-Counters' or label == 'Apply draft##buff-apply' then
            capture(label)
          end
          return clicked
        end
        ui.Checkbox = function(label, value, ...)
          local nextValue, changed = checkbox(label, value, ...)
          local id = label:match('##(.+)$')
          if id and (id:match('^show_') or id == 'buff-cures' or id == 'buff-hits') then
            capture(id)
            checked[id] = value
          end
          return nextValue, changed
        end
        modern_buff_manager.Open()
    )lua");
    s.frames(3);
    const auto click = [&](const char* name) { click_captured_control(s, name); };
    click("Standard Overlays##buff-mode");
    REQUIRE(bridge.set_contribution({"tray", "timer", "OptionsWindow", "setting:show_buff_timer",
                                     "The timer is controlled by the add-on.", {}, {}, true}));
    s.frames(2);
    click("show_buff_timer");
    CHECK(s.conn.client_option(game::ClientOption::ShowBuffTimer));
    REQUIRE(bridge.remove_contribution("tray", "timer"));
    s.frames(2);
    for (const char* name : {"show_buff_timer", "show_buff_counters", "show_buff_limit_use",
                             "show_song_timer", "show_song_counters", "show_song_limit_use"}) {
        const auto option = game::find_client_option(name);
        REQUIRE(option);
        CHECK(s.conn.client_option(*option));
        click(name);
        CHECK_FALSE(s.conn.client_option(*option));
    }
    run("local c = dofile('lib/buffconfig.lua'); for _, w in ipairs(c.Windows) do assert(not c.HasCustom(w)) end");

    click("Design##buff-mode");
    click("Counters##buff-page-Counters");
    run("assert(checked['buff-cures'] == false and checked['buff-hits'] == false)");
    click("buff-cures");
    click("Standard Overlays##buff-mode");
    click("show_buff_limit_use");
    CHECK(s.conn.client_option(game::ClientOption::ShowBuffLimitUse));
    CHECK_FALSE(s.conn.client_option(game::ClientOption::ShowBuffCounters));
    click("Design##buff-mode");
    run("assert(checked['buff-cures'] == true and checked['buff-hits'] == true)");
    click("Apply draft##buff-apply");
    run(R"lua(
        local c = dofile('lib/buffconfig.lua')
        local buffs, songs = table.unpack(c.Windows)
        assert(c.HasCustom(buffs) and c.Read(buffs).cures and c.Read(buffs).hits)
        assert(not c.HasCustom(songs))
    )lua");
    CHECK_FALSE(s.conn.client_option(game::ClientOption::ShowBuffCounters));
    for (const auto& failure : s.lua.load_status().errors) { MESSAGE(failure); }
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Chat Window Manager moves Tell by drag or click and undoes either move") {
    test::ScratchDir scratch("ui_pack_chat_moves");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    std::ofstream(dir / "game" / "eqstr_us.txt") << "EQST0002\n6623 Main Chat\n6624 Chat\n6630 Say\n6631 Tell\n";
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    s.lua.set_entry_scripts({"chat_window_manager.lua"});
    s.frames(2);
    auto* L = s.lua.state();
    const auto run = [&](const char* code) {
        const int status = luaL_dostring(L, code);
        REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
    };
    run(R"lua(
        local c = hs.UI.chat
        local _, state = c.ManagerState()
        local frame = state.windows[1]
        local ok, slot, serial = c.ManagerAction("new-tab", frame.slot, frame.serial, "Social")
        assert(ok and slot == 2)
        function checkTell(owner)
          local here, other = c.ManagerFilters(slot, serial, -1, "Tell")
          assert(#here + #other == 1)
          local row = here[1] or other[1]
          assert(row.id == 1 and row.tab == owner and (#here == 1) == (owner == slot))
        end
        -- Observe the actual controls. The tab title and the chooser both draw the same destination name.
        targets = {}
        local last, invisible, text, button = nil, ui.InvisibleButton, ui.DrawText, ui.Button
        local function capture(id)
          local x0, y0, x1, y1 = ui.GetItemRect()
          targets[id] = {(x0 + x1) / 2, (y0 + y1) / 2}
        end
        ui.InvisibleButton = function(id, ...)
          last = id
          local pressed = invisible(id, ...)
          if id == "##full menus" or id == "##add" then capture(id) end
          return pressed
        end
        ui.DrawText = function(x, y, r, g, b, a, label, ...)
          if last == "##library filter" and label == "Tell" then capture("Tell") end
          if last == "##filter" and label == "Tell" then capture("Add Tell") end
          if (last == "##tab" or last == "##destination") and label == "Social" then capture(last) end
          return text(x, y, r, g, b, a, label, ...)
        end
        ui.Button = function(label, ...)
          local clicked = button(label, ...)
          if label == "Undo" then capture(label) end
          return clicked
        end
    )lua");
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(4);
    REQUIRE(s.lua.load_status().errors.empty());
    run("checkTell(1)");
    const auto from = captured_control_center(s, "Tell");
    const auto to = captured_control_center(s, "##tab");
    io.AddMousePosEvent(from.x, from.y);
    s.frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    s.frames(1);
    io.AddMousePosEvent(from.x - 20, from.y);
    s.frames(1);
    REQUIRE(ImGui::GetDragDropPayload() != nullptr);
    io.AddMousePosEvent(to.x, to.y);
    s.frames(2);
    run("checkTell(1)"); // hover alone must not move the route
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    s.frames(3);
    run("checkTell(2)");
    click_captured_control(s, "Undo");
    run("checkTell(1); targets['##destination'] = nil");
    click_captured_control(s, "Tell");
    run("checkTell(1)");
    click_captured_control(s, "##destination");
    run("checkTell(2)");
    click_captured_control(s, "Undo");
    run("checkTell(1)");
    click_captured_control(s, "##tab");
    click_captured_control(s, "##add");
    s.frames(3);
    click_captured_control(s, "Add Tell");
    run("checkTell(2)");
    click_captured_control(s, "Undo");
    run("checkTell(1); local _, state = hs.UI.chat.ManagerState(); assert(not state.fullMenus)");
    click_captured_control(s, "##full menus");
    run("local _, state = hs.UI.chat.ManagerState(); assert(state.fullMenus)");
    click_captured_control(s, "Undo");
    run("local _, state = hs.UI.chat.ManagerState(); assert(not state.fullMenus)");
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Chat Window Manager edits one window and links to each tab's appearance") {
    test::ScratchDir scratch("ui_pack_chat_appearance");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    s.lua.set_entry_scripts({"chat_window_manager.lua"});
    s.host.layout_setting = [&](std::string_view key) { return s.lua.setting(key); };
    s.host.set_layout_setting = [&](std::string_view key, std::string_view value) { s.lua.set_setting(key, value); };
    s.host.option_choices = [](std::string_view) { return std::vector<std::string>{"Default", "Roboto"}; };
    REQUIRE(app::chat_tabs::new_tab(1, "Social") == 2);
    REQUIRE(app::chat_tabs::new_window("Combat") == 3);
    REQUIRE(app::chat_tabs::select(1, 1));
    s.lua.set_setting("chat.tabFont.1", "15");
    s.lua.set_setting("hud.pos.Chat1", "50,90");
    s.lua.set_setting("hud.size.Chat1", "360,230");
    s.lua.set_setting("hud.pos.Chat3", "250,90");
    s.frames(2);
    const auto run = [&](const char* code) {
        auto* L = s.lua.state();
        const int rc = luaL_dostring(L, code);
        REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    };
    run(R"lua(
        targets, labels = {}, {}
        local function capture(id)
          local x0, y0, x1, y1 = ui.GetItemRect()
          targets[id] = {(x0 + x1) / 2, (y0 + y1) / 2}
        end
        for _, method in ipairs({"Button", "Checkbox", "SliderInt", "Selectable", "BeginCombo"}) do
          local original = ui[method]
          ui[method] = function(id, ...)
            local result, changed = original(id, ...)
            if method == "BeginCombo" then labels[id] = ... end
            if method ~= "BeginCombo" or not result then capture(id) end
            return result, changed
          end
        end
        function snapshot() return select(2, hs.UI.chat.ManagerState()) end
    )lua");
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(4);
    const auto click = [&](const char* label) { click_captured_control(s, label); };
    click("Windows");
    run("assert(labels['##tab label size'] == '15' and labels['##font size'] == '15 px (style 3)')");
    click("##font size");
    click("20 px bold (style 5)");
    click("##font face");
    click("Roboto");
    click("Show scrollbar");
    click("##timestamps");
    click("24-hour");
    run(R"lua(
        local state = snapshot()
        local a, b = state.windows[1], state.windows[2]
        assert(a.font == 5 and a.face == 'Roboto' and a.time == '24h-minutes' and not a.scrollbar)
        assert(b.font == 3 and b.face == '' and b.time == 'off' and b.scrollbar)
    )lua");
    click("##window scale");
    click("##window opacity");
    click("Collapse to tab strip");
    CHECK_FALSE(s.lua.setting("hud.scale.Chat1").empty());
    CHECK_FALSE(s.lua.setting("hud.alpha.Chat1").empty());
    CHECK(s.lua.setting("hud.rolled.Chat1") == "1");
    click("Reset position");
    click("Reset size");
    CHECK(s.lua.setting("hud.pos.Chat1").empty());
    CHECK(s.lua.setting("hud.size.Chat1").empty());
    CHECK(s.lua.setting("hud.scale.Chat1").empty());
    CHECK(s.lua.setting("hud.pos.Chat3") == "250,90");
    CHECK(s.lua.setting("hud.rolled.Chat3").empty());
    click("Appearance"); // last row, Social
    click("##font size");
    click("16 px (style 4)");
    click("Windows");
    run("assert(labels['##font size'] == 'Mixed' and snapshot().tabs[1].font == 5 and snapshot().tabs[2].font == 4)");
    click("##chat window");
    click("Combat [3]");
    click("Highlight new messages");
    run("assert(snapshot().windows[1].highlight and not snapshot().windows[2].highlight)");
    CHECK(app::chat_tabs::group(1).selected == 1);
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Chat Window Manager owns text filters and respects Options contributions for tells") {
    test::ScratchDir scratch("ui_pack_chat_settings");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    plugin::UiBridge bridge;
    mq::ChatTextFilters filters;
    std::vector<std::pair<std::string, std::string>> actions;
    Session s(dir, "modern");
    s.host.chat_text_filters = &filters;
    s.host.plugin_ui = &bridge;
    s.host.plugin_caps = [](std::string_view owner) {
        return owner == "plugin:chat-addon" ? plugin::kCapUi | plugin::kCapExtend : 0u;
    };
    s.host.find_option = [](std::string_view name) -> std::optional<int> {
        if (name == "use_tell_windows") return 0;
        return std::nullopt;
    };
    s.host.submit_chat = [&](const std::string& line) { actions.emplace_back(plugin::caller_name(), line); };
    s.lua.set_entry_scripts({"options.lua", "chat_window_manager.lua"});
    REQUIRE(s.lua.set_setting("options.section", "General"));
    s.frames(2);
    auto* L = s.lua.state();
    const auto run = [&](const char* code) {
        const int status = luaL_dostring(L, code);
        REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
    };
    run(R"lua(
        targets, visited = {}, {}
        local function capture(id)
          local x0, y0, x1, y1 = ui.GetItemRect()
          targets[id] = {(x0 + x1) / 2, (y0 + y1) / 2}
        end
        local text, checkbox, button = ui.Text, ui.Checkbox, ui.Button
        local wrapped, input = ui.TextWrapped, ui.InputTextWithHint
        local combo, selectable = ui.BeginCombo, ui.Selectable
        ui.BeginCombo = function(id, ...)
          local opened = combo(id, ...)
          if id == '##melee reports' then capture(id) end
          return opened
        end
        ui.Selectable = function(label, ...)
          local pressed = selectable(label, ...)
          if label == 'Number only' then capture(label) end
          return pressed
        end
        ui.Text = function(label, ...)
          if label == 'Gameplay' or label == 'Chat & Social' then visited[label] = true end
          return text(label, ...)
        end
        ui.Checkbox = function(label, ...)
          local value, changed = checkbox(label, ...)
          if label == 'Use Tell Windows' or label == '##use_tell_windows'
              or label == 'Hide messages matching a text filter' or label == 'Hide chat lines by text##textfilters' then
            capture(label)
          end
          return value, changed
        end
        ui.Button = function(label, ...)
          local clicked = button(label, ...)
          if label == 'Chat Window Manager → Chat-wide settings' or label == 'Open tell settings'
              or label == 'Add filter' or label == 'Remove' or label == 'Undo' then capture(label) end
          return clicked
        end
        ui.TextWrapped = function(text, ...)
          wrapped(text, ...)
          if text == 'chat-addon: The add-on controls tells.' then capture('reason') end
        end
        ui.InputTextWithHint = function(label, ...)
          local value, changed = input(label, ...)
          if label == '##text filter' then capture(label) end
          return value, changed
        end
    )lua");
    s.api.show("OptionsWindow", true);
    s.frames(3);
    run("assert(visited.Gameplay and not targets['##use_tell_windows'])");
    run("hs.UI.windows.SetTabPage('OptionsWindow', 'OPTW_OptionsSubwindows', 4)");
    s.frames(3);
    run(R"lua(assert(visited["Chat & Social"] and not targets["Hide chat lines by text##textfilters"]))lua");

    const auto click = [&](const char* name) { click_captured_control(s, name); };
    click("Chat Window Manager → Chat-wide settings");
    REQUIRE(s.api.shown("ChatWindowManagerWindow"));
    CHECK_FALSE(s.api.shown("OptionsWindow"));
    run("local _, state = hs.UI.chat.ManagerState(); assert(not state.tells)");
    click("Use Tell Windows");
    run("local _, state = hs.UI.chat.ManagerState(); assert(state.tells)");
    REQUIRE(bridge.set_contribution({"chat-addon", "tells", "OptionsWindow", "setting:use_tell_windows",
                                     "The add-on controls tells.", "Open tell settings", "/tellsettings", true}));
    s.frames(2);
    run("assert(targets.reason and targets['Open tell settings'])");
    click("Use Tell Windows");
    run("local _, state = hs.UI.chat.ManagerState(); assert(state.tells)");
    click("Open tell settings");
    CHECK(actions == std::vector<std::pair<std::string, std::string>>{{"plugin:chat-addon", "/tellsettings"}});
    REQUIRE(bridge.remove_contribution("chat-addon", "tells"));
    s.frames(2);
    click("Use Tell Windows");
    run("local _, state = hs.UI.chat.ManagerState(); assert(not state.tells)");

    click("Hide messages matching a text filter");
    CHECK_FALSE(filters.enabled());
    click("##text filter");
    io.AddInputCharactersUTF8("A rat says");
    s.frames(2);
    click("Add filter");
    CHECK(filters.names() == std::vector<std::string>{"A rat says"});
    click("Remove");
    CHECK(filters.names().empty());
    click("Undo");
    CHECK(filters.names() == std::vector<std::string>{"A rat says"});
    click("Undo");
    CHECK(filters.names().empty());
    run("hs.UI.chat.SetHitMode(1, 1)");
    s.frames(2);
    click("##melee reports");
    s.frames(3);
    click("Number only");
    run("local m = hs.UI.chat.HitModes(); assert(m[1].mode == 2 and m[2].mode == 2 and m[8].mode == 0)");
    click("Undo");
    run("local m = hs.UI.chat.HitModes(); assert(m[1].mode == 1 and m[2].mode == 0 and m[8].mode == 0)");
    for (const auto& failure : s.lua.load_status().errors) { MESSAGE(failure); }
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): the EQ UI Managers submenu opens each available editor") {
    test::ScratchDir scratch("ui_pack_managers_menu");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Config config;
    app::ActionsUi actions(config, dir / "hailstone.ini");
    Session s(dir, "modern");
    s.host.actions = &actions;
    s.host.hot_buttons = &actions.hot_buttons();
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_entry_scripts({"menus.lua"});
    s.frames(2);
    auto run = [&](const char* code) {
        INFO(code);
        lua_State* lua = s.lua.state();
        const int rc = luaL_dostring(lua, code);
        REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(lua, -1)));
    };
    auto toggle_menu = [&] { REQUIRE(s.api.click_child("EQMainWnd", "EQButton", "left")); };
    toggle_menu();
    run(R"lua(
        local menu = hs.UI.menus
        function managersRow()
          for row, item in ipairs(assert(menu.Cascades()[1]).items) do
            assert(item.text ~= 'Buff & Song Bar Manager' and item.text ~= 'Hotbar Manager'
                and item.text ~= 'Unit Frame Manager' and item.text ~= 'Chat Window Manager'
                and item.text ~= 'Nameplate Manager')
            if item.text == 'UI Managers' then return row end
          end
        end
        assert(not managersRow())
    )lua");
    toggle_menu();
    s.lua.set_entry_scripts({"menus.lua", "buffmanager.lua", "chat_window_manager.lua", "hotbar_manager.lua",
                             "nameplate_manager.lua", "unit_frame_manager.lua"});
    s.lua.rescan_for_test();
    s.frames(2);
    constexpr std::array window_names{
        "Buff & Song Bar Manager##hailstone", "Chat Window Manager###chat-window-manager",
        "Hotbar Manager##hotbar-manager", "Nameplate Manager", "Unit Frame Manager##hailstone"
    };
    for (std::size_t i = 0; i < window_names.size(); ++i) {
        CAPTURE(window_names[i]);
        toggle_menu();
        lua_pushinteger(s.lua.state(), static_cast<lua_Integer>(i + 1));
        lua_setglobal(s.lua.state(), "managerChoice");
        run(R"lua(
            local menu = hs.UI.menus
            local row = assert(managersRow())
            assert(menu.Cascades()[1].items[row].kind == 'submenu')
            menu.CascadeHover(1, row)
            local items = assert(menu.Cascades()[2]).items
            assert(#items == 5 and items[1].text == 'Buff & Song Bar Manager' and items[2].text == 'Chat Window Manager'
                and items[3].text == 'Hotbar Manager' and items[4].text == 'Nameplate Manager'
                and items[5].text == 'Unit Frame Manager')
            menu.CascadeClick(2, managerChoice)
            assert(#menu.Cascades() == 0)
        )lua");
        s.frames(2);
        const auto* window = ImGui::FindWindowByName(window_names[i]);
        REQUIRE(window);
        CHECK(window->Active);
    }
    for (const auto& failure : s.lua.load_status().errors) { MESSAGE(failure); }
    CHECK(s.lua.load_status().errors.empty());
    s.host.trusted_ui = false;
    toggle_menu();
    run(R"lua(
        local menu = hs.UI.menus
        menu.CascadeHover(1, assert(managersRow()))
        local items = assert(menu.Cascades()[2]).items
        assert(#items == 2 and items[1].text == 'Chat Window Manager' and items[2].text == 'Unit Frame Manager')
    )lua");
}

TEST_CASE("UI packs (modern): Buff and Song bars reuse the Lua records of stable effects") {
    test::ScratchDir scratch("ui_pack_buff_song_allocations");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_entry_scripts({"buffmanager.lua", "buffs.lua", "songs.lua"});

    auto spells = std::make_shared<game::SpellTable>();
    auto& buffs = net::GameConnectionTestAccess::spells(s.conn).buffs;
    std::string spell_lines;
    for (int i = 0; i < 24; ++i) {
        const auto spell = static_cast<std::uint32_t>(7000 + i);
        const auto slot = static_cast<std::size_t>(i < 16 ? i : game::kLongBuffSlots + i - 16);
        std::vector<std::string> columns(237, "0");
        for (int c = 86; c <= 97; ++c) columns[static_cast<std::size_t>(c)] = "254";
        columns[0] = std::to_string(spell);
        columns[1] = "A long protective enchantment for a mountain encampment " + std::to_string(i);
        columns[16] = "3";
        columns[17] = "600";
        columns[83] = "1";
        columns[200] = "1"; // suspendable: held below, so no countdown changes while a phase is measured
        if (i == 0) {
            columns[20] = "20";
            columns[86] = std::to_string(game::kSpaDiseaseCounter);
            columns[176] = "20";
        }
        for (std::size_t c = 0; c < columns.size(); ++c) {
            if (c != 0) spell_lines += '^';
            spell_lines += columns[c];
        }
        spell_lines += '\n';
        buffs[slot].spell = spell;
        buffs[slot].tics = 300;
        buffs[slot].received_ms = net::GameConnection::now_ms();
    }
    REQUIRE(spells->parse(spell_lines) == 24);
    s.conn.set_spell_table_for_test(spells);
    // The countdowns follow the real clock: a phase that crossed a whole second rebuilt the time text of every effect
    // (13 KB in the Songs window), which a slow build (the sanitizers') did on most runs. A zone that suspends buffs
    // holds them, so a phase measures only what changes with nothing else changing.
    net::GameConnectionTestAccess::spells(s.conn).zone_suspends_buffs = true;

    auto run = [&](const char* code) {
        lua_State* lua = s.lua.state();
        const int rc = luaL_dostring(lua, code);
        INFO(std::string(rc == LUA_OK ? "" : lua_tostring(lua, -1)));
        REQUIRE(rc == LUA_OK);
    };
    constexpr int kFrames = 60;
    auto measured = [&](const char* phase, std::size_t tray_limit, std::size_t manager_limit, bool edit_unrelated = false) {
        INFO(phase);
        s.frames(20);
        core::frame_sections::current_bytes().clear();
        for (int frame = 0; frame < kFrames; ++frame) {
            if (edit_unrelated) s.lua.set_setting("hud.audit.unrelated", std::to_string(frame));
            s.frames(1);
        }
        const auto sections = core::frame_sections::take_bytes();
        auto measured_window = [&](std::string_view name) {
            const auto found = std::find_if(sections.begin(), sections.end(), [name](const auto& row) {
                return row.first == name;
            });
            REQUIRE(found != sections.end());
            return found->second;
        };
        const auto buff_bytes = measured_window("Lua window Buffs");
        const auto song_bytes = measured_window("Lua window Songs");
        const auto manager_bytes = measured_window("Lua window Buff & Song Bar Manager");
        CAPTURE(buff_bytes);
        CAPTURE(song_bytes);
        CAPTURE(manager_bytes);
        CHECK(buff_bytes < kFrames * tray_limit);
        CHECK(song_bytes < kFrames * tray_limit);
        CHECK(manager_bytes < kFrames * manager_limit);
        CHECK(s.lua.load_status().errors.empty());
    };

    s.api.show("BuffWindow", false);
    s.api.show("ShortDurationBuffWindow", false);
    measured("both trays closed", 64, 64);
    s.api.show("BuffWindow", true);
    s.api.show("ShortDurationBuffWindow", true);
    measured("visible legacy layout with 16 buffs and eight songs", 128, 64);
    measured("legacy layout while unrelated settings change", 128, 64, true);
    const auto* buff_tray = ImGui::FindWindowByName("###modern.BuffWindow");
    const auto* song_tray = ImGui::FindWindowByName("###modern.ShortDurationBuffWindow");
    REQUIRE(buff_tray);
    REQUIRE(song_tray);
    CHECK(buff_tray->Active);
    CHECK(song_tray->Active);
    run(R"lua(
        local C = dofile("lib/buffconfig.lua")
        local buffs, songs = table.unpack(C.Windows)
        assert(C.Write(buffs, C.Preset(buffs, "Numbered Spell List")))
        assert(C.Write(songs, C.Preset(songs, "Full-Width Countdown")))
        assert(C.Live(buffs).names and C.Live(songs).progress)
    )lua");
    measured("applied presets", 128, 64);
    run(R"lua(
        local C = dofile("lib/buffconfig.lua")
        local buffs, songs = table.unpack(C.Windows)
        local list, bars = C.Read(buffs), C.Read(songs)
        list.width, bars.width = 350, 390
        bars.trackText, bars.trackTemplate = "custom", "{slot} {name} while the enchantment timer reads {time}"
        assert(C.Write(buffs, list) and C.Write(songs, bars))
        local liveList, liveBars = C.Live(buffs), C.Live(songs)
        ui.SetSetting("hud.audit.unrelated", "before")
        assert(C.Live(buffs) == liveList and C.Live(songs) == liveBars)
    )lua");
    measured("clipped names and countdown text while unrelated settings change", 128, 64, true);
    s.api.show("BuffWindow", false);
    s.frames(2);
    buffs[0].tics = 8;
    buffs[0].received_ms = net::GameConnection::now_ms();
    s.api.show("BuffWindow", true);
    s.frames(2);
    run(R"lua(
        local first = modern_buff_tray.LiveItems("BuffWindow", true)[1]
        assert(first and first.spell == 7000 and first.totalMs == 48000)
    )lua");
    s.api.show("BuffSongBarManagerWindow", true);
    measured("manager Design preview open", 128, 256);
    const auto* manager = ImGui::FindWindowByName("Buff & Song Bar Manager##hailstone");
    REQUIRE(manager);
    CHECK(manager->Active);
    s.api.show("BuffSongBarManagerWindow", false);
    s.frames(1);
    s.lua.set_setting("test.buffManager.demo", "1");
    s.lua.set_setting("test.buffManager.view", "presets");
    s.api.show("BuffSongBarManagerWindow", true);
    measured("manager Presets gallery open", 128, 256);
    CHECK(manager->Active);
    run(R"lua(
        local C = dofile("lib/buffconfig.lua")
        local buffs = C.Windows[1]
        assert(C.Restore(buffs, ""))
        ui.SetSetting("hud.buffNames.BuffWindow", "1")
        assert(C.Live(buffs).legacy and C.Live(buffs).names)
        ui.SetSetting("hud.buffNames.BuffWindow", "")
        assert(not C.Live(buffs).names)
    )lua");

    s.api.show("BuffSongBarManagerWindow", false);
    s.api.show("BuffWindow", false);
    s.api.show("ShortDurationBuffWindow", false);
    s.conn.set_client_option_for_session(game::ClientOption::ShowBuffCounters, 1);
    s.conn.set_client_option_for_session(game::ClientOption::ShowBuffLimitUse, 1);
    buffs[1] = buffs[0]; // two copies of one spell with distinct counters and hits
    buffs[0].counters_known = buffs[1].counters_known = true;
    buffs[0].slot_data[0] = 3;
    buffs[1].slot_data[0] = 5;
    buffs[0].num_hits = 11;
    buffs[1].num_hits = 7;
    lua_pushlightuserdata(s.lua.state(), &s);
    lua_setglobal(s.lua.state(), "buffTestTexture");
    run(R"lua(
        function checkBuffPresentations(managedFirst, secondCounter)
            local tray = modern_buff_tray
            local window = 'BuffWindow'
            local art, slot = hs.UI.windows.ChildArt, hs.UI.buffs.Slot
            local artCalls, slotCalls = 0, 0
            ui.Invalidate() -- (the decals are read once per spell, and again after this: each read below shares one)
            hs.UI.windows.ChildArt = function(w, child, part)
                assert(w == window and part == 'decal')
                artCalls = artCalls + 1
                local index = tonumber(child:match('^Buff(%d+)$'))
                return buffTestTexture, index, 0.25, index + 0.5, 0.75
            end
            hs.UI.buffs.Slot = function(...)
                slotCalls = slotCalls + 1
                return slot(...)
            end
            local a = tray.LiveItems(window, managedFirst)
            local b = tray.LiveItems(window, not managedFirst)
            assert(a == tray.LiveItems(window, managedFirst) and b == tray.LiveItems(window, not managedFirst))
            hs.UI.windows.ChildArt, hs.UI.buffs.Slot = art, slot
            assert(artCalls == 16 and slotCalls == 84, ('art %d, slots %d'):format(artCalls, slotCalls))
            local legacy, managed = a, b
            if managedFirst then legacy, managed = b, a end
            assert(legacy ~= managed and legacy[1] ~= managed[1])
            assert(legacy[1].counter == '8' and legacy[2].counter == '8')
            assert(legacy[1].limit == '7' and legacy[2].limit == '7')
            assert(managed[1].counter == '3' and managed[1].counterType == 'D')
            assert(managed[2].counter == secondCounter and managed[2].counterType == (secondCounter and 'D'))
            assert(managed[1].limit == '11' and managed[2].limit == '7')
            assert(managed[1].totalMs == 48000 and legacy[1].totalMs <= managed[1].totalMs)
            for i = 1, 16 do
                local l, m = legacy[i], managed[i]
                assert(l.name == m.name and l.spell == m.spell)
                assert(m.tex == buffTestTexture and l.tex == m.tex)
                assert(l.u0 == i - 1 and l.u0 == m.u0 and l.u1 == m.u1 and l.v0 == m.v0 and l.v1 == m.v1)
            end
        end
    )lua");
    s.frames(1);
    run("checkBuffPresentations(false, '5')");
    buffs[1].counters_known = false;
    s.frames(1);
    run("checkBuffPresentations(true, nil)");
}

TEST_CASE("UI packs (modern): Buff and Song labels expand only the template tokens they use") {
    test::ScratchDir scratch("ui_pack_buff_song_templates");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    s.lua.set_entry_scripts({"buffs.lua", "songs.lua"});
    s.frames(2);
    auto run = [&](const char* code) {
        INFO(std::string(code));
        lua_State* lua = s.lua.state();
        const int rc = luaL_dostring(lua, code);
        INFO(std::string(rc == LUA_OK ? "" : lua_tostring(lua, -1)));
        REQUIRE(rc == LUA_OK);
    };
    run(R"lua(
        local Tray = dofile('lib/bufftray.lua')
        local C = dofile('lib/buffconfig.lua')
        local window = C.Windows[1]
        local cfg = C.Preset(window, 'Full-Width Countdown')
        cfg.trackText, cfg.trackDualContrast, cfg.timerFormat = 'custom', false, 'seconds'
        cfg.width, cfg.permanent = 400, false
        cfg.trackTemplate = '{{name}} {time0} {TIME} { time } {other} {slot}'
        local item = { slot = 2, name = 'Guard', ms = 16000, good = true, totalMs = 32000 }
        local items = { item }
        local gsub = string.gsub
        local draw = ui.DrawText
        buffLabelTest = { cfg = cfg, item = item, expansions = 0, text = {} }
        local test = buffLabelTest
        string.gsub = function(source, pattern, ...)
            if pattern == '{(%a+)}' then test.expansions = test.expansions + 1 end
            return gsub(source, pattern, ...)
        end
        ui.DrawText = function(x, y, r, g, b, a, text, ...)
            test.text[text] = true
            return draw(x, y, r, g, b, a, text, ...)
        end
        ui.window('Buff template fixture', function()
            test.text = {}
            ui.SetNextWindowSize(1200, 200)
            ui.Begin('Buff template fixture')
            local x, y = ui.GetCursorScreenPos()
            Tray.Preview(window, cfg, items, x, y, 1100, 150)
            ui.End()
        end)
        function checkBuffLabel(count, text)
            assert(test.expansions == count, ('actual expansions %d, expected %d'):format(test.expansions, count))
            assert(test.text[text], 'missing drawn text: ' .. text)
        end
    )lua");
    s.frames(2);
    run("checkBuffLabel(1, '{Guard} {time0} {TIME} { time } {other} 2'); buffLabelTest.item.ms = 15000");
    s.frames(1);
    run("checkBuffLabel(1, '{Guard} {time0} {TIME} { time } {other} 2'); buffLabelTest.item.name = 'Ward'");
    s.frames(1);
    run("checkBuffLabel(2, '{Ward} {time0} {TIME} { time } {other} 2'); buffLabelTest.cfg.trackTemplate = '{{time}} {slot} {time}'");
    s.frames(1);
    run("checkBuffLabel(3, '{15s} 2 15s'); buffLabelTest.item.name = 'Aura'");
    s.frames(1);
    run("checkBuffLabel(3, '{15s} 2 15s'); buffLabelTest.item.ms = 14000");
    s.frames(1);
    run("checkBuffLabel(4, '{14s} 2 14s'); buffLabelTest.cfg.trackTemplate = '{name} {time} {name}'");
    s.frames(1);
    run("checkBuffLabel(5, 'Aura 14s Aura'); buffLabelTest.cfg.trackTemplate = 'Øverall 100% {slot}'");
    s.frames(1);
    run("checkBuffLabel(6, 'Øverall 100% 2'); buffLabelTest.item.name, buffLabelTest.item.ms = 'Light', -1");
    s.frames(1);
    run("checkBuffLabel(6, 'Øverall 100% 2'); buffLabelTest.cfg.trackTemplate = '{slot} {name} {time}'");
    s.frames(1);
    run("checkBuffLabel(7, '2 Light '); buffLabelTest.cfg.permanent = true");
    s.frames(1);
    run("checkBuffLabel(8, '2 Light ∞')");
    CHECK(s.lua.load_status().errors.empty());
}

// CBuffWindow::OnProcessFrame fades a buff under 19 s; an applied draft or preset keeps that cue.
TEST_CASE("UI packs (modern): Buff and Song icons fade under 19 s in the stock layout and in a preset") {
    test::ScratchDir scratch("ui_pack_buff_song_fade");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    s.lua.set_entry_scripts({"buffs.lua", "songs.lua"});
    s.frames(2);
    auto run = [&](const char* code) {
        INFO(std::string(code));
        lua_State* lua = s.lua.state();
        const int rc = luaL_dostring(lua, code);
        INFO(std::string(rc == LUA_OK ? "" : lua_tostring(lua, -1)));
        REQUIRE(rc == LUA_OK);
    };
    lua_pushlightuserdata(s.lua.state(), &s);
    lua_setglobal(s.lua.state(), "buffFadeTexture");
    run(R"lua(
        local Tray = dofile('lib/bufftray.lua')
        local C = dofile('lib/buffconfig.lua')
        local window = C.Windows[1]
        local stock = C.Live(window)
        assert(stock.legacy)
        buffFadeTest = { cfg = stock, alphas = {} }
        local test = buffFadeTest
        -- the icon's art is drawn with the tray's opacity times the fade (its alpha, the image's last argument)
        local image = ui.DrawImage
        ui.DrawImage = function(tex, ...)
            if tex == buffFadeTexture then test.alphas[#test.alphas + 1] = select(12, ...) end
            return image(tex, ...)
        end
        local items = { { slot = 1, name = 'Guard', ms = 9000, good = true, totalMs = 32000, fade = 0.5,
                          tex = buffFadeTexture, u0 = 0, v0 = 0, u1 = 1, v1 = 1 } }
        ui.window('Buff fade fixture', function()
            test.alphas = {}
            ui.SetNextWindowSize(800, 200)
            ui.Begin('Buff fade fixture')
            local x, y = ui.GetCursorScreenPos()
            Tray.Preview(window, test.cfg, items, x, y, 700, 150)
            ui.End()
        end)
        function checkBuffFade(fade)
            local expected = C.Normalize(window, test.cfg).opacity / 100 * fade
            assert(#test.alphas >= 1, 'no icon drawn')
            for _, a in ipairs(test.alphas) do
                assert(math.abs(a - expected) < 1e-6, ('alpha %.4f, expected %.4f'):format(a, expected))
            end
        end
        function useBuffPreset(name) test.cfg = C.Preset(window, name) end
    )lua");
    s.frames(2);
    run("checkBuffFade(0.6); useBuffPreset('Numbered Spell List')"); // 0.2 + 0.8 * 0.5
    s.frames(2);
    run("checkBuffFade(0.6); useBuffPreset('Full-Width Countdown')");
    s.frames(2);
    run("checkBuffFade(0.6)");
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): a dragged fixed-anchor Buff tray saves its place once, when the mouse is let go") {
    test::ScratchDir scratch("ui_pack_buff_tray_drag");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_entry_scripts({"buffs.lua"});
    s.lua.set_setting("hud.unlocked", "1"); // layout mode: a drag anywhere on the frame moves it
    auto run = [&](const char* code) {
        INFO(std::string(code));
        lua_State* lua = s.lua.state();
        const int rc = luaL_dostring(lua, code);
        INFO(std::string(rc == LUA_OK ? "" : lua_tostring(lua, -1)));
        REQUIRE(rc == LUA_OK);
    };
    run(R"lua(
        local C = dofile('lib/buffconfig.lua')
        local window = C.Windows[1]
        local cfg = C.Preset(window, 'Numbered Spell List')
        cfg.anchor, cfg.offsetX, cfg.offsetY, cfg.hideEmpty, cfg.show = 'top-left', 100, 120, false, true
        assert(C.Write(window, cfg))
        buffTrayWrites = 0
        local set = ui.SetSetting
        ui.SetSetting = function(key, ...)
            if key == 'hud.buffManager.settings.' .. window then buffTrayWrites = buffTrayWrites + 1 end
            return set(key, ...)
        end
        function buffTrayOffsets()
            local live = C.Live(window)
            return live.offsetX .. ',' .. live.offsetY .. ',' .. buffTrayWrites
        end
    )lua");
    s.api.show("BuffWindow", true);
    s.frames(3);
    const auto* tray = ImGui::FindWindowByName("###modern.BuffWindow");
    REQUIRE(tray);
    const auto read = [&] {
        lua_State* lua = s.lua.state();
        REQUIRE(luaL_dostring(lua, "return buffTrayOffsets()") == LUA_OK);
        std::string v = lua_tostring(lua, -1);
        lua_settop(lua, 0);
        return v;
    };
    REQUIRE(read() == "100,120,0");
    const ImVec2 start = tray->Pos;
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 from(tray->Pos.x + tray->Size.x / 2, tray->Pos.y + tray->Size.y / 2);
    io.AddMousePosEvent(from.x, from.y);
    s.frames(1);
    io.AddMouseButtonEvent(0, true);
    s.frames(1);
    for (int i = 1; i <= 10; ++i) {
        io.AddMousePosEvent(from.x + 8.0f * static_cast<float>(i), from.y + 6.0f * static_cast<float>(i));
        s.frames(1);
    }
    CHECK(read() == "100,120,0"); // nothing written while the mouse is down
    CHECK(tray->Pos.x > start.x + 40); // drawn where it is dragged meanwhile
    io.AddMouseButtonEvent(0, false);
    s.frames(2);
    io.AddMousePosEvent(-1000, -1000);
    s.frames(2);
    int x = 0, y = 0, writes = 0;
    REQUIRE(std::sscanf(read().c_str(), "%d,%d,%d", &x, &y, &writes) == 3);
    CHECK(writes == 1);
    CHECK(x > 140);
    CHECK(y > 150);
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs: server shroud catalogs and storage draw in both packs") {
    for (const char* pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch("ui_pack_shroud_test");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack,
                 fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            test::Rig rig;
            REQUIRE(rig.to_zone());
            Session s(dir, pack);
            s.host.conn = &rig.conn;
            lua_State* L = s.lua.state();
            auto run = [&](const char* code) {
                INFO(code);
                const int result = luaL_dostring(L, code);
                INFO((lua_tostring(L, -1) ? lua_tostring(L, -1) : ""));
                REQUIRE(result == LUA_OK);
                lua_settop(L, 0);
            };
            auto offer = [&](std::uint32_t context) {
                ByteWriter payload;
                payload.le(context);
                payload.zeros(8);
                net::detail::write_cstring(payload, "PROGRESSION\a" "12\a" "Scouts\a" "Scout forms\a"
                    "BRANCH\a" "44\a" "Trackers\a" "Track a target\a" "50\a"
                    "TEMPLATE\a" "Kobold\a" "391\a" "20\a" "1\a"
                    "TEMPLATE\a" "Gnoll\a" "392\a" "25\a" "0");
                rig.conn.receive_zone_packet_for_test(net::make_packet(net::Op::ShroudSelectionWindow, std::move(payload)));
            };
            auto drawn = [&](std::string title, std::string_view screen) {
                if (std::string_view(pack) == "modern") title += "###modern." + std::string(screen);
                const auto* window = ImGui::FindWindowByName(title.c_str());
                return window && window->WasActive;
            };
            s.frames(2);
            CHECK_FALSE(s.api.shown("ProgressionSelectionWnd"));
            offer(0);
            s.frames(2);
            CHECK(s.api.shown("ProgressionSelectionWnd"));
            CHECK(s.api.replaces("ProgressionSelectionWnd"));
            CHECK(drawn("Spirit Shroud Selection", "ProgressionSelectionWnd"));
            run(R"lua(
                local screen = "ProgressionSelectionWnd"
                local windows = hs.UI.windows
                assert(windows.ListInfo(screen, "Forms") == 2)
                assert(windows.ListRow(screen, "Forms", 0)[2] == "Kobold")
                assert(windows.ListClick(screen, "Forms", 1, "left"))
                assert(windows.ChildState(screen, "Accept") == false)
                windows.Show(screen, false)
            )lua");
            CHECK_FALSE(s.api.shown("ProgressionSelectionWnd"));

            game::Task mission;
            mission.task_id = 926;
            mission.title = "Scout the ruins";
            mission.type = game::kTaskTypeShared;
            rig.conn.receive_zone_packet_for_test(net::encode_task_description(mission));
            offer(mission.task_id);
            s.frames(2);
            CHECK(s.api.shown("TaskTemplateSelectWnd"));
            CHECK(s.api.replaces("TaskTemplateSelectWnd"));
            CHECK(drawn("Monster Mission Selection", "TaskTemplateSelectWnd"));
            run(R"lua(hs.UI.windows.Show("TaskTemplateSelectWnd", false))lua");
            CHECK_FALSE(s.api.shown("TaskTemplateSelectWnd"));

            ByteWriter roles;
            roles.zeros(8);
            roles.le(mission.task_id);
            roles.zeros(5);
            roles.le<std::uint32_t>(1);
            roles.le<std::uint32_t>(913);
            roles.le<std::int32_t>(1);
            roles.le<std::int32_t>(1);
            roles.zeros(4);
            roles.le<std::uint8_t>(1);
            net::detail::write_cstring(roles, "Watch Captain");
            rig.conn.receive_zone_packet_for_test(net::make_packet(net::Op::MonsterMissionCatalog, std::move(roles)));
            s.frames(2);
            CHECK(drawn("Monster Mission Selection", "TaskTemplateSelectWnd"));
            run(R"lua(
                local screen = "TaskTemplateSelectWnd"
                local windows = hs.UI.windows
                local role = windows.ListRow(screen, "Forms", 0)
                assert(role[1] == "Required" and role[2] == "Watch Captain" and role[5] == "0 / 1")
                assert(windows.ListClick(screen, "Forms", 0, "left"))
                assert(windows.ChildState(screen, "Accept"))
                assert(windows.ClickChild(screen, "Accept", "left"))
                assert(windows.ChildState(screen, "Accept") == false)
            )lua");
            ByteWriter refused;
            refused.zeros(8);
            refused.le<std::uint32_t>(913);
            refused.le<std::uint32_t>(1);
            rig.conn.receive_zone_packet_for_test(net::make_packet(net::Op::MonsterMissionResult, std::move(refused)));
            run(R"lua(assert(hs.UI.windows.ChildState("TaskTemplateSelectWnd", "Accept")))lua");
            rig.conn.receive_zone_packet_for_test(net::encode(std::vector<net::SharedTaskMember>{{"Helper", true, 0}}));
            ByteWriter assignment;
            assignment.zeros(8);
            assignment.fixed_string("Helper", 64);
            assignment.le<std::uint32_t>(913);
            rig.conn.receive_zone_packet_for_test(net::make_packet(net::Op::MonsterMissionAssignment, std::move(assignment)));
            s.frames(2);
            run(R"lua(
                local screen = "TaskTemplateSelectWnd"
                local windows = hs.UI.windows
                local role = windows.ListRow(screen, "Forms", 0)
                assert(role[4] == "Full" and role[5] == "1 / 1")
                assert(windows.ChildState(screen, "Accept") == false)
                windows.Show(screen, false)
            )lua");

            ByteWriter progress;
            progress.le<std::uint32_t>(1);
            constexpr std::string_view progress_text = "PROGRESSION\a" "12\a" "Scouts\a" "Scout forms\a"
                "1\a" "2\a" "Gnoll\a" "Gnoll form\a" "50";
            progress.bytes(std::as_bytes(std::span(progress_text.data(), progress_text.size())));
            rig.conn.receive_zone_packet_for_test(net::make_packet(net::Op::ShroudProgress, std::move(progress)));
            run(R"lua(
                local windows = hs.UI.windows
                assert(windows.ChildShown("InventoryWindow", "ShroudProgressButton") == true)
                assert(windows.ClickChild("InventoryWindow", "ShroudProgressButton", "left"))
            )lua");
            s.frames(2);
            CHECK(drawn("Spirit Shroud Progress", "ShroudProgressWnd"));
            run(R"lua(hs.UI.windows.Show("ShroudProgressWnd", false))lua");

            REQUIRE(rig.conn.profile());
            net::Spawn banker;
            banker.spawn_id = 133;
            banker.name = "Shroud Banker";
            banker.npc = 1;
            banker.class_ = 40;
            banker.motion.x = rig.conn.profile()->x;
            banker.motion.y = rig.conn.profile()->y;
            banker.motion.z = rig.conn.profile()->z;
            rig.conn.receive_zone_packet_for_test(net::encode(banker));
            ByteWriter open;
            open.le<std::uint32_t>(0);
            open.le(banker.spawn_id);
            rig.conn.receive_zone_packet_for_test(net::make_packet(net::Op::AltStorage, std::move(open)));
            ByteWriter items;
            items.le<std::uint32_t>(3600);
            items.le<std::uint32_t>(1);
            net::detail::write_cstring(items, "Tracker's Ledger");
            items.le<std::uint32_t>(431);
            items.le<std::uint64_t>(937);
            items.le<std::uint32_t>(2);
            rig.conn.receive_zone_packet_for_test(net::make_packet(net::Op::AltStorageList, std::move(items)));
            s.frames(2);
            CHECK(s.api.shown("AltStorageWnd"));
            CHECK(s.api.replaces("AltStorageWnd"));
            CHECK(drawn("Shroud Bank", "AltStorageWnd"));
            run(R"lua(
                local windows = hs.UI.windows
                local screen = "AltStorageWnd"
                assert(windows.ListRow(screen, "ItemList", 0)[1] == "Tracker's Ledger")
                assert(windows.Text(screen, "TimerLabel") == "01:00:00")
                assert(windows.ChildState(screen, "GetButton") == false)
            )lua");
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: the server plugins' question draws above the loading cover in each pack") {
    // In the world, and on the loading screen, where a required plugin's question holds the zone-in (no game or
    // character UI is ready there).
    for (const bool in_game : {true, false})
    for (const char* pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        CAPTURE(in_game);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch(std::string("ui_pack_consent_") + pack + (in_game ? "_game" : "_load"));
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack, {}, in_game);
            std::optional<plugin::ConsentPrompt> prompt;
            s.host.plugin_consent = [&] { return prompt; };
            s.host.answer_plugin_consent = [&](std::optional<bool>) { prompt.reset(); };
            ui::LoadingView loading;
            loading.title = "Checking required add-ons";
            loading.detail = "Review the required plugin's permission request to continue.";
            auto consent_window = [&]() -> ImGuiWindow* {
                for (ImGuiWindow* win : ImGui::GetCurrentContext()->Windows)
                    if (win->WasActive && (std::string(win->Name).find("###modern.PluginConsent") != std::string::npos ||
                                           std::string(win->Name) == "Server Plugins"))
                        return win;
                return nullptr;
            };
            auto draw_index = [](const ImDrawList* list) {
                const ImDrawData* data = ImGui::GetDrawData();
                for (int i = 0; i < data->CmdLists.Size; ++i)
                    if (data->CmdLists[i] == list) return i;
                return -1;
            };
            auto foreground_cover = [&] {
                const ImDrawList* foreground = ImGui::GetForegroundDrawList();
                CHECK_FALSE(foreground->VtxBuffer.empty());
                CHECK(draw_index(foreground) == ImGui::GetDrawData()->CmdLists.Size - 1);
                CHECK(ImGui::GetBackgroundDrawList()->VtxBuffer.empty());
            };
            s.frames(2, nullptr, &loading);
            CHECK(s.api.replaces("PluginConsent")); // the client's own prompt stays off
            CHECK(consent_window() == nullptr);
            foreground_cover();
            plugin::ConsentPrompt p;
            p.server = "Alpha";
            p.serial = 1;
            p.files.push_back({"MQ2Thing", "MQ2Thing.so", 2u * 1024 * 1024, {}});
            p.files.push_back({"MQ2Other", "MQ2Other.so", 4096, {}});
            prompt = p;
            s.frames(3, nullptr, &loading);
            ImGuiWindow* consent = consent_window();
            REQUIRE(consent);
            // The loading screen is a window over every other one (in the world: the pack's windows, drawn before it),
            // beneath the question alone; nothing goes in the foreground list over the question.
            ImGuiWindow* cover = ImGui::FindWindowByName(ui::kLoadingCoverWindow);
            REQUIRE(cover);
            CHECK_FALSE(cover->DrawList->VtxBuffer.empty());
            CHECK(draw_index(consent->DrawList) > draw_index(cover->DrawList));
            int beneath = 0;
            for (ImGuiWindow* win : ImGui::GetCurrentContext()->Windows) {
                if (win == cover || win->RootWindow == consent || !win->WasActive || win->DrawList->VtxBuffer.empty() ||
                    draw_index(win->DrawList) < 0)
                    continue;
                CAPTURE(win->Name);
                CHECK(draw_index(win->DrawList) < draw_index(cover->DrawList));
                ++beneath;
            }
            if (in_game) CHECK(beneath > 0); // (the pack draws its game windows; the check above has something to do)
            CHECK(ImGui::GetForegroundDrawList()->VtxBuffer.empty());
            // The mouse anywhere but the question is over the cover, not the windows beneath it.
            ImGui::GetIO().AddMousePosEvent(consent->Pos.x > 40.0f ? 5.0f : 1595.0f, 895.0f);
            s.frames(1, nullptr, &loading);
            CHECK(ImGui::GetCurrentContext()->HoveredWindow == cover);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            prompt.reset();
            s.frames(2, nullptr, &loading);
            CHECK(consent_window() == nullptr);
            foreground_cover();
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs (modern): closed dialogs and the stable EQ button avoid idle allocations") {
    test::ScratchDir scratch("ui_pack_closed_dialog_allocations");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    s.lua.set_entry_scripts({"blockedbuff.lua", "blockedpetbuff.lua", "pluginconsent.lua", "game_menu.lua", "shrouds.lua"});
    s.host.plugin_consent = [] { return std::optional<plugin::ConsentPrompt>{}; };
    s.api.show("EQMainWnd", true);
    REQUIRE(s.lua.set_setting("test.pos.EQMainWnd", "24,48"));
    s.frames(12);

    for (const char* name : {"BlockedBuffWnd", "BlockedPetBuffWnd", "PluginConsent", "ShroudProgressWnd",
                             "AltStorageWnd"}) {
        CHECK(s.api.replaces(name));
        CHECK_FALSE(s.api.shown(name));
    }
    REQUIRE(s.lua.run_for_test("", "firstAnchor = modern.menuAnchor; return firstAnchor ~= nil") == "true");
    core::frame_sections::current_bytes().clear();
    s.frames(30);
    const auto sections = core::frame_sections::take_bytes();
    for (const std::string_view name : {"Lua window Blocked Spells", "Lua window Blocked Pet Spells",
                                        "Lua window Server Plugins", "Lua window EQ Button",
                                        "Lua window Spirit Shroud Progress", "Lua window Shroud Bank"}) {
        CAPTURE(name);
        const auto row = std::find_if(sections.begin(), sections.end(), [name](const auto& e) { return e.first == name; });
        REQUIRE(row != sections.end());
        CHECK(row->second == 0);
    }
    CHECK(s.lua.run_for_test("", "return modern.menuAnchor == firstAnchor") == "true");
    REQUIRE(s.lua.set_setting("test.pos.EQMainWnd", "42,72"));
    s.frames(3);
    CHECK(s.lua.run_for_test("", "return modern.menuAnchor ~= firstAnchor and "
                                "modern.menuAnchor[1] - firstAnchor[1] == 18 and "
                                "modern.menuAnchor[2] - firstAnchor[2] == 24") == "true");

    s.api.show("BlockedBuffWnd", true);
    s.api.show("BlockedPetBuffWnd", true);
    s.frames(3);
    const auto* own = ImGui::FindWindowByName("Blocked Spells###modern.BlockedBuffWnd");
    const auto* pet = ImGui::FindWindowByName("Blocked Pet Spells###modern.BlockedPetBuffWnd");
    REQUIRE(own);
    REQUIRE(pet);
    CHECK(own->WasActive);
    CHECK(pet->WasActive);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    core::frame_sections::current_bytes().clear();
}

// A required add-on that failed in the world (docs/plugins.md "Opt-in add-on policies"): each pack draws the Server
// add-ons warning in the client's place ("AddonPolicy" replaced) only while there is one, with a close box, and its
// Retry calls the client's with that failure's serial; no Retry where the failure cannot be retried.
TEST_CASE("UI packs: the Server add-ons warning shows only for a failure, can be closed, and Retry reaches the client") {
    for (const char* pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch(std::string("ui_pack_addon_policy_") + pack);
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            ui::AddonPolicyView view;
            int retries = 0;
            s.host.addon_policy = &view;
            s.host.retry_required_addons = [&] { ++retries; };
            auto window = [&]() -> ImGuiWindow* {
                for (ImGuiWindow* win : ImGui::GetCurrentContext()->Windows)
                    if (win->WasActive && (std::string(win->Name).find("###modern.AddonPolicy") != std::string::npos ||
                                           std::string(win->Name) == "Server add-ons"))
                        return win;
                return nullptr;
            };
            lua_State* L = s.lua.state();
            REQUIRE(luaL_dostring(L, R"lua(
local button, invisible = ui.Button, ui.InvisibleButton
retryRect = nil
ui.Button = function(label, ...)
  local hit = button(label, ...)
  if label == "Retry##addonpolicy" then retryRect = { ui.GetItemRect() } end
  return hit
end
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  if id == "##addonpolicyretry" then retryRect = { ui.GetItemRect() } end
  if id == "##close" then closeSeen = true end -- (the gamepad pack's own close button)
  return hit
end
)lua") == LUA_OK);
            s.frames(2);
            CHECK(s.api.replaces("AddonPolicy")); // the client's own window stays off
            CHECK(window() == nullptr);           // nothing failed: nothing shown

            view.failed = view.can_retry = true;
            view.serial = 1;
            view.message = "Required add-on owner/thing failed with an error in a command";
            s.frames(3);
            ImGuiWindow* shown = window();
            REQUIRE(shown != nullptr);
            lua_getglobal(L, "closeSeen");
            CHECK((shown->HasCloseButton || lua_toboolean(L, -1))); // the player can put it away
            lua_settop(L, 0);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            lua_getglobal(L, "retryRect");
            REQUIRE(lua_istable(L, -1));
            float rect[4]{};
            for (int i = 0; i < 4; ++i) {
                lua_rawgeti(L, -1, i + 1);
                rect[i] = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
            lua_settop(L, 0);
            auto& io = ImGui::GetIO();
            io.AddMousePosEvent((rect[0] + rect[2]) / 2, (rect[1] + rect[3]) / 2);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            io.AddMouseButtonEvent(0, false);
            s.frames(1);
            CHECK(retries == 1);

            // A failure Retry cannot help with: shown, without Retry.
            view.can_retry = false;
            view.serial = 2;
            luaL_dostring(L, "retryRect = nil");
            s.frames(3);
            CHECK(window() != nullptr);
            lua_getglobal(L, "retryRect");
            CHECK(lua_isnil(L, -1));
            lua_settop(L, 0);

            view.failed = false;
            view.serial = 3;
            s.frames(3);
            CHECK(window() == nullptr);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("Modern Server Management uses authorized snapshots and submits only reviewed edits") {
    const fs::path source = fs::path(__FILE__).parent_path().parent_path() / "ui/modern";
    hailstone::test::ScratchDir scratch("ui_server_management_");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(source, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session session(dir, "modern");
        bool authorized = false;
        bool paused = false;
        int saves = 0;
        int reloads = 0;
        int full_snapshots = 0;
        int catalog_refreshes = 0;
        app::ServerManagementView snapshot;
        snapshot.serial = 1;
        snapshot.catalog_serial = 1;
        snapshot.revision = "42";
        snapshot.file_revision = "20261124T010000Z-zone-1";
        snapshot.minimum_status = 210;
        snapshot.fields = {{"commands", "block_groups", "movement_automation"},
                           {"commands", "gm", "/nav:200"},
                           {"addons", "required", "example/hud:1.0.0"}, {"local_extension", "keep_me", "original"},
                           {"commands", "default", "deny"}};
        snapshot.commands = {{"/nav", "Walk a route", "extended", {}, {"movement_automation", "non_rof2"}},
                             {"/moveto", "Walk to a location", "extended", {}, {"movement_automation", "non_rof2"}},
                             {"/finditem", "Search your inventory", "extended", {"/advi"}, {"non_rof2"}},
                             {"/follow", "Follow a player", "stock", {}, {}},
                             {"/target", "Select a target", "stock", {}, {}},
                             {"/camp", "Camp", "stock", {}, {}},
                             {"/quit", "Quit", "stock", {}, {}},
                             {"/exit", "Exit", "stock", {}, {}},
                             {"/servermanagement", "Open this window", "extended", {}, {"non_rof2"}},
                             {"/notes", "Add-on notes", "addon", {}, {"addon_commands"}}};
        session.host.server_management_available = [] { return true; };
        session.host.server_management = [&](std::uint32_t known, std::uint32_t known_catalog) -> std::optional<app::ServerManagementView> {
            if (!authorized) return std::nullopt;
            if (paused) return app::ServerManagementView{.paused = true};
            if (known != snapshot.serial) {
                ++full_snapshots;
                return snapshot;
            }
            app::ServerManagementView metadata;
            metadata.serial = snapshot.serial;
            metadata.catalog_serial = snapshot.catalog_serial;
            metadata.revision = snapshot.revision;
            metadata.file_revision = snapshot.file_revision;
            metadata.saving = snapshot.saving;
            metadata.reloading = snapshot.reloading;
            metadata.reload_required = snapshot.reload_required;
            metadata.message = snapshot.message;
            if (known_catalog != snapshot.catalog_serial) {
                ++catalog_refreshes;
                metadata.commands = snapshot.commands;
            }
            return metadata;
        };
        session.host.open_server_management = [&] {
            CHECK(snapshot.reload_required);
            CHECK_FALSE(snapshot.reloading);
            snapshot.reloading = true;
            ++reloads;
            return true;
        };
        session.host.save_server_management = [&](std::string_view revision, const auto& edits) {
            ++saves;
            if (saves == 4) {
                CHECK(revision == "46");
                REQUIRE(edits.size() == 1);
                CHECK(edits.front().section == "camping");
                CHECK(edits.front().key == "client_fast_camp");
                CHECK(edits.front().value == "off");
                snapshot.saving = true;
                return true;
            }
            CHECK(revision == (saves == 1 ? "43" : saves == 2 ? "44" : "45"));
            REQUIRE(edits.size() == (saves <= 2 ? 2 : 1));
            if (saves <= 2) {
                CHECK(edits.front().section == "commands");
                CHECK(edits.front().key == "blocked_message");
                CHECK(edits.front().value == "This command was blocked by your server admin.");
            }
            CHECK(edits.back().section == "commands");
            CHECK(edits.back().key == "gm");
            CHECK(edits.back().value == "/nav:253, /targ:205");
            snapshot.saving = true;
            return true;
        };
        auto visible = [] {
            ImGuiWindow* win = ImGui::FindWindowByName("Server Management###modern.ServerManagement");
            return win && win->WasActive;
        };
        lua_State* L = session.lua.state();
        REQUIRE(luaL_dostring(L, R"lua(
local draftModel = dofile("lib/server_management.lua")
local draft = draftModel.new({
  fields = {
    { section = "commands", key = "allow", value = "Ephemeral, /ADVI, :, /" },
    { section = "commands", key = "block_groups", value = "non_rof2" },
    { section = "commands", key = "gm", value = "/Retained:typo" },
    { section = "addons", key = "allow", value = "https://github.com/example/hud, example/keep" },
    { section = "addons", key = "required", value = "example/hud : V1.2.0-rc.10+written, example/hud:1.2.0-rc.2, " ..
      "example/hud:1.2.0-rc.10+equal, example/release:2.0.0+release, example/release:2.0.0-rc.1, " ..
      "example/text:3.1.0-alpha.zz, example/text:3.1.0-alpha.100, example/text:3.1.0-alpha" },
    { section = "addons", key = "suggest", value = "example/other@v1.3.0" }
  },
  commands = {
    { name = "/finditem", description = "Search inventory", origin = "extended", aliases = { "/advi" }, groups = { "non_rof2" } },
    { name = "/emote", description = "Emote", origin = "stock", aliases = { ":" }, groups = {} }
  }
})
local command = assert(draftModel.filterCommands(draft, "extended", "AdVi")[1])
assert(draftModel.commandEffective(draftModel.commandRules(draft), command) == "allow")
assert(draftModel.commandRules(draft).commands["/emote"] == "allow")
draftModel.setCommandRule(draft, "/advi", "", false)
assert(draftModel.commandEffective(draftModel.commandRules(draft), command) == "block")
assert(draftModel.get(draft, "commands.allow") == "Ephemeral, :, /")
draftModel.set(draft, "commands.gm", "/ADVI:200, /finditem:150, ::210, /Unlisted:75, /Retained:typo")
local rule, _, status = draftModel.commandEffective(draftModel.commandRules(draft), command)
assert(rule == "gm" and status == 200)
assert(draftModel.commandRules(draft).gm["/emote"].minimum == 210)
draftModel.setCommandRule(draft, "/advi", "gm", false, 253)
local retained = draftModel.get(draft, "commands.gm")
assert(retained == "/ADVI:253, ::210, /Unlisted:75, /Retained:typo")
assert(draftModel.validCommandGmList(retained, draft.saved["commands.gm"]))
assert(not draftModel.validCommandGmList(retained .. ", /Retained:typo", draft.saved["commands.gm"]))
assert(not draftModel.validCommandGmList(retained .. ", /Other:typo", draft.saved["commands.gm"]))
draftModel.set(draft, "commands.block", "/ADVI")
assert(draftModel.commandEffective(draftModel.commandRules(draft), command) == "block")
draftModel.set(draft, "commands.block", "")
draftModel.set(draft, "commands.gm", "/ADVI:oops, /finditem:150")
rule, _, status = draftModel.commandEffective(draftModel.commandRules(draft), command)
assert(rule == "gm" and status == nil)
draftModel.setCommandRule(draft, "/advi", "gm")
assert(draftModel.get(draft, "commands.gm") == "/ADVI:200")
draftModel.setCommandRule(draft, "/advi", "allow")
assert(draftModel.get(draft, "commands.gm") == "")
assert(draftModel.commandEffective(draftModel.commandRules(draft), command) == "allow")
assert(not draftModel.validCommandGmList("/finditem:0"))
assert(not draftModel.validCommandGmList("/finditem:32768"))
assert(not draftModel.validCommandGmList("/:200"))
assert(draftModel.validCommandGmList("/finditem:32767, ::150"))
local _, byId = draftModel.addons(draft)
local addon = assert(byId["example/hud"])
assert(addon.mode == "required" and addon.minimum == "V1.2.0-rc.10+written")
assert(byId["example/release"].minimum == "2.0.0+release")
assert(byId["example/text"].minimum == "3.1.0-alpha.zz")
assert(draft.edits["addons.required"] == nil)
draftModel.setAddonMinimum(draft, addon, "2.0.1")
assert(draftModel.get(draft, "addons.required") == "example/hud:2.0.1, example/release:2.0.0+release, " ..
  "example/release:2.0.0-rc.1, example/text:3.1.0-alpha.zz, example/text:3.1.0-alpha.100, example/text:3.1.0-alpha")
assert(draftModel.get(draft, "addons.allow") == "https://github.com/example/hud, example/keep")
assert(draftModel.get(draft, "addons.suggest") == "example/other@v1.3.0")

local target = { name = "/target", description = "Select a target", origin = "stock", aliases = {}, groups = {} }
local resolves = 0
local prefixDraft = draftModel.new({ fields = {}, commands = { target } }, function(name)
  assert(name == "/targ")
  resolves = resolves + 1
  return "/target"
end)
draftModel.set(prefixDraft, "commands.gm", "/TARG:204")
rule, _, status = draftModel.commandEffective(draftModel.commandRules(prefixDraft), target)
assert(rule == "gm" and status == 204)
draftModel.setCommandRule(prefixDraft, "/target", "gm", false, 205)
assert(draftModel.get(prefixDraft, "commands.gm") == "/TARG:205" and resolves == 1)

local button, input, select, color, invisibleButton, header =
  ui.Button, ui.InputTextWithHint, ui.Selectable, ui.TextColored, ui.InvisibleButton, ui.CollapsingHeader
local beginCombo, endCombo = ui.BeginCombo, ui.EndCombo
local fastCampCombo
ui.BeginCombo = function(id, preview, ...)
  if editFastCamp and id == "##camping.client_fast_camp" then
    assert(preview == "On")
    fastCampCombo = true
    return true
  end
  return beginCombo(id, preview, ...)
end
ui.EndCombo = function()
  if fastCampCombo then fastCampCombo, editFastCamp = false, nil return end
  endCombo()
end
ui.Button = function(label, ...)
  local clicked = button(label, ...)
  if clickManagement == label then clickManagement = nil return true end
  return clicked
end
ui.InputTextWithHint = function(label, ...)
  local value, changed = input(label, ...)
  if label == "##commands.blocked_message" and managementText then
    value, changed, managementText = managementText, true, nil
  elseif label == "##smgm/nav" and managementStatus then
    value, changed, managementStatus = managementStatus, true, nil
  elseif label == "##commands.gm" and managementGmList then
    value, changed, managementGmList = managementGmList, true, nil
  elseif label == "##smgm/target" and managementTargetStatus then
    value, changed, managementTargetStatus = managementTargetStatus, true, nil
  end
  return value, changed
end
ui.CollapsingHeader = function(label, ...)
  local open = header(label, ...)
  return open or (label == "Command lists" and managementGmList ~= nil)
end
ui.Selectable = function(label, ...)
  if fastCampCombo then return label == "Off" end
  local clicked = select(label, ...)
  if label == visitManagement then visitManagement = nil return true end
  return clicked
end
ui.InvisibleButton = function(label, ...)
  local clicked = invisibleButton(label, ...)
  if label == originManagement then originManagement = nil return true end
  return clicked
end
ui.TextColored = function(r, g, b, a, text)
  if text == "GM access / 210+" then managementRankSeen = true end
  if text == "Blocked" then managementBlockSeen = true end
  if text == "GM 200+" then managementInitialRuleSeen = true end
  if text == "GM 253+" then managementUpdatedRuleSeen = true end
  if text == "GM 204+" then managementPrefixSeen = true end
  if text == "GM 205+" then managementCanonicalSeen = true end
  if text == "Client Fast Camp" then managementFastCampReviewSeen = true end
  if text == "Review changes" then managementReviewSeen = true end
  if text == "This policy restricts /camp, /quit, /exit, /servermanagement. Review these rules before saving." then
    if managementReviewSeen then managementReviewWarningSeen = true else managementWarningSeen = true end
  end
  if text == "GM rules require command:status with a status from 1 to 32767." then managementValidationSeen = true end
  if text == "/notes" then managementNotesSeen = true end
  if text == "/freshaddon" then managementFreshAddonSeen = true end
  if text == "The editor snapshot expired. Reload before saving." then managementExpiredSeen = true end
  if text == "Reloading policy..." then managementReloadingSeen = true end
  if text == "/nav:195 -> /nav:253, /targ:205" then managementServerValueSeen = true end
  if text == "Resolve the changed server values before saving." then managementConflictSeen = true end
  color(r, g, b, a, text)
end
)lua") == LUA_OK);
        session.frames(2);
        CHECK_FALSE(visible());
        authorized = true;
        session.frames(3);
        CHECK(visible());
        CHECK(full_snapshots == 1);
        REQUIRE(luaL_dostring(L, "assert(managementRankSeen and managementBlockSeen and managementInitialRuleSeen and managementWarningSeen)") == LUA_OK);
        // Exercise all controls' immediate-mode window paths, including the add-on list and smaller viewport.
        for (const char* label : {"Client & gameplay", "Add-ons", "Scripts & plugins", "Socials", "Assets & web", "Commands"}) {
            lua_pushstring(L, label);
            lua_setglobal(L, "visitManagement");
            session.frames(2);
            REQUIRE(luaL_dostring(L, "assert(visitManagement == nil)") == LUA_OK);
        }
        session.display_size = {800, 560};
        session.frames(2);
        REQUIRE(luaL_dostring(L, R"lua(
managementStatus = "0"
clickManagement = "Review changes##sm"
)lua") == LUA_OK);
        session.frames(2);
        REQUIRE(luaL_dostring(L, "assert(managementValidationSeen and not managementReviewSeen)") == LUA_OK);
        REQUIRE(luaL_dostring(L, R"lua(
managementStatus = "253"
managementText = "This command was blocked by your server admin."
)lua") == LUA_OK);
        session.frames(2);
        REQUIRE(luaL_dostring(L, R"lua(
originManagement = '##smorigin1'
managementGmList = "/nav:253, /targ:204"
)lua") == LUA_OK);
        session.frames(2);
        REQUIRE(luaL_dostring(L, "assert(managementPrefixSeen); managementTargetStatus = '205'") == LUA_OK);
        session.frames(2);
        REQUIRE(luaL_dostring(L, "assert(managementCanonicalSeen)") == LUA_OK);
        REQUIRE(luaL_dostring(L, "originManagement = '##smorigin3'") == LUA_OK);
        session.frames(2);
        REQUIRE(luaL_dostring(L, "assert(managementUpdatedRuleSeen and managementNotesSeen and not managementFreshAddonSeen)") == LUA_OK);
        snapshot.catalog_serial = 2;
        snapshot.commands.back() = {"/freshaddon", "Newly registered command", "addon", {}, {"addon_commands"}};
        REQUIRE(luaL_dostring(L, "managementNotesSeen = nil") == LUA_OK);
        session.frames(2);
        CHECK(full_snapshots == 1);
        CHECK(catalog_refreshes == 1);
        REQUIRE(luaL_dostring(L, "assert(managementFreshAddonSeen and not managementNotesSeen)") == LUA_OK);
        REQUIRE(luaL_dostring(L, R"lua(
clickManagement = "Review changes##sm"
)lua") == LUA_OK);
        session.frames(2);
        REQUIRE(luaL_dostring(L, "assert(managementReviewWarningSeen)") == LUA_OK);
        paused = true;
        session.host.in_game = false;
        session.frames(2);
        CHECK_FALSE(visible());
        paused = false;
        session.host.in_game = true;
        snapshot.serial = 2;
        snapshot.revision = "43";
        snapshot.reloaded = true;
        session.frames(2);
        CHECK(visible());
        CHECK(full_snapshots == 2);
        REQUIRE(luaL_dostring(L, "clickManagement = 'Save policy##sm'") == LUA_OK);
        session.frames(2);
        CHECK(saves == 1);
        snapshot.saving = false;
        snapshot.reload_required = true;
        snapshot.message = "The editor snapshot expired. Reload before saving.";
        REQUIRE(luaL_dostring(L, "clickManagement = 'Save policy##sm'") == LUA_OK);
        session.frames(2);
        CHECK(saves == 1);
        REQUIRE(luaL_dostring(L, "assert(managementExpiredSeen); clickManagement = 'Reload policy##sm'") == LUA_OK);
        session.frames(2);
        CHECK(reloads == 1);
        REQUIRE(luaL_dostring(L, "assert(managementReloadingSeen)") == LUA_OK);
        snapshot.serial = 3;
        snapshot.revision = "44";
        snapshot.reload_required = false;
        snapshot.reloading = false;
        snapshot.reloaded = true;
        snapshot.message.clear();
        session.frames(2);
        CHECK(full_snapshots == 3);
        REQUIRE(luaL_dostring(L, "clickManagement = 'Save policy##sm'") == LUA_OK);
        session.frames(2);
        CHECK(saves == 2);

        // A lost confirmation may mean a change already landed. If a different value arrived for another key,
        // compare it with the proposed edit and require a choice before allowing the new save.
        snapshot.saving = false;
        snapshot.reload_required = true;
        REQUIRE(luaL_dostring(L, "clickManagement = 'Reload policy##sm'") == LUA_OK);
        session.frames(2);
        CHECK(reloads == 2);
        snapshot.serial = 4;
        snapshot.revision = "45";
        snapshot.reload_required = false;
        snapshot.reloading = false;
        snapshot.fields.push_back({"commands", "blocked_message", "This command was blocked by your server admin."});
        snapshot.fields[1].value = "/nav:195";
        session.frames(2);
        CHECK(full_snapshots == 4);
        REQUIRE(luaL_dostring(L, R"lua(
assert(managementConflictSeen and managementServerValueSeen)
clickManagement = 'Save policy##sm'
)lua") == LUA_OK);
        session.frames(2);
        CHECK(saves == 2);
        REQUIRE(luaL_dostring(L, "clickManagement = 'Keep my edit##commands.gm'") == LUA_OK);
        session.frames(2);
        CHECK(saves == 2);
        REQUIRE(luaL_dostring(L, "clickManagement = 'Save policy##sm'") == LUA_OK);
        session.frames(2);
        CHECK(saves == 3);

        snapshot.serial = 5;
        snapshot.saving = false;
        snapshot.reloaded = false;
        snapshot.revision = "46";
        snapshot.fields[1].value = "/nav:253, /targ:205";
        session.frames(2);
        CHECK(full_snapshots == 5);
        REQUIRE(luaL_dostring(L, R"lua(
visitManagement = "Client & gameplay"
editFastCamp = true
clickManagement = "Review changes##sm"
)lua") == LUA_OK);
        session.frames(2);
        REQUIRE(luaL_dostring(L, R"lua(
assert(editFastCamp == nil and managementFastCampReviewSeen)
clickManagement = "Save policy##sm"
)lua") == LUA_OK);
        session.frames(2);
        CHECK(saves == 4);
        session.host.trusted_ui = false;
        session.frames(2);
        CHECK_FALSE(visible());
        REQUIRE(luaL_dostring(L, R"lua(
assert(not hs.UI.serverManagement.Available())
assert(not hs.UI.serverManagement.Save("46", {}))
)lua") == LUA_OK);
        CHECK(saves == 4);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Modern Server Management edits TLO policy and keeps the draft during catalog changes and reloads") {
    const fs::path source = fs::path(__FILE__).parent_path().parent_path() / "ui/modern";
    hailstone::test::ScratchDir scratch("ui_server_tlo_policy_");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(source, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session session(dir, "modern");
        app::ServerManagementView snapshot;
        snapshot.serial = snapshot.catalog_serial = 1;
        snapshot.revision = "42";
        snapshot.fields = {{"tlos", "allow", "mE, Unloaded"}, {"tlos", "block", "sPaWn, Me, Retained"},
                           {"local_extension", "keep_me", "original"}};
        snapshot.tlos = {{"Me", "Your character", "builtin"}, {"Spawn", "Search nearby spawns", "builtin"},
                         {"RaidNotes", "Live notes", "addon"}, {"Odd.Name", "Name outside the policy format", "addon"}};
        session.host.server_management = [&](std::uint32_t known, std::uint32_t known_catalog)
            -> std::optional<app::ServerManagementView> {
            auto view = snapshot;
            if (known == view.serial) {
                view.fields.clear();
                if (known_catalog == view.catalog_serial) view.tlos.clear();
            }
            return view;
        };
        int reloads = 0;
        session.host.open_server_management = [&] {
            CHECK(snapshot.reload_required);
            snapshot.reloading = true;
            ++reloads;
            return true;
        };
        int saves = 0;
        session.host.save_server_management = [&](std::string_view revision, const auto& edits) {
            ++saves;
            CHECK(revision == "43");
            REQUIRE(edits.size() == 3);
            for (const auto& edit : edits) CHECK(edit.section == "tlos");
            CHECK(edits[0].key == "allow");
            CHECK(edits[0].value == "mE, Unloaded, sPaWn");
            CHECK(edits[1].key == "block");
            CHECK(edits[1].value == "Retained, futureTLO");
            CHECK(edits[2].key == "default");
            CHECK(edits[2].value == "deny");
            return true;
        };
        lua_State* L = session.lua.state();
        auto lua = [&](const char* body) {
            const int result = luaL_dostring(L, body);
            REQUIRE_MESSAGE(result == LUA_OK, (result == LUA_OK ? "" : lua_tostring(L, -1)));
        };
        lua(R"lua(
local begin, finish, select, input, color, button, tab, header =
    ui.BeginCombo, ui.EndCombo, ui.Selectable, ui.InputTextWithHint, ui.TextColored, ui.Button,
    ui.InvisibleButton, ui.CollapsingHeader
local faked, current
tloSeen, tloEffective = {}, {}
ui.BeginCombo = function(id, ...)
  if id == "##smtloruleodd.name" then invalidTloRule = true end
  if tloCombo and id == tloCombo then faked = true return true end
  return begin(id, ...)
end
ui.EndCombo = function()
  if faked then faked = false return end
  finish()
end
ui.Selectable = function(label, ...)
  if faked then
    if label == tloPick then tloPick, tloCombo = nil, nil return true end
    return false
  end
  local clicked = select(label, ...)
  if label == tloPage then tloPage = nil return true end
  return clicked
end
ui.InputTextWithHint = function(id, ...)
  if id == "##smtlolisearch" and tloSearch ~= nil then
    local text = tloSearch tloSearch = nil return text, true
  end
  if id == "##tlos.block" and tloBlock ~= nil then
    local text = tloBlock tloBlock = nil return text, true
  end
  return input(id, ...)
end
ui.CollapsingHeader = function(label, ...)
  return header(label, ...) or (label == "TLO lists" and tloBlock ~= nil)
end
ui.TextColored = function(r, g, b, a, label)
  if label == "Me" or label == "Spawn" or label == "Odd.Name" or label == "RaidNotes" or label == "RaidPlan"
      or label == "Unloaded" or label == "Retained" or label == "futureTLO" then
    tloSeen[label], current = true, label
  elseif current and (label == "Allowed" or label == "Blocked") then
    tloEffective[current], current = label, nil
  end
  if label == "Top-level objects" then tloHeading = true end
  if label == "Deny by default can break scripts that depend on TLOs such as Me, If, or Math." then
    if tloReviewSeen then tloReviewWarning = true else tloPageWarning = true end
  end
  if label == "Review changes" then tloReviewSeen = true end
  color(r, g, b, a, label)
end
ui.Button = function(label, ...)
  local clicked = button(label, ...)
  if label == tloAction then tloAction = nil return true end
  return clicked
end
ui.InvisibleButton = function(label, ...)
  local clicked = tab(label, ...)
  if label == tloTab then tloTab = nil return true end
  return clicked
end
tloPage = "TLO access"
)lua");
        session.frames(3);
        lua("assert(tloHeading and tloEffective.Me == 'Blocked' and tloEffective.Spawn == 'Blocked')");
        lua("tloSeen = {}; tloSearch = 'NEARBY SPAWNS'");
        session.frames(2);
        lua("assert(tloSeen.Spawn and not tloSeen.Me); tloSearch = ''; tloCombo, tloPick = '##tlos.default', 'Deny'");
        session.frames(2);
        lua("assert(tloPageWarning); tloCombo, tloPick = '##smtloruleme', 'Allow'");
        session.frames(2);
        lua("assert(tloEffective.Me == 'Allowed'); tloCombo, tloPick = '##smtlorulespawn', 'Allow'");
        session.frames(2);
        lua("assert(tloEffective.Spawn == 'Allowed'); tloTab = '##smtloorigin2'");
        session.frames(2);
        lua("assert(tloSeen.RaidNotes and tloSeen.Unloaded and tloSeen.Retained and tloSeen['Odd.Name']); "
            "assert(tloEffective.Unloaded == 'Allowed' and tloEffective['Odd.Name'] == 'Blocked' and not invalidTloRule); tloSeen = {}");
        ++snapshot.catalog_serial;
        snapshot.tlos[2] = {"RaidPlan", "Live plans", "addon"};
        session.frames(2);
        lua("assert(tloSeen.RaidPlan and tloSeen.Retained and not tloSeen.RaidNotes); tloBlock = 'Retained, futureTLO'");
        session.frames(2);
        lua("assert(tloEffective.futureTLO == 'Blocked'); tloAction = 'Review changes##sm'");
        session.frames(2);
        lua("assert(tloReviewSeen and tloReviewWarning)");
        CHECK(saves == 0);
        snapshot.reload_required = true;
        lua("tloAction = 'Reload policy##sm'");
        session.frames(2);
        CHECK(reloads == 1);
        ++snapshot.serial;
        snapshot.revision = "43";
        snapshot.reload_required = snapshot.reloading = false;
        snapshot.reloaded = true;
        session.frames(2);
        lua("tloAction = 'Save policy##sm'");
        session.frames(2);
        CHECK(saves == 1);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Modern Server Management reviews add-on dependencies and writes only explicit TLO grants") {
    const fs::path source = fs::path(__FILE__).parent_path().parent_path() / "ui/modern";
    hailstone::test::ScratchDir scratch("ui_server_addon_tlo_grants_");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(source, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session session(dir, "modern");
        app::ServerManagementView view;
        view.serial = view.catalog_serial = 1;
        view.revision = "42";
        view.fields = {{"addons", "allow", "Team/RaidNotes, old/legacy"},
                       {"addons", "required", "other/needsme:1.2.0"},
                       {"addons", "suggest", "team/checks"},
                       {"tlos", "block", "Me, Spawn"},
                       {"tlos", "addon_allow", "Team/RaidNotes:Retired, other/unloaded:Me"}};
        session.host.server_management = [&](std::uint32_t, std::uint32_t) -> std::optional<app::ServerManagementView> {
            return view;
        };
        int lookups = 0;
        bool loaded = false;
        session.host.server_management_addon_tlos =
            [&](std::string_view addon, bool request) -> std::optional<app::ServerManagementAddonTlos> {
            if (request) {
                CHECK(addon == "team/raidnotes");
                ++lookups;
            }
            if (addon == "team/raidnotes") {
                if (loaded) {
                    return app::ServerManagementAddonTlos{"team/raidnotes", "2.1.0", "ready",
                        std::vector<std::string>{"Me", "Target"}, std::vector<std::string>{"Spawn", "mE"}};
                }
                return app::ServerManagementAddonTlos{"team/raidnotes", "", lookups ? "pending" : "unchecked", {}, {}};
            }
            if (addon == "other/needsme") {
                return app::ServerManagementAddonTlos{"other/needsme", "1.2.0", "ready",
                    std::vector<std::string>{"Me"}, std::vector<std::string>{}};
            }
            if (addon == "team/checks") {
                return app::ServerManagementAddonTlos{"team/checks", "1.2.0", "ready",
                    std::vector<std::string>{"Spawn"}, std::vector<std::string>{}};
            }
            return std::nullopt;
        };
        int saves = 0;
        session.host.save_server_management = [&](std::string_view revision, const auto& edits) {
            ++saves;
            CHECK(revision == "42");
            REQUIRE(edits.size() == 1);
            CHECK(edits[0].section == "tlos");
            CHECK(edits[0].key == "addon_allow");
            CHECK(edits[0].value == "other/unloaded:Me, team/raidnotes:Me, team/raidnotes:Spawn");
            return true;
        };
        lua_State* L = session.lua.state();
        auto lua = [&](const char* body) {
            const int result = luaL_dostring(L, body);
            REQUIRE_MESSAGE(result == LUA_OK, (result == LUA_OK ? "" : lua_tostring(L, -1)));
        };
        lua(R"lua(
local select, button, colored = ui.Selectable, ui.Button, ui.TextColored
local current
labels, access, dependency = {}, {}, {}
ui.Selectable = function(label, ...)
  local clicked = select(label, ...)
  if label == pageChoice then pageChoice = nil return true end
  return clicked
end
ui.Button = function(label, ...)
  local clicked = button(label, ...)
  if label == actionChoice then actionChoice = nil return true end
  return clicked
end
ui.TextColored = function(r, g, b, a, label)
  labels[label] = true
  if label == "Me" or label == "Spawn" or label == "Target" or label == "Retired" then
    current = label
  elseif current and (label == "Required" or label == "Suggested" or label == "Existing grant") then
    dependency[current] = label
  elseif current and (label == "Conflict" or label == "Denied" or label == "Allowed" or label == "Granted") then
    access[current], current = label, nil
  end
  colored(r, g, b, a, label)
end
pageChoice = "Add-ons"
)lua");
        session.frames(3);
        lua("actionChoice = 'Review TLOs##smaddonteam/raidnotes'");
        session.frames(2);
        lua("assert(labels['TLO dependencies'] and labels['Required TLOs are unknown.']); "
            "actionChoice = 'Check dependencies##smaddontlo'");
        session.frames(2);
        CHECK(lookups == 1);
        loaded = true;
        session.frames(2);
        lua("assert(labels['Version 2.1.0'] and access.Me == 'Conflict' and access.Spawn == 'Denied' and "
            "access.Target == 'Allowed' and access.Retired == 'Granted'); "
            "assert(dependency.Me == 'Required' and dependency.Spawn == 'Suggested' and "
            "dependency.Retired == 'Existing grant'); actionChoice = 'Grant##smaddontlome'");
        session.frames(2);
        lua("assert(access.Me == 'Granted'); actionChoice = 'Grant##smaddontlospawn'");
        session.frames(2);
        lua("assert(access.Spawn == 'Granted'); actionChoice = 'Revoke##smaddontloretired'");
        session.frames(2);
        lua("actionChoice = 'Review changes##sm'");
        session.frames(2);
        lua("assert(labels['other/needsme requires denied TLOs: Me'] and labels['team/checks requires denied TLOs: Spawn'] "
            "and labels['Required TLOs are unknown for 1 add-on. Check dependencies on the Add-ons page.']); "
            "assert(not labels['team/raidnotes requires denied TLOs: Me']); actionChoice = 'Save policy##sm'");
        session.frames(2);
        CHECK(lookups == 1);
        CHECK(saves == 1);
        session.host.trusted_ui = false;
        lua("assert(hs.UI.serverManagement.AddonTlos('team/raidnotes', true) == nil)");
        CHECK(lookups == 1);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// A click meant for something else the instant the question pops up must not answer it: both buttons wait a
// second after the question shows. The real loading cover must leave both answers reachable afterward.
TEST_CASE("UI packs: both plugin answers arm and remain reachable above the loading cover") {
    for (const bool in_game : {true, false})
    for (const bool allow : {true, false})
    for (const char* pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        CAPTURE(in_game);
        CAPTURE(allow);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch(std::string("ui_pack_consent_arm_") + pack +
                                               (in_game ? "_game" : "_load") + (allow ? "_allow" : "_deny"));
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack, {}, in_game);
            ui::LoadingView loading;
            loading.title = "Checking required add-ons";
            loading.detail = "Review the required plugin's permission request to continue.";
            std::optional<plugin::ConsentPrompt> prompt;
            std::vector<std::optional<bool>> answers;
            s.host.plugin_consent = [&] { return prompt; };
            s.host.answer_plugin_consent = [&](std::optional<bool> a) {
                answers.push_back(a);
                prompt.reset();
            };
            lua_State* L = s.lua.state();
            REQUIRE(luaL_dostring(L, R"lua(
local button, invisible = ui.Button, ui.InvisibleButton
ui.Button = function(label, ...)
  local hit = button(label, ...)
  if label == "Allow##consent" then allowRect = { ui.GetItemRect() } end
  if label == "Don't allow##consent" then denyRect = { ui.GetItemRect() } end
  return hit
end
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  if id == "##consentallow" then allowRect = { ui.GetItemRect() } end
  if id == "##consentdeny" then denyRect = { ui.GetItemRect() } end
  return hit
end
)lua") == LUA_OK);
            auto click_answer = [&] {
                lua_getglobal(L, allow ? "allowRect" : "denyRect");
                REQUIRE(lua_istable(L, -1));
                float rect[4]{};
                for (int i = 0; i < 4; ++i) {
                    lua_rawgeti(L, -1, i + 1);
                    rect[i] = static_cast<float>(lua_tonumber(L, -1));
                    lua_pop(L, 1);
                }
                lua_settop(L, 0);
                auto& io = ImGui::GetIO();
                io.AddMousePosEvent((rect[0] + rect[2]) / 2, (rect[1] + rect[3]) / 2);
                s.frames(1, nullptr, &loading);
                io.AddMouseButtonEvent(0, true);
                s.frames(1, nullptr, &loading);
                io.AddMouseButtonEvent(0, false);
                s.frames(1, nullptr, &loading);
            };
            plugin::ConsentPrompt p;
            p.server = "Alpha";
            p.serial = 4;
            p.files.push_back({"MQ2Thing", "MQ2Thing.so", 4096, {}});
            prompt = p;
            s.frames(3, nullptr, &loading);
            click_answer(); // within its first second: nothing
            CHECK(answers.empty());
            CHECK(prompt.has_value());
            s.frames(65, nullptr, &loading);
            click_answer();
            REQUIRE(answers.size() == 1);
            CHECK(answers[0] == std::optional<bool>(allow));
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

// The gamepad pack has no popup of its own: the client's prompt stays, and its group window gives it the pad.
TEST_CASE("UI packs (gamepad): an invitation to a group keeps the client's own prompt") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad";
    hailstone::test::ScratchDir dir_scratch("ui_pack_group_invite_gamepad_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "gamepad", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "gamepad");
        net::GroupInvite inv;
        inv.invitee = "Tester";
        inv.inviter = "Bob";
        s.conn.receive_zone_packet_for_test(net::encode(inv));
        s.frames(2);
        CHECK_FALSE(s.api.replaces("GroupInvite"));
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// A resizable dialog's bottom-right corner resizes it (the AA window): its size in design pixels grows on both
// axes and its scale stays (the scale is the right-click menu's). Its right edge changes the width alone.
TEST_CASE("UI packs (modern): a dialog's corner and edge resize it, neither scales it") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_dialog_corner_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        lua_State* L = s.lua.state();
        auto setting = [&](const char* name) {
            REQUIRE(luaL_dostring(L, (std::string("return ui.GetSetting('") + name + "') or ''").c_str()) == LUA_OK);
            std::string v = lua_tostring(L, -1);
            lua_settop(L, 0);
            return v;
        };
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.size.AAWindow', '600,450') ui.SetSetting('test.pos.AAWindow', "
                                 "'40,40') hs.ShowWindow('AAWindow', true)") == LUA_OK);
        s.frames(3);
        ImGuiWindow* win = ImGui::FindWindowByName("Alternate Advancement###modern.AAWindow");
        REQUIRE(win);
        const ImVec2 before = win->Size;
        ImGuiIO& io = ImGui::GetIO();
        auto drag = [&](ImVec2 from, float dx, float dy) {
            io.AddMousePosEvent(from.x, from.y);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            for (int i = 1; i <= 10; ++i) {
                io.AddMousePosEvent(from.x + dx * static_cast<float>(i) / 10, from.y + dy * static_cast<float>(i) / 10);
                s.frames(1);
            }
            io.AddMouseButtonEvent(0, false);
            s.frames(1);
            io.AddMousePosEvent(-1000, -1000);
            s.frames(3);
        };
        // the corner: a larger design size on both axes, the scale untouched
        drag(ImVec2(win->Pos.x + win->Size.x - 4, win->Pos.y + win->Size.y - 4), 120, 90);
        CHECK(setting("hud.scale.AAWindow").empty());
        int sw = 0, sh = 0;
        REQUIRE(std::sscanf(setting("hud.size.AAWindow").c_str(), "%d,%d", &sw, &sh) == 2);
        CHECK(sw > 680);
        CHECK(sh > 510);
        CHECK(win->Size.x > before.x + 80);
        CHECK(win->Size.y > before.y + 60);
        // the right edge: a wider design size, the height and scale unchanged
        const ImVec2 grown = win->Size;
        drag(ImVec2(win->Pos.x + win->Size.x - 2, win->Pos.y + win->Size.y / 2), 60, 0);
        CHECK(setting("hud.scale.AAWindow").empty());
        CHECK(win->Size.x > grown.x + 30);
        CHECK(win->Size.y == doctest::Approx(grown.y).epsilon(0.01));
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): Hotbar Manager opens and stages a layout on the native HUD") {
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    test::ScratchDir scratch("ui_pack_hotbar_manager");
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
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_entry_scripts({"hotbar_manager.lua", "hotbuttons.lua"});
    s.api.show("HotButtonWnd6", true);
    s.api.show("HotbarManagerWindow", true);
    s.frames(3);
    CAPTURE(s.lua.load_status().errors.size());
    for (const auto& failure : s.lua.load_status().errors) { MESSAGE(failure); }
    REQUIRE(s.lua.load_status().errors.empty());
    CHECK(s.api.replaces("HotbarManagerWindow"));
    CHECK(ImGui::FindWindowByName("Hotbar Manager##hotbar-manager") != nullptr);
    lua_State* lua = s.lua.state();
    const char* stage = R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        S.open(6)
        assert(S.identify == 6 and S.selected == 6)
        S.update(6, 'count', 6)
        S.update(6, 'rows', 2)
        S.setText(6, 'Stack counts', 'textSize', 14)
        assert(S.dirty() and S.bar(6).count == 6)
        assert(ui.GetSetting('hud.hotbar.6.count', '') == '')
        S.beginPlacement()
        S.setPosition(6, 9, -20, -42)
    )lua";
    if (luaL_dostring(lua, stage) != LUA_OK) { FAIL(lua_tostring(lua, -1)); }
    s.frames(3);
    CHECK(ImGui::FindWindowByName("Place bars##hotbar-placement") != nullptr);
    const char* apply = R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        S.endPlacement(false)
        assert(S.bar(6).anchor == 0)
        assert(S.saveProfile('Raid bars'))
        assert(S.apply(function() return true end))
        assert(not S.dirty())
        assert(ui.GetSetting('hud.hotbar.6.count') == '6')
        assert(ui.GetSetting('hud.hotbar.6.rows') == '2')
        S.update(6, 'count', 12)
        assert(S.loadProfile('Raid bars'))
        assert(S.bar(6).count == 6 and S.bar(6).textStyles['Stack counts'].textSize == 14)
        S.revert()
        assert(S.bar(6).automaticPosition)
        S.setPosition(6, 9, -28, -34)
        assert(S.apply(function() return true end))
        assert(ui.GetSetting('hud.hotbar.6.anchor') == '9')
        assert(S.loadProfile('Raid bars') and S.bar(6).automaticPosition)
        assert(S.apply(function() return true end))
        assert(ui.GetSetting('hud.hotbar.6.anchor') == '' and ui.GetSetting('hud.hotbar.6.x') == '')
        ui.SetSetting('hud.lockLayout.HotButtonWnd6', '1')
        S.update(6, 'rows', 3)
        local applied, error = S.apply(function() error('Binding commit ran despite the layout lock') end)
        assert(not applied and error:find('Hotbar 6') and ui.GetSetting('hud.hotbar.6.rows') == '2')
        S.revert()
    )lua";
    if (luaL_dostring(lua, apply) != LUA_OK) { FAIL(lua_tostring(lua, -1)); }
    s.frames(3);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (modern): Hotbar Manager moves by its title and remembers its position") {
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    test::ScratchDir scratch("ui_pack_hotbar_manager_drag");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Config config;
    app::ActionsUi actions(config, dir / "hailstone.ini");
    Session s(dir, "modern");
    s.host.actions = &actions;
    s.host.hot_buttons = &actions.hot_buttons();
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_entry_scripts({"hotbar_manager.lua"});
    s.api.show("HotbarManagerWindow", true);
    s.frames(3);

    ImGuiWindow* window = ImGui::FindWindowByName("Hotbar Manager##hotbar-manager");
    REQUIRE(window);
    auto drag = [&](ImVec2 from, ImVec2 delta, int mouse_button) {
        io.AddMousePosEvent(from.x, from.y);
        s.frames(1);
        io.AddMouseButtonEvent(mouse_button, true);
        s.frames(1);
        for (int i = 1; i <= 8; ++i) {
            const float progress = static_cast<float>(i) / 8.0f;
            io.AddMousePosEvent(from.x + delta.x * progress, from.y + delta.y * progress);
            s.frames(1);
        }
        io.AddMouseButtonEvent(mouse_button, false);
        s.frames(2);
    };

    const ImVec2 original = window->Pos;
    drag({original.x + 135.0f, original.y + 18.0f}, {160.0f, 100.0f}, ImGuiMouseButton_Left);
    const ImVec2 moved = window->Pos;
    REQUIRE(moved.x > original.x + 100.0f);
    REQUIRE(moved.y > original.y + 60.0f);
    const std::string saved = s.lua.setting("hud.pos.HotbarManagerWindow");
    int saved_x = 0, saved_y = 0;
    REQUIRE(std::sscanf(saved.c_str(), "%d,%d", &saved_x, &saved_y) == 2);
    CHECK(static_cast<float>(saved_x) == moved.x);
    CHECK(static_cast<float>(saved_y) == moved.y);

    drag({moved.x + 135.0f, moved.y + 18.0f}, {-90.0f, -60.0f}, ImGuiMouseButton_Right);
    drag({moved.x + 60.0f, moved.y + window->Size.y - 22.0f}, {-100.0f, -65.0f}, ImGuiMouseButton_Left);
    CHECK(window->Pos.x == moved.x);
    CHECK(window->Pos.y == moved.y);
    CHECK(s.lua.setting("hud.pos.HotbarManagerWindow") == saved);

    const ImVec2 close_button{moved.x + window->Size.x - 24.0f, moved.y + 18.0f};
    io.AddMousePosEvent(close_button.x, close_button.y);
    s.frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    s.frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    s.frames(2);
    REQUIRE_FALSE(window->Active);
    s.api.show("HotbarManagerWindow", true);
    s.frames(3);
    REQUIRE(window->Active);
    CHECK(window->Pos.x == moved.x);
    CHECK(window->Pos.y == moved.y);

    s.display_size = {1120.0f, 670.0f};
    s.frames(3);
    CHECK(window->Pos.x >= 0.0f);
    CHECK(window->Pos.y >= 0.0f);
    CHECK(window->Pos.x + window->Size.x <= s.display_size.x);
    CHECK(window->Pos.y + window->Size.y <= s.display_size.y);
    CHECK(s.lua.load_status().errors.empty());
}

namespace {

// Intercept widget bounds while leaving the native ImGui calls and their return values intact.
struct ManagerControls {
    Session& session;
    lua_State* lua = session.lua.state();

    explicit ManagerControls(Session& current) : session(current) {
        run(R"lua(
            hotbarTestRects = {}
            hotbarTestText = {}
            local function observe(name, controlOnly)
                local draw = ui[name]
                ui[name] = function(label, ...)
                    local results = table.pack(draw(label, ...))
                    if name ~= 'BeginCombo' or not results[1] then
                        hotbarTestRects[label] = { ui.GetItemRect(controlOnly) }
                    end
                    return table.unpack(results, 1, results.n)
                end
            end
            for _, name in ipairs({ 'Checkbox', 'Button', 'Selectable', 'BeginCombo', 'InputText', 'InputTextWithHint', 'ColorEdit3' }) do
                observe(name, false)
            end
            observe('SliderInt', true)
            for _, name in ipairs({ 'TextDisabled', 'TextWrapped' }) do
                local draw = ui[name]
                ui[name] = function(text, ...)
                    hotbarTestText[text] = ui.GetFrameCount()
                    return draw(text, ...)
                end
            end
        )lua");
    }

    void run(const char* script) const {
        const auto status = luaL_dostring(lua, script);
        const char* error = status == LUA_OK ? "" : lua_tostring(lua, -1);
        REQUIRE_MESSAGE(status == LUA_OK, error);
    }

    std::array<float, 4> rectangle(const char* label) const {
        CAPTURE(std::string_view(label));
        lua_getglobal(lua, "hotbarTestRects");
        lua_getfield(lua, -1, label);
        REQUIRE(lua_istable(lua, -1));
        std::array<float, 4> rect{};
        for (std::size_t i = 0; i < rect.size(); ++i) {
            lua_rawgeti(lua, -1, static_cast<lua_Integer>(i + 1));
            rect[i] = static_cast<float>(lua_tonumber(lua, -1));
            lua_pop(lua, 1);
        }
        lua_pop(lua, 2);
        return rect;
    }

    void click(const char* label, int edge = 0) const {
        const auto rect = rectangle(label);
        const float x = edge < 0 ? rect[0] + 1 : edge > 0 ? rect[2] - 1 : (rect[0] + rect[2]) / 2;
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(x, (rect[1] + rect[3]) / 2);
        session.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        session.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        session.frames(2);
    }

    void enter(const char* label, const char* text, bool accept = true) const {
        click(label);
        auto& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(ImGuiKey_A, true);
        session.frames(1);
        io.AddKeyEvent(ImGuiKey_A, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        io.AddInputCharactersUTF8(text);
        session.frames(1);
        if (accept) {
            io.AddKeyEvent(ImGuiKey_Enter, true);
            session.frames(1);
            io.AddKeyEvent(ImGuiKey_Enter, false);
            session.frames(1);
        }
    }

    void drag(ImVec2 from, ImVec2 delta) const {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(from.x, from.y);
        session.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        session.frames(1);
        for (int step = 1; step <= 8; ++step) {
            const float progress = static_cast<float>(step) / 8.0f;
            io.AddMousePosEvent(from.x + delta.x * progress, from.y + delta.y * progress);
            session.frames(1);
        }
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        session.frames(2);
    }
};

struct HotbarManagerFixture {
    test::ScratchDir scratch;
    const fs::path dir = prepare(scratch.path());
    const fs::path settings = dir / "character-modern.txt";
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{ImGui::CreateContext(), ImGui::DestroyContext};
    Config config;
    app::ActionsUi actions{config, dir / "hailstone.ini"};
    Session session{dir, "modern"};
    ManagerControls controls{session};

    explicit HotbarManagerFixture(const std::string& tag) : scratch(tag) {
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        session.host.actions = &actions;
        session.host.hot_buttons = &actions.hot_buttons();
        session.lua.set_character_settings(settings);
        session.lua.set_entry_scripts({"hotbar_manager.lua", "hotbuttons.lua"});
        session.api.show("HotButtonWnd", true);
        session.api.show("HotbarManagerWindow", true);
    }

    static fs::path prepare(const fs::path& dir) {
        fs::create_directories(dir / "game");
        const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
        fs::copy(src, dir / "modern", fs::copy_options::recursive);
        return dir;
    }

    std::string saved_settings() const {
        std::ifstream input(settings);
        REQUIRE(input);
        return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }
};

} // namespace

TEST_CASE("UI packs (modern): Spell Bar presets and favorites stay in the draft until Apply") {
    HotbarManagerFixture f("ui_pack_spell_bar_settings");
    auto& s = f.session;
    auto& ui = f.controls;
    REQUIRE(s.lua.set_setting("hud.gemNames.CastSpellWnd", "1"));
    REQUIRE(s.lua.set_setting("hud.gemWrap.CastSpellWnd", "3"));
    REQUIRE(s.lua.set_setting("hud.icon.CastSpellWnd", "35"));
    REQUIRE(s.lua.set_setting("hud.gemHideBackground.CastSpellWnd", "1"));
    REQUIRE(s.lua.set_setting("hud.lock.CastSpellWnd", "1"));
    REQUIRE(s.lua.set_setting("hud.pos.CastSpellWnd", "42,80"));
    REQUIRE(s.lua.set_setting("hud.alpha.CastSpellWnd", "0.75"));
    ui.run(R"lua(
        local hit = ui.InvisibleButton
        ui.InvisibleButton = function(label, ...)
            local result = hit(label, ...)
            hotbarTestRects[label] = { ui.GetItemRect(false) }
            return result
        end
    )lua");
    s.frames(3);
    ui.click("Spell Bar");
    s.frames(3);
    for (const auto& error : s.lua.load_status().errors) { MESSAGE(error); }
    REQUIRE(s.lua.load_status().errors.empty());
    ui.run(R"lua(
        B = dofile("lib/spell_bar_settings.lua")
        local current = B.get()
        assert(not B.dirty() and not current.custom and current.names and current.wrap == 3)
        assert(current.lock and current.size == 35 and current.opacity == 75 and not current.background)
        B.update("anchor", "Right")
        B.update("favorites", true)
        B.star(42)
        B.star(142)
        B.star(42)
        assert(not B.isStar(42) and B.starCount() == 1 and not B.isStar(142, true))
        for i = 1, 7 do
            B.preset(i)
            assert(B.matching(B.draft()) == i)
            assert(B.draft().anchor == "Right" and B.draft().lock and B.draft().favorites and B.isStar(142))
            assert(B.get().size == 35 and B.get().anchor == "Center" and not B.get().favorites)
        end
        assert(B.canRestore())
        B.restore()
        assert(B.draft().wrap == 3 and B.draft().size == 35 and B.draft().anchor == "Right")
        assert(not B.stage(function() return false, "simulated failure" end) and B.dirty())
    )lua");
    s.frames(2);
    ui.click("Revert");
    ui.run("assert(not B.dirty() and B.starCount() == 0 and not B.draft().custom)");
    ui.click("Spell list");
    ui.run(R"lua(
        assert(B.dirty() and B.draft().barWidth == 320 and B.draft().fillNames and B.draft().tinted)
        assert(B.draft().lines == "Word wrap" and B.get().wrap == 3)
    )lua");
    ui.click("Current");
    ui.click("Compact");
    ui.run("assert(B.matching(B.draft()) == 3)");
    ui.click("Draft");
    ui.click("Customize");
    ui.click("Fading");
    ui.click("##fadeMode");
    ui.click("Custom##fadeMode2");
    ui.click("Show on hover");
    ui.run("assert(B.draft().fadeMode == 'Custom' and not B.draft().fadeHover and B.draft().fadeChange and B.get().fadeMode == 'Use global')");
    ui.click("Names");
    ui.click("100%");
    s.frames(2);
    REQUIRE(s.lua.load_status().errors.empty());
    ui.click("Fit");
    ui.click("Test cooldowns");
    ui.click("Stop cooldowns");
    ui.run(R"lua(
        B.update("numAnchor", "Bottom right")
        B.update("numX", -15)
        B.update("shade", "#9145AA")
        hs.SpellBook = function()
            return { { id = 142, name = 'Wildfire', slot = 5, icon = 3, categoryName = 'Damage' } }
        end
    )lua");
    ui.click("Spells");
    ui.click("Show Favorite spells first");
    ui.click("##spell-5");
    ui.run("assert(B.isStar(142) and not B.isStar(142, true) and B.draft().favorites)");
    ui.click("Apply changes");
    ui.run(R"lua(
        local live = B.get()
        assert(not B.dirty() and live.fillNames and live.custom and live.wrap == 1)
        assert(live.numAnchor == "Bottom right" and live.numX == -15 and live.shade == "#9145aa")
        assert(live.lock and live.favorites and B.isStar(142, true))
        assert(ui.GetSetting("hud.pos.CastSpellWnd") == "42,80")
    )lua");
    const auto saved = f.saved_settings();
    CHECK(saved.find("hud.spellBar.fillNames=1") != std::string::npos);
    CHECK(saved.find("hud.spellBar.fadeMode=Custom") != std::string::npos);
    CHECK(saved.find("hud.spellBar.fadeHover=0") != std::string::npos);
    CHECK(saved.find("spellbar.stars=142") != std::string::npos);
    ui.run(R"lua(
        B.reset()
        assert(B.draft().lock and B.draft().favorites and B.isStar(142))
        assert(B.stage(function(key, value) ui.SetSetting(key, value) return true end))
        B.commit()
        assert(not B.get().custom and not B.get().names and B.get().wrap == 0 and B.get().fadeMode == 'Use global')
        assert(ui.GetSetting("hud.gemWrap.CastSpellWnd", "") == "")
    )lua");
    REQUIRE(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Buff Bar slot slider trims empty slots and keeps active effects") {
    test::ScratchDir scratch("ui_pack_buff_slot_limit");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session session(dir, "modern");
    const auto settings = dir / "character-modern.txt";
    session.lua.set_character_settings(settings);
    session.lua.set_entry_scripts({"buffmanager.lua", "buffs.lua"});
    session.lua.set_setting("hud.buffManager.settings.BuffWindow",
                            "slotNumbers=1;timer=off;anchor=top-left;");
    session.api.show("BuffWindow", false);
    session.api.show("BuffSongBarManagerWindow", true);
    ManagerControls controls(session);
    controls.run(R"lua(
        local slider = ui.SliderInt
        ui.SliderInt = function(label, value, min, max, ...)
            local nextValue = slider(label, value, min, max, ...)
            if label == '##buff-maxVisibleSlots' then
                assert(min == 10 and max == 42)
                slotLimitDrawnAt, slotLimitDisabled = ui.GetFrameCount(), ui.IsItemDisabled()
            end
            return nextValue
        end
    )lua");
    session.frames(3);
    controls.run("assert(modern_buff_config.Read('BuffWindow').maxVisibleSlots == 42)");
    controls.click("##buff-group-Layout");
    controls.click("Order and slots##Order and slots");
    controls.run("assert(slotLimitDrawnAt == ui.GetFrameCount() and slotLimitDisabled)");
    controls.click("Show empty slots##buff-emptySlots");
    controls.run("assert(slotLimitDrawnAt == ui.GetFrameCount() and not slotLimitDisabled)");
    controls.click("##buff-maxVisibleSlots", -1);
    controls.run("assert(modern_buff_config.Read('BuffWindow').maxVisibleSlots == 42)");
    controls.click("Apply draft##buff-apply");
    std::ifstream input(settings);
    REQUIRE(input);
    const std::string saved{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    CHECK(saved.find("maxVisibleSlots=10;") != std::string::npos);
    controls.click("Song Bar##buff-scope-ShortDurationBuffWindow");
    controls.run("assert(slotLimitDrawnAt ~= ui.GetFrameCount())");
    lua_pushinteger(session.lua.state(), game::kLongBuffSlots);
    lua_setglobal(session.lua.state(), "lastBuffSlot");
    controls.run(R"lua(
        local C = modern_buff_config
        local config = C.Read('BuffWindow')
        assert(config.emptySlots and config.maxVisibleSlots == 10)
        assert(C.Read('ShortDurationBuffWindow').maxVisibleSlots == nil)
        visibleSlotLimit = config.maxVisibleSlots
        assert(lastBuffSlot > visibleSlotLimit)
        effectsForSlotLimit = { {slot = 3, name = 'Guard', ms = -1, good = true},
                                {slot = lastBuffSlot, name = 'Ward', ms = -1, good = true} }
        modern_buff_tray.LiveItems = function() return effectsForSlotLimit end
        drawnBuffSlots, seenBuffSlots = {}, {}
        local draw = ui.DrawText
        ui.DrawText = function(x, y, r, g, b, a, value, ...)
            local slot = tonumber(value)
            if slot and not seenBuffSlots[slot] then
                seenBuffSlots[slot] = true
                drawnBuffSlots[#drawnBuffSlots + 1] = slot
            end
            return draw(x, y, r, g, b, a, value, ...)
        end
    )lua");
    session.api.show("BuffSongBarManagerWindow", false);
    session.api.show("BuffWindow", true);
    session.frames(2);
    controls.run(R"lua(
        local slots = table.concat(drawnBuffSlots, ',')
        assert(#drawnBuffSlots == visibleSlotLimit, slots)
        for slot = 1, visibleSlotLimit - 1 do
            assert(drawnBuffSlots[slot] == slot, slots)
        end
        assert(drawnBuffSlots[visibleSlotLimit] == lastBuffSlot, slots)
        drawnBuffSlots, seenBuffSlots = {}, {}
        effectsForSlotLimit = {}
        for slot = lastBuffSlot - visibleSlotLimit, lastBuffSlot do
            effectsForSlotLimit[#effectsForSlotLimit + 1] = {slot = slot, name = 'Ward', ms = -1, good = true}
        end
    )lua");
    session.frames(1);
    controls.run(R"lua(
        local slots = table.concat(drawnBuffSlots, ',')
        assert(#drawnBuffSlots == visibleSlotLimit + 1, slots)
        for index, effect in ipairs(effectsForSlotLimit) do
            assert(drawnBuffSlots[index] == effect.slot, slots)
        end
    )lua");
    CHECK(session.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Hotbar Manager fits every preview slot in HUD order") {
    struct RestoreScale {
        float previous = ui::ui_scale();
        ~RestoreScale() { ui::set_ui_scale(previous); }
    } restore_scale;
    ui::set_ui_scale(1.5f);
    HotbarManagerFixture f("ui_pack_hotbar_preview_fit");
    auto& s = f.session;
    s.display_size = {1280, 720};
    REQUIRE(s.lua.set_setting("hud.perRow.HotButtonWnd", "5"));
    f.controls.run(R"lua(
        local begin, finish, stroke = ui.BeginChild, ui.EndChild, ui.DrawRect
        local children, preview = {}, nil
        ui.BeginChild = function(id, width, height, ...)
            local visible = begin(id, width, height, ...)
            children[#children + 1] = id
            if id == '##live-preview' then
                local x, y = ui.GetWindowPos()
                preview = { x = x, y = y, width = width, height = height, frame = ui.GetFrameCount(), slots = {} }
            end
            return visible
        end
        ui.EndChild = function()
            children[#children] = nil
            return finish()
        end
        ui.DrawRect = function(x, y, right, bottom, r, g, b, alpha, ...)
            if children[#children] == '##live-preview' and (alpha == 0.40 or alpha == 0.68) then
                preview.slots[#preview.slots + 1] = {x, y, right, bottom}
            end
            return stroke(x, y, right, bottom, r, g, b, alpha, ...)
        end
        local S = dofile('lib/hotbar_manager_state.lua')
        local L = dofile('lib/hotbar_layout.lua')
        local hud = dofile('lib/hud.lua')
        function checkHotbarPreview(expectedRows, expectedColumns)
            local b, io = S.bar(1), ui.GetIO()
            local geometry = L.geometry(b, b.count, hud.WindowScale(S.window(1)), io.width, io.height)
            assert(geometry.rows == expectedRows and geometry.cols == expectedColumns)
            assert(preview.frame == ui.GetFrameCount() and #preview.slots == b.count, 'preview must draw all slots')
            local first = preview.slots[1]
            local scale = (first[3] - first[1] + 1) / geometry.size
            local firstX, firstY = L.cell(geometry, 1, b.flipSlots, b.flipRows)
            for index, bounds in ipairs(preview.slots) do
                local dx, dy = L.cell(geometry, index, b.flipSlots, b.flipRows)
                assert(math.abs(bounds[1] - first[1] - (dx - firstX) * scale) < 0.25)
                assert(math.abs(bounds[2] - first[2] - (dy - firstY) * scale) < 0.25)
                assert(bounds[1] >= preview.x and bounds[2] >= preview.y and
                       bounds[3] <= preview.x + preview.width and bounds[4] <= preview.y + preview.height,
                       'Preview clips slot ' .. index)
            end
        end
    )lua");
    s.frames(3);
    f.controls.run("checkHotbarPreview(3, 5)");
    f.controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        S.update(1, 'rows', 1)
    )lua");
    s.frames(2);
    f.controls.run("checkHotbarPreview(1, 12)");
    f.controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        S.update(1, 'rows', 5)
        S.update(1, 'flipSlots', true)
        S.update(1, 'flipRows', true)
    )lua");
    s.frames(2);
    f.controls.run("checkHotbarPreview(5, 3)");
    f.controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        S.update(1, 'rows', 12)
        S.update(1, 'scale', 175)
        S.update(1, 'gap', 16)
        S.update(1, 'flipRows', false)
    )lua");
    s.frames(2);
    f.controls.run("checkHotbarPreview(12, 1)");
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Hotbar Manager applies global and selected-bar locks independently") {
    HotbarManagerFixture f("ui_pack_hotbar_locks");
    auto& s = f.session;
    const auto& controls = f.controls;
    s.api.show("HotButtonWnd2", true);
    s.frames(3);
    controls.click("Lock bar position");
    controls.click("Lock bar buttons");
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.bar(1).positionLocked and S.bar(1).buttonsLocked)
        assert(S.positionLocked(1) and S.buttonsLocked(1))
        assert(not S.positionLocked(2) and not S.buttonsLocked(2))
        assert(not S.settings().positionsLocked and not S.settings().buttonsLocked)
    )lua");
    controls.click("Lock all positions");
    controls.click("Lock all buttons");
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(not S.bar(2).positionLocked and not S.bar(2).buttonsLocked)
        assert(S.positionLocked(2) and S.buttonsLocked(2))
        assert(S.positionLocked(1, true) and not S.positionLocked(2, true))
    )lua");
    controls.click("Global settings");
    controls.click("##buttonLockOverride");
    controls.click("Shift##buttonLockOverride2");
    controls.click("Apply changes");
    s.api.show("HotbarManagerWindow", false);
    s.frames(3);
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.mode == nil and S.bar(1).positionLocked and S.bar(1).buttonsLocked)
        assert(not S.bar(2).positionLocked and not S.bar(2).buttonsLocked)
        assert(S.positionLocked(2) and S.buttonsLocked(2))
        assert(S.settings().buttonLockOverride == 'Shift')
    )lua");
    const auto saved = f.saved_settings();
    for (const char* configuration : {"hud.lock.HotButtonWnd=1", "hud.hotbar.1.buttonsLocked=1",
                                      "hud.hotbar.global.positionsLocked=1", "hud.hotbar.global.buttonsLocked=1",
                                      "hud.hotbar.global.buttonLockOverride=Shift"}) {
        CAPTURE(configuration);
        CHECK(saved.find(std::string(configuration) + "\n") != std::string::npos);
    }
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Hotbar Manager Apply writes toolbar and bar edits from mouse clicks") {
    HotbarManagerFixture f("ui_pack_hotbar_manager_apply");
    auto& s = f.session;
    const auto& controls = f.controls;
    s.api.show("HotButtonWnd2", false);
    s.frames(3);
    auto bar_two_visible = [] {
        const ImGuiWindow* bar = ImGui::FindWindowByName("Hotbuttons 2###modern.HotButtonWnd2");
        return bar && bar->Active;
    };
    auto reopen = [&] {
        s.api.show("HotbarManagerWindow", false);
        s.frames(2);
        s.api.show("HotbarManagerWindow", true);
        s.frames(3);
    };

    controls.click("Lock all positions");
    controls.click("Enabled");
    controls.click("##hotbar2");
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.selected == 2 and not S.bar(2).enabled and S.bar(2).showIn == 'Always')
        assert(not hs.UI.windows.Shown('HotButtonWnd2'))
        assert(hotbarTestText['· Page 1 / 10 · Disabled'] == ui.GetFrameCount())
    )lua");
    CHECK_FALSE(bar_two_visible());
    controls.click("Enabled");
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.dirty() and S.bar(2).enabled and S.bar(2).showIn == 'Always')
        assert(hs.UI.windows.Shown('HotButtonWnd') and not hs.UI.windows.Shown('HotButtonWnd2'))
        assert(ui.GetSetting('hud.hotbar.global.positionsLocked', '') == '')
    )lua");
    CHECK(bar_two_visible());
    controls.click("Apply changes");
    CHECK(bar_two_visible());
    reopen();
    CHECK(bar_two_visible());
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(not S.dirty() and S.settings().positionsLocked)
        assert(not S.bar(1).enabled and S.bar(2).enabled and S.bar(2).showIn == 'Always')
        assert(not hs.UI.windows.Shown('HotButtonWnd') and hs.UI.windows.Shown('HotButtonWnd2'))
    )lua");

    controls.click("##hotbar2");
    controls.click("Visibility");
    controls.click("##showIn");
    controls.click("In combat##showIn2");
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        local context = hs.UI.hotbars.Context()
        assert(S.dirty() and S.selected == 2 and S.bar(2).enabled and S.bar(2).showIn == 'In combat')
        assert(not context.combat and hs.UI.windows.Shown('HotButtonWnd2'))
        assert(not S.isShown(S.bar(2), context) and ui.GetSetting('hud.hotbar.2.showIn', '') == '')
    )lua");
    CHECK_FALSE(bar_two_visible());

    controls.click("Apply changes");
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(not S.dirty())
        assert(ui.GetSetting('hud.hotbar.global.positionsLocked') == '1')
        assert(ui.GetSetting('hud.hotbar.2.showIn') == 'In combat')
        assert(not hs.UI.windows.Shown('HotButtonWnd'))
        assert(hs.UI.windows.Shown('HotButtonWnd2') and S.identify == nil)
        assert(hotbarTestText['· Page 1 / 10 · Hidden · In combat only'] == ui.GetFrameCount())
    )lua");
    CHECK_FALSE(bar_two_visible());
    const std::string pack_text = f.saved_settings();
    CHECK(pack_text.find("hud.hotbar.global.positionsLocked=1\n") != std::string::npos);
    CHECK(pack_text.find("hud.hotbar.2.showIn=In combat\n") != std::string::npos);
    IniFile layout;
    REQUIRE(layout.load(f.dir / "UI_Test_Server.ini"));
    CHECK(layout.get_int("HotButtonWnd", "Show", -1) == 0);
    CHECK(layout.get_int("HotButtonWnd2", "Show", -1) == 1);

    reopen();
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.mode == 'manager' and not S.dirty())
        assert(S.settings().positionsLocked and not S.bar(1).enabled and S.bar(2).showIn == 'In combat')
    )lua");
    controls.click("##hotbar2");
    CHECK_FALSE(bar_two_visible());
    controls.click("Place bars");
    CHECK(bar_two_visible());
    controls.click("Cancel placement");
    CHECK_FALSE(bar_two_visible());

    controls.click("Enabled");
    controls.run("assert(hotbarTestText['· Page 1 / 10 · Disabled'] == ui.GetFrameCount())");
    controls.click("Enabled");
    CHECK_FALSE(bar_two_visible());
    controls.run("assert(hotbarTestText['· Page 1 / 10 · Hidden · In combat only'] == ui.GetFrameCount())");
    controls.click("Visibility settings");
    controls.click("##showIn");
    controls.click("Always##showIn1");
    CHECK(bar_two_visible());
    controls.click("Revert");
    CHECK_FALSE(bar_two_visible());
    controls.run("assert(ui.GetSetting('hud.hotbar.2.showIn') == 'In combat')");
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Hotbar Manager stages and saves Discipline and Actions settings independently") {
    HotbarManagerFixture fixture("ui_pack_managed_action_windows");
    auto& s = fixture.session;
    const auto& controls = fixture.controls;
    s.lua.set_entry_scripts({"actions.lua", "combatability.lua", "hotbar_manager.lua", "hotbuttons.lua"});
    s.api.show("ActionsWindow", false);
    s.api.show("CombatAbilityWnd", false);
    REQUIRE(s.lua.set_setting("hud.pos.CombatAbilityWnd", "324,200"));
    REQUIRE(s.lua.set_setting("hud.size.CombatAbilityWnd", "340,220"));
    controls.run(R"lua(
        local beginTab = ui.BeginTabItem
        ui.BeginTabItem = function(label, ...)
            local visible = beginTab(label, ...)
            if label == 'Socials' then hotbarTestRects['Preview Socials'] = { ui.GetItemRect() } end
            return visible
        end
    )lua");
    s.frames(3);
    for (const auto& failure : s.lua.load_status().errors) { MESSAGE(failure); }
    REQUIRE(s.lua.load_status().errors.empty());

    controls.click("Discipline Window");
    controls.click("Show cooldown overlay");
    controls.click("Show cooldown timers");
    controls.run(R"lua(
        local S = dofile('lib/managed_action_windows.lua')
        local discipline = S.get('CombatAbilityWnd')
        assert(not discipline.overlay and not discipline.timers and S.dirty())
        assert(ui.GetSetting('hud.actionWindow.CombatAbilityWnd.overlay', '') == '')
    )lua");
    controls.click("Actions");
    controls.click("Preview Socials");
    controls.run(R"lua(
        assert(hotbarTestText['Page 1 of 10'] == ui.GetFrameCount())
        assert(hs.UI.windows.TabPage('ActionsWindow', 'ACTW_ActionsSubwindows') == 0)
    )lua");
    controls.click("Show tile borders");
    controls.click("Lock position");
    controls.run(R"lua(
        local S = dofile('lib/managed_action_windows.lua')
        local actions = S.get('ActionsWindow')
        assert(not actions.borders and actions.positionLocked)
        assert(not S.get('CombatAbilityWnd').overlay)
    )lua");
    CHECK_FALSE(s.api.shown("ActionsWindow"));
    CHECK_FALSE(s.api.shown("CombatAbilityWnd"));

    controls.click("Revert");
    controls.run(R"lua(
        local S = dofile('lib/managed_action_windows.lua')
        local discipline, actions = S.get('CombatAbilityWnd'), S.get('ActionsWindow')
        assert(discipline.overlay and discipline.timers and actions.borders and not actions.positionLocked)
        assert(not S.dirty())
    )lua");

    controls.click("Lock position");
    controls.click("Fading");
    controls.click("##fadeMode");
    controls.click("Custom##fadeMode2");
    controls.click("Have a target");
    controls.click("Discipline Window");
    controls.click("Show cooldown overlay");
    controls.click("Show cooldown timers");
    controls.click("Fading");
    controls.click("##fadeMode");
    controls.click("Custom##fadeMode2");
    controls.click("Show on change");
    controls.click("Apply changes");
    const auto saved = fixture.saved_settings();
    CHECK(saved.find("hud.actionWindow.CombatAbilityWnd.overlay=0\n") != std::string::npos);
    CHECK(saved.find("hud.actionWindow.CombatAbilityWnd.timers=0\n") != std::string::npos);
    CHECK(saved.find("hud.actionWindow.ActionsWindow.positionLocked=1\n") != std::string::npos);
    CHECK(saved.find("hud.actionWindow.ActionsWindow.fadeTarget=1\n") != std::string::npos);
    CHECK(saved.find("hud.actionWindow.CombatAbilityWnd.fadeChange=0\n") != std::string::npos);
    controls.run(R"lua(
        local S = dofile('lib/managed_action_windows.lua')
        local discipline, actions = S.get('CombatAbilityWnd'), S.get('ActionsWindow')
        assert(actions.fadeMode == 'Custom' and actions.fadeChange and actions.fadeTarget)
        assert(discipline.fadeMode == 'Custom' and not discipline.fadeChange and not discipline.fadeTarget)
    )lua");

    s.api.show("HotbarManagerWindow", false);
    s.frames(2);
    s.api.show("HotbarManagerWindow", true);
    s.frames(3);
    controls.click("Discipline Window");
    controls.click("Reset window");
    controls.click("Apply changes");
    CHECK(s.lua.setting("hud.pos.CombatAbilityWnd").empty());
    CHECK(s.lua.setting("hud.size.CombatAbilityWnd").empty());
    controls.run(R"lua(
        local S = dofile('lib/managed_action_windows.lua')
        local discipline = S.get('CombatAbilityWnd')
        assert(discipline.overlay and discipline.timers and S.get('ActionsWindow').positionLocked)
        assert(not S.dirty())
    )lua");
    REQUIRE(s.lua.load_status().errors.empty());
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (modern): Place bars preserves live positions and lets the mouse move absolute and anchored bars") {
    HotbarManagerFixture f("ui_pack_hotbar_placement_coordinates");
    auto& s = f.session;
    const auto& controls = f.controls;
    REQUIRE(s.lua.set_setting("hud.pos.HotButtonWnd", "96,670"));
    REQUIRE(s.lua.set_setting("hud.hotbar.2.anchor", "9"));
    REQUIRE(s.lua.set_setting("hud.hotbar.2.x", "-40"));
    REQUIRE(s.lua.set_setting("hud.hotbar.2.y", "-62"));
    REQUIRE(s.lua.set_setting("hud.hotbar.global.snap", "0"));
    REQUIRE(s.lua.set_setting("hud.hotbar.global.positionsLocked", "1"));
    s.api.show("HotButtonWnd2", true);
    s.frames(3);
    controls.run(R"lua(
        local layout = dofile('lib/hotbar_layout.lua')
        initialBarX, initialBarY = {}, {}
        for index = 1, 2 do
            initialBarX[index], initialBarY[index] = layout.getPosition(index)
            assert(initialBarX[index] and initialBarY[index])
        end
        function checkPlacement(index, dx, dy)
            local x, y = layout.getPosition(index)
            assert(math.abs(x - initialBarX[index] - dx) < 1.1 and math.abs(y - initialBarY[index] - dy) < 1.1,
                   ('Hotbar %d offset was (%s, %s), expected (%d, %d)'):format(index, x - initialBarX[index],
                                                                                 y - initialBarY[index], dx, dy))
        end
    )lua");

    auto move_bar = [&](const char* handle_name, ImVec2 delta) {
        const auto* handle = ImGui::FindWindowByName(handle_name);
        REQUIRE(handle);
        REQUIRE(handle->Active);
        controls.drag({handle->Pos.x + handle->Size.x / 2, handle->Pos.y + handle->Size.y / 2}, delta);
    };
    controls.click("Place bars");
    controls.run("checkPlacement(1, 0, 0) checkPlacement(2, 0, 0)");
    move_bar("###hotbar_placement_1", {72, 40});
    controls.run("checkPlacement(1, 72, 40) checkPlacement(2, 0, 0)");
    controls.click("Cancel placement");
    controls.run("checkPlacement(1, 0, 0) checkPlacement(2, 0, 0)");

    controls.click("Place bars");
    const auto* bar_one = ImGui::FindWindowByName("Hotbuttons###modern.HotButtonWnd");
    REQUIRE(bar_one);
    REQUIRE(bar_one->Active);
    controls.drag({bar_one->Pos.x + 50, bar_one->Pos.y + bar_one->Size.y / 2}, {72, 40});
    move_bar("###hotbar_placement_2", {-48, -48});
    controls.run("checkPlacement(1, 72, 40) checkPlacement(2, -48, -48)");
    controls.click("Done##place");
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.mode == 'manager' and S.dirty() and S.settings().positionsLocked)
        assert(S.bar(1).anchor == 1 and S.bar(2).anchor == 9)
        assert(ui.GetSetting('hud.pos.HotButtonWnd') == '96,670')
        assert(ui.GetSetting('hud.hotbar.1.anchor', '') == '')
        assert(ui.GetSetting('hud.hotbar.2.x') == '-40' and ui.GetSetting('hud.hotbar.2.y') == '-62')
        checkPlacement(1, 72, 40) checkPlacement(2, -48, -48)
    )lua");
    controls.click("Apply changes");
    controls.run(R"lua(
        assert(not dofile('lib/hotbar_manager_state.lua').dirty())
        assert(tonumber(ui.GetSetting('hud.hotbar.2.x')) == -88 and tonumber(ui.GetSetting('hud.hotbar.2.y')) == -110)
        checkPlacement(1, 72, 40) checkPlacement(2, -48, -48)
    )lua");
    const std::string saved = f.saved_settings();
    for (const char* key : {"hud.hotbar.1.anchor", "hud.hotbar.2.anchor", "hud.hotbar.2.x", "hud.hotbar.2.y"}) {
        CAPTURE(key);
        CHECK(saved.find(std::string(key) + "=" + s.lua.setting(key) + "\n") != std::string::npos);
    }
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): binding keeps the HUD stable and outlines only the selected hotbar slot") {
    HotbarManagerFixture f("ui_pack_hotbar_binding_hud");
    auto& s = f.session;
    const auto& controls = f.controls;
    REQUIRE(s.lua.set_setting("hud.pos.HotButtonWnd", "48,700"));
    REQUIRE(s.lua.set_setting("hud.pos.HotButtonWnd2", "680,700"));
    REQUIRE(s.lua.set_setting("hud.hotbar.1.count", "4"));
    REQUIRE(s.lua.set_setting("hud.hotbar.1.rows", "2"));
    s.api.show("HotButtonWnd2", true);
    f.actions.hot_buttons().at(1, 0, 0).type = game::HotButtonType::MenuButton;
    int activations = 0;
    s.host.press_hot_button = [&](int, int, bool) { ++activations; };
    controls.run(R"lua(
        local draw = ui.DrawRect
        ui.DrawRect = function(x, y, right, bottom, r, g, b, a, rounding, thickness)
            if a == 1 and thickness == 2 and math.abs(right - x - (bottom - y)) < 0.01 then
                local frame = ui.GetFrameCount()
                if bindingRingsFrame ~= frame then bindingRings, bindingRingsFrame = {}, frame end
                bindingRings[#bindingRings + 1] = { x, y }
            end
            return draw(x, y, right, bottom, r, g, b, a, rounding, thickness)
        end
        function expectBindingRing(bar, slot)
            local state = dofile('lib/hotbar_manager_state.lua')
            local layout = dofile('lib/hotbar_layout.lua')
            local selected, selectedSlot = dofile('lib/hotbar_manager_bindings.lua').target()
            assert(selected == bar and selectedSlot == slot)
            assert(bindingRingsFrame == ui.GetFrameCount() and #bindingRings == 1)
            local x, y = layout.getPosition(bar)
            local config = state.bar(bar)
            local tileX, tileY = layout.cell(layout.geometry(config, config.count, 1), slot, config.flipSlots, config.flipRows)
            assert(bindingRings[1][1] == x + tileX and bindingRings[1][2] == y + tileY)
        end
    )lua");
    s.frames(3);
    const auto* bar_one = ImGui::FindWindowByName("Hotbuttons###modern.HotButtonWnd");
    const auto* bar_two = ImGui::FindWindowByName("Hotbuttons 2###modern.HotButtonWnd2");
    REQUIRE(bar_one);
    REQUIRE(bar_two);
    const ImVec4 first{bar_one->Pos.x, bar_one->Pos.y, bar_one->Size.x, bar_one->Size.y};
    const ImVec4 second{bar_two->Pos.x, bar_two->Pos.y, bar_two->Size.x, bar_two->Size.y};
    auto check_bounds = [](const ImGuiWindow& bar, const ImVec4& base) {
        REQUIRE(bar.Active);
        CHECK(bar.Pos.x == base.x);
        CHECK(bar.Pos.y == base.y);
        CHECK(bar.Size.x == base.z);
        CHECK(bar.Size.y == base.w);
    };

    controls.click("Key bindings");
    controls.click("##bind-slot-3");
    check_bounds(*bar_one, first);
    check_bounds(*bar_two, second);
    controls.run("expectBindingRing(1, 3)");

    controls.click("##bind-slot-12");
    check_bounds(*bar_one, first);
    controls.run(R"lua(
        local bar, slot = dofile('lib/hotbar_manager_bindings.lua').target()
        local frame = ui.GetFrameCount()
        assert(bar == 1 and slot == 12 and bindingRingsFrame ~= frame)
        local explained = false
        for text, frameDrawn in pairs(hotbarTestText) do
            if frameDrawn == frame and text:find('Outside the visible HUD slots', 1, true) then explained = true end
        end
        assert(explained)
    )lua");
    controls.click("##bind-slot-3");

    // Visible non-target bars are passive while the binding picker owns input.
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(second.x + 56, second.y + 28);
    s.frames(2);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    s.frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    s.frames(2);
    controls.run("expectBindingRing(1, 3)");
    CHECK(activations == 0);

    controls.click("##hotbar-binding-bar");
    controls.click("Hotbar 2##select-bar2");
    controls.click("##bind-slot-3");
    check_bounds(*bar_one, first);
    check_bounds(*bar_two, second);
    controls.run("expectBindingRing(2, 3)");
    controls.click("Done");
    check_bounds(*bar_one, first);
    check_bounds(*bar_two, second);
    controls.run("assert(bindingRingsFrame ~= ui.GetFrameCount())");
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Place bars edits and nudges exact screen pixels at fractional scale") {
    struct ScaleRestore {
        float previous = ui::ui_scale();
        ~ScaleRestore() { ui::set_ui_scale(previous); }
    } restore_scale;
    ui::set_ui_scale(1.25f);
    HotbarManagerFixture f("ui_pack_hotbar_placement_pixels");
    auto& s = f.session;
    const auto& controls = f.controls;
    s.display_size = {1920, 1080};
    REQUIRE(s.lua.set_setting("hud.hotbar.global.snap", "1"));
    REQUIRE(s.lua.set_setting("hud.hotbar.2.anchor", "9"));
    REQUIRE(s.lua.set_setting("hud.hotbar.2.x", "-32"));
    REQUIRE(s.lua.set_setting("hud.hotbar.2.y", "-64"));
    s.api.show("HotButtonWnd2", true);
    s.frames(3);
    controls.run(R"lua(
        local layout = dofile('lib/hotbar_layout.lua')
        pixelStartX, pixelStartY = layout.getPosition(2)
        function expectHotbarPixels(x, y)
            local actualX, actualY = layout.getPosition(2)
            assert(actualX == x and actualY == y,
                ('Hotbar was at (%s, %s), expected (%s, %s)'):format(actualX, actualY, x, y))
        end
    )lua");
    auto select_bar_two = [&] {
        controls.click("##placement-bar");
        controls.click("Hotbar 2##placement-bar2");
        controls.run(R"lua(
            local S = dofile('lib/hotbar_manager_state.lua')
            assert(S.selected == 2 and S.settings().snap and S.bar(2).anchor == 9)
        )lua");
    };

    controls.click("Place bars");
    select_bar_two();
    controls.click("→##nudge-right");
    controls.run("expectHotbarPixels(pixelStartX + 1, pixelStartY)");
    controls.click("↓##nudge-down");
    controls.run("expectHotbarPixels(pixelStartX + 1, pixelStartY + 1)");
    controls.click("←##nudge-left");
    controls.run("expectHotbarPixels(pixelStartX, pixelStartY + 1)");
    controls.click("↑##nudge-up");
    controls.run("expectHotbarPixels(pixelStartX, pixelStartY)");

    controls.enter("##place-x2", "720");
    controls.run("expectHotbarPixels(720, pixelStartY)");
    controls.enter("##place-y2", "760", false);
    controls.click("##place-x2"); // An edited field commits on focus loss as well as Enter.
    controls.run("expectHotbarPixels(720, 760)");
    controls.click("Cancel placement");
    controls.run("expectHotbarPixels(pixelStartX, pixelStartY)");

    controls.click("Place bars");
    select_bar_two();
    controls.enter("##place-x2", "720");
    controls.enter("##place-y2", "760", false);
    controls.click("Done##place");
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.mode == 'manager' and S.dirty() and S.bar(2).anchor == 9)
        assert(ui.GetSetting('hud.hotbar.2.x') == '-32' and ui.GetSetting('hud.hotbar.2.y') == '-64')
        expectHotbarPixels(720, 760)
    )lua");
    controls.click("Apply changes");
    const auto saved = f.saved_settings();
    CHECK(saved.find("hud.hotbar.2.anchor=9\n") != std::string::npos);
    CHECK(saved.find("hud.hotbar.2.x=-32\n") == std::string::npos);
    CHECK(saved.find("hud.hotbar.2.y=-64\n") == std::string::npos);
    s.api.show("HotbarManagerWindow", false);
    s.frames(2);
    s.api.show("HotbarManagerWindow", true);
    s.frames(3);
    controls.run("expectHotbarPixels(720, 760)");
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Hotbar Manager General Settings handles limits, appearance and independent locks") {
    HotbarManagerFixture f("ui_pack_hotbar_general");
    auto& ui = f.controls;
    f.session.frames(3);

    ui.click("Lock all positions");
    ui.click("##scale", -1);
    ui.click("##count", -1);
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        local bar, locks = S.bar(1), S.settings()
        assert(locks.positionsLocked and not locks.buttonsLocked)
        assert(bar.scale == 40 and bar.count == 1 and bar.rows == 1)
        assert(hs.UI.hotbars.Setting(1, 'PercentSize') == 100)
    )lua");
    ui.click("Apply changes");
    ui.run("assert(hs.UI.hotbars.Setting(1, 'PercentSize') == 40)");

    ui.click("Lock all positions");
    ui.click("Lock all buttons");
    ui.click("##scale", 1);
    ui.click("##count", 1);
    ui.click("##rows", 1);
    ui.click("##gap", 1);
    ui.click("##opacity", -1);
    for (const char* label : {"Show empty slots", "Show key labels", "Show action names", "Show stack counts",
                              "Show slot borders", "Show page arrows", "Show bar frame"}) {
        ui.click(label);
    }
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        local bar, locks = S.bar(1), S.settings()
        assert(not locks.positionsLocked and locks.buttonsLocked)
        assert(bar.scale == 175 and bar.count == 12 and bar.rows == 12 and bar.gap == 16 and bar.opacity == 10)
        assert(not bar.grid and not bar.keys and bar.actionText and not bar.counts)
        assert(not bar.borders and not bar.spinner and not bar.frame)
        assert(hs.UI.hotbars.Setting(1, 'PercentSize') == 40 and hs.UI.hotbars.Setting(1, 'ShowSpinner'))
    )lua");
    ui.click("Apply changes");
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(not S.dirty())
        assert(hs.UI.hotbars.Setting(1, 'PercentSize') == 175 and not hs.UI.hotbars.Setting(1, 'ShowSpinner'))
        assert(not hs.UI.hotbars.Setting(1, 'ShowKeyMap'))
    )lua");
    IniFile layout;
    REQUIRE(layout.load(f.dir / "UI_Test_Server.ini"));
    CHECK(layout.get_int("HotButtonWnd", "PercentSize", 0) == 175);
    CHECK(layout.get_int("HotButtonWnd", "ShowSpinner", 1) == 0);
    CHECK(layout.get_int("HotButtonWnd", "ShowKeyMap", 1) == 0);
    const std::string saved = f.saved_settings();
    for (const char* line : {"hud.hotbar.1.count=12\n", "hud.hotbar.1.rows=12\n", "hud.hotbar.1.gap=16\n",
                             "hud.hotbar.1.opacity=10\n", "hud.hotbar.1.grid=0\n", "hud.hotbar.1.actionText=1\n",
                             "hud.hotbar.1.counts=0\n", "hud.hotbar.1.borders=0\n", "hud.hotbar.1.frame=0\n",
                             "hud.hotbar.global.positionsLocked=0\n", "hud.hotbar.global.buttonsLocked=1\n"}) {
        CAPTURE(line);
        CHECK(saved.find(line) != std::string::npos);
    }
}

TEST_CASE("UI packs (modern): Hotbar Manager Alignment applies exact offsets, centering, reset and Revert") {
    HotbarManagerFixture f("ui_pack_hotbar_alignment");
    auto& ui = f.controls;
    f.session.frames(3);

    ui.click("Alignment");
    ui.click("Lock all positions");
    ui.click("Bottom right");
    ui.run("assert(dofile('lib/hotbar_manager_state.lua').bar(1).automaticPosition)");
    ui.click("Lock all positions");
    ui.click("Lock all buttons"); // Button protection still permits changing placement.
    ui.click("Bottom right");
    ui.enter("##offset1x", "-22");
    ui.enter("##offset1y", "-35");
    ui.click("Reverse button order");
    ui.click("Reverse row growth");
    ui.click("Snap to grid");
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        local bar = S.bar(1)
        assert(bar.anchor == 9 and bar.x == -22 and bar.y == -35)
        assert(bar.flipSlots and bar.flipRows and not S.settings().snap)
        assert(ui.GetSetting('hud.hotbar.1.anchor', '') == '')
    )lua");
    ui.click("Apply changes");
    auto* bar = ImGui::FindWindowByName("Hotbuttons###modern.HotButtonWnd");
    REQUIRE(bar);
    CHECK(bar->Pos.x + bar->Size.x == doctest::Approx(f.session.display_size.x - 8 - 22));
    CHECK(bar->Pos.y + bar->Size.y == doctest::Approx(f.session.display_size.y - 8 - 35));
    const std::string saved = f.saved_settings();
    for (const char* line : {"hud.hotbar.1.anchor=9\n", "hud.hotbar.1.x=-22\n", "hud.hotbar.1.y=-35\n",
                             "hud.hotbar.1.flipSlots=1\n", "hud.hotbar.1.flipRows=1\n", "hud.hotbar.global.snap=0\n"}) {
        CAPTURE(line);
        CHECK(saved.find(line) != std::string::npos);
    }

    ui.click("Center horizontally");
    ui.run(R"lua(
        local bar = dofile('lib/hotbar_manager_state.lua').bar(1)
        assert(bar.anchor == 8 and bar.x == 0 and bar.y == -35)
    )lua");
    ui.click("Center vertically");
    ui.click("Apply changes");
    CHECK(bar->Pos.x + bar->Size.x / 2 == doctest::Approx(f.session.display_size.x / 2));
    CHECK(bar->Pos.y + bar->Size.y / 2 == doctest::Approx(f.session.display_size.y / 2));

    ui.click("Reset position");
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.dirty() and S.bar(1).anchor == 8 and S.bar(1).x == 0 and S.bar(1).y == -8)
        assert(ui.GetSetting('hud.hotbar.1.anchor') == '5')
    )lua");
    ui.click("Revert");
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(not S.dirty() and S.bar(1).anchor == 5 and S.bar(1).y == 0)
    )lua");
    ui.click("Reset position");
    ui.click("Apply changes");
    CHECK(bar->Pos.y + bar->Size.y == doctest::Approx(f.session.display_size.y - 16));
}

TEST_CASE("UI packs (modern): Hotbar Manager layout copies restore geometry without replacing actions or keys") {
    HotbarManagerFixture f("ui_pack_hotbar_profile_round_trip");
    auto& ui = f.controls;
    auto& action = f.actions.hot_buttons().at(0, 0, 0);
    action.type = game::HotButtonType::Skill;
    action.slot = 7;
    action.label = "Original action";
    const int slot_command = static_cast<int>(game::KeyCommand::HOT1_1);
    const game::KeyCombo original_key{0x42, true, false, false};
    REQUIRE(f.actions.keymap().bind(slot_command, 0, original_key));
    f.session.frames(3);

    ui.click("##scale", -1);
    ui.click("Show slot backgrounds");
    ui.click("Visibility");
    ui.click("##fadeMode");
    ui.click("Custom##fadeMode2");
    ui.click("Show on hover");
    ui.click("##fadeDelay", 1);
    ui.click("Alignment");
    ui.click("Top right");
    ui.click("Layout profiles");
    ui.enter("##profile-name", "Raid layout", false);
    ui.click("Save copy");
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.dirty() and S.activeProfile() == 'Raid layout')
        assert(ui.GetSetting('hotbarManager.profile.active', '') == '')
    )lua");
    ui.click("Apply changes");
    CHECK(f.saved_settings().find("hotbarManager.profile.active=Raid layout\n") != std::string::npos);

    action.label = "Changed after saving the layout";
    const game::KeyCombo updated_key{0x43, false, true, false};
    REQUIRE(f.actions.keymap().bind(slot_command, 0, updated_key));
    ui.click("##profile");
    ui.click("Modern default##profile1");
    ui.click("Load layout");
    ui.click("Apply changes");
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(not S.dirty() and S.activeProfile() == 'Modern default')
        assert(S.bar(1).scale == 100 and S.bar(1).anchor == 8 and S.bar(1).slotBackground)
    )lua");

    ui.click("##profile");
    ui.click("Raid layout##profile2");
    ui.click("Load layout");
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.dirty() and S.activeProfile() == 'Raid layout')
        assert(S.bar(1).scale == 40 and S.bar(1).anchor == 3 and not S.bar(1).slotBackground)
        assert(S.bar(1).fadeMode == 'Custom' and not S.bar(1).fadeHover and S.bar(1).fadeChange and S.bar(1).fadeDelay == 30000)
        assert(hs.UI.hotbars.Setting(1, 'PercentSize') == 100)
    )lua");
    ui.click("Apply changes");
    CHECK(f.saved_settings().find("hud.hotbar.1.anchor=3\n") != std::string::npos);
    CHECK(f.saved_settings().find("hud.hotbar.1.slotBackground=0\n") != std::string::npos);
    ui.run("assert(hs.UI.hotbars.Setting(1, 'PercentSize') == 40)");

    // Saved layout keys encode the title as hex. The old format had 46 values and no extension fields.
    const std::string prefix = "hotbarManager.profile.";
    const std::string raid_id = "52616964206c61796f7574";     // Raid layout
    const std::string legacy_id = "4c6567616379206c61796f7574"; // Legacy layout
    for (int bar = 1; bar <= 10; ++bar) {
        const std::string key_end = "." + std::to_string(bar);
        std::string previous = f.session.lua.setting(prefix + raid_id + key_end);
        while (std::ranges::count(previous, '|') > 45) previous.resize(previous.rfind('|'));
        REQUIRE(std::ranges::count(previous, '|') == 45);
        REQUIRE(f.session.lua.set_setting(prefix + legacy_id + key_end, previous));
    }
    REQUIRE(f.session.lua.set_setting(prefix + "names", raid_id + "," + legacy_id));
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        S.update(1, 'positionLocked', true)
        S.update(1, 'buttonsLocked', true)
    )lua");
    f.session.frames(2);
    ui.click("##profile");
    ui.click("Legacy layout##profile2");
    ui.click("Load layout");
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.activeProfile() == 'Legacy layout' and S.bar(1).slotBackground)
        assert(S.bar(1).fadeMode == 'Custom' and S.bar(1).fadeHover and not S.bar(1).fadeChange)
        assert(S.bar(1).scale == 40 and S.bar(1).anchor == 3)
        assert(S.bar(1).positionLocked and S.bar(1).buttonsLocked)
    )lua");
    ui.click("Apply changes");
    CHECK(f.saved_settings().find("hud.hotbar.1.slotBackground=1\n") != std::string::npos);
    CHECK(action.type == game::HotButtonType::Skill);
    CHECK(action.slot == 7);
    CHECK(action.label == "Changed after saving the layout");
    CHECK(f.actions.keymap().binding(slot_command, 0) == updated_key);
}

TEST_CASE("UI packs (modern): Hotbar slot backgrounds toggle square fills independently on the HUD and preview") {
    HotbarManagerFixture f("ui_pack_hotbar_slot_background");
    auto& s = f.session;
    const auto& controls = f.controls;
    REQUIRE(s.lua.set_setting("hud.pos.HotButtonWnd", "40,780"));
    REQUIRE(s.lua.set_setting("hud.hotbar.1.count", "2"));
    REQUIRE(s.lua.set_setting("hud.hotbar.1.rows", "1"));
    auto& action = f.actions.hot_buttons().at(0, 0, 0);
    action.type = game::HotButtonType::MenuButton;
    action.slot = static_cast<int>(game::MenuButton::Who);
    action.label = "Test";
    controls.run(R"lua(
        local colors = dofile('lib/theme.lua').color
        local filled, border, text = ui.DrawRectFilled, ui.DrawRect, ui.DrawText
        local frame, paints
        local function probe(y)
            local now = ui.GetFrameCount()
            if frame ~= now then
                frame, paints = now, {}
                for _, area in ipairs({ 'hud', 'preview' }) do
                    paints[area] = { filled = 0, empty = 0, tint = 0, borders = 0, labels = 0 }
                end
            end
            return paints[y >= 775 and 'hud' or 'preview']
        end
        local function square(x0, y0, x1, y1) return math.abs(x1 - x0 - (y1 - y0)) < .01 end
        local function same(color, r, g, b) return color[1] == r and color[2] == g and color[3] == b end
        ui.DrawRectFilled = function(x0, y0, x1, y1, r, g, b, a, ...)
            if square(x0, y0, x1, y1) then
                local p = probe(y0)
                if same(colors.inset, r, g, b) then
                    if a == .85 then p.filled = p.filled + 1 end
                    if a == .42 then p.empty = p.empty + 1 end
                elseif a == .10 and same(colors.accent, r, g, b) then
                    p.tint = p.tint + 1
                end
            end
            return filled(x0, y0, x1, y1, r, g, b, a, ...)
        end
        ui.DrawRect = function(x0, y0, x1, y1, r, g, b, a, ...)
            if square(x0, y0, x1, y1) and (a == .40 or a == .68) and same(colors.frameBorder, r, g, b) then
                local p = probe(y0)
                p.borders = p.borders + 1
            end
            return border(x0, y0, x1, y1, r, g, b, a, ...)
        end
        ui.DrawText = function(x, y, r, g, b, a, label, ...)
            if label == 'Test' then
                local p = probe(y)
                p.labels = p.labels + 1
            end
            return text(x, y, r, g, b, a, label, ...)
        end
        function checkSlotPaint(expected)
            for _, area in ipairs({ 'hud', 'preview' }) do
                local p = paints[area]
                assert(p.filled == expected and p.empty == expected and p.tint == expected,
                    ('%s fill counts %d/%d/%d, expected %d'):format(area, p.filled, p.empty, p.tint, expected))
                assert(p.borders == 2 and p.labels > 0, area .. ' lost a slot border or action label')
            end
        end
    )lua");
    s.frames(3);
    controls.run("checkSlotPaint(1)");
    controls.click("Show slot backgrounds");
    controls.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        local bar = S.bar(1)
        assert(S.dirty() and not bar.slotBackground and bar.grid and bar.borders and bar.frame)
        assert(ui.GetSetting('hud.hotbar.1.slotBackground', '') == '')
        checkSlotPaint(0)
    )lua");
    controls.click("Revert");
    controls.run("checkSlotPaint(1)");
    controls.click("Show slot backgrounds");
    controls.click("Apply changes");
    controls.run("checkSlotPaint(0)");
    CHECK(f.saved_settings().find("hud.hotbar.1.slotBackground=0\n") != std::string::npos);
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): Hotbar Manager text, visibility and global widgets save their own fields") {
    HotbarManagerFixture f("ui_pack_hotbar_style_controls");
    auto& ui = f.controls;
    f.session.frames(3);
    auto choose = [&](const char* combo, const char* option) {
        ui.click(combo);
        ui.click(option);
    };

    ui.click("Text Style");
    choose("##textKind", "Action names##textKind2");
    ui.click("##textSize", 1);
    choose("##textAnchor", "Bottom right##textAnchor3");
    ui.click("Text outline");
    ui.click("Zoom icon art");
    auto& io = ImGui::GetIO();
    // Drag the native red channel, within the first third of the RGB editor.
    const auto rgb = ui.rectangle("##text-color");
    const float channel_x = rgb[0] + (rgb[2] - rgb[0]) * 0.15f;
    const float channel_y = (rgb[1] + rgb[3]) / 2;
    io.AddMousePosEvent(channel_x, channel_y);
    f.session.frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    f.session.frames(1);
    for (int step = 1; step <= 6; ++step) {
        io.AddMousePosEvent(channel_x - 8 * static_cast<float>(step), channel_y);
        f.session.frames(1);
    }
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    f.session.frames(2);
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        testedHotbarTextColor = S.bar(1).textStyles['Action names'].textColor
        assert(testedHotbarTextColor:match('^#%x%xf2fa$') and tonumber(testedHotbarTextColor:sub(2, 3), 16) < 237,
               'The red channel did not move: ' .. testedHotbarTextColor)
    )lua");

    ui.click("Visibility");
    choose("##targetRule", "Has target##targetRule2");
    ui.click("Click-through");
    ui.click("Show tooltips");
    choose("##fadeMode", "Custom##fadeMode2");
    ui.click("##fadeOpacity", -1);
    ui.click("##fadeDelay", -1);
    ui.click("##fadeDuration", 1);
    ui.click("Show on hover");
    ui.click("In combat");
    ui.click("Target");
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.simulation.target and S.isShown(S.bar(1), S.simulation))
        assert(not S.isShown(S.bar(1), {}))
        assert(S.bar(1).fadeMode == 'Custom' and not S.bar(1).fadeHover and S.bar(1).fadeCombat)
        assert(S.bar(2).fadeMode == 'Use global' and S.bar(2).fadeHover and not S.bar(2).fadeCombat)
    )lua");

    ui.click("Global settings");
    choose("##grid-spacing", "16 px##grid-spacing3");
    choose("##tooltipPolicy", "Out of combat##tooltipPolicy2");
    choose("##rangeCue", "Tint button##rangeCue2");
    choose("##fadeMode", "Custom##fadeMode2");
    ui.click("Have a pet");
    ui.click("##fadeDelay", 1);
    ui.click("Apply changes");
    const auto saved = f.saved_settings();
    for (const char* line : {"hud.hotbar.1.text.2.textSize=16\n",
                             "hud.hotbar.1.text.2.textAnchor=Bottom right\n", "hud.hotbar.1.text.2.outline=0\n",
                             "hud.hotbar.1.zoom=1\n", "hud.hotbar.1.targetRule=Has target\n", "hud.hotbar.1.clickThrough=1\n",
                             "hud.hotbar.1.tooltip=0\n", "hud.hotbar.1.fadeMode=Custom\n", "hud.hotbar.1.fadeOpacity=0\n",
                             "hud.hotbar.1.fadeDelay=0\n", "hud.hotbar.1.fadeDuration=3000\n", "hud.hotbar.1.fadeHover=0\n",
                             "hud.hotbar.global.fadeMode=Custom\n", "hud.hotbar.global.fadePet=1\n", "hud.hotbar.global.fadeDelay=30000\n",
                             "hud.hotbar.1.fadeCombat=1\n", "hud.hotbar.global.snapSize=16\n",
                             "hud.hotbar.global.tooltipPolicy=Out of combat\n", "hud.hotbar.global.rangeCue=Tint button\n"}) {
        CAPTURE(std::string_view(line));
        CHECK(saved.find(line) != std::string::npos);
    }
    ui.run(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(not S.dirty() and next(S.simulation) == nil)
        assert(S.settings().fadeMode == 'Custom' and S.settings().fadePet)
        assert(S.bar(1).fadeMode == 'Custom' and not S.bar(1).fadePet and S.bar(2).fadeMode == 'Use global')
        assert(ui.GetSetting('hud.hotbar.1.text.2.textColor') == testedHotbarTextColor)
        assert(S.bar(1).textStyles['Key labels'].textSize == 10 and S.bar(1).textStyles['Stack counts'].outline)
    )lua");
    choose("##fadeMode", "Off##fadeMode3");
    ui.click("Revert");
    ui.run("assert(dofile('lib/hotbar_manager_state.lua').settings().fadeMode == 'Custom')");
    choose("##fadeMode", "Use UI global##fadeMode1");
    ui.click("Apply changes");
    CHECK(f.saved_settings().find("hud.hotbar.global.fadeMode=Use global\n") != std::string::npos);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (modern): Hotbar Manager stages, reverts and saves linked numbered bar fades") {
    HotbarManagerFixture f("ui_pack_hotbar_linked_fades");
    auto& ui = f.controls;
    f.session.frames(3);
    ui.click("Global settings");
    ui.run(R"lua(
        bars = dofile('lib/hotbar_manager_state.lua')
        assert(bars.settings().fadeMode == 'Use global' and bars.settings().fadeTogether == false)
    )lua");
    ui.click("Fade numbered bars together");
    ui.run(R"lua(
        assert(bars.dirty() and bars.settings().fadeTogether)
        assert(ui.GetSetting('hud.hotbar.global.fadeTogether', '') == '')
    )lua");
    ui.click("Revert");
    ui.run("assert(not bars.dirty() and not bars.settings().fadeTogether)");
    ui.click("Fade numbered bars together");
    ui.click("Apply changes");
    CHECK(f.saved_settings().find("hud.hotbar.global.fadeTogether=1\n") != std::string::npos);
    ui.run("assert(not bars.dirty() and bars.settings().fadeTogether and bars.bar(1).fadeTogether == nil)");
    ui.click("##fadeMode");
    ui.click("Custom##fadeMode2");
    ui.click("Fade numbered bars together");
    ui.click("Apply changes");
    CHECK(f.saved_settings().find("hud.hotbar.global.fadeTogether=0\n") != std::string::npos);
    ui.run("assert(bars.settings().fadeMode == 'Custom' and not bars.settings().fadeTogether)");
    CHECK(f.session.lua.load_status().errors.empty());
}

TEST_CASE("UI packs (modern): fallback chat appears only without a chat replacement") {
    namespace tabs = app::chat_tabs;
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir scratch("ui_pack_fallback_chat");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    s.lua.set_entry_scripts({"chat.lua"});
    ReplacementCheck replacements(s.api);
    ui::InGameView fallback;
    const auto fallback_active = [] {
        const ImGuiWindow* window = ImGui::FindWindowByName("Chat##hailstone");
        return window && window->Active;
    };

    s.frames(4, &fallback);
    REQUIRE(s.api.replaces("Chat1"));
    CHECK_FALSE(fallback_active());

    const int destination = tabs::new_window("Other Chat");
    REQUIRE(destination > 1);
    REQUIRE(tabs::combine(destination) > 0);
    REQUIRE(tabs::group(1).tabs.empty());
    const std::string slot = std::to_string(destination);
    const std::string screen = "Chat" + slot;
    s.frames(4, &fallback);
    CHECK_FALSE(s.api.replaces("Chat1"));
    REQUIRE(s.api.replaces(screen));
    const ImGuiWindow* modern = ImGui::FindWindowByName(("###modern." + screen).c_str());
    REQUIRE(modern);
    CHECK(modern->Active);
    CHECK_FALSE(fallback_active());

    s.host.keep_cpp_windows = true;
    s.frames(1, &fallback);
    CHECK(modern->Active);
    CHECK(fallback_active());
    s.host.keep_cpp_windows = false;

    const std::string disable = "ui.DisableWindow('Chat " + slot + "')";
    REQUIRE(luaL_dostring(s.lua.state(), disable.c_str()) == LUA_OK);
    s.frames(4, &fallback);
    CHECK_FALSE(s.api.replaces(screen));
    CHECK_FALSE(modern->Active);
    CHECK(fallback_active());
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);

    REQUIRE(tabs::detach(1) == 1);
    s.frames(4, &fallback);
    CHECK(s.api.replaces("Chat1"));
    CHECK_FALSE(fallback_active());
}

// A resizable HUD frame's bottom-right corner resizes it (the chat): a larger design size, the scale untouched. A
// frame sized to what it shows (the player) has no corner grip: a drag there moves it and leaves its scale alone.
TEST_CASE("UI packs (modern): a frame's corner resizes it, never scales it") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_frame_corner_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        lua_State* L = s.lua.state();
        auto setting = [&](const char* name) {
            REQUIRE(luaL_dostring(L, (std::string("return ui.GetSetting('") + name + "') or ''").c_str()) == LUA_OK);
            std::string v = lua_tostring(L, -1);
            lua_settop(L, 0);
            return v;
        };
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.size.Chat1', '400,200') ui.SetSetting('test.pos.Chat1', '40,300') "
                                 "ui.SetSetting('test.pos.PlayerWindow', '600,40')") == LUA_OK);
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(-1000, -1000);
        s.frames(3);
        ImGuiWindow* chat = ImGui::FindWindowByName("###modern.Chat1");
        ImGuiWindow* player = ImGui::FindWindowByName("Player###modern.PlayerWindow");
        REQUIRE(chat);
        REQUIRE(player);
        auto drag = [&](ImVec2 from, float dx, float dy) {
            io.AddMousePosEvent(from.x, from.y);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            for (int i = 1; i <= 10; ++i) {
                io.AddMousePosEvent(from.x + dx * static_cast<float>(i) / 10, from.y + dy * static_cast<float>(i) / 10);
                s.frames(1);
            }
            io.AddMouseButtonEvent(0, false);
            s.frames(1);
            io.AddMousePosEvent(-1000, -1000);
            s.frames(3);
        };
        const ImVec2 before = chat->Size;
        drag(ImVec2(chat->Pos.x + chat->Size.x - 4, chat->Pos.y + chat->Size.y - 4), 100, 60);
        CHECK(setting("hud.scale.Chat1").empty());
        int sw = 0, sh = 0;
        REQUIRE(std::sscanf(setting("hud.size.Chat1").c_str(), "%d,%d", &sw, &sh) == 2);
        CHECK(sw > 460);
        CHECK(sh > 230);
        CHECK(chat->Size.x > before.x + 60);
        CHECK(chat->Size.y > before.y + 30);
        const ImVec2 playerSize = player->Size;
        drag(ImVec2(player->Pos.x + player->Size.x - 4, player->Pos.y + player->Size.y - 4), 80, 40);
        CHECK(setting("hud.scale.PlayerWindow").empty());
        CHECK(player->Size.x == doctest::Approx(playerSize.x));
        CHECK(player->Size.y == doctest::Approx(playerSize.y));
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// A dialog's roll-up button sits beside its close box (ImGui's collapse button at the right of the title bar): a click
// sends it to the window dock (dock.lua) and keeps that in hud.rolled.<window>. The dialog is then not drawn, and the
// dock shows a button for it, which brings it back in front. Closed, it leaves the dock; opened again, it is back in it.
TEST_CASE("UI packs (modern): a dialog goes to the window dock from the button beside its close box") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_dialog_rollup_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::ofstream(dir / "modern" / "zz_many_dialogs.lua") << R"(
local hud = dofile("lib/hud.lua")
ui.window("Many dialogs", function()
  if not manyDialogs then return end
  for i = 1, 16 do
    hud.Dialog("AAWindow", "Long docked dialog title " .. i, { key = "Many" .. i, keepTitle = true,
      size = function() return 200, 100 end }, function() end)
  end
end)
)";
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        lua_State* L = s.lua.state();
        auto run = [&](const char* code) {
            REQUIRE(luaL_dostring(L, code) == LUA_OK);
            std::string v = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_settop(L, 0);
            return v;
        };
        // (the dock is off until Options > Windows > Window Dock switches it on)
        run("ui.SetSetting('hud.dock', '1') ui.SetSetting('test.pos.AAWindow', '40,40') hs.ShowWindow('AAWindow', true)");
        s.frames(3);
        ImGuiWindow* win = ImGui::FindWindowByName("Alternate Advancement###modern.AAWindow");
        REQUIRE(win);
        CHECK_FALSE(win->Collapsed);
        CHECK((win->Flags & ImGuiWindowFlags_NoCollapse) == 0);
        auto dock = [] { return ImGui::FindWindowByName("Window Dock###modern.WindowDock"); };
        CHECK((dock() == nullptr || !dock()->Active)); // (nothing docked: no dock)
        ImGuiIO& io = ImGui::GetIO();
        auto click = [&](ImVec2 at) {
            io.AddMousePosEvent(at.x, at.y);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            io.AddMouseButtonEvent(0, false);
            s.frames(1);
            io.AddMousePosEvent(-1000, -1000);
            s.frames(2);
        };
        auto clickRollup = [&] {
            // where ImGui puts it with WindowMenuButtonPosition = Right: left of the close box
            const ImGuiStyle& st = ImGui::GetStyle();
            const float fs = win->TitleBarHeight - st.FramePadding.y * 2;
            click(ImVec2(win->Pos.x + win->Size.x - st.FramePadding.x - fs - st.ItemInnerSpacing.x - fs / 2,
                         win->Pos.y + st.FramePadding.y + fs / 2));
        };
        auto clickDockButton = [&] {
            ImGuiWindow* d = dock();
            REQUIRE(d);
            click(ImVec2(d->Pos.x + 12, d->Pos.y + d->Size.y / 2)); // (the first button)
        };
        clickRollup();
        CHECK(run("return ui.GetSetting('hud.rolled.AAWindow')") == "1");
        CHECK(run("return tostring(hs.WindowShown('AAWindow'))") == "true"); // (docked, not closed)
        CHECK_FALSE(win->Active);
        REQUIRE(dock());
        CHECK(dock()->Active);
        ImGuiWindow* mark = ImGui::FindWindowByName("###hud.dock.AAWindow");
        REQUIRE(mark);
        CHECK(mark->Active);
        CHECK(run("local l = dofile('lib/hud.lua').DockEntries() return #l == 1 and l[1].id == 'AAWindow' "
                  "and l[1].title or ''") == "Alternate Advancement");
        // its button in the dock: back, in front, and out of the dock
        clickDockButton();
        CHECK(win->Active);
        CHECK_FALSE(win->Collapsed);
        CHECK(run("return ui.GetSetting('hud.rolled.AAWindow') or ''") == "");
        CHECK(ImGui::GetCurrentContext()->NavWindow == win);
        s.frames(2);
        CHECK_FALSE(dock()->Active);
        // docked, then closed: out of the dock; opened again: back in it
        clickRollup();
        CHECK_FALSE(win->Active);
        run("hs.ShowWindow('AAWindow', false)");
        s.frames(2);
        CHECK(run("return tostring(#dofile('lib/hud.lua').DockEntries())") == "0");
        CHECK_FALSE(dock()->Active);
        run("hs.ShowWindow('AAWindow', true)");
        s.frames(2);
        CHECK_FALSE(win->Active);
        CHECK(run("return tostring(#dofile('lib/hud.lua').DockEntries())") == "1");
        REQUIRE(dock()->Active);
        // the buttons, all one width, fill a grid: one row until the dock is sized, then as many columns as its width
        // holds; the dock is as large as its buttons
        run("ui.SetSetting('hud.rolled.SkillsWindow', '1') hs.ShowWindow('SkillsWindow', true)");
        s.frames(3);
        REQUIRE(run("return tostring(#dofile('lib/hud.lua').DockEntries())") == "2");
        const float oneRow = dock()->Size.y;
        const float twoButtons = dock()->Size.x;
        run("ui.SetSetting('hud.size.WindowDock', '100,28')"); // (one button wide)
        s.frames(3);
        CHECK(dock()->Size.y > oneRow * 1.5f);
        CHECK(dock()->Size.x < twoButtons);
        run("ui.SetSetting('hud.size.WindowDock', '600,200')"); // (wider and taller than two buttons need)
        s.frames(3);
        CHECK(dock()->Size.y == doctest::Approx(oneRow));
        CHECK(dock()->Size.x == doctest::Approx(twoButtons));
        run("ui.SetSetting('hud.size.WindowDock', '') ui.SetSetting('hud.rolled.SkillsWindow', '') "
            "hs.ShowWindow('SkillsWindow', false)");
        s.frames(3);
        REQUIRE(run("return tostring(#dofile('lib/hud.lua').DockEntries())") == "1");
        // at another HUD scale an unsized dock is still one row, and its last button is inside it: a click near its
        // right end brings back the window docked last
        run("ui.SetSetting('hud.scale', '1.32') ui.SetSetting('hud.rolled.InventoryWindow', '1') "
            "hs.ShowWindow('InventoryWindow', true)");
        s.frames(3);
        run("ui.SetSetting('hud.rolled.SkillsWindow', '1') hs.ShowWindow('SkillsWindow', true)");
        s.frames(3);
        REQUIRE(run("local l = dofile('lib/hud.lua').DockEntries() return #l == 3 and l[3].id or ''") ==
                "SkillsWindow");
        const float uiScale = std::stof(run("return tostring(ui.GetIO().uiScale or 1)"));
        CHECK(dock()->Size.y == doctest::Approx(28 * uiScale * 1.32f).epsilon(0.05));
        click(ImVec2(dock()->Pos.x + dock()->Size.x - 40, dock()->Pos.y + dock()->Size.y / 2)); // (left of its X)
        CHECK(run("return ui.GetSetting('hud.rolled.SkillsWindow') or ''") == "");
        CHECK(run("return ui.GetSetting('hud.rolled.InventoryWindow') or ''") == "1");
        run("ui.SetSetting('hud.scale', '') ui.SetSetting('hud.rolled.InventoryWindow', '') "
            "hs.ShowWindow('InventoryWindow', false) hs.ShowWindow('SkillsWindow', false)");
        s.frames(3);
        REQUIRE(run("return tostring(#dofile('lib/hud.lua').DockEntries())") == "1");
        // Options > Windows > Window Dock off (its default, an empty setting): the dock empties and a rolled-up dialog
        // keeps its title bar; on again, it is back in the dock
        run("ui.SetSetting('hud.dock', '')");
        s.frames(3);
        CHECK(win->Active);
        CHECK(win->Collapsed);
        CHECK_FALSE(dock()->Active);
        CHECK(run("return tostring(#dofile('lib/hud.lua').DockEntries())") == "0");
        run("ui.SetSetting('hud.dock', '1')");
        s.frames(3);
        CHECK_FALSE(win->Active);
        CHECK(dock()->Active);
        // the close box at a button's right end closes that window, also its lower right part under the frame's
        // corner grip; it stays rolled up, so it is back in the dock
        // when opened again
        REQUIRE(dock()->Active);
        click(ImVec2(dock()->Pos.x + dock()->Size.x - 13, dock()->Pos.y + dock()->Size.y / 2));
        CHECK(run("return tostring(hs.WindowShown('AAWindow'))") == "false");
        CHECK(run("return tostring(#dofile('lib/hud.lua').DockEntries())") == "0");
        CHECK(run("return ui.GetSetting('hud.rolled.AAWindow') or ''") == "1");
        run("hs.ShowWindow('AAWindow', true)");
        s.frames(3);
        CHECK_FALSE(win->Active);
        REQUIRE(dock()->Active);
        // Both an unsized dock and a previously saved wide dock wrap at the screen edge.
        run("for i=1,16 do ui.SetSetting('hud.rolled.Many'..i, '1') end manyDialogs=true");
        for (const char* size : {"", "4000,28"}) {
            REQUIRE(s.lua.set_setting("hud.size.WindowDock", size));
            s.frames(4);
            REQUIRE(dock()->Active);
            CHECK(dock()->Size.x <= io.DisplaySize.x);
            CHECK(dock()->Size.y > oneRow);
        }
        run("manyDialogs=false ui.SetSetting('hud.size.WindowDock','') ui.SetSetting('hud.reopen','unrolled')");
        s.frames(5);
        REQUIRE(dock()->Active);
        click(ImVec2(dock()->Pos.x + dock()->Size.x - 13, dock()->Pos.y + dock()->Size.y / 2));
        CHECK(run("return ui.GetSetting('hud.rolled.AAWindow') or ''") == "");
        run("ui.SetSetting('hud.rolled.AAWindow','1') hs.ShowWindow('AAWindow',true)");
        s.frames(3);
        // a docked dialog whose script stops drawing it leaves the dock
        run("ui.DisableWindow('Alternate Advancement')");
        s.frames(4);
        CHECK(run("return tostring(#dofile('lib/hud.lua').DockEntries())") == "0");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// Before the world (character creation draws "Set Appearance") there is no dock: a rolled-up dialog keeps its title
// bar there, as before.
TEST_CASE("UI packs (modern): out of game a dialog rolls up to its title bar, not to the dock") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_dialog_rollup_pregame_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    {
        std::ofstream f(dir / "modern" / "zz_dock_pregame_test.lua");
        f << "local hud = dofile('lib/hud.lua')\n"
             "ui.window('Dock pregame test', function()\n"
             "  hud.Dialog('DockPregameTestWnd', 'Dock pregame test', { shown = true, keepTitle = true,\n"
             "    size = function() return 200, 100 end, place = function() return 40, 40 end },\n"
             "    function() end)\n"
             "end)\n";
    }
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session s(dir, "modern", {}, false);
        REQUIRE(s.lua.set_setting("hud.rolled.DockPregameTestWnd", "1"));
        s.frames(3);
        ImGuiWindow* win = ImGui::FindWindowByName("Dock pregame test###modern.DockPregameTestWnd");
        REQUIRE(win);
        CHECK(win->Active);
        CHECK(win->Collapsed);
        CHECK(ImGui::FindWindowByName("###hud.dock.DockPregameTestWnd") == nullptr);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// A dialog's roll-up button sits beside its close box (ImGui's collapse button at the right of the title bar): a click
// rolls it up to its title bar and keeps that in hud.rolled.<window>, through closing and opening it again; a second
// click unrolls it. A question to answer (rollup = false) has none.
TEST_CASE("UI packs (modern): a dialog rolls up from the button beside its close box") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_dialog_rollup_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    // (a dialog on AAWindow's screen under a key of its own, drawn while keyedTestShown: as the dye picker draws one)
    std::ofstream(dir / "modern" / "zz_keyed_dialog_test.lua") << R"(
local hud = dofile("lib/hud.lua")
ui.window("Keyed dialog test", function()
  if not keyedTestShown or not hs.UI.windows.Shown("AAWindow") then return end
  hud.Dialog("AAWindow", "Keyed test", { key = "KeyedTestDlg", keepTitle = true, size = function() return 200, 100 end,
    place = function() return 600, 40 end }, function() end)
end)
)";
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        lua_State* L = s.lua.state();
        auto run = [&](const char* code) {
            REQUIRE(luaL_dostring(L, code) == LUA_OK);
            std::string v = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_settop(L, 0);
            return v;
        };
        run("ui.SetSetting('test.pos.AAWindow', '40,40') hs.ShowWindow('AAWindow', true)");
        s.frames(3);
        ImGuiWindow* win = ImGui::FindWindowByName("Alternate Advancement###modern.AAWindow");
        REQUIRE(win);
        CHECK_FALSE(win->Collapsed);
        CHECK((win->Flags & ImGuiWindowFlags_NoCollapse) == 0);
        const float fullHeight = win->Size.y;
        ImGuiIO& io = ImGui::GetIO();
        auto clickRollup = [&] {
            // where ImGui puts it with WindowMenuButtonPosition = Right: left of the close box
            const ImGuiStyle& st = ImGui::GetStyle();
            const float fs = win->TitleBarHeight - st.FramePadding.y * 2;
            const ImVec2 at(win->Pos.x + win->Size.x - st.FramePadding.x - fs - st.ItemInnerSpacing.x - fs / 2,
                            win->Pos.y + st.FramePadding.y + fs / 2);
            io.AddMousePosEvent(at.x, at.y);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            io.AddMouseButtonEvent(0, false);
            s.frames(1);
            io.AddMousePosEvent(-1000, -1000);
            s.frames(2);
        };
        clickRollup();
        CHECK(win->Collapsed);
        CHECK(win->Size.y < fullHeight / 2);
        CHECK(run("return ui.GetSetting('hud.rolled.AAWindow')") == "1");
        CHECK(run("return tostring(hs.WindowShown('AAWindow'))") == "true"); // (rolled up, not closed)
        // closed and opened again: still rolled up
        run("hs.ShowWindow('AAWindow', false)");
        s.frames(2);
        run("hs.ShowWindow('AAWindow', true)");
        s.frames(2);
        CHECK(win->Active);
        CHECK(win->Collapsed);
        clickRollup();
        CHECK_FALSE(win->Collapsed);
        CHECK(run("return ui.GetSetting('hud.rolled.AAWindow') or ''") == "");
        // Options > Windows > Reopened Windows "Always unrolled": closed while rolled up, it opens unrolled
        run("ui.SetSetting('hud.reopen', 'unrolled')");
        clickRollup();
        CHECK(win->Collapsed);
        run("hs.ShowWindow('AAWindow', false)");
        s.frames(2);
        CHECK(run("return ui.GetSetting('hud.rolled.AAWindow') or ''") == "");
        run("hs.ShowWindow('AAWindow', true)");
        s.frames(2);
        CHECK(win->Active);
        CHECK_FALSE(win->Collapsed);
        // a window whose script stops drawing while it is closed (the map): reopen.lua forgets its roll-up
        run("ui.SetSetting('hud.rolled.MapViewWnd', '1') hs.ShowWindow('MapViewWnd', true)");
        s.frames(3);
        CHECK(run("return tostring(modern.reopenWatch.MapViewWnd)") == "MapViewWnd");
        run("hs.ShowWindow('MapViewWnd', false)");
        s.frames(2);
        CHECK(run("return ui.GetSetting('hud.rolled.MapViewWnd') or ''") == "");
        CHECK(run("return tostring(modern.reopenWatch.MapViewWnd)") == "nil");
        // a dialog whose key is not its game screen (the dye picker's DyeColorPicker on ColorPickerWnd): rolled up while
        // its screen is open, it stays rolled up
        run("ui.SetSetting('hud.rolled.KeyedTestDlg', '1') keyedTestShown = true");
        s.frames(3);
        CHECK(run("return tostring(modern.reopenWatch.KeyedTestDlg)") == "AAWindow");
        CHECK(run("return ui.GetSetting('hud.rolled.KeyedTestDlg') or ''") == "1");
        run("keyedTestShown = false ui.SetSetting('hud.rolled.KeyedTestDlg', '')");
        s.frames(2);
        // Keep rolled up: closed and opened again, the map stays rolled up
        run("ui.SetSetting('hud.reopen', 'rolled') ui.SetSetting('hud.rolled.MapViewWnd', '1') "
            "hs.ShowWindow('MapViewWnd', true)");
        s.frames(3);
        run("hs.ShowWindow('MapViewWnd', false)");
        s.frames(2);
        CHECK(run("return ui.GetSetting('hud.rolled.MapViewWnd') or ''") == "1");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// Reopened Windows is the pack's setting; a plugin's ui.GetSetting falls back to the pack's key, so a plugin's dialog
// closed while rolled up opens unrolled too.
TEST_CASE("UI packs (modern): Reopened Windows reaches a plugin's dialog") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_dialog_reopen_plugin_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::create_directories(dir / "plug");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::ofstream(dir / "plug" / "plug.lua") << R"(
local hud = dofile("lib/hud.lua")
plugShown = true
ui.window("Plug", function()
  hud.Dialog("PlugDlg", "Plug", { shown = plugShown, keepTitle = true, size = function() return 200, 100 end,
    place = function() return 300, 40 end }, function() end)
end)
)";
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session s(dir, "modern");
        s.lua.set_folders({{"plugin:Example", dir / "plug"}});
        s.frames(3);
        auto plug = [&](const std::string& code) { return s.lua.run_for_test("plugin:Example", code); };
        plug("ui.SetSetting('hud.rolled.PlugDlg', '1')");
        s.frames(2);
        ImGuiWindow* win = ImGui::FindWindowByName("Plug###modern.PlugDlg");
        REQUIRE(win);
        CHECK(win->Collapsed);
        // the pack's default: closed and opened again, still rolled up
        plug("plugShown = false");
        s.frames(2);
        plug("plugShown = true");
        s.frames(2);
        CHECK(win->Collapsed);
        // the pack's Always unrolled
        REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('hud.reopen', 'unrolled')") == LUA_OK);
        s.frames(2);
        plug("plugShown = false");
        s.frames(2);
        CHECK(plug("return ui.GetSetting('hud.rolled.PlugDlg') or ''") == "");
        plug("plugShown = true");
        s.frames(2);
        CHECK(win->Active);
        CHECK_FALSE(win->Collapsed);
        CHECK(s.lua.load_status().errors.empty());
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): Guild visibility and roll-up survive camping") {
    test::ScratchDir scratch("ui_pack_guild_visibility");
    const auto dir = scratch.path();
    const auto src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    fs::create_directories(dir / "game");
    fs::create_directories(dir / "first");
    fs::create_directories(dir / "second");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    Session s(dir, "modern");
    s.lua.set_entry_scripts({"guild.lua"});
    constexpr auto guild = "GuildManagementWnd";
    const auto enter_character = [&](const fs::path& character) {
        s.lua.set_character_settings(character / "ui-modern.txt");
        s.api.load_layout({}, character / "UI.ini", {});
        s.host.in_game = true;
    };
    const auto camp = [&] {
        REQUIRE(s.api.save_layout());
        s.host.in_game = false;
        s.lua.set_character_settings({});
    };

    enter_character(dir / "first");
    CHECK_FALSE(s.api.shown(guild));
    s.api.toggle(guild);
    REQUIRE(s.lua.set_setting("hud.rolled.GuildManagementWnd", "1"));
    s.frames(2);
    const auto* window = ImGui::FindWindowByName("Guild###modern.GuildManagementWnd");
    REQUIRE(window);
    REQUIRE(window->Active);
    CHECK(window->Collapsed);
    camp();

    enter_character(dir / "second");
    CHECK_FALSE(s.api.shown(guild));
    s.frames(2);
    CHECK_FALSE(window->Active);
    s.api.show(guild, true);
    s.frames(2);
    CHECK(window->Active);
    CHECK_FALSE(window->Collapsed);
    s.api.show(guild, false);
    camp();

    enter_character(dir / "first");
    REQUIRE(s.api.shown(guild));
    s.frames(2);
    CHECK(window->Active);
    CHECK(window->Collapsed);

    s.api.show(guild, false);
    camp(); // The player can camp before another frame.
    IniFile saved;
    REQUIRE(saved.load(dir / "first" / "UI.ini"));
    CHECK(saved.get(guild, "Show") == std::optional<std::string>("0"));
    enter_character(dir / "first");
    CHECK_FALSE(s.api.shown(guild));
}

// The gamepad pack's shared pieces that every window calls each frame, against the way they worked before they were
// made cheaper: T.fit (a binary search; never half a UTF-8 character), G.wrapped (a line measured whole only near the
// width; maxLines lines drawn, the bottom of all), CH.testOpen (off for good once test.show is empty in the world).
TEST_CASE("UI packs (gamepad): T.fit, G.wrapped and CH.testOpen give what they gave") {
    constexpr const char* kScript = R"lua(
local T = dofile("lib/theme.lua")
local G = dofile("lib/stock.lua")
local CH = dofile("lib/child.lua")
local function check(ok, what) if not ok then error(what, 2) end end
ui.Begin("gamepad lib test")
-- T.fit: the old byte-by-byte search, for ASCII
local function oldFit(text, w)
  if ui.CalcTextSize(text) <= w then return text end
  local n = #text
  while n > 1 and ui.CalcTextSize(text:sub(1, n) .. "...") > w do n = n - 1 end
  return text:sub(1, n) .. "..."
end
for _, text in ipairs({ "", "a", "ab", "Lord Nagafen's Lair", "A very long item name, of the ages (Legendary)" }) do
  for w = -5, 400, 3 do
    check(T.fit(text, w) == oldFit(text, w), "ascii " .. text .. " @" .. w)
  end
end
-- T.fit, UTF-8: the longest start that ends a character and fits, never fewer than the first character
local function isCont(b) return b and b >= 0x80 and b < 0xC0 end
for _, text in ipairs({ "\u{C9}l\u{E9}onore d\u{2019}Ambr\u{E9}e", "\u{1F600}\u{1F600}x\u{E9}\u{E9}\u{E9}", "\u{E9}" }) do
  local first = 1
  while isCont(text:byte(first + 1)) do first = first + 1 end
  for w = -5, 300, 2 do
    local got = T.fit(text, w)
    local want = text
    if ui.CalcTextSize(text) > w then
      local best = first
      for n = first, #text do
        if not isCont(text:byte(n + 1)) and ui.CalcTextSize(text:sub(1, n) .. "...") <= w then best = n end
      end
      want = text:sub(1, best) .. "..."
    end
    check(got == want, "utf8 @" .. w .. ": " .. got .. " / " .. want)
  end
end
-- G.wrapped: the old wrap (every line measured whole), the lines drawn and the bottom
local function oldWrapped(text, x, y, width, maxLines, out)
  local _, lh = ui.CalcTextSize("Ag")
  local n = 0
  for para in (text .. "\n"):gmatch("(.-)\n") do
    local line = ""
    for word in para:gmatch("%S+") do
      local try = line == "" and word or (line .. " " .. word)
      if ui.CalcTextSize(try) > width and line ~= "" then
        if not maxLines or n < maxLines then out[#out + 1] = y .. ":" .. line end
        y, n, line = y + lh, n + 1, word
      else
        line = try
      end
    end
    if not maxLines or n < maxLines then out[#out + 1] = y .. ":" .. line end
    y, n = y + lh, n + 1
  end
  return y
end
local words = {}
for i = 1, 120 do words[#words + 1] = ({ "a", "gnoll", "pup", "the", "Commonlands", "of", "W", "iiii", "MMMM" })[i % 9 + 1] end
local long = table.concat(words, " ") .. "\n\nA second paragraph  with  spaces.\nSupercalifragilisticexpialidocious!"
local drawn
local draw = T.draw
T.draw = function(x, y, text) drawn[#drawn + 1] = y .. ":" .. text end
for _, maxLines in ipairs({ false, 1, 3 }) do
  for width = 20, 600, 7 do
    drawn = {}
    local want = {}
    local yNew = G.wrapped(long, 10, 100, width, nil, maxLines or nil)
    local yOld = oldWrapped(long, 10, 100, width, maxLines or nil, want)
    check(yNew == yOld, "bottom @" .. width)
    check(table.concat(drawn, "|") == table.concat(want, "|"), "lines @" .. width)
    if maxLines then check(#drawn <= maxLines, "maxLines @" .. width) end
  end
end
T.draw = draw
ui.End()
-- CH.testOpen: test.show empty in the world turns it off for good (as M.testShow and G.testShow); a list is read
GPSTATE.testOpenOff = nil
ui.SetSetting("test.show", "NoSuchWnd,OtherWnd")
CH.testOpen("OtherWnd")
check(not GPSTATE.testOpenOff and GPSTATE.testOpenList.names.OtherWnd and GPSTATE.testOpenList.names.NoSuchWnd,
  "list read")
ui.SetSetting("test.show", "")
CH.testOpen("OtherWnd")
check(GPSTATE.testOpenOff == true, "off when empty")
ui.SetSetting("test.show", "OtherWnd")
GPSTATE.testOpenList = nil
CH.testOpen("OtherWnd")
check(GPSTATE.testOpenList == nil, "stays off")
return "ok"
)lua";
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad";
    hailstone::test::ScratchDir dir_scratch("ui_pack_gamepad_lib_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "gamepad", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "gamepad");
        s.frames(1);
        ImGui::GetIO().DisplaySize = ImVec2(1600, 900);
        s.api.begin_frame();
        ImGui::NewFrame();
        lua_State* L = s.lua.state();
        int rc = luaL_dostring(L, kScript);
        std::string out = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
        INFO(out);
        CHECK(rc == LUA_OK);
        CHECK(out == "ok");
        lua_settop(L, 0);
        ImGui::Render();
    }
    ImGui::DestroyContext(ctx);
}

namespace {
// Runs `script` in the gamepad pack (its lib/ files reachable with dofile) inside a window; it returns "ok".
std::string run_gamepad_lib_script(const char* script, const char* scratch_name) {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad";
    hailstone::test::ScratchDir dir_scratch(scratch_name);
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "gamepad", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    std::string out;
    {
        Session s(dir, "gamepad");
        s.frames(1);
        ImGui::GetIO().DisplaySize = ImVec2(1600, 900);
        s.api.begin_frame();
        ImGui::NewFrame();
        lua_State* L = s.lua.state();
        const int rc = luaL_dostring(L, script);
        out = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
        if (rc != LUA_OK) out = "error: " + out;
        lua_settop(L, 0);
        ImGui::Render();
    }
    ImGui::DestroyContext(ctx);
    return out;
}
} // namespace

// The gamepad pack's text edits (lib/theme.lua): Delete takes the last character, a length limit and a shortened
// title cut, and a text shortened from its start begins, only between UTF-8 characters; a byte that is not UTF-8
// (Latin-1) counts as one.
TEST_CASE("UI packs (gamepad): text edits never split a UTF-8 character") {
    constexpr const char* kScript = R"lua(
local T = dofile("lib/theme.lua")
local function check(ok, what) if not ok then error(what, 2) end end
-- Delete
check(T.dropChar("") == "", "empty")
check(T.dropChar("ab") == "a", "ascii")
check(T.dropChar("a\u{E9}") == "a", "two bytes")
check(T.dropChar("a\u{20AC}") == "a", "three bytes")
check(T.dropChar("a\u{1F600}") == "a", "four bytes")
check(T.dropChar("\u{E9}") == "", "only one")
check(T.dropChar("a\xA9") == "a", "latin-1 byte")
check(T.dropChar("\xA9\xA9") == "\xA9", "stray continuation bytes, one at a time")
-- a limit in bytes, cut between characters
check(T.cutBytes("abc", 5) == "abc" and T.cutBytes("abc", 2) == "ab" and T.cutBytes("abc", 0) == "", "ascii cut")
check(T.cutBytes("a\u{20AC}b", 1) == "a", "before")
check(T.cutBytes("a\u{20AC}b", 2) == "a", "inside (1)")
check(T.cutBytes("a\u{20AC}b", 3) == "a", "inside (2)")
check(T.cutBytes("a\u{20AC}b", 4) == "a\u{20AC}", "after")
check(T.cutBytes("\u{E9}\u{E9}", 3) == "\u{E9}", "two-byte")
check(T.cutBytes("ab\xA9\xA9\xA9\xA9c", 4) == "ab\xA9\xA9", "not UTF-8: by bytes")
-- every cut of a mixed text is a whole-character start of it
local text = "\u{C9}l\u{E9}onore \u{1F600} d\u{2019}Ambr\u{E9}e"
for n = 0, #text + 1 do
  local c = T.cutBytes(text, n)
  check(#c <= n and text:sub(1, #c) == c and utf8.len(c) ~= nil, "cut " .. n)
  check(n > #text or #c > n - 4, "cut too short " .. n)
end
-- a start moved on to a character
check(T.charStart("a\u{20AC}b", 1) == 1 and T.charStart("a\u{20AC}b", 2) == 2, "on a start")
check(T.charStart("a\u{20AC}b", 3) == 5 and T.charStart("a\u{20AC}b", 4) == 5, "inside")
check(T.charStart("a\u{E9}", 3) == 4, "to the end")
check(T.charStart("a\xA9\xA9\xA9\xA9", 2) == 2, "not UTF-8: as it is")
return "ok"
)lua";
    CHECK(run_gamepad_lib_script(kScript, "ui_pack_gamepad_utf8_test") == "ok");
}

// A click deferred until A is released (lib/window.lua W.deferred, used by lib/exchange.lua and lib/markets.lua)
// runs while the window it was asked in is still drawn, waits while A is held, and is dropped once that window is gone
// rather than firing into whichever window draws next.
TEST_CASE("UI packs (gamepad): a click deferred to A's release is dropped when its window closes") {
    constexpr const char* kScript = R"lua(
local W = dofile("lib/window.lua")
local function check(ok, what) if not ok then error(what, 2) end end
local held = false
local real = hs.UI.gamepad.Down
hs.UI.gamepad.Down = function(b) return b == "a" and held end
local frame = ui.GetFrameCount()
local ran = 0
local slot = {}
local function ask(owner)
  GPSTATE.currentWindow = owner
  W.deferred(slot, function() ran = ran + 1 end)
  GPSTATE.currentWindow = nil
end
-- its window drawn last frame: waits for A, then runs once
ask("Owner")
GPSTATE.drawn.Owner = frame - 1
held = true
W.runDeferred(slot)
check(ran == 0 and slot.fn ~= nil, "ran with A held")
held = false
W.runDeferred(slot)
check(ran == 1 and slot.fn == nil, "did not run on release")
W.runDeferred(slot)
check(ran == 1, "ran twice")
-- its window gone (not drawn for a few frames): dropped, even once A is up
ask("Owner")
GPSTATE.drawn.Owner = frame - 5
W.runDeferred(slot)
check(ran == 1 and slot.fn == nil, "a closed window's click fired")
-- asked outside a window: as before, runs on release
ask(nil)
W.runDeferred(slot)
check(ran == 2, "a click without a window did not run")
hs.UI.gamepad.Down = real
return "ok"
)lua";
    CHECK(run_gamepad_lib_script(kScript, "ui_pack_gamepad_deferred_test") == "ok");
}

// A pad button a window reads itself (T.settledPress: the Quantity, colour, appearance and icon dialogs' A) is
// dropped while the pack's settling time after a window gains the focus runs, as T.settle drops a button's press.
TEST_CASE("UI packs (gamepad): a dialog's own A waits out the settling time") {
    constexpr const char* kScript = R"lua(
local T = dofile("lib/theme.lua")
local function check(ok, what) if not ok then error(what, 2) end end
local down = true
local fake = { menuPressed = function(b) return b == "a" and down end }
GPSTATE.padSettleUntil = ui.GetTime() + 1
check(not T.settledPress(fake, "a"), "pressed while settling")
GPSTATE.padSettleUntil = ui.GetTime() - 1
check(T.settledPress(fake, "a"), "not pressed once settled")
down = false
check(not T.settledPress(fake, "a"), "pressed without a press")
GPSTATE.padSettleUntil = nil
down = true
check(T.settledPress(fake, "a"), "no settling time yet")
return "ok"
)lua";
    CHECK(run_gamepad_lib_script(kScript, "ui_pack_gamepad_settle_test") == "ok");
}

// One highlight (lib/theme.lua T.button, T.slot): with a pad given, its focus alone says which item is focused; the
// mouse resting over an item the pad's focus is not on does not light it as well. Without a pad, the mouse does. And
// the pack's mouse checks over a rectangle (T.mouseOver) need the window itself hovered: not a popup above it.
TEST_CASE("UI packs (gamepad): a pad's focus is the only highlight, and the mouse needs its window") {
    constexpr const char* kScript = R"lua(
local T = dofile("lib/theme.lua")
local function check(ok, what) if not ok then error(what, 2) end end
ui.Begin("gamepad highlight test")
local hovered, padFocus = ui.IsItemHovered, false
ui.IsItemHovered = function() return true end
local fake = { focused = function() return padFocus end, yActivated = function() return false end,
  navVisible = function() return false end }
local _, focused = T.button("##b1", "One", 100, 40, nil, fake)
check(focused == false, "button: the mouse lit an item the pad is not on")
_, focused = T.slot("##s1", nil, 40, nil, fake)
check(focused == false, "slot: the mouse lit an item the pad is not on")
padFocus = true
_, focused = T.button("##b2", "Two", 100, 40, nil, fake)
check(focused == true, "button: the pad's focus not shown")
_, focused = T.button("##b3", "Three", 100, 40)
check(focused == true, "button without a pad: the mouse not shown")
_, focused = T.slot("##s2", nil, 40)
check(focused == true, "slot without a pad: the mouse not shown")
ui.IsItemHovered = hovered
local overRect, overWindow = ui.IsMouseHoveringRect, ui.IsWindowHovered
local flags
ui.IsMouseHoveringRect = function() return true end
ui.IsWindowHovered = function(f) flags = f; return false end
check(not T.mouseOver(0, 0, 10, 10), "over a window above")
check(flags & ui.HoveredFlags.ChildWindows ~= 0 and flags & ui.HoveredFlags.AllowWhenBlockedByActiveItem ~= 0, "flags")
ui.IsWindowHovered = function() return true end
check(T.mouseOver(0, 0, 10, 10), "over its own window")
ui.IsMouseHoveringRect, ui.IsWindowHovered = overRect, overWindow
ui.End()
return "ok"
)lua";
    CHECK(run_gamepad_lib_script(kScript, "ui_pack_gamepad_highlight_test") == "ok");
}

// lib/markets.lua M.rows: a row that reads as nothing (gone since the count was read) is left out, so every later row
// is still there for ipairs and a sort, whether the whole list is read or a few rows a frame; filled again, it is back.
TEST_CASE("UI packs (gamepad): a market list's missing row leaves no hole") {
    constexpr const char* kScript = R"lua(
local M = dofile("lib/markets.lua")
local function check(ok, what) if not ok then error(what, 2) end end
local windows = hs.UI.windows
local info, row = windows.ListInfo, windows.ListRow
local LIST = {}
for i = 1, 30 do LIST[i] = "r" .. i end
local gone = { [3] = true }
windows.ListInfo = function() return #LIST, 1, 4 end
windows.ListRow = function(_, _, r)
  if gone[r + 1] then return nil end
  return { LIST[r + 1] }
end
local function names(rows)
  local out = {}
  for _, r in ipairs(rows) do out[#out + 1] = r.texts[1] end
  return out
end
-- read whole: 29 rows, the one after the hole kept
local rows, selected = M.rows("MarketTestWnd", "L")
local got = names(rows)
check(#got == 29 and #rows == 29 and got[3] == "r4" and got[29] == "r30", "whole: " .. table.concat(got, ","))
check(selected == 4, "selected")
-- filled again: read back in a few rows a frame (30 rows: 13 a call)
gone[3] = nil
for _ = 1, 3 do rows = M.rows("MarketTestWnd", "L") end
got = names(rows)
check(#got == 30 and got[3] == "r3", "filled: " .. table.concat(got, ","))
-- gone in the middle while read a few rows a frame
gone[10] = true
for _ = 1, 3 do rows = M.rows("MarketTestWnd", "L") end
got = names(rows)
check(#got == 29 and #rows == 29 and got[10] == "r11" and got[29] == "r30", "a few a frame: " .. table.concat(got, ","))
local copy = table.move(rows, 1, #rows, 1, {})
table.sort(copy, function(a, b) return a.index > b.index end) -- (a hole would hand the sort a nil)
windows.ListInfo, windows.ListRow = info, row
return "ok"
)lua";
    CHECK(run_gamepad_lib_script(kScript, "ui_pack_gamepad_market_rows_test") == "ok");
}

// The gamepad STML parser (lib/stml.lua): a "<" that opens no tag is text, shown with what follows it, in the colour
// it is in; a closed tag is still dropped.
TEST_CASE("UI packs (gamepad): STML keeps the text after an unmatched <") {
    constexpr const char* kScript = R"lua(
local S = dofile("lib/stml.lua")
local function check(ok, what) if not ok then error(what, 2) end end
check(S.plain(S.parse("a < b")) == "a < b", "a < b: " .. S.plain(S.parse("a < b")))
check(S.plain(S.parse("<3")) == "<3", "<3")
check(S.plain(S.parse("x <")) == "x <", "a < at the end")
local segs = S.parse('<c "#ff0000">love &amp; <3', { 0, 0, 0, 1 })
check(S.plain(segs) == "love & <3", "entities and the rest: " .. S.plain(segs))
local last = segs[#segs]
check(last[1] == "<3" and last[2][1] == 1 and last[2][2] == 0, "the rest takes the colour it is in")
check(S.plain(S.parse("one <b>two</b> three")) == "one two three", "closed tags dropped")
return "ok"
)lua";
    CHECK(run_gamepad_lib_script(kScript, "ui_pack_gamepad_stml_lt_test") == "ok");
}

// Popup STML tables (lib/stml_blocks.lua, the same file in both packs): the subset RoF2's ParseSTMLTable reads that
// servers send (attributes, <th>, EQEmu's <tbody>), malformed tables left as text, and a hostile popup read in one
// pass rather than one scan of the rest of the text per <table>.
TEST_CASE("UI packs: popup STML tables read what servers send and leave malformed ones as text") {
    const fs::path ui = fs::path(__FILE__).parent_path().parent_path() / "ui";
    const auto slurp = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    const std::string modern = slurp(ui / "modern" / "lib" / "stml_blocks.lua");
    CHECK(!modern.empty());
    CHECK(modern == slurp(ui / "gamepad" / "lib" / "stml_blocks.lua"));

    constexpr const char* kScript = R"lua(
local M = dofile("lib/stml_blocks.lua")
local function check(ok, what) if not ok then error(what, 2) end end
local function text(raw)
  local b = M.parse(raw)
  check(#b == 1 and b[1].text == raw, "left as text: " .. raw:sub(1, 80))
end
local function cells(block)
  local out = {}
  for _, row in ipairs(block.rows) do out[#out + 1] = table.concat(row, "|") end
  return table.concat(out, "/")
end

-- Attributes, <th> and the sections (EQEmu's #npcstats: zone/mob_info.cpp).
local b = M.parse('<TABLE border="1"><thead><tr><th width=40>Stat</th><TH>Value</TH></tr></thead>'
  .. '<tbody><tr align="left"><td bgcolor="#202020">AC</td><td>10</td></tr></tbody><tfoot></tfoot></TABLE>')
check(#b == 1 and b[1].columns == 2 and cells(b[1]) == "Stat|Value/AC|10", "attributes and sections")
b = M.parse("<c \"#FFFF66\">Stats</c><br><table><tbody><tr><td>HP</td><td>5</td></tr></tbody></table>")
check(#b == 2 and b[1].text == "<c \"#FFFF66\">Stats</c><br>" and cells(b[2]) == "HP|5", "tbody")

-- Malformed: an unclosed cell, row or table, text between cells, a section inside a cell, an unread tag.
text("<table><tr><td>a</tr></table>")
text("<table><tr><td>a</td></table>")
text("<table><tr><td>a</td></tr>")
text("<table><tr><td>a</td>stray<td>b</td></tr></table>")
text("<table><tr><td><tbody>a</td></tr></table>")
text("<table><caption>x</caption><tr><td>a</td></tr></table>")
text("<table></table>")

-- 64 cells in a row are read; a 65th leaves the table as text.
b = M.parse("<table><tr>" .. string.rep("<td>x</td>", 64) .. "</tr></table>")
check(#b == 1 and b[1].columns == 64, "64 cells")
text("<table><tr>" .. string.rep("<td>x</td>", 65) .. "</tr></table>")

-- A nested table: the outer one stays text, the inner one is read, and a table after it still is.
b = M.parse("<table><tr><td><table><tr><td>in</td></tr></table></td></tr></table><table><tr><td>next</td></tr></table>")
check(#b == 4 and b[1].text == "<table><tr><td>" and cells(b[2]) == "in" and b[3].text == "</td></tr></table>"
  and cells(b[4]) == "next", "nested")

-- Hostile: ~200 KB of tables that never close a cell, or close one only at the very end. (Scanning the rest of the
-- text for each <table> took seconds here.)
for _, tail in ipairs({ "", "</td>", "</td></tr></table>" }) do
  local raw = string.rep("<table><tbody><tr><td width=1>", 7000) .. tail
  local start = os.clock()
  b = M.parse(raw)
  check(os.clock() - start < 2, "hostile popup took " .. (os.clock() - start) .. " s")
  check(#b == (tail:find("table") and 2 or 1), "hostile result")
end
return "ok"
)lua";
    CHECK(run_gamepad_lib_script(kScript, "ui_pack_gamepad_stml_tables_test") == "ok");
}

// The Gamepad pack says when a paging rule (set in Modern's Hotbar Manager) has turned a bar (lib/paging.lua): the
// first rule that holds, in the host's order, the page it shows and the page picked by hand; nothing without one.
TEST_CASE("UI packs (gamepad): a paging rule's page is shown with its reason") {
    constexpr const char* kScript = R"lua(
local function check(ok, what) if not ok then error(what, 2) end end
local paging = { defaultPage = 1, shiftPage = 0, ctrlPage = 0, altPage = 0, combatPage = 3, petPage = 0,
  basePage = 2, effectivePage = 2 }
local asked = 0
local real = hs
hs = { UI = { hotbars = {
  Paging = function(bar) asked = bar return paging end,
  Context = function() return { combat = true } end,
} } }
local P = dofile("lib/paging.lua")
hs = real
check(P.override(4, { combat = false }) == nil, "no rule holds")
check(asked == 4, "the bar asked")
paging.effectivePage = 3
local page, why = P.override(4, { combat = true })
check(page == 3, "the rule's page")
check(why == "Hot bar 4: page 3 in combat (a paging rule, Options > Hot Bars); your page is 2", why)
check(rawequal(why, select(2, P.override(4, { combat = true }))), "the note is kept")
check(select(2, P.override(4)) == why, "the context asked for when not given")
paging.shiftPage, paging.effectivePage = 5, 5
page, why = P.override(4, { shift = true, combat = true })
check(page == 5 and why:find("while Shift is held", 1, true), "Shift comes before combat")
paging.combatPage, paging.shiftPage = 0, 0
check(P.override(4, { shift = true, combat = true }) == nil, "rules that are off never hold")
return "ok"
)lua";
    CHECK(run_gamepad_lib_script(kScript, "ui_pack_gamepad_paging_test") == "ok");
}

// The gamepad bag grids' cell ids (lib/items.lua I.cellId) are the strings they were, made once.
TEST_CASE("UI packs (gamepad): bag grid cell ids are kept") {
    constexpr const char* kScript = R"lua(
local I = dofile("lib/items.lua")
local function check(ok, what) if not ok then error(what, 2) end end
check(I.cellId("sell", 23) == "##sell23_-1", "a bag slot")
check(I.cellId("sell", 25, 3) == "##sell25_3", "a bag's slot")
check(I.cellId("inv", 25, 3) == "##inv25_3", "another grid")
check(rawequal(I.cellId("sell", 25, 3), I.cellId("sell", 25, 3)), "kept")
return "ok"
)lua";
    CHECK(run_gamepad_lib_script(kScript, "ui_pack_gamepad_cellid_test") == "ok");
}

// The gamepad windows keep what is costly to read or lay out (a raid's members, the raid's and the guild's message of
// the day, the /who answer, an item's wrapped description) between frames: a change still shows. The stock windows'
// texts and lists are stood in for from Lua, and every text the theme draws is recorded.
TEST_CASE("UI packs (gamepad): cached window contents follow a change") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad";
    hailstone::test::ScratchDir dir_scratch("ui_pack_gamepad_caches_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "gamepad", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "gamepad");
        s.frames(2);
        lua_State* L = s.lua.state();
        auto run = [&](const char* code) {
            INFO(code);
            REQUIRE(luaL_dostring(L, code) == LUA_OK);
        };
        auto saw = [&](const char* needle) {
            lua_getglobal(L, "saw");
            lua_pushstring(L, needle);
            REQUIRE(lua_pcall(L, 1, 1, 0) == LUA_OK);
            bool found = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            return found;
        };
        run(R"lua(
            seen = {}
            -- (every theme text, T.text, T.draw and T.textIn alike, ends in ui.DrawText(x, y, r, g, b, a, text))
            local DrawText = ui.DrawText
            ui.DrawText = function(...)
              seen[#seen + 1] = select(7, ...)
              return DrawText(...)
            end
            function saw(needle)
              for _, s in ipairs(seen) do
                if type(s) == "string" and s:find(needle, 1, true) then return true end
              end
              return false
            end
            fake = {
              raidMotd = "Raid message one", members = { { "1", "Alpha", "50", "Warrior", "", "Leader" } },
              guildMotd = "Guild message one", desc = "The first description",
              who = 1, players = { { name = "Echo", line = "[50 Warrior] Echo (Human) <Guild> ZONE: qeynos" } },
            }
            local ListInfo, ListRow, WindowText, WhoResults = hs.ListInfo, hs.ListRow, hs.WindowText, hs.WhoResults
            hs.ListInfo = function(win, child, ...)
              if win == "RaidWindow" then
                if child == "RAID_PlayerList" then return #fake.members, 6, -1 end
                return 0, 0, -1
              end
              if win == "GuildManagementWnd" and child == "MemberList" then return 0, 0, -1 end
              return ListInfo(win, child, ...)
            end
            hs.ListRow = function(win, child, row, ...)
              if win == "RaidWindow" then
                return child == "RAID_PlayerList" and fake.members[row + 1] or nil
              end
              return ListRow(win, child, row, ...)
            end
            hs.WindowText = function(win, child, ...)
              if win == "RaidWindow" and child == "MOTDViewer" then return fake.raidMotd end
              if win == "GuildManagementWnd" and child == "MOTDViewer" then return fake.guildMotd end
              if win == "GuildManagementWnd" and child == "GuildName" then return "The Guild" end
              if win == "ItemDisplayWindow" and child == "ItemDescription" then return fake.desc end
              return WindowText(win, child, ...)
            end
            hs.WhoResults = function() return fake.who, fake.players end
            -- (the stock guild and item windows show only in a guild / for an item: shown here on asking)
            fake.shown = {}
            local ReplaceWindow, WindowShown = hs.ReplaceWindow, hs.WindowShown
            hs.ReplaceWindow = function(win, ...)
              local r = ReplaceWindow(win, ...)
              if fake.shown[win] ~= nil then return fake.shown[win] end
              return r
            end
            hs.WindowShown = function(win)
              local r = WindowShown(win)
              if fake.shown[win] ~= nil then return fake.shown[win] end
              return r
            end
        )lua");

        // the raid: its message of the day at once, a new member at once (the row count), a renamed one within 0.25 s
        run("hs.ShowWindow('RaidWindow', true) seen = {}");
        s.frames(2);
        CHECK(saw("MOTD: Raid message one"));
        CHECK(saw("Alpha"));
        run("fake.raidMotd = 'Raid message two' "
            "fake.members[2] = { '2', 'Bravo', '40', 'Cleric', '', '' } seen = {}");
        s.frames(1);
        CHECK(saw("MOTD: Raid message two"));
        CHECK_FALSE(saw("Raid message one"));
        CHECK(saw("Bravo"));
        run("fake.members[2] = { '2', 'Charlie', '40', 'Cleric', '', '' }");
        s.frames(20);
        run("seen = {}");
        s.frames(1);
        CHECK(saw("Charlie"));
        CHECK_FALSE(saw("Bravo"));
        run("hs.ShowWindow('RaidWindow', false)");

        // the guild's message of the day
        run("fake.shown.GuildManagementWnd = true seen = {}");
        s.frames(2);
        CHECK(saw("Guild message one"));
        run("fake.guildMotd = '<b>Guild</b>   message two' seen = {}");
        s.frames(1);
        CHECK(saw("Guild message two"));
        CHECK_FALSE(saw("Guild message one"));
        run("fake.shown.GuildManagementWnd = false");

        // the /who answer: each row's line cut down to what follows the name; another reply within 0.25 s
        run("GPSTATE.whoOpen = true seen = {}");
        s.frames(2);
        CHECK(saw("Echo"));
        CHECK(saw("(Human) <Guild> ZONE: qeynos"));
        run("fake.who = 2 fake.players = { { name = 'Delta', line = '[60 Cleric] Delta (Erudite)' } }");
        s.frames(20);
        run("seen = {}");
        s.frames(1);
        CHECK(saw("Delta"));
        CHECK(saw("(Erudite)"));
        CHECK_FALSE(saw("Echo"));
        run("GPSTATE.whoOpen = false");

        // an item's description, wrapped once while it stays the same
        run("fake.shown.ItemDisplayWindow = true seen = {}");
        s.frames(2);
        CHECK(saw("The first description"));
        run("fake.desc = 'Another description' seen = {}");
        s.frames(1);
        CHECK(saw("Another description"));
        CHECK_FALSE(saw("The first description"));
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (gamepad): Final Result stays reachable and dispatches only an enabled explicit click") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad";
    hailstone::test::ScratchDir scratch("ui_pack_evolving_final_test");
    fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "gamepad", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "gamepad");
        s.frames(2);
        lua_State* L = s.lua.state();
        auto run = [&](const char* code) {
            INFO(code);
            const int result = luaL_dostring(L, code);
            INFO((lua_tostring(L, -1) ? lua_tostring(L, -1) : ""));
            REQUIRE(result == LUA_OK);
            lua_settop(L, 0);
        };
        run(R"lua(
            finalTest = { shown = true, enabled = true, click = false, calls = 0, drawn = 0 }
            local WindowShown, ChildShown = hs.WindowShown, hs.ChildShown
            local WindowText, ChildState, ClickChild = hs.WindowText, hs.ChildState, hs.ClickChild
            hs.WindowShown = function(win, ...)
              if win == "ItemDisplayWindow" then return true end
              return WindowShown(win, ...)
            end
            hs.ChildShown = function(win, child, ...)
              if win == "ItemDisplayWindow" and child == "Hailstone_EvolvingFinalResult" then
                return finalTest.shown
              end
              return ChildShown(win, child, ...)
            end
            hs.ChildState = function(win, child, ...)
              if win == "ItemDisplayWindow" and child == "Hailstone_EvolvingFinalResult" then
                return finalTest.enabled
              end
              return ChildState(win, child, ...)
            end
            hs.WindowText = function(win, child, ...)
              if win == "ItemDisplayWindow" then
                if child == "Hailstone_EvolvingFinalResult" then return "Final Result" end
                if child == "ItemDescription" then return ("A very long item description. "):rep(500) end
              end
              return WindowText(win, child, ...)
            end
            hs.ClickChild = function(win, child, button, ...)
              if win == "ItemDisplayWindow" and child == "Hailstone_EvolvingFinalResult" then
                assert(button == "left")
                finalTest.calls = finalTest.calls + 1
                return true
              end
              return ClickChild(win, child, button, ...)
            end
            local InvisibleButton = ui.InvisibleButton
            ui.InvisibleButton = function(id, w, h, flags, ...)
              if id == "##evolvingfinal" then
                finalTest.drawn = finalTest.drawn + 1
                assert((flags & ui.ButtonFlags.EnableNav) ~= 0, "Final Result must allow pad focus")
                local x, y = ui.GetCursorScreenPos()
                local wx, wy = ui.GetWindowPos()
                local ww, wh = ui.GetWindowSize()
                assert(x >= wx and y >= wy and x + w <= wx + ww and y + h <= wy + wh,
                  "Final Result must remain inside the item window")
                InvisibleButton(id, w, h, flags, ...)
                return finalTest.click
              end
              return InvisibleButton(id, w, h, flags, ...)
            end
        )lua");
        s.frames(2);
        run("assert(finalTest.drawn == 2 and finalTest.calls == 0)");
        run("finalTest.click = true");
        s.frames(1);
        run("assert(finalTest.calls == 1)");
        run("finalTest.enabled = false");
        s.frames(1);
        run("assert(finalTest.calls == 1) finalTest.shown = false finalTest.drawn = 0");
        s.frames(1);
        run("assert(finalTest.calls == 1 and finalTest.drawn == 0)");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// The modern item display reads the window's info lines and stat grid again only when the item changes (or every
// quarter second): another item shows at once, and what it draws is what the window holds.
TEST_CASE("UI packs (modern): an item display draws the shown item's stats, and another item at once") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_item_display_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        auto item = [](std::uint32_t id, const char* name, int str) {
            net::Item it;
            it.id = id;
            it.name = name;
            it.classes = 0xffff;
            it.races = 0xffff;
            it.equip_slots = 1u << 13;
            it.damage = 4;
            it.delay = 29;
            it.astr = static_cast<std::int8_t>(str);
            it.ac = str * 2;
            return it;
        };
        std::vector<net::Item> displays{item(1001, "Test Sword", 3)};
        std::vector<std::uint64_t> ids{1};
        s.host.item_displays = &displays;
        s.host.item_display_ids = &ids;
        lua_State* L = s.lua.state();
        // Every string drawn (DrawText, TextColored); then: is each stat value the window holds among them?
        REQUIRE(luaL_dostring(L, R"(
            test_seen = {}
            local dt, tc = ui.DrawText, ui.TextColored
            ui.DrawText = function(...) local a = { ... } test_seen[tostring(a[#a])] = true return dt(...) end
            ui.TextColored = function(...) local a = { ... } test_seen[tostring(a[5])] = true return tc(...) end
            function test_check()
              local n, missing = 0, {}
              for c = 1, 3 do
                for r = 1, 26 do
                  local st = hs.WindowText("ItemDisplayWindow", "IDW_Row" .. r .. "Col" .. c .. "Stat") or ""
                  local v = (hs.WindowText("ItemDisplayWindow", "IDW_Row" .. r .. "Col" .. c .. "Value") or "")
                    :match("^%s*(.-)%s*$")
                  if hs.ChildShown("ItemDisplayWindow", "IDW_Row" .. r .. "Col" .. c .. "Stat") ~= false
                      and st:match("%S") and v ~= "" then
                    n = n + 1
                    if not test_seen[v] then missing[#missing + 1] = v end
                  end
                end
              end
              return n, table.concat(missing, ",")
            end)") == LUA_OK);
        auto check = [&](const char* name) {
            REQUIRE(luaL_dostring(L, "test_seen = {}") == LUA_OK);
            s.frames(1);
            REQUIRE(luaL_dostring(L, "return test_check()") == LUA_OK);
            CHECK(lua_tointeger(L, -2) > 0);
            CHECK(std::string(lua_tostring(L, -1)) == "");
            lua_settop(L, 0);
            REQUIRE(luaL_dostring(L, (std::string("return test_seen['") + name + "'] == true").c_str()) == LUA_OK);
            CHECK(lua_toboolean(L, -1));
            lua_settop(L, 0);
        };
        s.frames(2);
        check("Test Sword");
        // another item in the same window: drawn the next frame
        displays[0] = item(1002, "Other Blade", 7);
        check("Other Blade");
        // one of the same name with other stats: drawn within the quarter second the parse is kept
        displays[0] = item(1003, "Other Blade", 11);
        s.frames(20);
        check("Other Blade");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Modern inventory can reuse a paint record while public slot snapshots stay independent") {
    test::ScratchDir scratch("ui_pack_inventory_records");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "modern");
    lua_State* L = s.lua.state();
    auto run = [&](const char* code) {
        const int rc = luaL_dostring(L, code);
        REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    };
    auto& inventory = net::GameConnectionTestAccess::inventory(s.conn);
    const auto slot = net::ItemSlot::possessions(23);
    net::Item item;
    item.id = 1001;
    item.name = "An unusually long inventory item name for a stable paint";
    item.slot = slot;
    item.icon = 592;
    item.ornament_icon = 772;
    item.serial = "0000000000000042";
    item.aug_sockets[5] = {20, 1, 0};
    net::Item ornament;
    ornament.id = 1002;
    ornament.name = "Sword Ornament";
    item.contents.push_back({5, std::move(ornament)});
    item.effects[net::kEffectClick].effect = 123;
    item.effects[net::kEffectClick].extra[2] = 900;
    item.effects[net::kEffectClick].extra[3] = 14;
    s.conn.receive_zone_packet_for_test(net::encode_char_inventory({item}));
    REQUIRE(inventory.at(slot));
    CHECK(inventory.at(slot)->icon == 592);
    run(R"lua(
        local get = hs.UI.inventory.Item
        storage = { mine = 15, cooldown = 0.2, cooldownLeftMs = 50 }
        local fresh = get(23)
        assert(fresh.icon == 772)
        assert(get(23, nil, storage) == storage and storage.mine == 15)
        for k,v in pairs(fresh) do assert(storage[k] == v, k) end
        for k,v in pairs(storage) do assert(k == "mine" or fresh[k] == v, k) end
        local protected = setmetatable({}, {__metatable = false, __newindex = function() error("callback") end})
        assert(get(23, nil, protected).id == fresh.id and next(protected) == nil)
        assert(get(23, nil, false).id == fresh.id and fresh ~= get(23))
        function repeatedReads()
          for i = 1, 60 do assert(get(23, nil, storage) == storage) end
        end

        local items = dofile("lib/items.lua")
        items.Slot = function(id, x, y, w, scale, item) painted = item end
        function draw() return items.DrawInvSlot(23, nil, 0, 0, 32, 1) end
        function publicSlot() return items.InvSlot(23, nil, 0, 0, 32, 1) end
        first = publicSlot()
        assert(first == painted and first ~= publicSlot())
        assert(select("#", draw()) == 0)
        drawRecord = painted
        assert(drawRecord ~= first and drawRecord.id == first.id)
        draw()
        assert(painted == drawRecord and painted.icon == 772)
        local decorated = {id=777, name="hook result"}
        hs.UI.inventory.Item = function() return decorated end
        draw()
        assert(painted == decorated)
        hs.UI.inventory.Item = get
        draw()
        assert(painted == drawRecord and decorated.id == 777)
        hs.UI.inventory.Item = function(...)
          assert(select("#", ...) == 2)
          return decorated
        end
        local preloaded = dofile("lib/items.lua")
        preloaded.Slot = function(_, _, _, _, _, value) painted = value end
        preloaded.DrawInvSlot(23, nil, 0, 0, 32, 1)
        assert(painted == decorated)
        hs.UI.inventory.Item = get
        local original = items.InvSlot
        local sawOverride = false
        items.InvSlot = function(...)
          assert(select("#", ...) == 7)
          local fresh = original(...)
          assert(fresh == painted and fresh ~= drawRecord and fresh ~= first)
          sawOverride = true
          return fresh
        end
        draw()
        assert(sawOverride)
        items.InvSlot = original
        items.DrawInvSlot(23, nil, 0, 0, 32, 1, nil, items)
        assert(painted ~= drawRecord and painted ~= first)
        local replayed = false
        local inherited = setmetatable({InvSlot = function(...) replayed = true return original(...) end}, {__index=items})
        inherited.DrawInvSlot(23, nil, 0, 0, 32, 1, nil, inherited)
        assert(replayed and painted ~= drawRecord and painted ~= first)
    )lua");
    lua_getglobal(L, "repeatedReads");
    const auto before = s.lua.allocated_bytes();
    REQUIRE(lua_pcall(L, 0, 0, 0) == LUA_OK);
    CHECK(s.lua.allocated_bytes() - before < 256);

    auto revision = inventory.revision();
    s.conn.set_item_recast_timer(nullptr, 150, 14);
    run(R"lua(
        draw()
        assert(painted == drawRecord and painted.cooldownLeftMs > 0 and painted.cooldown ~= nil)
        heldDuringCooldown = publicSlot()
        assert(first.cooldownLeftMs == nil and heldDuringCooldown.cooldownLeftMs > 0)
    )lua");
    s.conn.reset_all_item_recast_timers();
    CHECK(inventory.revision() == revision);
    run("draw(); assert(painted.cooldown == nil and painted.cooldownLeftMs == nil and heldDuringCooldown.cooldown ~= nil)");
    item.ornament_icon = 0;
    item.contents.clear();
    net::ItemPacket replacement;
    replacement.type = net::kItemPacketTrade;
    replacement.item = item;
    s.conn.receive_zone_packet_for_test(net::encode_item_packet(false, replacement));
    run("draw(); assert(painted == drawRecord and painted.icon == 592 and first.icon == 772)");
    REQUIRE(inventory.take(slot).has_value());
    run(R"lua(
        draw()
        assert(painted == nil and publicSlot() == nil)
        assert(hs.Item(23, nil, storage) == nil and hs.Item(65536, nil, storage) == nil)
        assert(storage.id == 1001 and storage.mine == 15)
    )lua");
    net::Item bag;
    bag.id = 1002;
    bag.name = "Different bag";
    bag.item_class = 1;
    bag.bag_slots = 4;
    REQUIRE(inventory.put(slot, bag));
    run(R"lua(
        draw()
        assert(painted == drawRecord and painted.id == 1002 and painted.bagSlots == 4)
        assert(first.id == 1001 and first.bagSlots == 0 and heldDuringCooldown.id == 1001)
        local latest = publicSlot()
        assert(latest == painted and latest ~= drawRecord and latest.name == "Different bag")
    )lua");
}

TEST_CASE("Modern bag tooltip shows the carried item's remaining recast") {
    test::ScratchDir scratch("ui_pack_item_recast_test");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);

    net::Item clicky;
    clicky.id = 1002;
    clicky.name = "Test Clicky";
    clicky.effects[net::kEffectClick].effect = 123;
    clicky.effects[net::kEffectClick].extra[2] = 900;
    clicky.effects[net::kEffectClick].extra[3] = 14;
    net::Item bag;
    bag.id = 1001;
    bag.name = "Test Bag";
    bag.slot = net::ItemSlot::possessions(net::kSlotGeneral1);
    bag.item_class = 1;
    bag.bag_slots = 4;
    bag.contents.push_back({0, clicky});
    auto config = test::MockConfig::standard();
    config.characters[0].inventory.push_back(std::move(bag));
    test::Rig rig(std::move(config));
    REQUIRE(rig.to_zone());

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session s(dir, "modern");
        s.host.conn = &rig.conn;
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, R"(
            assert(hs.ClickSlot(23, nil, "right"))
            assert(hs.BagSlotItem("Pack1", 0).name == "Test Clicky")
            local items = dofile("lib/items.lua")
            local text = ui.Text
            ui.Text = function(t, ...)
              if type(t) == "string" and t:match("^Ready in ") then test_ready = t end
              return text(t, ...)
            end
            ui.window("Bag tooltip test", function()
              test_ready = nil
              items.Tooltip(hs.BagSlotItem("Pack1", 0), "Bag")
            end))") == LUA_OK);
        auto seen = [&](const char* check) {
            REQUIRE(luaL_dostring(L, check) == LUA_OK);
            const bool result = lua_toboolean(L, -1);
            lua_settop(L, 0);
            return result;
        };

        rig.conn.set_item_recast_timer(nullptr, 150, 14);
        s.frames(2);
        CHECK(seen("return test_ready and test_ready:match('^Ready in 2m %d+s$')"));
        CHECK(seen("return hs.BagSlotItem('Pack1', 0).cooldownLeftMs > 0"));
        rig.conn.set_item_recast_timer(nullptr, 40, 14);
        s.frames(2);
        CHECK(seen("return test_ready and test_ready:match('^Ready in %d+s$')"));
        rig.conn.reset_all_item_recast_timers();
        s.frames(2);
        CHECK(seen("return test_ready == nil and hs.BagSlotItem('Pack1', 0).cooldownLeftMs == nil"));
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Gamepad item summary shows the carried item's remaining recast") {
    test::ScratchDir scratch("ui_pack_item_recast_gamepad_test");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
             fs::copy_options::recursive);

    net::Item clicky;
    clicky.id = 1002;
    clicky.name = "Test Clicky";
    clicky.effects[net::kEffectClick].effect = 123;
    clicky.effects[net::kEffectClick].extra[2] = 900;
    clicky.effects[net::kEffectClick].extra[3] = 14;
    net::Item bag;
    bag.id = 1001;
    bag.name = "Test Bag";
    bag.slot = net::ItemSlot::possessions(net::kSlotGeneral1);
    bag.item_class = 1;
    bag.bag_slots = 4;
    bag.contents.push_back({0, clicky});
    auto config = test::MockConfig::standard();
    config.characters[0].inventory.push_back(std::move(bag));
    test::Rig rig(std::move(config));
    REQUIRE(rig.to_zone());

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session s(dir, "gamepad");
        s.host.conn = &rig.conn;
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, R"(
            test_items = dofile("lib/items.lua")
            function test_ready()
              local item = hs.Item(23, 0)
              assert(item and item.name == "Test Clicky")
              local line
              for _, f in ipairs(test_items.facts(item)) do
                if f[1]:match("^Ready in ") then line = f[1] end
              end
              return line or "none"
            end)") == LUA_OK);
        auto ready = [&] {
            REQUIRE(luaL_dostring(L, "return test_ready()") == LUA_OK);
            std::string out = lua_tostring(L, -1);
            lua_settop(L, 0);
            return out;
        };
        CHECK(ready() == "none");
        rig.conn.set_item_recast_timer(nullptr, 150, 14);
        CHECK(ready().starts_with("Ready in 2m "));
        rig.conn.set_item_recast_timer(nullptr, 40, 14);
        const std::string short_wait = ready();
        CHECK(short_wait.starts_with("Ready in "));
        CHECK(short_wait.find('m') == std::string::npos);
        rig.conn.reset_all_item_recast_timers();
        CHECK(ready() == "none");
    }
    ImGui::DestroyContext(ctx);
}

// Hailstone's item comparison (docs/item-compare.md): a linked item's display says what wearing it would change,
// in both packs, and the Options switch turns it off.
TEST_CASE("UI packs: the item display compares the item with what you wear") {
    for (const char* pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir dir_scratch("ui_pack_item_compare_test");
        fs::path dir = dir_scratch.path();
        fs::create_directories(dir / "game");
        std::ofstream(dir / "game" / "eqstr_us.txt") << "3029 (Combat)\n3036 Effect: %1 %2\n";
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            if (pack == std::string_view("gamepad")) s.lua.set_entry_scripts({"itemdisplay.lua"});
            namespace mech = game::mechanics;
            mech::GameTables tables;
            tables.class_levels.parse("60^1^400^0^300^3^6^0.9^0^1.25\n");
            tables.skill_caps.parse("1^15^60^210^0\n");
            mech::CharacterSheet sheet;
            sheet.level = sheet.highest_level = 60;
            sheet.base_str = sheet.base_sta = sheet.base_cha = sheet.base_dex = sheet.base_int = sheet.base_agi =
                sheet.base_wis = 75;
            sheet.buffs.resize(mech::kPlayerBuffSlots);
            net::Item old_helm;
            old_helm.name = "Old Helm";
            old_helm.classes = old_helm.races = 0xffff;
            old_helm.equip_slots = 1u << 2;
            old_helm.hp = 10;
            sheet.possessions[2] = old_helm;
            mech::Character ch(sheet, tables, [](std::int32_t) -> const game::SpellData* { return nullptr; });
            ch.process_all_stats();
            s.host.character = &ch;
            int compare_option = 1;
            std::optional<int> item_id_option;
            s.host.find_option = [&](std::string_view o) -> std::optional<int> {
                if (o == "item_show_id") return item_id_option;
                return o == "item_compare" ? compare_option : 1;
            };

            net::Item helm = old_helm;
            helm.id = 1001;
            helm.name = "Iron Helm";
            helm.hp = 60;
            helm.effects[net::kEffectProc].effect = -1;
            helm.effects[net::kEffectProc].name = "Frost & Fire";
            std::vector<net::Item> displays{helm};
            std::vector<std::uint64_t> ids{1};
            s.host.item_displays = &displays;
            s.host.item_display_ids = &ids;
            lua_State* L = s.lua.state();
            REQUIRE(luaL_dostring(L, R"(
                test_seen = {}
                local dt, tc, tw = ui.DrawText, ui.TextColored, ui.TextWrapped
                ui.DrawText = function(...) local a = { ... } test_seen[tostring(a[#a])] = true return dt(...) end
                ui.TextColored = function(...) local a = { ... } test_seen[tostring(a[5])] = true return tc(...) end
                ui.TextWrapped = function(t, ...) test_seen[tostring(t)] = true return tw(t, ...) end)") ==
                    LUA_OK);
            auto seen = [&](const std::string& text) {
                REQUIRE(luaL_dostring(L, ("return test_seen['" + text + "'] == true").c_str()) == LUA_OK);
                bool b = lua_toboolean(L, -1);
                lua_settop(L, 0);
                return b;
            };
            // With the teal "Effect:" label (Spell Slot Details) a pack may draw the line in runs: the label, then
            // the words.
            auto seen_label_line = [&](const std::string& label, const std::string& last_word, const std::string& whole) {
                return seen(whole) || (seen(label) && seen(last_word));
            };
            s.frames(3);
            // The HP change for you beside the item's HP in the stat grid, not as a line of its own below it.
            const std::string heading = pack == std::string("modern") ? "vs your Old Helm (Head)"
                                                                      : "Compared with your Old Helm (Head)";
            CHECK(seen(heading));
            CHECK(seen("Upgrade"));
            CHECK(seen("60"));
            CHECK(seen("+50"));
            CHECK(seen("Gains Proc: Frost & Fire"));
            CHECK(seen_label_line("Effect:", "(Combat)", "Effect: Frost & Fire (Combat)"));
            CHECK(seen("Item ID: 1001"));
            CHECK_FALSE(seen("+50 HP"));
            CHECK_FALSE(seen("+50 HP (" + std::to_string(ch.max_hp(true)) + " to " + std::to_string(ch.max_hp(true) + 50) + ")"));
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);

            if (pack == std::string("modern")) {
                // The tooltip: the verdict under the name, the HP change beside the item's HP, the rest as "+n NAME".
                REQUIRE(luaL_dostring(L, R"(
                    test_seen = {}
                    local items = dofile("lib/items.lua")
                    local c = { usable = true, whyNot = "", notes = {}, slots = { { slot = 2, slotName = "Head",
                      current = { "Old Helm" }, verdict = "upgrade", score = 60, gained = {}, lost = {},
                      changes = { { key = "hp", name = "HP", before = 100, after = 150, delta = 50, weight = 1 },
                                  { key = "str", name = "STR", before = 80, after = 85, delta = 5, weight = 0.5 } } } } }
                    local dt, tx, td = ui.DrawText, ui.Text, ui.TextDisabled
                    ui.Text = function(t, ...) test_seen[tostring(t)] = true return tx(t, ...) end
                    ui.TextDisabled = function(t, ...) test_seen[tostring(t)] = true return td(t, ...) end
                    ui.window("Compare tooltip test", function()
                      items.Tooltip({ name = "Iron Helm", hp = 60, weight = 3 }, "Head", c)
                    end))") == LUA_OK);
                s.frames(2);
                CHECK(seen("Upgrade"));
                CHECK(seen("HP 60"));
                CHECK(seen("+50"));
                CHECK(seen("+5 STR"));
                CHECK_FALSE(seen("+50 HP"));
                CHECK(seen("vs your Old Helm (Head)"));
                CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
                REQUIRE(luaL_dostring(L, "ui.window('Compare tooltip test', function() end)") == LUA_OK);
            }

            compare_option = 0;
            REQUIRE(luaL_dostring(L, "test_seen = {}") == LUA_OK);
            s.frames(2);
            CHECK_FALSE(seen(heading));
            CHECK_FALSE(seen("+50"));
            CHECK_FALSE(seen("Gains Proc: Frost & Fire"));
            CHECK(seen_label_line("Effect:", "(Combat)", "Effect: Frost & Fire (Combat)"));

            item_id_option = 0;
            REQUIRE(luaL_dostring(L, "test_seen = {}") == LUA_OK);
            s.frames(1);
            CHECK_FALSE(seen("Item ID: 1001"));
            CHECK(seen_label_line("Effect:", "(Combat)", "Effect: Frost & Fire (Combat)"));

            item_id_option = 1;
            REQUIRE(luaL_dostring(L, "test_seen = {}") == LUA_OK);
            s.frames(1);
            CHECK(seen("Item ID: 1001"));

            if (pack == std::string_view("gamepad")) {
                auto& long_item = displays.front();
                ++long_item.id;
                for (int i = 0; i < 420; ++i) long_item.effects[net::kEffectProc].name += " Frost and fire";
                s.frames(3);
                auto* details = ImGui::FindWindowByName("Item Details");
                REQUIRE(details);
                REQUIRE(details->DC.ChildWindows.Size == 1);
                const auto* content = details->DC.ChildWindows.front();
                REQUIRE(content->ScrollMax.y > 0.0f);
                ImGui::FocusWindow(details);
                ImGui::GetIO().AddMousePosEvent(content->Pos.x + content->Size.x / 2,
                                               content->Pos.y + content->Size.y / 2);
                s.frames(2);
                const auto* hovered = ImGui::GetCurrentContext()->HoveredWindow;
                INFO((hovered ? hovered->Name : "No hovered window"));
                REQUIRE(hovered == content);
                ImGui::GetIO().AddMouseWheelEvent(0.0f, -100.0f);
                s.frames(2);
                CHECK(content->Scroll.y == content->ScrollMax.y);
            }
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: socketed augment options open from the item display") {
    for (const std::string pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        const bool gamepad = pack == "gamepad";
        test::ScratchDir scratch("ui_pack_augment_socket");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        std::ofstream(dir / "game" / "eqstr_us.txt") << "EQST0002\n3355 Slot %1 (%2): %3\n"
                                                   << "5470 Remove\n5471 Destroy\n6699 empty\n";
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack,
                 fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad | ImGuiBackendFlags_RendererHasTextures;
        Session s(dir, pack);
        s.lua.set_entry_scripts({"itemdisplay.lua", "menus.lua"});
        using Access = net::GameConnectionTestAccess;
        Access::state(s.conn) = net::ConnectionState::InZone;
        Access::profile(s.conn).emplace();

        net::Item armor;
        armor.id = 1001;
        armor.name = "Test Breastplate";
        armor.slot = net::ItemSlot::possessions(net::kSlotChest);
        armor.instance_id = 2001;
        armor.aug_sockets[0] = {1, 1, 0};
        armor.aug_sockets[1] = {2, 1, 0};
        net::Item augment;
        augment.id = 1002;
        augment.name = "TestAugment";
        augment.aug_distiller = 1003;
        armor.contents.push_back({0, augment});
        REQUIRE(Access::inventory(s.conn).put(armor.slot, armor));
        std::vector<net::Item> displays{armor};
        std::vector<std::uint64_t> ids{1};
        s.host.item_displays = &displays;
        s.host.item_display_ids = &ids;

        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, R"lua(
            socketTargets = {}
            local function capture(key)
              local x0, y0, x1, y1 = ui.GetItemRect()
              socketTargets[key] = {ui.GetItemID(), (x0 + x1) / 2, (y0 + y1) / 2}
            end
            local invisible, colored = ui.InvisibleButton, ui.TextColored
            ui.InvisibleButton = function(id, ...)
              local clicked = invisible(id, ...)
              if id == "##sockIDW_Socket_Slot_1_Item" then capture("icon") end
              if id == "##augment-IDW_Socket_Slot_1_Item" then capture("row") end
              if id == "##augment-IDW_Socket_Slot_2_Item" then emptySocketButton = true end
              return clicked
            end
            ui.TextColored = function(r, g, b, a, text)
              colored(r, g, b, a, text)
              if text == "TestAugment" then capture("name") end
            end
        )lua") == LUA_OK);
        s.frames(30);
        REQUIRE(luaL_dostring(L, "assert(not emptySocketButton)") == LUA_OK);
        const auto target = [&](const std::string& name) {
            INFO(name);
            REQUIRE(luaL_dostring(L, ("return table.unpack(assert(socketTargets." + name + "))").c_str()) == LUA_OK);
            const auto id = static_cast<ImGuiID>(lua_tointeger(L, -3));
            const auto x = static_cast<float>(lua_tonumber(L, -2));
            const auto y = static_cast<float>(lua_tonumber(L, -1));
            lua_settop(L, 0);
            return std::tuple{id, x, y};
        };
        const auto check_menu = [&] {
            REQUIRE(s.host.menus.size() == 1);
            const auto& rows = s.host.menus.front().rows;
            CHECK(std::ranges::any_of(rows, [](const auto& r) { return r.enabled && r.text == "Remove"; }));
            CHECK(std::ranges::any_of(rows, [](const auto& r) { return r.enabled && r.text == "Destroy"; }));
            s.host.menus.clear();
            s.frames(2);
        };
        const auto right_click = [&](float x, float y) {
            CHECK(s.host.menus.empty());
            io.AddMousePosEvent(x, y);
            s.frames(1);
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
            s.frames(1);
            if (!gamepad) {
                // The row owns mouse-down. The generic item-window popup must stay closed through mouse-up.
                CHECK(s.host.menus.empty());
                CHECK(context->OpenPopupStack.Size == 0);
            }
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
            s.frames(2);
            CHECK(context->OpenPopupStack.Size == 0);
            check_menu();
        };
        if (gamepad) {
            const auto [row, x, y] = target("row");
            REQUIRE(row != 0);
            right_click(x, y);
            auto* details = ImGui::FindWindowByName("Item Details");
            REQUIRE(details);
            REQUIRE(details->DC.ChildWindows.Size == 1);
            auto* content = details->DC.ChildWindows.front();
            io.AddMousePosEvent(-100.0f, -100.0f);
            ImGui::FocusWindow(content);
            ImGui::SetFocusID(row, content);
            ImGui::SetNavCursorVisible(true);
            s.frames(20);
            io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
            s.frames(1);
            io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
            s.frames(2);
            check_menu();
        } else {
            const auto [icon, icon_x, icon_y] = target("icon");
            REQUIRE(icon != 0);
            right_click(icon_x, icon_y);
            const auto [name, name_x, name_y] = target("name");
            right_click(name_x, name_y);
        }
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}

TEST_CASE("UI packs: item panels, tooltips and context menus follow their add-on") {
    for (const std::string pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch("ui_pack_item_extensions");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::create_directories(dir / "plug");
        std::ofstream(dir / "plug" / "entry.lua") << "loaded=true\n";
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack,
                 fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        plugin::UiBridge bridge;
        REQUIRE(bridge.set_contribution({"gear", "info", "ItemDisplayWindow", "panel", "Panel", "", ""}));
        REQUIRE(bridge.set_contribution({"gear", "note", "ItemDisplayWindow", "tooltip", "Note", "", ""}));
        REQUIRE(bridge.set_contribution({"gear", "more", "ItemDisplayWindow", "context", "Menu", "Details", "/gear"}));
        bool enabled = true;
        std::vector<std::pair<std::string, std::string>> actions;
        std::vector<net::Item> items(1);
        items[0].id = 101;
        items[0].name = "Test Helm";
        std::vector<std::uint64_t> ids{1};
        Session s(dir, pack);
        s.host.item_displays = &items;
        s.host.item_display_ids = &ids;
        s.host.plugin_ui = &bridge;
        s.host.plugin_caps = [&](std::string_view owner) {
            return enabled && owner == "plugin:gear" ? plugin::kCapUi | plugin::kCapExtend | plugin::kCapRead : 0u;
        };
        s.host.submit_chat = [&](const std::string& line) { actions.emplace_back(plugin::caller_name(), line); };
        s.lua.set_caller_scope([&](std::string_view tag) -> std::shared_ptr<void> {
            return std::make_shared<plugin::CallerScope>(s.host.plugin_caps(tag), tag);
        });
        s.lua.set_entry_scripts({"itemdisplay.lua"});
        s.lua.set_folders({{"plugin:gear", dir / "plug"}});
        s.frames(2);
        REQUIRE(s.lua.run_for_test("plugin:gear", R"lua(
            local E = hs.UI.extensions
            for _, slot in ipairs({"panel", "context", "tooltip"}) do
              assert(E.RegisterSection("ItemDisplayWindow", slot, "after", "check",
                function(window, section, placement, context)
                  assert(window == "ItemDisplayWindow" and section == slot and placement == "after")
                  assert(context.display == window and context.name == "Test Helm")
                  drawn[section] = context.id
                end))
            end
            drawn = {}
            return true
        )lua") == "true");
        auto* L = s.lua.state();
        REQUIRE(luaL_dostring(L, R"lua(
            targets, seen = {}, {}
            local button, text = ui.Button, ui.TextWrapped
            ui.Button = function(label,...)
              local result = button(label,...)
              local key = label:match("^(.-)##")
              if key then
                local x0, y0, x1, y1 = ui.GetItemRect()
                targets[key] = {(x0+x1)/2, (y0+y1)/2}
              end
              return result
            end
            ui.TextWrapped = function(t,...)
              seen[t] = true
              return text(t,...)
            end
        )lua") == LUA_OK);
        s.frames(3);
        CHECK(s.lua.run_for_test("plugin:gear", "return drawn.panel") == "101");
        CHECK(s.lua.run_for_test("", "return seen['gear · Panel']") == "true");
        const auto point = captured_control_center(s, "Item add-ons");
        io.AddMousePosEvent(point.x, point.y);
        s.frames(2);
        CHECK(s.lua.run_for_test("plugin:gear", "return drawn.tooltip") == "101");
        CHECK(s.lua.run_for_test("", "return seen['gear · Note']") == "true");
        click_captured_control(s, "Item add-ons");
        CHECK(s.lua.run_for_test("plugin:gear", "return drawn.context") == "101");
        CHECK(s.lua.run_for_test("", "return seen['gear · Menu']") == "true");
        CHECK(actions.empty());
        click_captured_control(s, "Details");
        CHECK(actions == std::vector<std::pair<std::string, std::string>>{{"plugin:gear", "/gear"}});
        ++items[0].id;
        s.frames(2);
        CHECK(s.lua.run_for_test("plugin:gear", "return drawn.panel") == "102");
        enabled = false;
        REQUIRE(luaL_dostring(L, "targets, seen = {}, {}") == LUA_OK);
        s.frames(2);
        CHECK(s.lua.run_for_test("", "return not seen['gear · Panel'] and not targets['Item add-ons']") == "true");
    }
}
