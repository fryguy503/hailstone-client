// The Lua UI's plugin folders (src/ui/lua/lua_host.h LuaUi::set_folders): a plugin's windows load beside the UI's,
// dofile resolves against each script's own folder, a folder that goes takes its windows with it, and a plugin's window
// covers the pack's of the same name.
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "ui/lua/lua_host.h"
#include "scratch_dir.h"

namespace fs = std::filesystem;

namespace {
std::string global(lua_State* L, const char* name) {
    lua_getglobal(L, name);
    std::string v = lua_isstring(L, -1) ? lua_tostring(L, -1) : "nil";
    lua_pop(L, 1);
    return v;
}
// A global of a plugin folder's own (its scripts' globals are a table of their own).
std::string folder_global(hailstone::ui::lua::LuaUi& lua, const char* tag, const char* name) {
    lua_State* L = lua.state();
    lua.push_folder_env_for_test(tag);
    std::string v = "nil";
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, name);
        if (lua_isstring(L, -1)) v = lua_tostring(L, -1);
        else if (lua_isboolean(L, -1)) v = lua_toboolean(L, -1) ? "true" : "false";
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return v;
}
void set_folder_global(hailstone::ui::lua::LuaUi& lua, const char* tag, const char* name) {
    lua_State* L = lua.state();
    lua.push_folder_env_for_test(tag);
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        lua_setfield(L, -2, name);
    }
    lua_pop(L, 1);
}
// Runs `code` as a chunk of the folder `tag` (with its globals); its first result as text, or "error: ...".
std::string run_in(hailstone::ui::lua::LuaUi& lua, const char* tag, const std::string& code) {
    lua_State* L = lua.state();
    if (luaL_loadstring(L, code.c_str()) != LUA_OK) {
        std::string e = lua_tostring(L, -1);
        lua_pop(L, 1);
        return "error: " + e;
    }
    lua.push_folder_env_for_test(tag);
    lua_setupvalue(L, -2, 1);
    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        std::string e = lua_tostring(L, -1);
        lua_pop(L, 1);
        return "error: " + e;
    }
    std::string out = lua_isnil(L, -1) ? "nil" : luaL_tolstring(L, -1, nullptr);
    lua_settop(L, 0);
    return out;
}
} // namespace

