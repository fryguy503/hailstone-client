// The modern inventory's paper-doll art (ui/modern/inventory.lua, lib/dollart.lua): Hailstone's own plate behind the
// worn slots and the character's class banner in the middle of them. Every packaged picture decodes under its
// content name; the Character page draws the plate and the banner of the character's class and asks for its next
// draw, the banner moves with the clock, another page draws neither, and a client without the packaged-art read
// draws the plain slots and is no more volatile than with the art. The art alone in a window of its own reads
// nothing that changes without its own redraw: the cached HUD keeps it until then.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "mock_server/harness.h"
#include "scratch_dir.h"
#include "ui/lua/lua_host.h"
#include "ui/ui_textures.h"

using namespace hailstone;
using namespace hailstone::test;
namespace fs = std::filesystem;

namespace {

fs::path ui_dir() { return fs::path(__FILE__).parent_path().parent_path() / "ui"; }

// A packaged picture: it decodes under its name (the hash of its size and pixels), is a tall portrait, and has
// the share of clear and of solid pixels `clear` and `solid` asks of it.
void check_picture(const fs::path& src, std::string_view relative, double clear, double solid) {
    CAPTURE(std::string(relative));
    const auto image = ui::read_interface_content(relative, src / relative);
    REQUIRE(image.has_value());
    CHECK(image->format == assets::PixelFormat::RGBA8);
    CHECK(image->width > 0);
    CHECK(image->height * 10 >= image->width * 18); // about 1:2, the doll's shape
    CHECK(image->height * 10 <= image->width * 23);
    const auto& pixels = image->mips.front();
    REQUIRE(pixels.size() == std::size_t(image->width) * image->height * 4);
    std::size_t clear_pixels = 0, solid_pixels = 0;
    for (std::size_t i = 3; i < pixels.size(); i += 4) {
        const auto alpha = static_cast<unsigned char>(pixels[i]);
        clear_pixels += alpha == 0;
        solid_pixels += alpha == 255;
    }
    const auto count = static_cast<double>(image->width) * image->height;
    CHECK(static_cast<double>(clear_pixels) / count >= clear);
    CHECK(static_cast<double>(solid_pixels) / count >= solid);
}

std::string run(lua_State* L, const char* code) {
    const int status = luaL_dostring(L, code);
    REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
    std::string out = lua_isnoneornil(L, -1) ? "" : luaL_tolstring(L, -1, nullptr);
    lua_settop(L, 0);
    return out;
}

// The windows drawn on every refresh, each with the call that makes it so ("none": every window can be kept).
std::string volatile_text(const ui::lua::LuaUi& lua) {
    std::string text;
    for (const auto& [window, call] : lua.volatile_windows()) text += (text.empty() ? "" : ", ") + window + " (" + call + ")";
    return text.empty() ? "none" : text;
}

} // namespace

