// The gamepad pack's box set tools on the login screen (tags, Several at once, Copy settings, export / import, one
// password for several accounts) and the map's World view (the atlas pages), driven as the pad drives them.
#include <doctest/doctest.h>

#include "platform/credentials.h"
#include "ui_pack_session.h"

namespace {

// The login screen's box set page over a LoginView: two saved accounts ("first" with Bob and a saved password,
// "second" with Cid and none). A button whose id is CLICK reports a click, past the first SKIP of them (the pick
// list's rows share one id).
struct BoxFixture {
    test::ScratchDir scratch{"gamepad_boxset_tools"};
    std::string clipboard;
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{ImGui::CreateContext(), ImGui::DestroyContext};
    std::unique_ptr<Session> s;
    platform::MemoryCredentials keyring;
    ui::LoginView login;
    lua_State* L = nullptr;

    BoxFixture() {
        const fs::path dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
                 fs::copy_options::recursive);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        // Several shards can export at once. Give this context its own clipboard.
        auto& io = ImGui::GetPlatformIO();
        io.Platform_ClipboardUserData = &clipboard;
        io.Platform_GetClipboardTextFn = [](ImGuiContext*) {
            return static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData)->c_str();
        };
        io.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) {
            *static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData) = text;
        };
        s = std::make_unique<Session>(dir, "gamepad");
        s->host.in_game = s->host.ui_ready = false;
        L = s->lua.state();
        REQUIRE(luaL_dostring(L, "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame") == LUA_OK);
        login.servers_dir = dir / "servers";
        login.ui_packs = {{"gamepad", "Gamepad", "", "gamepad", false, {}}};
        login.ui = login.default_ui = "gamepad";
        login.credentials = &keyring;
        ServerProfile p;
        p.id = "alpha";
        p.name = "Alpha";
        p.host = "127.0.0.1";
        p.username = "first";
        p.accounts = {{"first", "Bob", "World One", {{"Bob", "World One", 12, "WAR"}}, true, true},
                      {"second", "", "", {{"Cid", "World Two", 50, "SHD/CLR"}}, false, false}};
        login.profiles = {p};
        ui::select_profile(login, 0);
        login.worlds = {"World One", "World Two"};
        login.game_folders = {{"/games/rof2", false, true}};
        s->host.login = &login;
        REQUIRE(luaL_dostring(L, R"lua(
CLICK, SKIP = nil, 0
local invisible = ui.InvisibleButton
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  if id == CLICK then
    if SKIP > 0 then SKIP = SKIP - 1 else CLICK = nil; return true end
  end
  return hit
end
)lua") == LUA_OK);
    }
    ~BoxFixture() { s.reset(); }
    // (a mouse click: the pad's navigation cursor hidden, so the pack's settling after a list opens does not drop it)
    void click(const char* id, int skip = 0) {
        REQUIRE(luaL_dostring(L, (std::string("ui.SetNavCursorVisible(false) CLICK, SKIP = [[") + id + "]], " +
                                  std::to_string(skip)).c_str()) == LUA_OK);
        s->frames(2);
        CHECK_MESSAGE(s->lua.run_for_test("", "return CLICK == nil") == "true", id);
        s->frames(1);
    }
    // Types text as a keyboard does into the keys' text box (focused when the keys open without the pad), then Done.
    void type(const char* text) {
        s->frames(2);
        ImGui::GetIO().AddInputCharactersUTF8(text);
        s->frames(2);
        click("##kdone");
    }
};

} // namespace

