// The login screen's character scene layout (ui/modern/lib/login_scene.lua) and the Modern login screen over Dear
// ImGui: the scene area passed to the client, the crest and note, the sign-in card at the left with the scene side up
// (centred otherwise), its wider layout with more rows, and the Font Size option.
#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "game/login_scene_camera.h"
#include "platform/credentials.h"
#include "render/camera.h"
#include "ui/imgui_layer.h"
#include "ui/text_floor.h"
#include "ui_pack_session.h"

namespace {

struct PureLua {
    lua_State* L = luaL_newstate();
    PureLua() {
        luaL_openlibs(L);
        const auto file = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern" / "lib" / "login_scene.lua";
        if (luaL_dofile(L, file.string().c_str()) != LUA_OK) {
            error = lua_tostring(L, -1) ? lua_tostring(L, -1) : "load error";
            lua_settop(L, 0);
            return;
        }
        lua_setglobal(L, "LS");
    }
    ~PureLua() { lua_close(L); }
    std::string operator()(const std::string& code) {
        if (luaL_dostring(L, code.c_str()) != LUA_OK) {
            std::string e = lua_tostring(L, -1) ? lua_tostring(L, -1) : "error";
            lua_settop(L, 0);
            return "error: " + e;
        }
        std::string out = lua_isnil(L, -1) ? "nil" : luaL_tolstring(L, -1, nullptr);
        lua_settop(L, 0);
        return out;
    }
    std::string error;
};

ServerProfile profile_with_characters(const std::vector<std::string>& names, bool saved) {
    ServerProfile p;
    p.id = "alpha";
    p.name = "Alpha";
    p.host = "127.0.0.1";
    p.username = "first";
    SavedAccount a;
    a.username = "first";
    a.world = "World One";
    a.save_password = saved;
    a.character = names.empty() ? "" : names.front();
    for (const auto& name : names) {
        SavedCharacter c;
        c.name = name;
        c.world = "World One";
        c.level = 12;
        c.classes = "WAR/PAL/MNK";
        a.characters.push_back(c);
    }
    p.accounts.push_back(a);
    return p;
}

// Restores the process-wide font scale and frees the font handles before the context goes.
struct FontReset {
    ~FontReset() {
        ui::set_ui_text_scale(1.0f);
        ui::clear_ui_fonts();
    }
};

} // namespace

TEST_CASE("login scene layout: Area, CardWidth, ListRows, Crest and Note") {
    PureLua lua;
    REQUIRE(lua.error.empty());
    // Area: the place beside the sign-in card (1600x900, s=1, card 440, top 82), 18 from the right edge.
    CHECK(lua("local r = LS.Area({width=1600,height=900},1,440,82) "
              "return string.format('%.1f %.1f %.1f %.1f', r.x0, r.y0, r.x1, r.y1)") ==
          "474.0 82.0 1582.0 884.0");
    CHECK(lua("local r = LS.Area({width=1600,height=900},1,550,82) "
              "return string.format('%.1f %.1f %.1f %.1f', r.x0, r.y0, r.x1, r.y1)") ==
          "584.0 82.0 1582.0 884.0");
    CHECK(lua("return tostring(LS.Area({width=672,height=900},1,440,82) ~= nil)") == "true");
    CHECK(lua("return tostring(LS.Area({width=671,height=900},1,440,82) == nil)") == "true");
    CHECK(lua("return tostring(LS.Area({width=1600,height=318},1,440,82) ~= nil)") == "true");
    CHECK(lua("return tostring(LS.Area({width=1600,height=317},1,440,82) == nil)") == "true");

    // CardWidth: 550 only when the sign-in card at the left keeps a free place at least half the window wide (with the
    // 18 px gaps: W - 602 >= W / 2 from 1204 on).
    CHECK(lua("return string.format('%d', LS.CardWidth({width=1204,height=900},1,440,82))") == "550");
    CHECK(lua("return string.format('%d', LS.CardWidth({width=1203,height=900},1,440,82))") == "440");
    CHECK(lua("return string.format('%d', LS.CardWidth({width=1600,height=900},1,440,82))") == "550");
    CHECK(lua("return string.format('%d', LS.CardWidth({width=1024,height=768},1,440,82))") == "440");

    // ListRows: as many rows as fit, minstens 1 and at most n.
    CHECK(lua("return string.format('%d', LS.ListRows(7, 420, 60))") == "7");
    CHECK(lua("return string.format('%d', LS.ListRows(7, 419, 60))") == "6");
    CHECK(lua("return string.format('%d', LS.ListRows(3, 1000, 60))") == "3");
    CHECK(lua("return string.format('%d', LS.ListRows(3, 10, 60))") == "1");

    // Crest: 13% of the smaller of width and 16:9 height, right and bottom margins from the window's width.
    CHECK(lua("local r = LS.Crest({width=1600,height=900},1,{}) "
              "return string.format('%.1f %.1f %.1f %.1f', r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0)") ==
          "1366.4 672.8 208.0 208.0");
    CHECK(lua("local r = LS.Crest({width=1024,height=768},1,{}) "
              "return string.format('%.1f', r.x1 - r.x0)") == "133.1");
    CHECK(lua("return tostring(LS.Crest({width=430,height=430},1,{}) == nil)") == "true");
    CHECK(lua("return tostring(LS.Crest({width=431,height=430},1,{}) ~= nil)") == "true");
    // A panel in its corner (or within 8*s of it) hides the crest; a far card does not.
    CHECK(lua("return tostring(LS.Crest({width=1600,height=900},1,"
              "{{x0=1300,y0=700,x1=1500,y1=800}}) == nil)") == "true");
    CHECK(lua("return tostring(LS.Crest({width=1600,height=900},1,"
              "{{x0=1360,y0=700,x1=1364,y1=800}}) == nil)") == "true");
    CHECK(lua("return tostring(LS.Crest({width=1600,height=900},1,"
              "{{x0=100,y0=100,x1=200,y1=200}}) ~= nil)") == "true");

    // Note: bottom right with the 16*s margin; above or below a card it touches; nil when neither fits.
    CHECK(lua("local r = LS.Note({width=1600,height=900},1,200,20,{}) "
              "return string.format('%.1f %.1f %.1f %.1f', r.x0, r.y0, r.x1, r.y1)") ==
          "1384.0 864.0 1584.0 884.0");
    CHECK(lua("local r = LS.Note({width=1600,height=900},1,200,20,"
              "{{x0=1300,y0=850,x1=1500,y1=890}}) "
              "return string.format('%.1f %.1f %.1f %.1f', r.x0, r.y0, r.x1, r.y1)") ==
          "1384.0 822.0 1584.0 842.0");
    CHECK(lua("local r = LS.Note({width=1600,height=900},1,200,20,"
              "{{x0=1300,y0=10,x1=1500,y1=870}}) "
              "return string.format('%.1f %.1f', r.y0, r.y1)") == "878.0 898.0");
    CHECK(lua("return tostring(LS.Note({width=1600,height=900},1,200,20,"
              "{{x0=0,y0=0,x1=1600,y1=900}}) == nil)") == "true");

    // CardY: middle of the window in a high window, never above the top bar in a low one, top mode, unknown -> middle.
    CHECK(lua("return string.format('%.1f', LS.CardY({width=1600,height=900},82,680))") == "110.0");
    CHECK(lua("return string.format('%.1f', LS.CardY({width=1600,height=500},82,380))") == "82.0");
    CHECK(lua("LS.values.cardHeight = 'top' return string.format('%.1f', LS.CardY({width=1600,height=900},82,680))") ==
          "82.0");
    CHECK(lua("local row = LS.LOOK.cardHeight "
              "local v = LS.Limits({ cardHeight = { 'bogus', row[2], row[3], row[4], row[5], row[6] } }).cardHeight "
              "LS.values.cardHeight = v "
              "return tostring(v == 'middle' and LS.CardY({width=1600,height=900},82,680) == 110)") == "true");
}

