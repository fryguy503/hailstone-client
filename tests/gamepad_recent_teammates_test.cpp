// Drive the shipped Gamepad menu and Friends pages over the real FriendsWindow. Only the
// pad and the button activations are synthetic, including the on-screen keyboard's keys.
#include <doctest/doctest.h>

#include "core/file_writer.h"
#include "core/frame_sections.h"
#include "core/ini_file.h"
#include "ui_pack_session.h"

TEST_CASE("UI packs (gamepad): recent teammates opens from the menu, changes views and edits private notes") {
    test::ScratchDir scratch("gamepad_recent_teammates");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad | ImGuiBackendFlags_RendererHasTextures;
    auto session = std::make_unique<Session>(dir, "gamepad");
    auto& s = *session;
    s.lua.set_entry_scripts({"mainmenu.lua", "friends.lua"});
    s.host.unix_time = [] { return std::int64_t{260}; };
    auto& history = s.conn.recent_teammates();
    const auto path = dir / "recent.ini";
    IniFile ini;
    ini.parse("[Group0]\nWhen=200\nZone=The Cairn\nName0=Aldric\nGuild0=Wayfarers\nLevel0=60\nClass0=1\n"
              "Race0=8\nGender0=0\nName1=Brenna\n[Group1]\nWhen=100\nZone=The Vale\nName0=Aldric\n");
    REQUIRE(ini.save(path));
    history.load(path);
    const auto run = [&](const std::string& code) { return s.lua.run_for_test("", code); };
    REQUIRE(run(R"lua(
        hs.gamepad = {
            connected = function() return true end,
            mode = function() return "menu" end,
            type = function() return "xbox" end,
            pressed = function(b) return b == press end,
            down = function(b) return b == press end,
            glyph = function(b) return b:upper() end,
            binding = function() return "" end,
            request_focus = function(w) ui.SetWindowFocus(w) end,
        }
        local button, text = ui.InvisibleButton, ui.DrawText
        ui.InvisibleButton = function(id, ...)
            local hit = button(id, ...)
            if id == click then
                if skip == 0 then click = nil return true end
                skip = skip - 1
            end
            return hit
        end
        ui.DrawText = function(x, y, r, g, b, a, label)
            if needle and tostring(label):find(needle, 1, true) then found = true end
            return text(x, y, r, g, b, a, label)
        end
        return true
    )lua") == "true");
    const auto click = [&](const std::string& id, int skip = 0) {
        run("click, skip = '" + id + "', " + std::to_string(skip));
        s.frames(3);
        REQUIRE_MESSAGE(run("return click == nil") == "true", id);
    };
    const auto press = [&](const std::string& button) {
        run("press = '" + button + "'");
        s.frames(1);
        run("press = nil");
        s.frames(2);
    };
    const auto drawn = [&](const std::string& text) {
        run("needle, found = [[" + text + "]], false");
        s.frames(1);
        return run("needle = nil return found") == "true";
    };
    const auto sample = [&](const std::string& label) {
        s.frames(30);
        core::frame_sections::take();
        core::frame_sections::take_bytes();
        constexpr int frames = 60;
        s.frames(frames);
        std::size_t total = 0;
        double ms = 0;
        for (const auto& [section, bytes] : core::frame_sections::take_bytes())
            if (std::string_view(section) == "Lua window Friends") total += bytes;
        for (const auto& [section, time] : core::frame_sections::take())
            if (std::string_view(section) == "Lua window Friends") ms += time;
        MESSAGE("Gamepad Friends " << label << ": " << total / frames << " bytes, " << ms * 1000 / frames << " us/frame");
        return total / frames;
    };
    const auto closed = sample("closed");
    const auto open_menu = [&] {
        press("menu");
        s.frames(20); // Gamepad ignores activation while the newly focused menu settles.
    };
    open_menu();
    REQUIRE(drawn("Augment Planner"));
    click("##tile3"); // Augment Planner, after Find Items
    CHECK(s.api.shown("AugmentManagerWnd"));
    open_menu();
    click("##tile3");
    CHECK_FALSE(s.api.shown("AugmentManagerWnd"));
    open_menu();
    click("##tile17"); // Recent Teammates, after Friends
    REQUIRE(s.api.shown("FriendsWindow"));
    REQUIRE(run("return hs.UI.windows.TabPage('FriendsWindow', 'Subwindows')") == "2");
    REQUIRE(drawn("The Cairn"));
    REQUIRE(drawn("Aldric  <Wayfarers>"));
    const auto open = sample("recent groups");
    CHECK(open < closed + 4096);
    click("##row"); // fold the latest group
    CHECK_FALSE(drawn("Brenna"));
    click("##row");
    REQUIRE(drawn("Brenna"));
    press("x"); // the expanded group heading still has the focus
    REQUIRE(run("return hs.UI.windows.Text('FriendsWindow', 'RecentDialog')") == "regroup");
    CHECK(drawn("2 selected"));
    click("##row");
    CHECK(drawn("1 selected"));
    press("b");
    CHECK(run("return hs.UI.windows.Text('FriendsWindow', 'RecentDialog')") == "");
    CHECK(s.api.shown("FriendsWindow"));

    press("y"); // one row per player
    click("##row");
    REQUIRE(drawn("Private note"));
    REQUIRE(run("return hs.UI.windows.Text('FriendsWindow', 'RecentTitle')") == "Aldric");
    click("##kb3_1"); // a
    click("##kbok");
    CHECK(history.note("Aldric") == "a");
    click("##row");
    click("##kbdel");
    press("b");
    CHECK(history.note("Aldric") == "a");
    CHECK(s.api.shown("FriendsWindow"));
    press("y"); // guild heading, then the player
    REQUIRE(drawn("Wayfarers"));
    click("##row");
    CHECK_FALSE(drawn("Aldric"));
    click("##row");
    click("##row", 1);
    click("##kbdel");
    click("##kbok");
    CHECK(history.note("Aldric").empty());
    press("lb");
    CHECK(run("return hs.UI.windows.TabPage('FriendsWindow', 'Subwindows')") == "1");
    press("rb");
    CHECK(drawn("The Cairn"));
    press("b");
    CHECK_FALSE(s.api.shown("FriendsWindow"));
    CHECK(s.lua.load_status().error_count == 0);
    CHECK(core::file_writer().flush(path));
}