TEST_CASE("Gamepad login: box sets get tags, edits of several at once, settings copies, export / import and one password") {
    using A = ui::LoginAction;
    BoxFixture f;
    REQUIRE(luaL_dostring(f.L, "ui.SetSetting('test.login', 'boxset')") == LUA_OK);
    f.s->frames(3);
    auto& sets = f.login.box.sets.sets;
    REQUIRE(sets.size() == 1);
    f.click("##boxadd");
    f.click("##row");
    REQUIRE(sets[0].entries.size() == 2);
    // An entry's tag (typed on the keys) and Start minimized, from its Plays list: second's nine rows (Cid, Character
    // select on the last world and on each, Tag, Start minimized, Move up, Move to the top, Take out) show eight,
    // scrolled to the one it plays (Character select), so Tag is the fourth shown.
    f.click("##plays2");
    f.click("##row", 3);
    f.type("grp");
    CHECK(sets[0].entries[1].tag == "grp");
    f.click("##plays2");
    f.click("##row", 4);
    CHECK(sets[0].entries[1].minimized);
    // second plays Cid (for Copy settings)
    CHECK(f.s->lua.run_for_test("", "hs.LoginDo('boxEntrySet', 2, 'world', 'World Two') "
                                    "return tostring(hs.LoginDo('boxEntrySet', 2, 'character', 'Cid'))") == "true");
    REQUIRE(sets[0].entries[1].character == "Cid");

    // Several at once: every entry picked, left out and played again, tagged; then only the first, minimized; Take
    // out asks first.
    f.click("##boxmanyopen");
    f.click("##bmpick");
    f.click("##row", 0);
    f.click("##bmout");
    CHECK_FALSE(sets[0].entries[0].on);
    CHECK_FALSE(sets[0].entries[1].on);
    f.click("##bmplay");
    CHECK(sets[0].entries[0].on);
    CHECK(sets[0].entries[1].on);
    f.click("##bmtag");
    f.type("raid");
    CHECK(sets[0].entries[0].tag == "raid");
    CHECK(sets[0].entries[1].tag == "raid");
    f.click("##bmpick");
    f.click("##row", 1); // None
    f.click("##bm1");
    CHECK_FALSE(sets[0].entries[0].minimized);
    f.click("##bmmin");
    CHECK(sets[0].entries[0].minimized);
    f.click("##bmremove");
    f.click("##confirmno");
    CHECK(sets[0].entries.size() == 2);
    f.click("##bmback");

    // Copy settings: from Bob, to every other character, the window layout left out; asked first.
    f.click("##boxcopyopen");
    f.click("##bcfrom");
    f.click("##row", 0);
    f.click("##bcpart1");
    f.s->host.login_action.reset();
    f.click("##bcgo");
    CHECK_FALSE(f.s->host.login_action.has_value());
    f.click("##confirmyes");
    CHECK(f.s->host.login_action == static_cast<int>(A::BoxCopy));
    CHECK(f.login.box.copy_from == 0);
    CHECK(f.login.box.copy_to == std::vector<int>{1});
    CHECK(f.login.box.copy_parts == 62u);
    // Undo shows once a copy left a backup
    f.login.box.copy_backup = "Cid";
    f.s->frames(2);
    f.click("##bcundo");
    CHECK(f.s->host.login_action == static_cast<int>(A::BoxCopyUndo));
    f.click("##bcback");

    // One password for the accounts without one (second), typed on the keys.
    f.click("##boxpass");
    f.type("pw");
    CHECK(f.s->host.login_action == static_cast<int>(A::BoxPasswords));
    CHECK(f.login.box.password == "pw");
    CHECK(f.login.box.password_for == std::vector<std::string>{"second"});

    // Export puts the set on the clipboard; Import adds it back as a second set. The Set list: the set, New set...,
    // Rename, Make a copy, Export, Import, Delete.
    f.click("##boxsetpick");
    f.click("##row", 4);
    const std::string exported = ImGui::GetClipboardText() ? ImGui::GetClipboardText() : "";
    CHECK(exported.find("second") != std::string::npos);
    f.click("##boxsetpick");
    f.click("##row", 5);
    REQUIRE(sets.size() == 2);
    CHECK(sets[1].entries.size() == 2);
    CHECK(sets[1].entries[1].tag == "raid");
    // An import of something else says so
    ImGui::SetClipboardText("nothing here");
    f.click("##boxsetpick");
    f.click("##row", 5); // (nine rows now, scrolled by one to the picked set)
    CHECK(sets.size() == 2);

    // Import from MQ autologin asks for the file, then its page: a wrong master password, the groups, Import.
    f.click("##boxsetpick");
    f.click("##row", 6);
    CHECK(f.s->host.login_action == static_cast<int>(A::BoxMqPick));
    f.login.box.mq_import = std::make_shared<ui::MqImport>();
    f.s->frames(2);
    MqLoginRead read;
    read.db.master_hash = "$argon2id$v=19$m=16,t=4,p=1$YWJjZGVmZ2hpamtsbW5vcA$G/5zHq7oNUJerYRCvk5EYksQLp9quDvuP7rGEfWQb+w";
    read.db.servers = {{"one", "world one"}};
    read.db.groups.push_back({"trio", {}});
    read.db.groups[0].entries.push_back({"third", "", "one", "dan", true});
    ui::begin_mq_import(f.login, std::move(read));
    f.click("##mqmaster");
    f.type("wrong");
    CHECK_FALSE(f.login.box.mq_import->error.empty());
    f.click("##mqmaster");
    f.type("hunter2");
    REQUIRE(f.login.box.mq_import->state == ui::MqImport::State::Choose);
    f.click("##mqrow2"); // the group off, and on again
    CHECK_FALSE(f.login.box.mq_import->groups[0].on);
    f.click("##mqrow2");
    f.click("##mqgo");
    CHECK(f.s->host.login_action == static_cast<int>(A::BoxMqImport));
    f.click("##mqcancel");
    CHECK_FALSE(f.login.box.mq_import);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

namespace {

// The pad as hs.gamepad gives it, menu mode: `padPress` the button down this frame. Text the pack draws is kept in
// `drawn` (nil while allocation is measured); a button whose id is focusId is focused as it is drawn.
constexpr const char* kPadStub = R"lua(
padPress, drawn, focusId, focusNth = nil, {}, nil, nil
hs.gamepad = {
  connected = function() return true end,
  type = function() return 'xbox' end,
  mode = function() return 'menu' end,
  set_mode = function() return 'menu' end,
  pressed = function(b) return b == padPress end,
  down = function(b) return b == padPress end,
  released = function() return false end,
  axis = function() return 0 end,
  glyph = function(b) return string.upper(b) end,
  takes_b = function() end,
  request_focus = function(window) ui.SetWindowFocus(window) end,
  cross_slot = function(set, n) return set, n end,
  cross_set = function() return nil end,
}
local drawText = ui.DrawText
ui.DrawText = function(...)
  if drawn then
    local n = select('#', ...)
    drawn[#drawn + 1] = tostring(select(n, ...))
  end
  return drawText(...)
end
local button = ui.InvisibleButton
local seen, seenFrame = 0, -1
ui.InvisibleButton = function(id, ...)
  if focusId and id == focusId then
    local frame = ui.GetFrameCount()
    if frame ~= seenFrame then seen, seenFrame = 0, frame end
    seen = seen + 1
    if seen == (focusNth or 1) then
      ui.SetKeyboardFocusHere()
      focusId, focusNth = nil, nil
    end
  end
  return button(id, ...)
end
function wasDrawn(text)
  for _, t in ipairs(drawn or {}) do
    if t:find(text, 1, true) then return 'yes' end
  end
  return 'no'
end
)lua";

// The world: Norrath (Default.xml) with Antonica's region in its middle; Antonica with Qeynos Hills (your zone) and
// Blackburrow, one zone away. hs.ShowZoneMap is recorded and answered by hs.MapZoneShown.
constexpr const char* kAtlasStub = R"lua(
MP = { shown = nil }
local shown = hs.WindowShown
hs.WindowShown = function(w, ...) if w == "MapViewWnd" then return true end return shown(w, ...) end
hs.ZoneName = function() return "Qeynos Hills", "qeytoqrg", 1 end
hs.DrawZoneMap = function() return 1, 10, 20, 10, 20 end
hs.ZoneExits = function() return {} end
hs.ZoneLinks = function() return false, 3, nil, nil end
local PAGES = {
  ["Default.xml"] = { width = 200, height = 100, images = {}, labels = {}, links = {
    { action = 1, target = "Antonica.xml", tip = "Antonica", x0 = 80, y0 = 30, x1 = 120, y1 = 70 } } },
  ["Antonica.xml"] = { width = 200, height = 100, images = {}, labels = { { text = "The plains", x = 5, y = 5 } },
    links = { { action = 2, target = "qeytoqrg", tip = "", x0 = 40, y0 = 40, x1 = 60, y1 = 60 },
      { action = 2, target = "blackburrow", tip = "", x0 = 140, y0 = 40, x1 = 160, y1 = 60 } } },
}
hs.AtlasIndex = function() return {
  pages = { { file = "Default.xml", title = "Norrath", parent = "" },
    { file = "Antonica.xml", title = "Antonica", parent = "Default.xml" } },
  zones = { { zone = "qeytoqrg", name = "Qeynos Hills", page = "Antonica.xml", x0 = 40, y0 = 40, x1 = 60, y1 = 60,
    id = 4, expansion = 0, allowed = true },
    { zone = "blackburrow", name = "Blackburrow", page = "Antonica.xml", x0 = 140, y0 = 40, x1 = 160, y1 = 60,
    id = 17, expansion = 0, allowed = true } } } end
hs.AtlasPageData = function(file) return PAGES[file] end
hs.AtlasTexture = function() return nil end
hs.ZoneRoute = function(to) if to == "blackburrow" then return { { zone = "qeytoqrg", name = "Qeynos Hills" },
  { zone = "blackburrow", name = "Blackburrow" } } end return nil end
hs.ShowZoneMap = function(z) MP.shown = z end
hs.MapZoneShown = function()
  if MP.shown and MP.shown ~= "qeytoqrg" then return "Blackburrow", MP.shown, false end
  return "Qeynos Hills", "qeytoqrg", true
end
)lua";

struct MapFixture {
    test::ScratchDir scratch;
    ImGuiContext* ctx = nullptr;
    std::unique_ptr<Session> s;

    explicit MapFixture(const char* name) : scratch(name) {
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
                 fs::copy_options::recursive);
        ctx = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        s = std::make_unique<Session>(dir, "gamepad");
        s->display_size = ImVec2(1920.0f, 1080.0f);
        run(kPadStub);
    }
    ~MapFixture() {
        s.reset();
        ImGui::DestroyContext(ctx);
    }
    std::string run(const char* code) {
        auto* L = s->lua.state();
        const int rc = luaL_dostring(L, code);
        INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
        const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
        lua_settop(L, 0);
        return result;
    }
    void press(const char* button) {
        run((std::string("padPress = '") + button + "'").c_str());
        s->frames(1);
        run("padPress = nil");
        s->frames(2);
    }
    void press_a() {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
        s->frames(1);
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
        s->frames(2);
    }
    void focus_a(const char* id, int nth = 1) {
        run((std::string("focusId, focusNth = '") + id + "', " + std::to_string(nth) + " ui.SetNavCursorVisible(true)").c_str());
        s->frames(3);
        press_a();
    }
    // The pick list's row n, chosen.
    void choose(int n) {
        run(("focusId, focusNth = '##row', " + std::to_string(n)).c_str());
        s->frames(30);
        press_a();
    }
    std::string drawn_now(const char* text) {
        run("drawn = {}");
        s->frames(1);
        return run((std::string("return wasDrawn([[") + text + "]])").c_str());
    }
    std::string setting(const char* key) { return run((std::string("return tostring(ui.GetSetting('") + key + "'))").c_str()); }
    std::size_t per_frame() {
        run("drawn = nil");
        s->frames(90);
        const std::size_t before = s->lua.allocated_bytes();
        s->frames(120);
        const std::size_t n = (s->lua.allocated_bytes() - before) / 120;
        run("drawn = {}");
        return n;
    }
};

} // namespace