TEST_CASE("Inventory (modern): the paper doll draws the plate and the character's class banner") {
    const fs::path src = ui_dir() / "modern";
    REQUIRE(fs::exists(src / "inventory.lua"));
    ScratchDir scratch("inventory_doll_art_test");

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Rig rig;
        REQUIRE(rig.to_zone());
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &rig.game;
        host.conn = &rig.conn;
        app::UiApi api(host);
        api.load_layout(scratch.path() / "defaults.ini", scratch.path() / "UI_Test_Server.ini", {});
        ui::lua::LuaUi lua(src, scratch.path() / "modern.txt");
        lua.set_entry_scripts({"inventory.lua"});
        lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
        lua.set_paint_listener([&](std::string_view window, bool kept) { api.window_painted(window, kept); });
        lua_State* L = lua.state();
        const auto frame = [&](float dt) {
            ImGui::GetIO().DisplaySize = ImVec2(1280, 800);
            ImGui::GetIO().DeltaTime = dt;
            api.begin_frame();
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
        };

        // The packaged pictures: the plate and sixteen class banners (each cut out, so most of it is clear).
        REQUIRE(luaL_dostring(L, "dollart = dofile('lib/dollart.lua')") == LUA_OK);
        check_picture(src, run(L, "return dollart.PLATE").c_str(), 0.0, 0.9);
        CHECK(run(L, "return #dollart.EMBLEMS") == "16");
        for (int id = 1; id <= 16; ++id) {
            check_picture(src, run(L, ("return dollart.EMBLEMS[" + std::to_string(id) + "]").c_str()).c_str(), 0.2, 0.1);
        }

        // Watch the draws of the window: the pictures it reads and draws, and when it asks to be drawn again.
        static int fake_texture = 0;
        lua_pushlightuserdata(L, &fake_texture);
        lua_setglobal(L, "FAKE_TEX");
        REQUIRE(luaL_dostring(L, R"(
            seen = { images = {}, redraws = {}, asked = {} }
            local draw, redraw = ui.DrawImage, ui.RedrawIn
            ui.DrawImage = function(tex, x0, y0, x1, y1, ...)
              seen.images[#seen.images + 1] = { tex = tex, x0 = x0, y0 = y0, x1 = x1, y1 = y1, a = select(8, ...) }
              return draw(tex, x0, y0, x1, y1, ...)
            end
            ui.RedrawIn = function(seconds)
              seen.redraws[#seen.redraws + 1] = seconds
              return redraw(seconds)
            end
            hs.UI.assets.InterfaceImageByHash = function(name)
              seen.asked[#seen.asked + 1] = name
              return FAKE_TEX, 256, 512
            end
            local label = hs.UI.character.Label
            class_label_text = "Necromancer"
            hs.UI.character.Label = function(t)
              if t == 3 then return class_label_text end
              return label(t)
            end)") == LUA_OK);
        const auto clear_seen = [&] { REQUIRE(luaL_dostring(L, "seen.images, seen.redraws, seen.asked = {}, {}, {}") == LUA_OK); };
        api.show("InventoryWindow", true);
        for (int i = 0; i < 3; ++i) frame(1.0f / 60.0f);
        clear_seen();
        frame(1.0f / 60.0f);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK(run(L, "return #seen.asked") == "2");
        CHECK(run(L, "return seen.asked[1] == dollart.PLATE and seen.asked[2] == dollart.EMBLEMS[11]") == "true");
        CHECK(run(L, "return #seen.images") == "2");
        CHECK(run(L, "return #seen.redraws") == "1");
        CHECK(run(L, "return seen.redraws[1] == dollart.INTERVAL") == "true");
        // The plate lies under the whole grid and the banner, drawn over it, keeps the pictures' shape inside it.
        CHECK(run(L, R"(
            local plate, banner = seen.images[1], seen.images[2]
            if plate.x0 >= banner.x0 or plate.y0 >= banner.y0 or plate.x1 <= banner.x1 or plate.y1 <= banner.y1 then
              return "the banner is not inside the plate"
            end
            local w, h = banner.x1 - banner.x0, banner.y1 - banner.y0
            if math.abs(w / h - 256 / 512) > 0.002 then return "the banner is not 256 x 512" end
            if w < 40 or h < 80 then return "the banner is too small" end
            return "ok")") == "ok");
        const std::string first_y = run(L, "return seen.images[2].y0");

        // On a multiclass server the label has one class per line: the first class picks the banner.
        REQUIRE(luaL_dostring(L, "class_label_text = 'Warrior\\nCleric'") == LUA_OK);
        clear_seen();
        frame(1.0f / 60.0f);
        CHECK(run(L, "return #seen.asked") == "2");
        CHECK(run(L, "return seen.asked[1] == dollart.PLATE and seen.asked[2] == dollart.EMBLEMS[1]") == "true");
        CHECK(run(L, "return #seen.images") == "2");
        REQUIRE(luaL_dostring(L, "class_label_text = 'Necromancer'") == LUA_OK);
        frame(1.0f / 60.0f);

        // Inventory slot size preference: default 36 px keeps the window compact; raising it scales slots and window.
        clear_seen();
        frame(1.0f / 60.0f);
        const double default_plate_h = std::stod(run(L, "return seen.images[1].y1 - seen.images[1].y0"));
        CHECK(default_plate_h >= 310.0);
        CHECK(default_plate_h <= 322.0);
        REQUIRE(luaL_dostring(L, "ui.SetSetting('inventory.slot_size', '46')") == LUA_OK);
        for (int i = 0; i < 3; ++i) frame(1.0f / 60.0f);
        clear_seen();
        frame(1.0f / 60.0f);
        const double large_plate_h = std::stod(run(L, "return seen.images[1].y1 - seen.images[1].y0"));
        CHECK(large_plate_h >= 398.0);
        REQUIRE(luaL_dostring(L, "ui.SetSetting('inventory.slot_size', '36')") == LUA_OK);
        for (int i = 0; i < 3; ++i) frame(1.0f / 60.0f);

        // It moves with the clock: a few seconds later the banner floats somewhere else.
        for (int i = 0; i < 5; ++i) frame(0.5f);
        clear_seen();
        frame(1.0f / 60.0f);
        CHECK(run(L, "return #seen.images") == "2");
        CHECK(run(L, "return seen.images[2].y0") != first_y);
        // (the art asks for its next draw instead of reading what changes all the time: the window is no more volatile
        // with it than without it, compared below; the art alone in a window of its own is the next test case)
        lua.set_paint_cache(true, true);
        frame(1.0f / 60.0f);
        const std::string volatile_with_art = volatile_text(lua);

        // Another page draws neither picture.
        REQUIRE(luaL_dostring(L, "ui.SetSetting('test.inv.page', 'stats')") == LUA_OK);
        for (int i = 0; i < 3; ++i) frame(1.0f / 60.0f);
        clear_seen();
        frame(1.0f / 60.0f);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK(run(L, "return #seen.images") == "0");
        CHECK(run(L, "return #seen.redraws") == "0");
        CHECK(run(L, "return #seen.asked") == "0");

        // A client that cannot read the packaged pictures (the read is missing, or a picture fails its check):
        // the plain slots, and a window the art made no more volatile.
        REQUIRE(luaL_dostring(L, "ui.SetSetting('test.inv.page', 'character')") == LUA_OK);
        REQUIRE(luaL_dostring(L, "hs.UI.assets.InterfaceImageByHash = function() return nil end") == LUA_OK);
        for (int i = 0; i < 3; ++i) frame(1.0f / 60.0f);
        clear_seen();
        frame(1.0f / 60.0f);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK(run(L, "return #seen.images") == "0");
        CHECK(run(L, "return #seen.redraws") == "0");
        lua.set_paint_cache(true, true);
        frame(1.0f / 60.0f);
        CHECK(volatile_text(lua) == volatile_with_art);
        for (const auto& error : lua.load_status().errors) { MESSAGE(error); }
        CHECK(lua.load_status().errors.empty());
    }
    ImGui::DestroyContext(ctx);
}

// The art alone in a window of its own (hud_window_replay_test.cpp's rig, over ui/modern as its base): what it reads
// decides whether the cached HUD can keep it. It reads the clock and asks for its own next draw, so the window is
// kept as drawn until then, and drawn again when that time comes.
TEST_CASE("Inventory (modern): the paper doll's art is kept by the cached HUD until it asks to be drawn again") {
    ScratchDir scratch("doll_art_replay_test");
    fs::create_directories(scratch.path() / "ui");
    std::ofstream(scratch.path() / "ui" / "windows.lua") << R"lua(
local dollart = dofile("lib/dollart.lua")
ui.window("Doll art", function()
  art_draws = (art_draws or 0) + 1
  ui.SetNextWindowPos(10, 10)
  ui.SetNextWindowSize(220, 320)
  if ui.Begin("Doll art") then
    dollart.Draw(20, 20, 180, 280, 70, 40, 150, 260, 1, ui.Clock(), { 0.6, 0.4, 0.9 },
      FAKE_TEX, 256, 512, FAKE_TEX, 256, 512)
  end
  ui.End()
end)
)lua";

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Rig rig;
        REQUIRE(rig.to_zone());
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &rig.game;
        host.conn = &rig.conn;
        app::UiApi api(host);
        api.load_layout(scratch.path() / "defaults.ini", scratch.path() / "UI_Test_Server.ini", {});
        ui::lua::LuaUi lua(scratch.path() / "ui", scratch.path() / "modern.txt", {ui_dir() / "modern"});
        lua.set_entry_scripts({"windows.lua"});
        lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
        lua_State* L = lua.state();
        static int fake_texture = 0;
        lua_pushlightuserdata(L, &fake_texture);
        lua_setglobal(L, "FAKE_TEX");
        const auto frame = [&](bool replay) {
            ImGui::GetIO().DisplaySize = ImVec2(1280, 800);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            api.begin_frame();
            ImGui::NewFrame();
            lua.set_paint_cache(true, replay);
            lua.frame();
            ImGui::Render();
            lua.after_render();
        };

        frame(false); // drawn, and what it read is recorded
        CHECK(run(L, "return art_draws") == "1");
        CHECK(volatile_text(lua) == "none");
        frame(true); // nothing it read has changed: kept as it was drawn
        CHECK(run(L, "return art_draws") == "1");
        CHECK(lua.paint_stats().kept == 1);
        // It asked for its next draw (dollart.INTERVAL): a routine refresh before then shows nothing new, and the one
        // after it draws the art again.
        const auto now = std::chrono::steady_clock::now();
        CHECK_FALSE(lua.paint_needed(now));
        CHECK(lua.paint_needed(now + std::chrono::milliseconds(101)));
        for (const auto& error : lua.load_status().errors) { MESSAGE(error); }
        CHECK(lua.load_status().errors.empty());
    }
    ImGui::DestroyContext(ctx);
}