TEST_CASE("login scene layout: LS.LOOK is clamped, LS.Scene carries the place and the camera look") {
    PureLua lua;
    REQUIRE(lua.error.empty());
    // Every numeric row: at and just outside both limits, halfway, text, NaN and infinity; font rows: known, unknown,
    // not a string.
    const char* check_limits = R"lua(
local bad = {}
for name, row in pairs(LS.LOOK) do
  local lo, hi, default = row[3], row[4], row[5]
  local function lim(v)
    return LS.Limits({ [name] = { v, row[2], lo, hi, default, row[6] } })[name]
  end
  if type(default) == "number" then
    if lim(lo) ~= lo then bad[#bad + 1] = name .. " lo" end
    if lim(lo - 1e-6) ~= lo then bad[#bad + 1] = name .. " lo-" end
    if lim(hi) ~= hi then bad[#bad + 1] = name .. " hi" end
    if lim(hi + 1e-6) ~= hi then bad[#bad + 1] = name .. " hi+" end
    local mid = (lo + hi) / 2
    if lim(mid) ~= mid then bad[#bad + 1] = name .. " mid" end
    if lim("x") ~= default then bad[#bad + 1] = name .. " text" end
    if lim(0 / 0) ~= default then bad[#bad + 1] = name .. " nan" end
    if lim(math.huge) ~= default then bad[#bad + 1] = name .. " inf" end
    if lim(-math.huge) ~= default then bad[#bad + 1] = name .. " -inf" end
  else
    for _, choice in ipairs(lo) do
      if lim(choice) ~= choice then bad[#bad + 1] = name .. " choice" end
    end
    if lim("bogus") ~= default then bad[#bad + 1] = name .. " unknown choice" end
    if lim(3) ~= default then bad[#bad + 1] = name .. " not a string" end
  end
end
return table.concat(bad, ", ")
)lua";
    CHECK(lua(check_limits) == "");

    // LS.Scene: LS.Area shrunk by air on every side, and the place between the card's right edge and the window edge.
    // Default centre window with placeLeast 0.32: 822.08 of 1600 with card 440 and 896.88 with card 550; 1920 of
    // 3840 at UI scale 1.76.
    CHECK(lua(R"lua(
local function near(a, b) return math.abs(a - b) < 1e-6 end
local r = LS.Scene({width=1600,height=900},1,440,82)
return tostring(near(r.x0, 529.4/1600) and near(r.y0, 122.1/900) and near(r.x1, 1526.6/1600) and
  near(r.y1, 843.9/900) and near(r.middleX, 822.08/1600) and r.emitterGap == 2)
)lua") == "true");
    CHECK(lua(R"lua(
local function near(a, b) return math.abs(a - b) < 1e-6 end
local r = LS.Scene({width=1600,height=900},1,550,82)
return tostring(near(r.x0, 633.9/1600) and near(r.y0, 122.1/900) and near(r.x1, 1532.1/1600) and
  near(r.y1, 843.9/900) and near(r.middleX, 896.88/1600) and r.emitterGap == 2)
)lua") == "true");
    CHECK(lua("local r = LS.Scene({width=3840,height=2053},1.76,550,82) "
              "return string.format('%.1f', r.middleX * 3840)") == "1920.0");
    // A narrow window shifts the character right but never below placeLeast: 1024x768 with card 440 gives 637.76.
    CHECK(lua("local r = LS.Scene({width=1024,height=768},1,440,82) "
              "return string.format('%.1f', r.middleX * 1024)") == "637.8");
    // centre free gives the old place; an unknown choice through LS.Limits becomes the default window.
    CHECK(lua("LS.values.centre = 'free' local r = LS.Scene({width=1600,height=900},1,440,82) "
              "return string.format('%.1f', r.middleX * 1600)") == "1028.0");
    CHECK(lua("LS.values.centre = 'free' local r = LS.Scene({width=1600,height=900},1,550,82) "
              "return string.format('%.1f', r.middleX * 1600)") == "1083.0");
    CHECK(lua("local row = LS.LOOK.centre "
              "local v = LS.Limits({ centre = { 'bogus', row[2], row[3], row[4], row[5], row[6] } }).centre "
              "LS.values.centre = v local r = LS.Scene({width=1600,height=900},1,550,82) "
              "return tostring(v == 'window' and math.abs(r.middleX * 1600 - 896.88) < 1e-6)") == "true");
    // place -1 is 0 and 2 is 1 with centre free; both stay within the scene area.
    CHECK(lua("LS.values.centre = 'free' LS.values.place = -1 local r = LS.Scene({width=1600,height=900},1,550,82) "
              "return tostring(r.middleX < r.x0)") == "true");
    CHECK(lua("LS.values.centre = 'free' LS.values.place = 2 local r = LS.Scene({width=1600,height=900},1,550,82) "
              "return tostring(r.middleX > r.x1)") == "true");
}

TEST_CASE("login scene layout: from LS.LOOK's place to the camera input for 0.4 and 0.6") {
    PureLua lua;
    REQUIRE(lua.error.empty());
    for (float place : {0.0f, 0.4f, 0.6f, 1.0f}) {
        const std::string code =
            "LS.values.centre = 'free' LS.values.place = " + std::to_string(place) +
            " local r = LS.Scene({width=1600,height=900}, 1, 550, 82)"
            " return string.format('%.9f %.9f %.9f %.9f %.9f %.9f %.9f %.9f', r.x0, r.y0, r.x1, r.y1, r.middleX,"
            " LS.values.minDistance, LS.values.pitch, r.emitterGap)";
        std::istringstream in(lua(code));
        double x0 = 0, y0 = 0, x1 = 0, y1 = 0, middle_x = 0, min_distance = 0, pitch = 0, emitter_gap = 0;
        REQUIRE(static_cast<bool>(in >> x0 >> y0 >> x1 >> y1 >> middle_x >> min_distance >> pitch >> emitter_gap));
        const float room = game::kSceneMiddleEdgeRoom * static_cast<float>(x1 - x0);
        const float expected = place == 0.0f   ? static_cast<float>(x0 + room) * 1600.0f
                               : place == 1.0f ? static_cast<float>(x1 - room) * 1600.0f
                                               : (566.0f + place * (1600.0f - 566.0f));
        game::LoginCameraInput cam_in;
        cam_in.lo = {-0.3f, -1.2f, 0.0f};
        cam_in.hi = {0.3f, 1.2f, 6.0f};
        cam_in.middle = {0.0f, 0.0f, 3.0f};
        cam_in.area = {static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x1),
                       static_cast<float>(y1)};
        cam_in.middle_x = static_cast<float>(middle_x);
        cam_in.pitch = static_cast<float>(pitch);
        cam_in.width = 1600;
        cam_in.height = 900;
        cam_in.min_distance = static_cast<float>(min_distance);
        cam_in.max_distance = 200.0f;
        cam_in.emitter_gap = static_cast<float>(emitter_gap);
        const game::LoginCamera cam = game::login_scene_camera(cam_in);
        render::FlyCamera camera;
        camera.position = cam.position;
        camera.yaw = cam.yaw;
        camera.pitch = cam.pitch;
        camera.fov_units = cam.fov_units;
        const glm::mat4 vp = camera.projection(cam_in.width, cam_in.height, 100000.0f) * camera.view();
        const glm::vec4 clip = vp * glm::vec4(cam_in.middle, 1.0f);
        REQUIRE(clip.w > 0.0f);
        const float x = (clip.x / clip.w * 0.5f + 0.5f) * 1600.0f;
        CAPTURE(place);
        CHECK(std::abs(x - expected) <= 1.0f);
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 p{(i & 1) ? cam_in.hi.x : cam_in.lo.x, (i & 2) ? cam_in.hi.y : cam_in.lo.y,
                              (i & 4) ? cam_in.hi.z : cam_in.lo.z};
            const glm::vec4 c = vp * glm::vec4(p, 1.0f);
            REQUIRE(c.w > 0.0f);
            const float sx = c.x / c.w * 0.5f + 0.5f, sy = 0.5f - c.y / c.w * 0.5f;
            CHECK(sx >= cam_in.area.x0 - 2e-3f);
            CHECK(sx <= cam_in.area.x1 + 2e-3f);
            CHECK(sy >= cam_in.area.y0 - 2e-3f);
            CHECK(sy <= cam_in.area.y1 + 2e-3f);
        }
    }
}

TEST_CASE("Modern login screen: the scene card at the left, centred without sceneSide, the note, no Lua error") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("login_scene_ui_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session s(dir, "modern");
        s.host.in_game = s.host.ui_ready = false;
        REQUIRE(luaL_dostring(s.lua.state(),
                              "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame") == LUA_OK);
        ui::LoginView login;
        login.servers_dir = dir / "servers";
        login.ui_packs = {{"modern", "Modern", "", "mouse", false, {}}};
        login.ui = login.default_ui = "modern";
        ServerProfile p;
        p.id = "alpha";
        p.name = "Alpha";
        p.host = "127.0.0.1";
        p.username = "first";
        p.accounts = {{"first", "Bob", "World One", {{"Bob", "World One", 12, "WAR/PAL/MNK"}}, false, false}};
        login.profiles = {p};
        ui::select_profile(login, 0);
        login.show_character = true;
        login.scene = true;
        login.scene_side = true;
        s.host.login = &login;
        // The interface gives the scene its free area in its first frame, before any frame is presented: a login
        // cover start without one ends before the first black frame (app/login_cover.h).
        s.frames(1);
        REQUIRE(login.scene_area);
        REQUIRE(luaL_dostring(s.lua.state(), R"lua(
NOTE_DRAWN = false
CLASS_COLOR, CLASS_LINES = {}, {}
SEEN_LABELS, SEEN_CHECK, CHECK_VALUE, CLICK_CHECK = {}, false, nil, false
local drawText, textColored, checkbox = ui.DrawText, ui.TextColored, ui.Checkbox
ui.DrawText = function(x, y, r, g, b, a, text, ...)
  if text == "Log in once to see this character here" then NOTE_DRAWN = true end
  if text == "WAR" or text == "PAL" or text == "MNK" then CLASS_COLOR[text] = { r, g, b } end
  if type(text) == "string" and text:find("WAR/PAL/MNK", 1, true) then CLASS_LINES[#CLASS_LINES + 1] = text end
  return drawText(x, y, r, g, b, a, text, ...)
end
ui.TextColored = function(r, g, b, a, text, ...)
  if type(text) == "string" then SEEN_LABELS[text] = true end
  return textColored(r, g, b, a, text, ...)
end
ui.Checkbox = function(id, value, ...)
  if id == "Vulkan only##streamer_mode" and CLICK_STREAM then CLICK_STREAM = false; return not value, true end
  if id == "##login_character" then
    SEEN_CHECK = true
    CHECK_VALUE = value
    if CLICK_CHECK then CLICK_CHECK = false; return not value, true end
  end
  return checkbox(id, value, ...)
end
)lua") == LUA_OK);
        auto no_errors = [] { return ImGui::FindWindowByName("UI errors") == nullptr; };
        auto card = [] { return ImGui::FindWindowByName("###modern.pregame.login"); };
        auto card_x = [&] { ImGuiWindow* w = card(); return w ? w->Pos.x : -1.0f; };
        auto card_y = [&] { ImGuiWindow* w = card(); return w ? w->Pos.y : -1.0f; };
        auto card_w = [&] { ImGuiWindow* w = card(); return w ? w->Size.x : -1.0f; };
        auto card_h = [&] { ImGuiWindow* w = card(); return w ? w->Size.y : -1.0f; };
        auto top = [&] {
            ImGuiWindow* bar = ImGui::FindWindowByName("###modern.pregame.login.bar");
            return bar ? bar->Pos.y + bar->Size.y + 18.0f : -1.0f;
        };
        auto note_drawn = [&] { return s.lua.run_for_test("", "return NOTE_DRAWN") == "true"; };
        auto class_colored = [&](const char* name, int r, int g, int b) {
            const std::string code = std::string("local c = CLASS_COLOR['") + name + "'] return c ~= nil and " +
                                     "math.abs(c[1] - " + std::to_string(r) + "/255) < 0.01 and math.abs(c[2] - " +
                                     std::to_string(g) + "/255) < 0.01 and math.abs(c[3] - " + std::to_string(b) +
                                     "/255) < 0.01";
            return s.lua.run_for_test("", code) == "true";
        };
        auto reappear = [&] {
            s.host.login = nullptr;
            s.frames(2);
            s.host.login = &login;
            s.frames(3);
        };
        bool has_login_character = false;
        int login_character_option = 0;
        int streamer_mode = 0;
        s.host.find_option = [&](std::string_view name) -> std::optional<int> {
            if (has_login_character && name == "login_character") return login_character_option;
            if (name == "streamer_mode") return streamer_mode;
            return std::nullopt;
        };
        s.host.set_option = [&](std::string_view name, int value) {
            if (name == "login_character") login_character_option = value;
            if (name == "streamer_mode") streamer_mode = value;
        };

        // With sceneSide the sign-in card stands at the left (x = 16, 550 wide); the scene area starts beside it at
        // x0 = 584 (margin 16 + card 550 + gap 18). The classes of the row take their class colours.
        s.frames(4);
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx(16.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(550.0f).epsilon(0.01));
        CHECK(card_y() == doctest::Approx(std::floor((900.0f - card_h()) / 2.0f)).epsilon(0.01));
        CHECK(card_y() > top());
        CHECK(ImGui::FindWindowByName("###modern.pregame.login.scene") != nullptr);
        REQUIRE(login.scene_area);
        CHECK(login.plays_behind_loading());
        CHECK((*login.scene_area)[0] == doctest::Approx(633.9f / 1600.0f));
        CHECK((*login.scene_area)[2] == doctest::Approx(1532.1f / 1600.0f));
        CHECK((*login.scene_area)[3] > 800.0f / 900.0f);
        CHECK((*login.scene_area)[3] < 884.0f / 900.0f);
        CHECK(login.scene_middle == doctest::Approx(896.88f / 1600.0f));
        CHECK(login.scene_min_distance == doctest::Approx(1.3f));
        CHECK(login.scene_pitch == doctest::Approx(-4.0f));
        CHECK_FALSE(note_drawn());
        CHECK(class_colored("WAR", 0xdb, 0xa7, 0x74));
        CHECK(class_colored("PAL", 0xbf, 0xa6, 0xfa));
        CHECK(class_colored("MNK", 0xe3, 0xd6, 0x77));
        CHECK(s.lua.run_for_test("", "return #CLASS_LINES == 0") == "true");

        // Without the option the row is one muted line with the classes together (no class colours), and the card is
        // centred at 440 again.
        login.show_character = false;
        login.scene = false;
        login.scene_side = false;
        REQUIRE(luaL_dostring(s.lua.state(), "CLASS_COLOR, CLASS_LINES = {}, {}") == LUA_OK);
        s.frames(3);
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx((1600.0f - 440.0f) / 2.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(440.0f).epsilon(0.01));
        CHECK(s.lua.run_for_test("", "return CLASS_COLOR.WAR == nil") == "true");
        CHECK(s.lua.run_for_test("", "return CLASS_LINES[1] ~= nil and "
                                     "CLASS_LINES[1]:find('Level 12 WAR/PAL/MNK', 1, true) ~= nil") == "true");
        login.show_character = true;
        login.scene = true;
        login.scene_side = true;

        // With sceneSide the card stays at the left without the scene drawn, and the option still sends the scene area.
        login.scene = false;
        s.frames(3);
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx(16.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(550.0f).epsilon(0.01));
        REQUIRE(login.scene_area);
        CHECK((*login.scene_area)[0] == doctest::Approx(633.9f / 1600.0f));
        CHECK_FALSE(note_drawn());

        // The note for a picked character without a saved look: the card stays at the left, the note is drawn.
        login.scene_note = true;
        s.frames(3);
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx(16.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(550.0f).epsilon(0.01));
        CHECK(note_drawn());
        REQUIRE(login.scene_area);
        CHECK((*login.scene_area)[0] == doctest::Approx(633.9f / 1600.0f));
        login.scene_note = false;
        REQUIRE(luaL_dostring(s.lua.state(), "NOTE_DRAWN = false") == LUA_OK);
        s.frames(2);
        CHECK_FALSE(note_drawn());

        // Without sceneSide the card is centred at 440, even with the scene drawn; the area is the one for the width
        // the card would get at the left.
        login.scene = true;
        login.scene_side = false;
        s.frames(3);
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx((1600.0f - 440.0f) / 2.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(440.0f).epsilon(0.01));
        CHECK(ImGui::FindWindowByName("###modern.pregame.login.scene") != nullptr);
        REQUIRE(login.scene_area);
        CHECK((*login.scene_area)[0] == doctest::Approx(633.9f / 1600.0f));

        // A panel beside the scene card (550 wide + gap 18), and in the card's place on a screen too narrow for both.
        login.scene_side = true;
        login.scene = true;
        s.frames(2);
        const float y_centred = card_y();
        const float h_centred = card_h();
        REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('test.login', 'settings')") == LUA_OK);
        reappear();
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx(16.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(550.0f).epsilon(0.01));
        CHECK(card_y() == doctest::Approx(y_centred).epsilon(0.01));
        CHECK(card_h() == doctest::Approx(h_centred).epsilon(0.01));
        ImGuiWindow* panel = ImGui::FindWindowByName("###modern.pregame.login.settings");
        REQUIRE(panel);
        CHECK(panel->Pos.x == doctest::Approx(16.0f + 550.0f + 18.0f).epsilon(0.01));
        CHECK(panel->Pos.y == doctest::Approx(std::floor(top())).epsilon(0.01));

        // The settings card's "Show character" row only with the option; a click sets it to 1.
        REQUIRE(luaL_dostring(s.lua.state(),
                              "SEEN_LABELS, SEEN_CHECK, CHECK_VALUE, CLICK_CHECK = {}, false, nil, false") == LUA_OK);
        has_login_character = false;
        s.frames(2);
        CHECK(no_errors());
        CHECK(s.lua.run_for_test("", "return SEEN_LABELS['Show character'] == nil and not SEEN_CHECK") == "true");
        has_login_character = true;
        login_character_option = 0;
        REQUIRE(luaL_dostring(s.lua.state(),
                              "SEEN_LABELS, SEEN_CHECK, CHECK_VALUE, CLICK_CHECK = {}, false, nil, false") == LUA_OK);
        s.frames(2);
        CHECK(no_errors());
        CHECK(s.lua.run_for_test("", "return SEEN_LABELS['Show character'] == true and "
                                     "SEEN_LABELS['Shows your picked character here from the start. Takes extra work when Hailstone starts and more power'] "
                                     "== true and SEEN_CHECK == true and CHECK_VALUE == false") == "true");
        REQUIRE(luaL_dostring(s.lua.state(), "CLICK_CHECK = true; CLICK_STREAM = true") == LUA_OK);
        s.frames(2);
        CHECK(login_character_option == 1);
        CHECK(streamer_mode == 1);

        s.display_size = ImVec2(700, 900);
        s.frames(3);
        CHECK(no_errors());
        panel = ImGui::FindWindowByName("###modern.pregame.login.settings");
        REQUIRE(panel);
        CHECK(panel->Pos.x == doctest::Approx(16.0f).epsilon(0.01));
        s.display_size = ImVec2(1600, 900);

        // The first-start setup keeps the card centred at 440, also with sceneSide.
        REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('test.login', '')") == LUA_OK);
        login.first_start = true;
        reappear();
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx((1600.0f - 440.0f) / 2.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(440.0f).epsilon(0.01));
        login.first_start = false;

        // No characters: the account card, centred at 440.
        login.accounts.clear();
        login.quick_selected = -1;
        login.scene_side = false;
        reappear();
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx((1600.0f - 440.0f) / 2.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(440.0f).epsilon(0.01));

        // 1024x768: sceneSide keeps the card at the left, at the normal 440 width; the area starts at x0 = 474.
        ui::select_profile(login, 0);
        login.scene_side = true;
        login.scene = true;
        login.show_character = true;
        s.display_size = ImVec2(1024, 768);
        reappear();
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx(16.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(440.0f).epsilon(0.01));
        REQUIRE(login.scene_area);
        CHECK((*login.scene_area)[0] == doctest::Approx(500.6f / 1024.0f));
        CHECK((*login.scene_area)[2] == doctest::Approx(979.4f / 1024.0f));
        CHECK(login.scene_middle == doctest::Approx(637.76f / 1024.0f));

        // A low window keeps the card under the top bar and its bottom inside the window.
        s.display_size = ImVec2(1600, 350);
        reappear();
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx(16.0f).epsilon(0.01));
        CHECK(card_y() == doctest::Approx(std::floor(top())).epsilon(0.01));
        CHECK(card_y() + card_h() <= 350.5f);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Modern login screen: wide rows, password field, 30 characters and font sizes 75 and 200") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("login_scene_ui_wide");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        ui::build_ui_fonts(ui::UiFontSetup{});
        FontReset font_reset;
        Session s(dir, "modern");
        s.host.in_game = s.host.ui_ready = false;
        REQUIRE(luaL_dostring(s.lua.state(),
                              "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame") == LUA_OK);
        ui::LoginView login;
        login.servers_dir = dir / "servers";
        login.ui_packs = {{"modern", "Modern", "", "mouse", false, {}}};
        login.ui = login.default_ui = "modern";
        platform::MemoryCredentials creds;
        login.credentials = &creds;
        login.show_character = true;
        login.scene = true;
        login.scene_side = true;
        s.host.login = &login;
        REQUIRE(luaL_dostring(s.lua.state(), R"lua(
TEXT_RECTS, FONTS, FONT_STACK, ROW_RECTS = {}, {}, {}, {}
local drawText, pushFont, popFont, selectable = ui.DrawText, ui.PushFont, ui.PopFont, ui.Selectable
ui.PushFont = function(f, ...)
  FONT_STACK[#FONT_STACK + 1] = type(f) == "table" and f[1] or f
  return pushFont(f, ...)
end
ui.PopFont = function(...)
  FONT_STACK[#FONT_STACK] = nil
  return popFont(...)
end
ui.Selectable = function(id, ...)
  local clicked = selectable(id, ...)
  if id == "##row" then
    local x0, y0, x1, y1 = ui.GetItemRect()
    ROW_RECTS[#ROW_RECTS + 1] = { x0 = x0, y0 = y0, x1 = x1, y1 = y1 }
  end
  return clicked
end
ui.DrawText = function(x, y, r, g, b, a, text, ...)
  if type(text) == "string" then
    local w, h = ui.CalcTextSize(text)
    local font = FONT_STACK[#FONT_STACK]
    TEXT_RECTS[#TEXT_RECTS + 1] = { text = text, x = x, y = y, w = w, h = h, font = font }
    if not FONTS[text] then FONTS[text] = font end
  end
  return drawText(x, y, r, g, b, a, text, ...)
end
function no_overlap()
  local nameRect, labelRect
  for _, r in ipairs(TEXT_RECTS) do
    if r.font == 6 and r.text:sub(1, 1) == NAME_PREFIX then
      if not nameRect or r.x < nameRect.x then nameRect = r end
    end
    if r.text == "last played" then
      if not labelRect or r.x < labelRect.x then labelRect = r end
    end
  end
  if not nameRect or not labelRect then return "missing" end
  return tostring(nameRect.x + nameRect.w <= labelRect.x + 0.01 and
    nameRect.y < labelRect.y + labelRect.h and labelRect.y < nameRect.y + nameRect.h)
end
)lua") == LUA_OK);
        auto no_errors = [] { return ImGui::FindWindowByName("UI errors") == nullptr; };
        auto card = [] { return ImGui::FindWindowByName("###modern.pregame.login"); };
        auto card_x = [&] { ImGuiWindow* w = card(); return w ? w->Pos.x : -1.0f; };
        auto card_w = [&] { ImGuiWindow* w = card(); return w ? w->Size.x : -1.0f; };
        auto card_scroll = [&] { ImGuiWindow* w = card(); return w ? w->ScrollMax.y : -1.0f; };
        auto quick_window = [&]() -> ImGuiWindow* {
            for (ImGuiWindow* w : ctx->Windows)
                if (w->Name && std::string_view(w->Name).find("##quick") != std::string_view::npos) return w;
            return nullptr;
        };
        auto use_profile = [&](const ServerProfile& p) {
            login.profiles = {p};
            ui::select_profile(login, 0);
        };
        auto reset_records = [&] {
            REQUIRE(luaL_dostring(s.lua.state(), "TEXT_RECTS, FONTS, ROW_RECTS = {}, {}, {}") == LUA_OK);
        };
        auto reappear = [&] {
            s.host.login = nullptr;
            s.frames(2);
            s.host.login = &login;
            s.frames(3);
        };
        auto row_center = [&](int row, float& cx, float& cy) {
            const std::string code = "local r = ROW_RECTS[" + std::to_string(row) + "] return r and "
                                     "string.format('%.2f %.2f %.2f %.2f', r.x0, r.y0, r.x1, r.y1) or ''";
            const std::string rect = s.lua.run_for_test("", code);
            float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            if (std::sscanf(rect.c_str(), "%f %f %f %f", &x0, &y0, &x1, &y1) != 4) return false;
            cx = (x0 + x1) / 2.0f;
            cy = (y0 + y1) / 2.0f;
            return true;
        };

        // One short character: with the option off the card is centred at 440 with the normal name font; with the
        // option and sceneSide on it is wide at the left with the large name font.
        use_profile(profile_with_characters({"Bob"}, true));
        login.show_character = false;
        login.scene = false;
        login.scene_side = false;
        reset_records();
        s.frames(3);
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx((1600.0f - 440.0f) / 2.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(440.0f).epsilon(0.01));
        CHECK(s.lua.run_for_test("", "return tostring(FONTS['Bob'] or 0)") == "5");
        login.show_character = true;
        login.scene = true;
        login.scene_side = true;
        reset_records();
        s.frames(3);
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx(16.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(550.0f).epsilon(0.01));
        CHECK(s.lua.run_for_test("", "return tostring(FONTS['Bob'] or 0)") == "6");

        // Seven characters on 1600x900: all rows fit without a scrollbar, the card neither scrolls nor changes height,
        // and picking a row with a password field keeps the list and the card the same height.
        ServerProfile mixed;
        mixed.id = "alpha";
        mixed.name = "Alpha";
        mixed.host = "127.0.0.1";
        mixed.username = "first";
        SavedAccount first;
        first.username = "first";
        first.world = "World One";
        first.save_password = true;
        first.character = "Hero1";
        for (int i = 1; i <= 4; ++i) {
            SavedCharacter c;
            c.name = "Hero" + std::to_string(i);
            c.world = "World One";
            c.level = 12;
            c.classes = "WAR/PAL/MNK";
            first.characters.push_back(c);
        }
        SavedAccount second;
        second.username = "second";
        second.world = "World One";
        second.save_password = false;
        second.character = "Alt1";
        for (int i = 1; i <= 3; ++i) {
            SavedCharacter c;
            c.name = "Alt" + std::to_string(i);
            c.world = "World One";
            c.level = 12;
            c.classes = "WAR/PAL/MNK";
            second.characters.push_back(c);
        }
        mixed.accounts = {first, second};
        use_profile(mixed);
        s.frames(4);
        CHECK(no_errors());
        CHECK(card_x() == doctest::Approx(16.0f).epsilon(0.01));
        CHECK(card_w() == doctest::Approx(550.0f).epsilon(0.01));
        ImGuiWindow* quick = quick_window();
        REQUIRE(quick);
        CHECK(quick->ScrollMax.y == doctest::Approx(0.0f));
        CHECK(card_scroll() == doctest::Approx(0.0f));
        ImGuiWindow* sign_in = card();
        REQUIRE(sign_in);
        CHECK(sign_in->Pos.x + sign_in->Size.x <= 1600.5f);
        CHECK(sign_in->Pos.y + sign_in->Size.y <= 900.5f);
        const float card_h = sign_in->Size.y;
        const float list_h = quick->Size.y;
        s.frames(2);
        CHECK(card()->Size.y == doctest::Approx(card_h).epsilon(0.001));
        CHECK(quick_window()->Size.y == doctest::Approx(list_h).epsilon(0.001));
        // Row 1 (Hero1) has a saved password; row 5 (Alt1) shows the password field.
        login.quick_selected = 4;
        s.frames(4);
        CHECK(no_errors());
        quick = quick_window();
        REQUIRE(quick);
        CHECK(quick->ScrollMax.y == doctest::Approx(0.0f));
        CHECK(card_scroll() == doctest::Approx(0.0f));
        CHECK(quick->Size.y == doctest::Approx(list_h).epsilon(0.001));
        CHECK(card()->Size.y == doctest::Approx(card_h).epsilon(0.001));

        // Thirty characters, the last one picked when the screen opens: the list scrolls the picked row into view,
        // the card does not scroll and stays inside the window. A mouse pick in the scrolling list leaves the list
        // where it is.
        std::vector<std::string> many;
        for (int i = 1; i <= 30; ++i)
            many.push_back(std::string("Char") + (i < 10 ? "0" : "") + std::to_string(i));
        ServerProfile many_profile = profile_with_characters(many, false);
        many_profile.accounts[0].character = many.back();
        use_profile(many_profile);
        reappear();
        s.frames(4);
        CHECK(no_errors());
        quick = quick_window();
        REQUIRE(quick);
        CHECK(quick->ScrollMax.y > 1.0f);
        CHECK(quick->Scroll.y > 0.0f);
        CHECK(card_scroll() == doctest::Approx(0.0f));
        sign_in = card();
        REQUIRE(sign_in);
        CHECK(sign_in->Pos.x >= -0.5f);
        CHECK(sign_in->Pos.y >= -0.5f);
        CHECK(sign_in->Pos.x + sign_in->Size.x <= 1600.5f);
        CHECK(sign_in->Pos.y + sign_in->Size.y <= 900.5f);
        CHECK(login.quick_selected == 29);
        reset_records();
        s.frames(1);
        quick = quick_window();
        REQUIRE(quick);
        const float scroll_before = quick->Scroll.y;
        int click_row = 0;
        float click_x = 0, click_y = 0;
        for (int row = 25; row <= 29; ++row) {
            float cx = 0, cy = 0;
            if (!row_center(row, cx, cy)) continue;
            if (cy > quick->Pos.y + 4 && cy < quick->Pos.y + quick->Size.y - 4) {
                click_row = row;
                click_x = cx;
                click_y = cy;
                break;
            }
        }
        REQUIRE(click_row != 0);
        ImGuiIO& mouse_io = ImGui::GetIO();
        mouse_io.AddMousePosEvent(click_x, click_y);
        s.frames(1);
        mouse_io.AddMouseButtonEvent(0, true);
        s.frames(1);
        mouse_io.AddMouseButtonEvent(0, false);
        s.frames(2);
        CHECK(login.quick_selected == click_row - 1);
        quick = quick_window();
        REQUIRE(quick);
        CHECK(quick->Scroll.y == doctest::Approx(scroll_before).epsilon(0.001));
        CHECK(card_scroll() == doctest::Approx(0.0f));

        // A row picked outside the view (row 1 here) comes into view with the down arrow key; the card's title is
        // clicked first so the card window has the keyboard focus.
        login.quick_selected = 0;
        s.frames(3);
        quick = quick_window();
        REQUIRE(quick);
        CHECK(quick->Scroll.y == doctest::Approx(scroll_before).epsilon(0.001));
        sign_in = card();
        REQUIRE(sign_in);
        mouse_io.AddMousePosEvent(sign_in->Pos.x + 40.0f, sign_in->Pos.y + 25.0f);
        s.frames(1);
        mouse_io.AddMouseButtonEvent(0, true);
        s.frames(1);
        mouse_io.AddMouseButtonEvent(0, false);
        s.frames(2);
        CHECK(login.quick_selected == 0);
        mouse_io.AddKeyEvent(ImGuiKey_DownArrow, true);
        s.frames(1);
        mouse_io.AddKeyEvent(ImGuiKey_DownArrow, false);
        s.frames(3);
        CHECK(login.quick_selected == 1);
        quick = quick_window();
        REQUIRE(quick);
        reset_records();
        s.frames(1);
        quick = quick_window();
        REQUIRE(quick);
        float picked_x = 0, picked_y = 0;
        REQUIRE(row_center(2, picked_x, picked_y));
        CHECK(picked_y >= quick->Pos.y);
        CHECK(picked_y <= quick->Pos.y + quick->Size.y);
        mouse_io.AddMousePosEvent(0, 0);

        // With Show character off the list does not scroll by itself when the screen opens or the pick changes.
        login.show_character = false;
        login.scene = false;
        login.scene_side = false;
        use_profile(many_profile);
        quick = quick_window();
        REQUIRE(quick);
        ImGui::SetScrollY(quick, 0.0f);
        s.frames(2);
        reappear();
        s.frames(4);
        CHECK(no_errors());
        quick = quick_window();
        REQUIRE(quick);
        CHECK(quick->ScrollMax.y > 1.0f);
        CHECK(quick->Scroll.y == doctest::Approx(0.0f));
        login.quick_selected = 0;
        s.frames(3);
        quick = quick_window();
        REQUIRE(quick);
        CHECK(quick->Scroll.y == doctest::Approx(0.0f));
        login.show_character = true;
        login.scene = true;
        login.scene_side = true;

        // Font Size 75 and 200 percent with a long name: no Lua error, the card stays inside the window, and the name
        // (clipped with T.Fit) does not overlap the label at the right.
        const std::string long_name = "Zorblax" + std::string(72, 'a') + "thelongnamed";
        std::vector<std::string> long_names(7, "Normal");
        long_names[0] = long_name;
        use_profile(profile_with_characters(long_names, true));
        REQUIRE(luaL_dostring(s.lua.state(), "NAME_PREFIX = 'Z'") == LUA_OK);
        auto check_scale = [&](float scale) {
            ui::UiFontSetup fonts;
            fonts.text_scale = scale;
            ui::build_ui_fonts(fonts);
            reset_records();
            s.frames(4);
            CHECK(no_errors());
            ImGuiWindow* w = card();
            REQUIRE(w);
            CHECK(w->Pos.x >= -0.5f);
            CHECK(w->Pos.y >= -0.5f);
            CHECK(w->Pos.x + w->Size.x <= 1600.5f);
            CHECK(w->Pos.y + w->Size.y <= 900.5f);
            CHECK(w->Pos.x == doctest::Approx(16.0f).epsilon(0.01));
            CHECK(w->Size.x == doctest::Approx(550.0f).epsilon(0.01));
            CHECK(s.lua.run_for_test("", "return no_overlap()") == "true");
        };
        check_scale(0.75f);
        check_scale(2.0f);
    }
    ImGui::DestroyContext(ctx);
}