TEST_CASE("UI packs (gamepad): the map's World view opens regions, finds zones, follows routes and shows a zone's map") {
    MapFixture f("ui_gamepad_map_world_test");
    f.run(kAtlasStub);
    f.s->frames(250);
    REQUIRE(ImGui::FindWindowByName("Map") != nullptr);
    const std::size_t zoneView = f.per_frame();
    // World: the atlas opens on your zone's page, the cross on your zone
    f.focus_a("##mapworld");
    CHECK(f.setting("map.view") == "world");
    CHECK(f.drawn_now("Antonica") == "yes");
    CHECK(f.drawn_now("The plains") == "yes");
    CHECK(f.drawn_now("Qeynos Hills") == "yes"); // what the cross picks
    const std::size_t worldView = f.per_frame();
    // X: up to the world's page, where the cross picks Antonica's region; A opens it
    f.press("x");
    CHECK(f.drawn_now("Norrath") == "yes");
    CHECK(f.drawn_now("The plains") == "no");
    f.press("a");
    CHECK(f.drawn_now("The plains") == "yes");
    // Find a zone: "black" on the keys, Blackburrow picked; the atlas centres on it
    f.focus_a("##mapfind");
    for (const char* key : {"##kb4_5", "##kb3_9", "##kb3_1", "##kb4_3", "##kb3_8"}) { // "black"
        f.run((std::string("focusId = '") + key + "'").c_str());
        f.s->frames(3);
        f.press_a();
    }
    f.run("focusId = '##kbok'");
    f.s->frames(3);
    f.press_a();
    f.choose(1);
    CHECK(f.drawn_now("Blackburrow") == "yes");
    // A on it: its map, or following the route (one zone away)
    f.run("ui.SetWindowFocus('Map')");
    f.s->frames(3);
    f.press("a");
    CHECK(f.drawn_now("1 zone away") == "yes");
    CHECK(f.drawn_now("Follow the route here") == "yes");
    f.choose(2);
    CHECK(f.setting("atlas.route") == "blackburrow");
    // Its map: the Zone view on Blackburrow, a banner naming it; Y back to your zone's
    f.run("ui.SetWindowFocus('Map')");
    f.s->frames(3);
    f.press("a");
    CHECK(f.drawn_now("Stop following the route") == "yes");
    f.choose(1);
    CHECK(f.run("return tostring(MP.shown)") == "blackburrow");
    CHECK(f.setting("map.view") == "zone");
    CHECK(f.drawn_now("Viewing Blackburrow") == "yes");
    f.run("ui.SetWindowFocus('Map')");
    f.s->frames(3);
    f.press("y");
    CHECK(f.run("return tostring(MP.shown)") == "nil");
    // B in the World view goes back to the zone's map; the window stays
    f.focus_a("##mapworld");
    CHECK(f.setting("map.view") == "world");
    f.run("ui.SetWindowFocus('Map')");
    f.s->frames(3);
    f.press("b");
    CHECK(f.setting("map.view") == "zone");
    CHECK(f.drawn_now("Mark the centre") == "yes");
    INFO("Lua bytes per frame: Zone view " << zoneView << ", World view " << worldView);
    CHECK(worldView < zoneView + 2500);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}
