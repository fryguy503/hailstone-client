// The windows a headless box leaves to the display (app/box_windows.h): every window is the box's unless one of the
// display's lists names it, so a name there that is not a window of the pack (renamed, or its title written in place
// of its ui.window name) silently runs that window in the box. Each listed name must be one of the pack's windows.
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/box_windows.h"
#include "app/lua_ui.h"
#include "core/game_dir.h"
#include "net/game_connection.h"
#include "scratch_dir.h"
#include "ui/dev_screens.h"
#include "ui/lua/lua_host.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {

// The modern pack's own windows, as its scripts register them (no game folder: every script still loads).
std::vector<std::string> modern_windows() {
    test::ScratchDir scratch("hailstone_box_windows");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    std::vector<std::string> names;
    {
        GameDir game(dir / "game");
        net::GameConnection conn(game);
        ui::ChatView chat;
        app::UiHost host;
        host.game = &game;
        host.conn = &conn;
        host.chat = &chat;
        app::UiApi api(host);
        ui::lua::LuaUi lua(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "ui.txt");
        lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
        lua.frame(false); // (the first frame loads the scripts)
        for (auto& [name, tag] : lua.window_names())
            if (tag.empty()) names.push_back(std::move(name)); // (an add-on folder's window is always the box's)
    }
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
    return names;
}

} // namespace

TEST_CASE("Box windows: every name on the display's lists is a window of the modern pack") {
    const auto names = modern_windows();
    REQUIRE(names.size() > 100); // (the pack loaded)
    const auto is_window = [&](std::string_view w) {
        return std::ranges::any_of(names, [&](const std::string& n) { return app::detail::window_named(n, w); });
    };
    std::vector<std::string_view> gone;
    for (std::string_view w : app::kDisplayPackWindows)
        if (!is_window(w)) gone.push_back(w);
    for (std::string_view w : app::kBoxAlsoWindows)
        if (!is_window(w)) gone.push_back(w);
    for (std::string_view w : gone)
        MESSAGE("\"", w, "\" in src/app/box_windows.h is not a ui.window name of ui/modern (renamed? a title?)");
    CHECK(gone.empty());
}

TEST_CASE("Box windows: the box draws its own windows and those both draw; the display hides only the box's") {
    CHECK(app::box_window("Inventory", ""));
    CHECK(app::box_window("Bank", ""));
    CHECK_FALSE(app::box_window("Map", ""));
    CHECK_FALSE(app::box_window("Minimap", ""));
    // The cursor is the display's: what the box holds of its own comes in its frame (net::box::UiFrame::cursor).
    CHECK_FALSE(app::box_window("Cursor Item", ""));
    CHECK(app::display_window("Cursor Item"));
    CHECK(app::box_window("NetworkBarWindow", "")); // (the HUD is the box's)
    CHECK_FALSE(app::box_window("Chat 3", ""));         // (a numbered copy of a listed window)
    CHECK(app::box_window("Chat Window Manager", ""));   // (not a copy of "Chat")
    CHECK_FALSE(app::box_window("Item Display 2", "")); // (both draw it)
    CHECK(app::box_also_window("Item Display 2"));
    CHECK(app::box_window("Map", "someplugin")); // (an add-on folder's window reads the box's own state)
    CHECK(app::box_top_window("##gamemenu2"));
    CHECK_FALSE(app::box_top_window("Inventory"));
}

TEST_CASE("Box windows: on the display, a screen a shown box draws counts as presented, its C++ fallback off") {
    app::UiHost host;
    app::UiApi api(host);
    // No box: nothing presented (no pack drew anything), so the C++ fallbacks draw.
    CHECK_FALSE(api.replaces("TargetWindow"));
    CHECK_FALSE(api.replaces("MapViewWnd"));
    // A box shown, its windows drawn here (as ClientApp sets it): its screens are presented; the display's own still
    // ask its pack.
    host.box_presents = [](std::string_view screen) { return !app::display_screen(screen); };
    CHECK(api.replaces("TargetWindow"));
    CHECK(api.replaces("GroupWindow"));
    CHECK(api.replaces("ConfirmationDialogBox"));
    CHECK_FALSE(api.replaces("MapViewWnd"));
    CHECK_FALSE(api.replaces("BrowserWnd"));
    // The C++ windows' own check (ui::lua::replaces) answers the same through the window's replaced check.
    ui::lua::set_replaced_check([&api](std::string_view screen) { return api.replaces(screen); });
    CHECK(ui::lua::replaces("BuffWindow"));
    CHECK_FALSE(ui::lua::replaces("CompassWindow"));
    ui::lua::set_replaced_check({});
}
