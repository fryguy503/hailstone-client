// A box's chat settings on its display (docs/research/headless-boxes.md "Which windows are the box's"): the box owns
// the chat windows' layout and sends it whole ([ChatManager] as the character's UI ini keeps it); the display's chat
// windows take it in place of their own, kept apart; a chat tab's menu opens where the settings are.
#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>

#include "app/chat_tabs.h"
#include "app/chat_tabs_command.h"
#include "app/lua_ui.h"
#include "core/game_dir.h"
#include "game/chat_windows.h"
#include "net/game_connection.h"
#include "scratch_dir.h"
#include "ui/dev_screens.h"

using namespace hailstone;
namespace tabs = app::chat_tabs;

TEST_CASE("Box chat layout: sent whole as the ini keeps it, taken back in place of the display's own, menus opened") {
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    test::ScratchDir dir("box_chat_layout");
    GameDir game_dir(dir.path());
    net::GameConnection conn(game_dir);
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &game_dir;
    host.conn = &conn;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout(dir.path() / "defaults.ini", dir.path() / "UI.ini", {});
    auto run = [&](std::string_view args) { app::run_chat_tabs_command(conn, args); };

    // The box's side: a tab made, the layout's revision moved, and the layout has it.
    const std::uint64_t before = api.chat_layout_revision();
    run("new Loot messages");
    const int loot = tabs::active_tab();
    REQUIRE(loot > 1);
    CHECK(api.chat_layout_revision() != before);
    const auto layout = api.chat_layout();
    const auto has = [&](std::string_view key, std::string_view value) {
        for (const auto& [k, v] : layout)
            if (k == key && v == value) return true;
        return false;
    };
    CHECK(std::ranges::any_of(layout, [](const auto& kv) { return kv.first == "NumWindows"; }));
    CHECK(has("ChatWindow" + std::to_string(loot - 1) + "_Name", "Loot messages"));

    // The display's side: what it changed itself goes, the box's layout stands.
    run("rename Not the box's");
    CHECK(tabs::tab(loot).title == "Not the box's");
    api.take_chat_layout(layout);
    CHECK(tabs::tab(loot).title == "Loot messages");
    CHECK(api.chat_layout() == layout);

    // A chat tab's menu, opened where it was asked (in a box, for the display's right click).
    host.menus.clear();
    api.open_chat_menu(1, false, 30.0f, 40.0f);
    REQUIRE(host.menus.size() == 1);
    CHECK(host.menus.front().x == 30.0f);
    CHECK_FALSE(host.menus.front().rows.empty());
}

TEST_CASE("Box chat layout: lines held before the box's layout came are routed again by it") {
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    test::ScratchDir dir("box_chat_reroute");
    GameDir game_dir(dir.path());
    net::GameConnection conn(game_dir);
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &game_dir;
    host.conn = &conn;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout(dir.path() / "defaults.ini", dir.path() / "UI.ini", {});
    auto run = [&](std::string_view args) { app::run_chat_tabs_command(conn, args); };

    // The box's layout: a tab that takes the plugins' and scripts' output (their channel moved to it).
    const auto display_own = api.chat_layout();
    run("new Plugins");
    const int plugins = tabs::active_tab();
    REQUIRE(plugins > 1);
    auto box_layout = api.chat_layout();
    bool mapped = false;
    for (auto& [k, v] : box_layout)
        if (k == "ChannelMap" + std::to_string(game::kChatChannelCode)) {
            v = std::to_string(plugins - 1);
            mapped = true;
        }
    REQUIRE(mapped);

    // The display's own layout (no such tab) routes a plugin's line, come with the box's backlog, to its main window.
    api.take_chat_layout(display_own);
    view.add(ui::ChatChannel::System, "[E3] loaded", 0, 0, {}, true);
    (void)app::chat_visible_text(); // (routes what is pending)
    REQUIRE(view.lines.size() == 1);
    CHECK(view.lines.front().window == tabs::tab(1).serial);

    // The box's layout comes: the line is in its plugin tab now, not left where the display's layout put it.
    api.take_chat_layout(box_layout);
    REQUIRE(view.lines.size() == 1);
    CHECK(view.lines.front().text == "[E3] loaded");
    CHECK(view.lines.front().window == tabs::tab(plugins).serial);
}