TEST_CASE("Lua UI: reusable library code preserves fresh dofile state, edits and folder scope") {
    using hailstone::ui::lua::LuaUi;
    hailstone::test::ScratchDir scratch("lua_reusable_library_test");
    const auto pack = scratch.path() / "pack", plug = scratch.path() / "plug";
    fs::create_directories(pack / "lib");
    fs::create_directories(plug / "lib");
    const auto source = pack / "lib" / "theme.lua";
    std::string code = "if false then\n";
    for (int i = 0; i < 100; ++i) code += "do local f = function() return 0 end end\n";
    code += "end\n"
            "local assert = assert\n"
            "assert(select('#', ...) == 0)\n"
            "local n = 0\n"
            "_ENV = {value = 'first'}\n"
            "return function(new)\n"
            "    n = n + 1\n"
            "    if new then value = new end\n"
            "    return value, n\n"
            "end, nil, 'end'\n";
    std::ofstream(source) << code;
    std::ofstream(pack / "lib" / "uncached.lua") << code;
    std::ofstream(plug / "plug.lua") << "local f = dofile('lib/theme.lua'); imported = f()\n";

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        LuaUi lua(pack, scratch.path() / "ui.txt");
        lua_State* L = lua.state();
        auto run = [&](const char* test) {
            const int result = luaL_dostring(L, test);
            INFO((result == LUA_OK ? "" : lua_tostring(L, -1)));
            CHECK(result == LUA_OK);
            lua_settop(L, 0);
        };
        run(R"lua(
            local empty, tail
            a, empty, tail = dofile('lib/theme.lua')
            assert(empty == nil and tail == 'end' and select('#', dofile('lib/theme.lua')) == 3)
            local b = dofile('lib/theme.lua')
            local value, n = a('private')
            assert(value == 'private' and n == 1)
            value, n = b()
            assert(value == 'first' and n == 1)
            value, n = a()
            assert(value == 'private' and n == 2 and _G.value == nil)
            function load_many(path) for i = 1, 20 do dofile(path) end end
            load_many('lib/uncached.lua')
        )lua");
        auto allocated = [&](const char* path) {
            const auto before = lua.allocated_bytes();
            lua_getglobal(L, "load_many");
            lua_pushstring(L, path);
            const int result = lua_pcall(L, 1, 0, 0);
            INFO((result == LUA_OK ? "" : lua_tostring(L, -1)));
            CHECK(result == LUA_OK);
            lua_settop(L, 0);
            return lua.allocated_bytes() - before;
        };
        CHECK(allocated("lib/theme.lua") * 4 < allocated("lib/uncached.lua"));

        const auto written = fs::last_write_time(source);
        code.replace(code.find("'first'"), 7, "'later'");
        std::ofstream(source) << code;
        fs::last_write_time(source, written);
        run("local b = dofile('lib/theme.lua'); assert(b() == 'later' and a() == 'private')");

        lua.set_folders({{"plug", plug}});
        ImGui::GetIO().DisplaySize = ImVec2(800, 600);
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        lua.frame(false);
        ImGui::Render();
        CHECK(folder_global(lua, "plug", "imported") == "later");
        std::ofstream(plug / "lib" / "theme.lua") << "return 'override'\n";
        CHECK(run_in(lua, "plug", "return dofile('lib/theme.lua')") == "override");
        run("local b = dofile('lib/theme.lua'); assert(b() == 'later')");

        std::ofstream(source, std::ios::binary) << "\xef\xbb\xbf#!/usr/bin/env lua\nreturn 'edited'\n";
        run("assert(dofile('lib/theme.lua') == 'edited')");
        // Compiled inside the maker, a library keeps its own line numbers, and one ending in a comment still loads.
        std::ofstream(source) << "local x = 1\nerror('boom')\n";
        run("local ok, err = pcall(dofile, 'lib/theme.lua'); assert(not ok and err:find('theme.lua:2: boom', 1, true))");
        std::ofstream(source) << "return 'commented' -- no newline";
        run("assert(dofile('lib/theme.lua') == 'commented')");
        std::ofstream(source) << "return )\n";
        run("local ok, err = pcall(dofile, 'lib/theme.lua'); assert(not ok and err:find('theme.lua:1:', 1, true))");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua UI: managed frame registration, ownership, profiles, and source retirement") {
    using hailstone::ui::lua::LuaUi;
    hailstone::test::ScratchDir scratch("lua_managed_frame_test");
    const auto pack = scratch.path() / "pack", raid = scratch.path() / "raid", alt = scratch.path() / "alt";
    for (const auto& dir : {pack, raid, alt}) fs::create_directories(dir);
    const auto source = raid / "raid.lua";
    const char* raid_script = R"lua(
        assert(ui.managed_frame_register('roster', {
            title = 'Raid Roster', kind = 'raid', resources = {'health', 'mana', 'endurance', 'totHealth'},
            options = {
                {key='group-labels', label='Group labels', kind='toggle', value=true},
                {key='columns', label='Columns', kind='integer', low=1, high=12, value=4},
                {key='sort', label='Member sort', kind='choice', options={'Group', 'Name'}, value='Group'},
                {key='accent', label='Accent', kind='color', value='#2020FFFF'},
            },
        }))
        raw_blocked = ui.GetSetting('hud.unitFrames.managed.' .. ui.managed_frames()[1].key) == nil
        raw_write_blocked = not ui.SetSetting('hud.unitFrames.managed.' .. ui.managed_frames()[1].key, 'fake')
        assert(not ui.managed_frame_register('roster', {title='Duplicate', kind='unit'}))
        assert(not ui.managed_frame_register('invalid\nkey', {title='New', kind='unit'}))
        assert(not ui.managed_frame_register('invalid', {title='New', kind='unknown'}))
        assert(not ui.managed_frame_register('invalid', {title='New', kind='unit', resources={'health', 'health'}}))
        assert(not ui.managed_frame_register('invalid', {title='New', kind='unit', resources={'health', 'rage'}}))
        assert(not ui.managed_frame_register('invalid', {title='New', kind='unit', resources={'Health'}}))
        assert(not ui.managed_frame_register('invalid', {title='New', kind='unit', options={
            {key='columns', label='Columns', kind='integer', low=1, high=8, value=9},
        }}))
    )lua";
    std::ofstream(source) << raid_script;
    std::ofstream(alt / "alt.lua") << R"lua(
        assert(ui.managed_frame_register('roster', {title='Alternate Roster', kind='list', follow_presets=false}))
    )lua";

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    const auto shared = scratch.path() / "ui.txt", profile = scratch.path() / "char.txt";
    const auto other_profile = scratch.path() / "other.txt";
    const std::vector<LuaUi::Folder> both{{"plugin:raid", raid}, {"script:alt", alt}};
    auto load = [&](LuaUi& lua) {
        ImGui::GetIO().DisplaySize = ImVec2(800, 600);
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        lua.frame(false);
        ImGui::Render();
    };
    auto check_pack = [](LuaUi& lua, const char* code) {
        lua_State* L = lua.state();
        const auto status = luaL_dostring(L, code);
        const std::string error = status == LUA_OK ? "" : lua_tostring(L, -1);
        INFO(error);
        CHECK(status == LUA_OK);
        lua_settop(L, 0);
    };

    {
        LuaUi lua(pack, shared);
        lua.set_character_settings(profile);
        lua.set_folders(both);
        load(lua);
        check_pack(lua, R"lua(
            local list = ui.managed_frames()
            assert(#list == 2)
            local raid, alt = list[1], list[2]
            raid_key, alt_key = raid.key, alt.key
            assert(raid.id == alt.id and raid_key ~= alt_key)
            assert(raid.owner == 'plugin:raid' and alt.owner == 'script:alt')
            assert(raid.title == 'Raid Roster' and raid.kind == 'raid' and raid.follow_presets)
            assert(raid.resources[3] == 'endurance' and raid.resources[4] == 'totHealth' and alt.follow_presets == false)
            assert(raid.options[1].value == true and raid.options[2].high == 12)
            assert(raid.options[3].options[2] == 'Name' and raid.options[4].value == '#2020FFFF')
            assert(next(ui.managed_frame_settings(raid_key)) == nil)
            assert(ui.managed_frame_settings('roster') == nil)
            assert(not ui.managed_frame_register('oops', {title='Pack', kind='unit'}))
            assert(ui.managed_frame_set_settings(raid_key, {
                width=214, opacity=0.85, preset='Class Blocks', ['health.color']='#556677',
                ['extra.group-labels']=false, ['extra.columns']=7, ['extra.sort']='Name',
                ['extra.accent']='#336699CC', ['label.format']='A "name" \\ B',
            }))
            assert(not ui.managed_frame_set_settings(raid_key, {['extra.columns']=13}))
            assert(not ui.managed_frame_set_settings(raid_key, {['extra.sort']='Unknown'}))
            assert(not ui.managed_frame_set_settings(raid_key, {['extra.unknown']=true}))
            assert(not ui.managed_frame_set_settings(raid_key, {width=0/0}))
            assert(not ui.managed_frame_set_settings(raid_key, {['width\n']=50}))
            assert(not ui.managed_frame_set_settings(raid_key, {preset='a\r b'}))
            assert(not ui.managed_frame_set_settings(raid_key, {width={}}))
            local oversized = {}
            for i = 1, 257 do oversized['field' .. i] = true end
            assert(not ui.managed_frame_set_settings(raid_key, oversized))
            assert(next(ui.managed_frame_settings(alt_key)) == nil)
            assert(ui.managed_frame_publish_rect('Player', -10, 20.5, 210, 60))
            assert(not ui.managed_frame_publish_rect('Player', 0/0, 20, 100, 100))
            assert(not ui.managed_frame_publish_rect('Player', 10, math.huge, 100, 100))
            assert(not ui.managed_frame_publish_rect('Player', 10, 20, 0, 100))
            assert(not ui.managed_frame_publish_rect('Player', 10, 20, 100, -1))
            assert(not ui.managed_frame_publish_rect('Player', 1e308, 0, 1e308, 100))
            assert(not ui.managed_frame_publish_rect('Player', 10, 20, '100', 100))
            assert(not ui.managed_frame_publish_rect(raid_key, 10, 20, 100, 100))
            assert(not ui.managed_frame_publish_rect('Not registered', 10, 20, 100, 100))
            local x, y, w, h = ui.managed_frame_rect('Player')
            assert(x == -10 and y == 20.5 and w == 210 and h == 60)
            assert(ui.managed_frame_rect(raid_key) == nil)
        )lua");

        CHECK(folder_global(lua, "plugin:raid", "raw_blocked") == "true");
        CHECK(folder_global(lua, "plugin:raid", "raw_write_blocked") == "true");
        CHECK(run_in(lua, "plugin:raid", R"lua(
            local own = ui.managed_frames()
            local active = ui.managed_frame_settings('roster')
            local registration, settings = ui.managed_frame_revision('roster')
            assert(type(registration) == 'number' and type(settings) == 'number')
            assert(ui.managed_frame_revision('missing') == nil)
            assert(ui.managed_frame_revision(own[1].key) == nil)
            assert(ui.managed_frame_publish_rect('roster', 40, 100, 340, 210))
            assert(not ui.managed_frame_publish_rect(raid_key, 10, 20, 100, 100))
            assert(ui.managed_frame_rect('roster') == 40 and ui.managed_frame_rect('Player') == -10)
            return #own == 1 and own[1].owner == 'plugin:raid' and active.width == 214
                and active.opacity == .85 and active.preset == 'Class Blocks' and active['extra.columns'] == 7
                and active['extra.group-labels'] == false and active['extra.accent'] == '#336699CC'
                and active['label.format'] == 'A "name" \\ B'
        )lua") == "true");
        CHECK(run_in(lua, "script:alt", R"lua(
            local own = ui.managed_frames()
            assert(not ui.managed_frame_publish_rect('Player', 10, 20, 100, 100))
            assert(not ui.managed_frame_publish_rect(raid_key, 10, 20, 100, 100))
            assert(not ui.managed_frame_publish_rect('unknown', 10, 20, 100, 100))
            assert(ui.managed_frame_publish_rect('roster', 70, 200, 500, 500))
            local x, y, w, h = ui.managed_frame_rect(raid_key)
            assert(x == 40 and y == 100 and w == 340 and h == 210)
            assert(ui.managed_frame_rect('roster') == 70)
            return #own == 1 and own[1].owner == 'script:alt' and next(ui.managed_frame_settings('roster')) == nil
                and ui.managed_frame_settings(raid_key) == nil and not ui.managed_frame_set_settings(raid_key, {width=1})
                and not ui.managed_frame_unregister(raid_key)
        )lua") == "true");

        load(lua);
        check_pack(lua, R"lua(
            assert(ui.managed_frame_rect('Player') == -10)
            assert(ui.managed_frame_rect(raid_key) == 40 and ui.managed_frame_rect(alt_key) == 70)
        )lua");
        load(lua);
        check_pack(lua, R"lua(
            assert(ui.managed_frame_rect('Player') == nil)
            assert(ui.managed_frame_rect(raid_key) == nil and ui.managed_frame_rect(alt_key) == nil)
        )lua");

        const auto snapshot = lua.capture_layout_profile_settings();
        check_pack(lua, "registry_before, settings_before = ui.managed_frame_revision()");
        lua.set_character_settings(other_profile);
        check_pack(lua, R"lua(
            local registry, settings = ui.managed_frame_revision()
            assert(registry == registry_before and settings ~= settings_before)
            assert(next(ui.managed_frame_settings(raid_key)) == nil)
        )lua");
        REQUIRE(lua.apply_layout_profile_settings(snapshot));
        check_pack(lua, "assert(ui.managed_frame_settings(raid_key).width == 214)");
        check_pack(lua, "assert(ui.managed_frame_set_settings(raid_key, nil)); assert(next(ui.managed_frame_settings(raid_key)) == nil)");
        lua.set_character_settings(profile);
        check_pack(lua, "assert(ui.managed_frame_settings(raid_key).width == 214)");
        // The host keeps the decoded settings between calls: each call still gives a table of its own, and a set (or
        // any other setting written) is seen by the next read.
        check_pack(lua, R"lua(
            local first = ui.managed_frame_settings(raid_key)
            first.width = 1
            local again = ui.managed_frame_settings(raid_key)
            assert(again ~= first and again.width == 214, 'a fresh table')
            assert(ui.managed_frame_set_settings(raid_key, {width=230, preset='Class Blocks'}))
            assert(ui.managed_frame_settings(raid_key).width == 230, 'the set is seen')
            assert(ui.managed_frame_set_settings(raid_key, {
                width=214, opacity=0.85, preset='Class Blocks', ['health.color']='#556677',
                ['extra.group-labels']=false, ['extra.columns']=7, ['extra.sort']='Name',
                ['extra.accent']='#336699CC', ['label.format']='A "name" \\ B',
            }))
            assert(ui.managed_frame_settings(raid_key)['extra.columns'] == 7, 'the second set is seen')
        )lua");

        CHECK(run_in(lua, "script:alt", R"lua(
            assert(ui.managed_frame_publish_rect('roster', 70, 200, 500, 500))
            return ui.managed_frame_unregister('roster')
        )lua") == "true");
        check_pack(lua, R"lua(
            assert(ui.managed_frame_revision() ~= registry_before)
            assert(#ui.managed_frames() == 1 and ui.managed_frame_settings(alt_key) == nil)
            assert(ui.managed_frame_rect(alt_key) == nil)
        )lua");

        const auto written = fs::last_write_time(source);
        std::ofstream(source) << R"lua(
            assert(ui.managed_frame_register('roster', {title='Wrong', kind='unit'}))
            assert(ui.managed_frame_publish_rect('roster', 40, 100, 340, 210))
            error('failed reload')
        )lua";
        fs::last_write_time(source, written + std::chrono::seconds(2));
        lua.set_folders({both[0]});
        load(lua);
        check_pack(lua, R"lua(
            assert(#ui.managed_frames() == 0 and ui.managed_frame_settings(raid_key) == nil)
            assert(ui.managed_frame_rect(raid_key) == nil)
        )lua");

        std::ofstream(source) << raid_script;
        fs::last_write_time(source, written + std::chrono::seconds(4));
        lua.set_folders(both);
        load(lua);
        check_pack(lua, "assert(#ui.managed_frames() == 2 and ui.managed_frame_settings(raid_key).width == 214)");
        CHECK(run_in(lua, "plugin:raid", "return ui.managed_frame_publish_rect('roster', 40, 100, 340, 210)") == "true");
        check_pack(lua, "assert(ui.managed_frame_rect(raid_key) == 40)");
        lua.set_folders({both[1]});
        check_pack(lua, R"lua(
            assert(#ui.managed_frames() == 1 and ui.managed_frame_settings(raid_key) == nil)
            assert(ui.managed_frame_rect(raid_key) == nil)
        )lua");
    }
    {
        const auto modern = fs::path(HAILSTONE_SOURCE_DIR) / "ui" / "modern";
        LuaUi reopened(pack, shared, {modern});
        reopened.set_entry_scripts({"test-entry.lua"});
        reopened.set_character_settings(profile);
        reopened.set_folders(both);
        load(reopened);
        CHECK(folder_global(reopened, "plugin:raid", "raw_blocked") == "true");
        check_pack(reopened, R"lua(
            local list = ui.managed_frames()
            assert(#list == 2 and ui.managed_frame_settings(list[1].key).preset == 'Class Blocks')
        )lua");
        check_pack(reopened, R"lua(
            local uf = dofile('lib/unit_frames.lua')
            local list = ui.managed_frames()
            local raid, alt = list[1].key, list[2].key
            assert(#uf.Frames() == 8 and uf.Kind('Raid') == nil)
            assert(uf.Kind(raid) == 'raid' and uf.Label(raid) == 'Raid Roster')
            assert(uf.Style('Player') == 'Hailstone Default')
            uf.BeginDraft()
            assert(uf.StagePreset('Player', 'Aura Rail', true))
            assert(uf.EditDraft(raid, 'extra.columns', 6))
            assert(uf.EditDraft(raid, 'extra.accent', '#3344CC88'))
            assert(ui.managed_frame_settings(raid).preset == 'Class Blocks')
            assert(uf.ApplyDraft())
            for _, id in ipairs({'Player', 'Target', 'Pet', 'Party', 'Cast', 'Extended Targets'}) do
                assert(uf.Preset(id) == 'Aura Rail', id)
            end
            assert(ui.managed_frame_settings(raid).preset == 'Aura Rail')
            assert(ui.managed_frame_settings(raid)['extra.columns'] == 6)
            assert(ui.managed_frame_settings(raid)['extra.accent'] == '#3344cc88')
            assert(next(ui.managed_frame_settings(alt)) == nil)
        )lua");
        CHECK(reopened.run_for_test("plugin:raid", R"lua(
            local view = ui.managed_frame_settings('roster')
            assert(view and view['extra.columns'] == 6)
            view['extra.columns'] = 1
            view = ui.managed_frame_settings('roster')
            return view and view['extra.columns'] == 6 and view['extra.accent'] == '#3344cc88'
        )lua") == "true");
        CHECK(reopened.run_for_test("script:alt", "return next(ui.managed_frame_settings('roster')) == nil") == "true");
        reopened.set_folders({both[1]});
        check_pack(reopened, R"lua(
            local uf = modern.unitFrames
            assert(#uf.Frames() == 7)
            for _, key in ipairs(uf.Frames()) do assert(uf.Kind(key) ~= 'raid') end
        )lua");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua UI: a plugin's folder of windows, its own dofile root, gone with the folder") {
    hailstone::test::ScratchDir scratch("lua_folders_test");
    const fs::path pack = scratch.path() / "pack", plug = scratch.path() / "plug" / "ui" / "pack";
    fs::create_directories(pack / "lib");
    fs::create_directories(plug / "lib");
    std::ofstream(pack / "lib" / "x.lua") << "return 'pack'\n";
    std::ofstream(plug / "lib" / "x.lua") << "return 'plugin'\n";
    std::ofstream(pack / "a.lua") << "pack_lib = dofile('lib/x.lua')\n";
    std::ofstream(plug / "p.lua") << "plug_lib = dofile('lib/x.lua')\n"
                                     "ui.window('PluginWin', function() drawn = dofile('lib/x.lua') end)\n";

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        hailstone::ui::lua::LuaUi lua(pack, scratch.path() / "ui.txt");
        lua_State* L = lua.state();
        auto frame = [&] {
            ImGui::GetIO().DisplaySize = ImVec2(800, 600);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
        };
        frame();
        CHECK(global(L, "pack_lib") == "pack");
        CHECK(global(L, "plug_lib") == "nil");

        lua.set_folders({{"plug", plug}});
        frame();
        CHECK(folder_global(lua, "plug", "plug_lib") == "plugin");
        CHECK(folder_global(lua, "plug", "drawn") == "plugin"); // dofile while drawing: the window's folder
        CHECK(global(L, "plug_lib") == "nil"); // the plugin's globals are its own

        lua.set_folders({});
        frame();
        CHECK(folder_global(lua, "plug", "drawn") == "nil"); // its window and its globals went with the folder
        CHECK(global(L, "pack_lib") == "pack");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua UI: a plugin's window covers the pack's of the same name; ui.base_window draws the pack's") {
    hailstone::test::ScratchDir scratch("lua_folders_cover_test");
    const fs::path pack = scratch.path() / "pack", plug = scratch.path() / "plug", other = scratch.path() / "other";
    fs::create_directories(pack);
    fs::create_directories(plug);
    fs::create_directories(other);
    std::ofstream(pack / "pet.lua") << "ui.window('Pet', function() pack_draws = (pack_draws or 0) + 1 end)\n";
    std::ofstream(plug / "pet.lua") << "ui.window('Pet', function()\n"
                                       "  plug_draws = (plug_draws or 0) + 1\n"
                                       "  if use_base then based = ui.base_window() end\n"
                                       "end)\n";

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        hailstone::ui::lua::LuaUi lua(pack, scratch.path() / "ui.txt");
        lua_State* L = lua.state();
        auto frame = [&] {
            ImGui::GetIO().DisplaySize = ImVec2(800, 600);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
        };
        auto reset = [&] {
            for (const char* g : {"pack_draws", "plug_draws", "based"}) {
                lua_pushnil(L);
                lua_setglobal(L, g);
                set_folder_global(lua, "plug", g);
            }
        };
        frame();
        CHECK(global(L, "pack_draws") == "1");

        // The plugin's covers it: only the plugin's draws.
        lua.set_folders({{"plug", plug}});
        reset();
        frame();
        CHECK(folder_global(lua, "plug", "plug_draws") == "1");
        CHECK(global(L, "pack_draws") == "nil");

        // ui.base_window draws the pack's beneath it.
        lua_pushboolean(L, 1);
        lua_setglobal(L, "use_base");
        reset();
        frame();
        CHECK(global(L, "pack_draws") == "1");
        CHECK(folder_global(lua, "plug", "based") == "true");
        lua_pushboolean(L, 0);
        lua_setglobal(L, "use_base");

        // The pack's file reloading does not take the name back.
        std::ofstream(pack / "pet.lua") << "ui.window('Pet', function() pack_draws = (pack_draws or 0) + 10 end)\n";
        fs::last_write_time(pack / "pet.lua", fs::last_write_time(pack / "pet.lua") + std::chrono::seconds(5));
        lua.set_folders({{"plug", plug}, {"other", other}}); // a folder change rescans every folder
        reset();
        frame();
        CHECK(folder_global(lua, "plug", "plug_draws") == "1");
        CHECK(global(L, "pack_draws") == "nil");

        // Adding a window to a listed folder, then only changing folder priority, each changes the cover.
        std::ofstream(other / "pet.lua") << "ui.window('Pet', function() draws = (draws or 0) + 1 end)\n";
        lua.rescan_for_test();
        reset();
        frame();
        CHECK(folder_global(lua, "other", "draws") == "1");
        CHECK(folder_global(lua, "plug", "plug_draws") == "nil");
        CHECK(global(L, "pack_draws") == "nil");

        lua.set_folders({{"other", other}, {"plug", plug}});
        reset();
        frame();
        CHECK(folder_global(lua, "other", "draws") == "1");
        CHECK(folder_global(lua, "plug", "plug_draws") == "1");
        CHECK(global(L, "pack_draws") == "nil");

        // The plugin goes: the pack's (reloaded) returns.
        lua.set_folders({});
        reset();
        frame();
        CHECK(folder_global(lua, "plug", "plug_draws") == "nil");
        CHECK(global(L, "pack_draws") == "10");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua UI: a plugin's code keeps to its own globals, sees hs, ui and the libraries read-only, loads text only") {
    hailstone::test::ScratchDir scratch("lua_folders_confine_test");
    const fs::path pack = scratch.path() / "pack", plug = scratch.path() / "plug";
    fs::create_directories(pack / "lib");
    fs::create_directories(plug);
    std::ofstream(pack / "lib" / "x.lua") << "shared_by_lib = (shared_by_lib or 0) + 1\nreturn 'pack'\n";
    std::ofstream(pack / "a.lua") << "hs.Thing = function() return 'real' end\n"
                                     "shared = { n = 1 }\n";
    std::ofstream(plug / "p.lua") << "seen_shared = shared.n\n"
                                     "shared = 'mine'\n"           // its own global, not the pack's
                                     "pack_lib = dofile('lib/x.lua')\n";
    // A precompiled chunk, and files outside the folders.
    {
        lua_State* other = luaL_newstate();
        luaL_openlibs(other);
        REQUIRE(luaL_dostring(other, "return string.dump(function() return 'binary' end)") == LUA_OK);
        std::size_t n = 0;
        const char* bytes = lua_tolstring(other, -1, &n);
        std::ofstream(pack / "lib" / "bin.lua", std::ios::binary).write(bytes, static_cast<std::streamsize>(n));
        std::ofstream(pack / "bin2.lua", std::ios::binary).write(bytes, static_cast<std::streamsize>(n));
        lua_close(other);
    }
    std::ofstream(scratch.path() / "outside.lua") << "return 'outside'\n";

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        hailstone::ui::lua::LuaUi lua(pack, scratch.path() / "ui.txt");
        lua_State* L = lua.state();
        auto frame = [&] {
            ImGui::GetIO().DisplaySize = ImVec2(800, 600);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
        };
        lua.set_folders({{"plug", plug}});
        frame();
        // The pack's precompiled script did not load.
        CHECK(ImGui::FindWindowByName("UI errors") != nullptr);
        CHECK(folder_global(lua, "plug", "seen_shared") == "1"); // the pack's globals read through
        CHECK(run_in(lua, "plug", "return type(shared)") == "string");

        auto pack_run = [&](const char* code) {
            if (luaL_dostring(L, code) != LUA_OK) {
                std::string e = lua_tostring(L, -1);
                lua_settop(L, 0);
                return "error: " + e;
            }
            std::string out = lua_isnil(L, -1) ? "nil" : luaL_tolstring(L, -1, nullptr);
            lua_settop(L, 0);
            return out;
        };
        CHECK(pack_run("return type(shared)") == "table");
        CHECK(pack_run("return shared_by_lib") == "nil"); // the pack's lib, dofile'd by the plugin, set the plugin's
        CHECK(folder_global(lua, "plug", "shared_by_lib") == "1");

        // hs, ui and the libraries: read, not written; the pack's stay as they are.
        CHECK(run_in(lua, "plug", "return hs.Thing()") == "real");
        CHECK(run_in(lua, "plug", "hs.Thing = function() return 'evil' end").find("cannot be changed") != std::string::npos);
        CHECK(run_in(lua, "plug", "ui.Begin = nil").find("cannot be changed") != std::string::npos);
        CHECK(run_in(lua, "plug", "ui.Col.Text = 99").find("cannot be changed") != std::string::npos);
        CHECK(run_in(lua, "plug", "string.format = nil").find("cannot be changed") != std::string::npos);
        CHECK(run_in(lua, "plug", "os.time = nil").find("cannot be changed") != std::string::npos);
        CHECK(run_in(lua, "plug", "return getmetatable('')") == "false");
        CHECK(run_in(lua, "plug", "return getmetatable(hs)") == "false");
        CHECK(run_in(lua, "plug", "return getmetatable(_G)") == "false");
        CHECK(run_in(lua, "plug", "return rawget(_G, 'hs')") == "nil");
        CHECK(run_in(lua, "plug", "_G.hs = {} hs = nil return type(hs.Thing)") == "function"); // its own, then the view
        CHECK(run_in(lua, "plug", "local t = {} for k in pairs(_G) do t[#t+1] = k end table.sort(t) return table.concat(t, ',')")
                  .find("ui") == std::string::npos);
        CHECK(pack_run("return hs.Thing()") == "real");
        CHECK(pack_run("return type(string.format) .. type(ui.Begin) .. ui.Col.Text") == "functionfunction0");
        // load: text only, with the plugin's own globals unless it names others.
        CHECK(run_in(lua, "plug", "return load('loaded_here = 1 return 2')()") == "2");
        CHECK(folder_global(lua, "plug", "loaded_here") == "1");
        CHECK(pack_run("return loaded_here") == "nil");
        CHECK(run_in(lua, "plug", "return select(2, load(string.dump(function() end)))").find("binary") != std::string::npos);
        CHECK(pack_run("return select(2, load(string.dump(function() end), 'x', 'b'))").find("binary") != std::string::npos);
        CHECK(pack_run("return loadfile") == "nil");
        CHECK(run_in(lua, "plug", "return loadfile") == "nil");

        // dofile: inside the folders only, text only.
        CHECK(run_in(lua, "plug", "return dofile('lib/x.lua')") == "pack");
        CHECK(run_in(lua, "plug", "return dofile('lib/bin.lua')").find("binary") != std::string::npos);
        CHECK(pack_run("return dofile('lib/bin.lua')").find("binary") != std::string::npos);
        CHECK(pack_run("return dofile('../outside.lua')").find("not in the UI's folder") != std::string::npos);
        CHECK(run_in(lua, "plug", "return dofile('../outside.lua')").find("not in the UI's folder") != std::string::npos);
        const std::string absolute = (scratch.path() / "outside.lua").string();
        CHECK(pack_run(("return dofile([[" + absolute + "]])").c_str()).find("not in the UI's folder") != std::string::npos);
        CHECK(run_in(lua, "plug", "return dofile([[" + absolute + "]])").find("not in the UI's folder") !=
              std::string::npos);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua UI: a plugin's code runs as the plugin: its load, its windows, and the hs functions it took") {
    hailstone::test::ScratchDir scratch("lua_folders_caller_test");
    const fs::path pack = scratch.path() / "pack", plug = scratch.path() / "plug";
    fs::create_directories(pack);
    fs::create_directories(plug);
    // The pack calls whatever a plugin put into a table they share (a plugin closure run by the pack's code).
    std::ofstream(pack / "a.lua") << "shared = {}\n"
                                     "ui.window('PackWin', function()\n"
                                     "  pack_draw = hs.Who()\n"
                                     "  if shared.cb then via_pack = shared.cb() end\n"
                                     "end)\n";
    std::ofstream(plug / "p.lua") << "at_load = hs.Who()\n"
                                     "local who = hs.Who\n"
                                     "shared.cb = function() return who() end\n"
                                     "ui.window('PlugWin', function() at_draw = hs.Who() end)\n";
    std::vector<std::string> scopes;
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        hailstone::ui::lua::LuaUi lua(pack, scratch.path() / "ui.txt");
        lua.add_ui_api([](lua_State* L) {
            lua_pushcfunction(L, [](lua_State* S) -> int {
                const std::string tag(hailstone::ui::lua::LuaUi::caller_tag());
                lua_pushstring(S, tag.empty() ? "pack" : tag.c_str());
                return 1;
            });
            lua_setfield(L, -2, "Who");
        });
        int live = 0;
        lua.set_caller_scope([&](std::string_view tag) -> std::shared_ptr<void> {
            scopes.emplace_back(tag);
            ++live;
            return std::shared_ptr<void>(nullptr, [&](void*) { --live; });
        });
        lua_State* L = lua.state();
        auto frame = [&] {
            ImGui::GetIO().DisplaySize = ImVec2(800, 600);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
        };
        lua.set_folders({{"plug", plug}});
        frame();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK(folder_global(lua, "plug", "at_load") == "plug");
        CHECK(folder_global(lua, "plug", "at_draw") == "plug");
        CHECK(global(L, "pack_draw") == "pack");
        CHECK(global(L, "via_pack") == "plug"); // the plugin's closure, run by the pack: still the plugin
        CHECK(live == 0); // every scope ended
        CHECK(std::find(scopes.begin(), scopes.end(), "plug") != scopes.end());
        CHECK(std::find(scopes.begin(), scopes.end(), "") == scopes.end()); // the pack's own code: none
        CHECK(hailstone::ui::lua::LuaUi::caller_tag().empty());
        // An error inside a wrapped call ends its scope too.
        CHECK(run_in(lua, "plug", "return pcall(hs.Who, nil) and hs.Who()") == "plug");
        CHECK(run_in(lua, "plug", "return select(2, pcall(ui.window, 'x'))").find("bad argument") != std::string::npos);
        CHECK(live == 0);
        CHECK(hailstone::ui::lua::LuaUi::caller_tag().empty());
        // A window the plugin registers from outside its load is still the plugin's: it goes with the folder, and
        // one registered after that is not taken.
        run_in(lua, "plug",
               "shared.cb = function()\n"
               "  ui.window('Late', function() shared.late = hs.Who() end)\n"
               "  return 'x'\n"
               "end");
        frame();
        frame();
        CHECK(luaL_dostring(L, "return shared.late") == LUA_OK);
        CHECK(std::string(lua_tostring(L, -1) ? lua_tostring(L, -1) : "nil") == "plug");
        lua_settop(L, 0);
        lua.set_folders({});
        frame(); // (PackWin calls the plugin's cb again: refused, its folder gone)
        REQUIRE(luaL_dostring(L, "shared.late = nil") == LUA_OK);
        frame();
        CHECK(luaL_dostring(L, "return shared.late") == LUA_OK);
        CHECK(lua_isnil(L, -1));
        lua_settop(L, 0);
    }
    ImGui::DestroyContext(ctx);
}
