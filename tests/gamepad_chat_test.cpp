// The gamepad pack's chat (ui/gamepad/chat.lua, chatsettings.lua, the chat pages of options.lua) over Dear ImGui
// with no renderer: tabs, the channel list, reply and history, the links on screen, paging, Chat Settings (which
// stands in for the Chat Window Manager) and the Options pages for the chat's filters and colours.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "net/zone_packets.h"
#include "ui_pack_session.h"

namespace {

// forcedKey: the W.list row under that ID (its rowKey, or "<list id>:<n>") reports one click; forcedId: the button
// with that ID does. submitted: what went to hs.ChatSubmit. padPress: the pad button that went down this frame (a
// connected pad in menu mode).
constexpr const char* kHooks = R"lua(
forcedKey, forcedId, idStack, submitted, padPress, drawn = nil, nil, {}, {}, nil, {}
local push, pop, button, drawText = ui.PushID, ui.PopID, ui.InvisibleButton, ui.DrawText
ui.PushID = function(id, ...) idStack[#idStack + 1] = id return push(id, ...) end
ui.PopID = function(...) idStack[#idStack] = nil return pop(...) end
ui.InvisibleButton = function(id, ...)
  local hit = button(id, ...)
  if forcedId == id then forcedId = nil return true end
  if id == "##row" and forcedKey ~= nil and idStack[#idStack] == forcedKey then forcedKey = nil return true end
  return hit
end
ui.DrawText = function(x, y, r, g, b, a, text, ...)
  if type(text) == "string" then drawn[text] = ui.GetFrameCount() end
  return drawText(x, y, r, g, b, a, text, ...)
end
hs.ChatSubmit = function(slot, line) submitted[#submitted + 1] = line end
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
}
function drewRecently(text) return drawn[text] ~= nil and ui.GetFrameCount() - drawn[text] <= 2 end
)lua";

struct PackFixture {
    test::ScratchDir scratch{"gamepad_chat_test"};
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{nullptr, ImGui::DestroyContext};
    std::unique_ptr<Session> s;

    explicit PackFixture(std::initializer_list<std::pair<const char*, const char*>> settings = {}) {
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
                 fs::copy_options::recursive);
        ctx.reset(ImGui::CreateContext());
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        s = std::make_unique<Session>(dir, "gamepad");
        s->host.layout_setting = [this](std::string_view key) { return s->lua.setting(key); };
        s->host.set_layout_setting = [this](std::string_view key, std::string_view value) {
            s->lua.set_setting(key, value);
        };
        for (const auto& [key, value] : settings) REQUIRE(s->lua.set_setting(key, value));
        s->frames(2); // (the pack's state exists)
        run(kHooks);
    }
    ~PackFixture() { s.reset(); }

    std::string run(const std::string& code) {
        lua_State* L = s->lua.state();
        const int rc = luaL_dostring(L, code.c_str());
        INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
        const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
        lua_settop(L, 0);
        return result;
    }
    void press(const char* button) {
        run(std::string("padPress = '") + button + "'");
        s->frames(1);
        run("padPress = nil");
        s->frames(2);
    }
    void click_row(const std::string& key) {
        run("forcedKey = '" + key + "'");
        s->frames(2);
    }
    void click(const std::string& id) {
        run("forcedId = '" + id + "'");
        s->frames(2);
    }
    // The mouse wheel over the middle of the screen (the centred window's list): its rows scroll by three a notch.
    void wheel(float notches) {
        ImGui::GetIO().AddMousePosEvent(s->display_size.x / 2, s->display_size.y / 2);
        s->frames(1);
        ImGui::GetIO().AddMouseWheelEvent(0, notches);
        s->frames(2);
    }
    bool no_errors() const { return ImGui::FindWindowByName("UI errors") == nullptr; }
};

} // namespace

TEST_CASE("UI packs (gamepad): Chat Settings stands in for the Chat Window Manager and edits tabs") {
    namespace tabs = app::chat_tabs;
    PackFixture f;
    auto& s = *f.s;
    s.frames(2);
    // The pack draws the manager's screen, so /chatmanager opens it here (client_app_commands.cpp: UiApi::replaces).
    CHECK(s.api.replaces("ChatWindowManagerWindow"));
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(3);
    REQUIRE(ImGui::FindWindowByName("Chat Settings") != nullptr);
    REQUIRE(f.no_errors());

    // The Tab page edits the main tab: Always Chat Here, its timestamps, a new tab in its window.
    const auto main_always = [&] { return f.run("return tostring(select(2, hs.UI.chat.ManagerState(-1)).tabs[1].always)"); };
    const std::string always = main_always();
    f.click_row("always");
    CHECK(main_always() != always);
    CHECK(tabs::timestamps(1) == "off");
    f.click_row("time"); // (A steps a choice forward)
    CHECK(tabs::timestamps(1) == "12h-seconds");
    const auto before = tabs::group(1).tabs.size();
    f.wheel(-20); // (the last rows)
    f.click_row("newtab");
    REQUIRE(tabs::group(1).tabs.size() == before + 1);
    const int added = tabs::group(1).tabs.back();

    // Renaming types on the on-screen keys: the new tab (now the one edited) gets "q" added to its name.
    const std::string old_name(tabs::tab(added).title);
    f.wheel(20); // (back to the first rows)
    f.click_row("rename");
    f.click("##kb2_1"); // (q)
    f.click("##kbok");
    CHECK(tabs::tab(added).title == old_name + "q");

    // The Filters page sends a kind of message to the edited tab.
    s.api.show("ChatWindowManagerWindow", false);
    s.frames(2);
    REQUIRE(s.lua.set_setting("test.chatsettings.page", "Filters"));
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(3);
    f.run("chatSettingsTest = " + std::to_string(added));
    const std::string id = f.run(R"lua(
local _, state = hs.UI.chat.ManagerState(-1)
local tab = state.tabs[chatSettingsTest]
local _, available = hs.UI.chat.ManagerFilters(tab.slot, tab.serial, 0, "")
return available[1] and tostring(available[1].id) or ""
)lua");
    REQUIRE_FALSE(id.empty());
    f.run("GPSTATE.chatSettingsTab = " + std::to_string(added));
    s.api.show("ChatWindowManagerWindow", false);
    s.frames(2);
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(3);
    f.click_row("filter:" + id);
    CHECK(f.run(R"lua(
local _, state = hs.UI.chat.ManagerState(-1)
local tab = state.tabs[chatSettingsTest]
local here = hs.UI.chat.ManagerFilters(tab.slot, tab.serial, 0, "")
for _, entry in ipairs(here) do if tostring(entry.id) == ')lua" + id + R"lua(' then return "here" end end
return "elsewhere"
)lua") == "here");

    // Closing it: B (the pad) puts the screen away.
    f.press("b");
    CHECK_FALSE(s.api.shown("ChatWindowManagerWindow"));
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Chat Settings changes all tabs in one window and keeps individual overrides") {
    namespace tabs = app::chat_tabs;
    PackFixture f({{"test.chatsettings.page", "Windows"}});
    auto& s = *f.s;
    s.host.option_choices = [](std::string_view option) {
        return option == "font_face" ? std::vector<std::string>{"Default", "Roboto"} : std::vector<std::string>{};
    };
    const int extra = tabs::new_tab(1, "Social");
    REQUIRE(extra != 0);
    REQUIRE(tabs::new_window("Other") != 0);
    REQUIRE(tabs::select(1, 1));
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(3);
    f.click_row("wsize:1");
    CHECK(s.lua.setting("chat.tabFont.1") == "14");
    f.click_row("wfont:1");
    f.click_row("wfont:1");
    f.click_row("wface:1");
    f.click_row("wtime:1");
    f.click_row("whighlight:1");
    f.run(R"lua(
local _, state = hs.UI.chat.ManagerState(-1)
assert(drewRecently("20 px bold (style 5)"))
for _, tab in pairs(state.tabs) do
  if tab.window == 1 then
    assert(tab.font == 5 and tab.face == "Roboto" and tab.time == "12h-seconds" and tab.highlight == false)
  else
    assert(tab.font == 3 and tab.face == "" and tab.time == "off" and tab.highlight)
  end
end
)lua");
    s.api.show("ChatWindowManagerWindow", false);
    s.frames(2);
    REQUIRE(s.lua.set_setting("test.chatsettings.page", "Tab"));
    f.run("GPSTATE.chatSettingsTab = " + std::to_string(extra));
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(3);
    f.click_row("font");
    f.click_row("face");
    CHECK(tabs::group(1).selected == 1);
    s.api.show("ChatWindowManagerWindow", false);
    s.frames(2);
    REQUIRE(s.lua.set_setting("test.chatsettings.page", "Windows"));
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(3);
    REQUIRE(f.run("return tostring(drewRecently('Mixed'))") == "true");
    f.click_row("wface:1"); // Mixed to UI default leaves the two sizes alone.
    f.run(R"lua(
local _, state = hs.UI.chat.ManagerState(-1)
assert(state.tabs[1].font == 5 and state.tabs[GPSTATE.chatSettingsTab].font == 6)
assert(state.tabs[1].face == "" and state.tabs[GPSTATE.chatSettingsTab].face == "")
)lua");
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Chat Log and ticker use the selected tab's font and highlight preferences") {
    namespace tabs = app::chat_tabs;
    PackFixture f;
    auto& s = *f.s;
    const int extra = tabs::new_tab(1, "Social");
    REQUIRE(extra != 0);
    f.run(R"lua(
local _, state = hs.UI.chat.ManagerState(-1)
local tab = state.tabs[state.windows[1].selected]
assert(hs.UI.chat.ManagerAction("font", tab.slot, tab.serial, 5))
assert(hs.UI.chat.ManagerAction("face", tab.slot, tab.serial, "Roboto"))
local push, circle = ui.PushChatFont, ui.DrawCircleFilled
ui.PushChatFont = function(style, face)
  logFont = style .. "/" .. face
  return push(style, face)
end
ui.DrawCircleFilled = function(x, y, radius, r, g, b, ...)
  if r == 17/255 and g == 34/255 and b == 51/255 then marker = true end
  return circle(x, y, radius, r, g, b, ...)
end
)lua");
    s.view.add(ui::ChatChannel::Say, "Social ticker");
    s.view.lines.back().window = tabs::tab(extra).serial;
    s.frames(3);
    CHECK(f.run("return logFont") == "5/Roboto");
    REQUIRE(tabs::set_color(1, 0x112233));
    s.view.add(ui::ChatChannel::Say, "Main message");
    f.run("logFont = nil GPSTATE.chatOpen = true");
    s.frames(3);
    CHECK(f.run("return logFont") == "5/Roboto");
    CHECK(f.run("return tostring(marker == true)") == "true");
    REQUIRE(tabs::set_highlight(1, false));
    f.run("marker = false");
    s.frames(3);
    CHECK(tabs::tab(1).unread);
    CHECK(f.run("return tostring(marker)") == "false");
    f.press("lb");
    CHECK(f.run("return logFont") == "3/");
    REQUIRE(s.lua.set_setting("chat.tabFont.1", "30"));
    for (int i = 0; i < 5; ++i) REQUIRE(tabs::new_tab(1, "Very Long Label") != 0);
    REQUIRE(tabs::new_tab(1, "End") != 0);
    s.frames(3);
    CHECK(f.run("return tostring(drewRecently('End'))") == "true");
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Chat Settings' Bubbles page changes the overhead bubbles") {
    PackFixture f;
    auto& s = *f.s;
    if (f.run("return tostring(hs.UI.Supports('chat', 'BubbleSettings'))") != "true") return;
    REQUIRE(s.lua.set_setting("test.chatsettings.page", "Bubbles"));
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(3);
    const auto enabled = [&] {
        return f.run("local _, view = hs.UI.chat.BubbleSettings(-1) return tostring(view.enabled)");
    };
    const std::string was = enabled();
    f.click_row("b:enabled");
    CHECK(enabled() != was);
    const auto size = [&] { return f.run("local _, view = hs.UI.chat.BubbleSettings(-1) return tostring(view.size)"); };
    const std::string old_size = size();
    f.wheel(-5); // (the sizes, past the switches and choices)
    f.click_row("b:size"); // (A steps a number up)
    CHECK(size() != old_size);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): the Chat Log steps through tabs, picks a channel, replies and recalls lines") {
    namespace tabs = app::chat_tabs;
    PackFixture f;
    auto& s = *f.s;
    REQUIRE(tabs::new_tab(1, "Social") != 0);
    f.run("GPSTATE.chatOpen = true");
    s.frames(4);
    REQUIRE(ImGui::FindWindowByName("Chat Log") != nullptr);
    const int first = tabs::group(1).selected;
    f.press("rb");
    CHECK(tabs::group(1).selected != first);
    f.press("lb");
    CHECK(tabs::group(1).selected == first);

    // X lists where plain text goes: the tab's Channel menu, then Shout and Reply. Its second item becomes the
    // tab's outgoing channel; Shout puts its command before a phrase.
    f.press("x");
    f.click_row("##channels:2");
    CHECK(f.run(R"lua(
local _, state = hs.UI.chat.ManagerState(-1)
local tab = state.tabs[)lua" + std::to_string(first) + R"lua(]
return tostring(tab.channel == state.channels[2].id)
)lua") == "true");
    const std::string shout = f.run("return tostring(#select(2, hs.UI.chat.ManagerState(-1)).channels + 1)");
    f.press("x");
    f.click_row("##channels:" + shout);
    f.click("##q1"); // Hail
    CHECK(f.run("return submitted[#submitted] or ''") == "/shout Hail");

    // Reply asks the client for the last tell's line (hs.UI.chat.CycleReply); Older the line sent before.
    f.run(R"lua(
chatInput = nil
hs.ChatCycleReply = function(text, back) replyAsked = text return "/tell Bob " end
hs.ChatHistory = function(slot, older) return older and "/say earlier" or "" end
local input = ui.InputText
ui.InputText = function(id, text, ...)
  if id == "##chatinput" then chatInput = text end
  return input(id, text, ...)
end
)lua");
    f.click("##reply");
    s.frames(2);
    CHECK(f.run("return replyAsked or ''") == "/tell ");
    CHECK(f.run("return chatInput or ''") == "/tell Bob ");
    f.click("##older");
    s.frames(1);
    CHECK(f.run("return chatInput or ''") == "/say earlier");
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): the Chat Log acts on a player's name and pages its lines") {
    PackFixture f;
    auto& s = *f.s;
    for (int i = 0; i < 80; ++i) s.view.add(ui::ChatChannel::Say, "line " + std::to_string(i));
    s.view.add(ui::ChatChannel::Tell, "Bob tells you, 'hi'", 0, 257, "Bob");
    f.run("GPSTATE.chatOpen = true");
    s.frames(4);
    // A on the log lists the links on screen; the player's name opens Tell, Target and Invite.
    f.click("##log");
    CHECK(f.run("return tostring(drewRecently('Links on screen'))") == "true");
    CHECK(f.run("return tostring(drewRecently('Player: Bob'))") == "true");
    f.click_row("##links:1");
    f.click_row("##player:2"); // Target
    CHECK(f.run("return submitted[#submitted] or ''") == "/target Bob");
    f.click_row("##links:1");
    f.click_row("##player:3"); // Invite
    CHECK(f.run("return submitted[#submitted] or ''") == "/invite Bob");
    f.press("b"); // back from the links to the quick chat
    f.press("b"); // closes the log
    // The Page Up key for this window (hs.UI.chat.Page) scrolls a page up.
    f.run("GPSTATE.chatOpen = true pageOnce = true local page = hs.ChatPage "
          "hs.ChatPage = function(slot) if pageOnce then pageOnce = false return -1 end return page(slot) end");
    s.frames(3);
    CHECK(f.run(R"lua(
for text, at in pairs(drawn) do
  if text:match("^%d+ lines up$") and ui.GetFrameCount() - at <= 1 then return "scrolled" end
end
return "at the end"
)lua") == "scrolled");
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Chat Log search jumps across windows and keeps the original draft") {
    namespace tabs = app::chat_tabs;
    PackFixture f;
    auto& s = *f.s;
    const int frame = tabs::new_window("Messages");
    REQUIRE(frame != 0);
    const int other = tabs::group(frame).selected;
    const int guild = tabs::new_tab(frame, "Guild");
    REQUIRE(guild != 0);
    REQUIRE(tabs::select(frame, other));
    const auto serial = tabs::tab(guild).serial;
    s.view.add(ui::ChatChannel::Say, "Quest");
    s.view.add_chat_group("Party", {"Greetings", "Qtarget"});
    s.view.lines.back().window = serial;
    const auto seq = s.view.lines.back().seq;
    for (int i = 0; i < 80; ++i) {
        s.view.add(ui::ChatChannel::Say, "after" + std::to_string(i));
        s.view.lines.back().window = serial;
    }
    f.run(R"lua(
GPSTATE.chatOpen = true
local input = ui.InputText
ui.InputText = function(id, text, ...)
  if id == "##chatinput" then draft = text end
  return input(id, text, ...)
end
)lua");
    s.frames(4);
    f.press("y");
    f.click("##k2_2"); // w in the outgoing text
    CHECK(f.run("return draft") == "w");
    f.click("##chatsearch");
    f.click("##kb2_1"); // q on the search keyboard
    f.click("##kbok");
    REQUIRE(f.no_errors());
    REQUIRE(f.run("return tostring(drewRecently('2 matches · All tabs'))") == "true");
    CHECK(tabs::group(frame).selected == other);
    CHECK_FALSE(s.view.lines[1].group_expanded);
    f.click_row(std::to_string(serial) + ":" + std::to_string(seq) + ":2");
    s.frames(3);
    CHECK(tabs::group(frame).selected == guild);
    CHECK(s.view.lines[1].group_expanded);
    CHECK(f.run("return tostring(drewRecently('Qtarget') and drewRecently('after0') and not drewRecently('after79'))") ==
          "true");
    f.press("rb");
    CHECK(f.run("return tostring(drewRecently('2 / 2 matches · All tabs'))") == "true");
    f.press("lb");
    CHECK(f.run("return tostring(drewRecently('1 / 2 matches · All tabs'))") == "true");
    for (int i = 0; i < 60; ++i) {
        s.view.add(ui::ChatChannel::Say, "Qmore" + std::to_string(i));
        s.view.lines.back().window = serial;
    }
    s.frames(4);
    // The newest match is in the results pane. Its presence alongside the original hit and its non-matching
    // neighbour proves that the log stayed on the hit even after it left the visible page of results.
    CHECK(f.run("return tostring(drewRecently('Qtarget') and drewRecently('after0') and drewRecently('Qmore59'))") ==
          "true");
    f.press("rb"); // across a page of results
    CHECK(f.run("return tostring(drewRecently('62 / 62 matches · All tabs'))") == "true");
    f.press("lb");
    f.click("##chatlive");
    s.frames(3);
    CHECK(f.run("return tostring(drewRecently('Quest'))") == "true");
    CHECK(f.run("return draft") == "w");
    CHECK(f.run("return tostring(#submitted)") == "0");

    // Closing and reusing the draft's tab while searching cannot redirect the pending line.
    const int draft_tab = tabs::new_tab(1, "Draft");
    REQUIRE(draft_tab != 0);
    REQUIRE(tabs::select(1, draft_tab));
    s.frames(3);
    f.click("##chatsearch");
    f.click("##kb2_1");
    f.click("##kbok");
    f.press("rb");
    REQUIRE(tabs::close(draft_tab));
    REQUIRE(tabs::new_tab(1, "Replacement") == draft_tab);
    f.click("##chatlive");
    f.click("##send");
    s.frames(2);
    CHECK(f.run("return draft") == "w");
    CHECK(f.run("return tostring(#submitted)") == "0");
    f.click("##kchannel");
    f.click_row("##channels:2");
    f.click("##send");
    CHECK(f.run("return tostring(#submitted)") == "1");
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Chat Log search button follows the Chat-wide setting") {
    PackFixture f({{"test.chatsettings.page", "Chat-wide"}});
    auto& s = *f.s;
    f.run("GPSTATE.chatOpen = true");
    s.frames(4);
    const auto visible = [&] { return f.run("return tostring(drewRecently('Search chat'))"); };
    REQUIRE(visible() == "true");
    const auto toggle = [&] {
        s.api.show("ChatWindowManagerWindow", true);
        s.frames(3);
        REQUIRE(f.run("return tostring(drewRecently('Show search button'))") == "true");
        f.click_row("search-button");
        s.api.show("ChatWindowManagerWindow", false);
        s.frames(4);
    };
    toggle();
    CHECK(visible() == "false");
    f.press("y"); // The same preference applies above the keyboard.
    CHECK(visible() == "false");
    toggle();
    REQUIRE(visible() == "true");
    f.click("##chatsearch");
    f.click("##kb2_1");
    f.click("##kbok");
    REQUIRE(f.run("return tostring(drewRecently('No matches in any tab'))") == "true");
    toggle();
    CHECK(f.run("return tostring(drewRecently('No matches in any tab'))") == "true");
    f.click("##chatlive");
    s.frames(3);
    CHECK(visible() == "false");
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Chat Log search handles stale matches and only draws its visible results") {
    PackFixture f;
    auto& s = *f.s;
    for (int i = 0; i < 250; ++i) s.view.add(ui::ChatChannel::Say, "q" + std::to_string(i));
    f.run("GPSTATE.chatOpen = true");
    const auto per_frame = [&](const char* phase) {
        s.frames(30);
        const auto before = s.lua.allocated_bytes();
        const auto start = std::chrono::steady_clock::now();
        s.frames(60);
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto bytes = (s.lua.allocated_bytes() - before) / 60;
        MESSAGE("Gamepad chat " << std::string(phase) << " " << bytes << " Lua bytes/frame, "
                << std::chrono::duration<double, std::micro>(elapsed).count() / 60 << " us/frame");
        return bytes;
    };
    const auto quick = per_frame("quick");
    f.click("##chatsearch");
    f.click("##kb2_1");
    f.click("##kbok");
    REQUIRE(f.run("return tostring(drewRecently('250 matches · All tabs'))") == "true");
    const auto search = per_frame("results");
    CHECK(search < quick + 1500);
    f.press("rb");
    REQUIRE(f.run("return tostring(drewRecently('1 / 250 matches · All tabs'))") == "true");
    REQUIRE(app::chat_tabs::clear(1));
    s.frames(3);
    CHECK(f.run("return tostring(drewRecently('No matches in any tab'))") == "true");
    f.press("b");
    CHECK(f.run("return tostring(GPSTATE.chatOpen and drewRecently('Search chat'))") == "true");
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options lists the chat's filters and opens the picker on a chat colour") {
    PackFixture f({{"options.section", "Chat Filters"}}); // (the page saved is read as the pack loads)
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    const auto settings = s.conn.chat_filters().settings;
    f.click_row("chat-filter:0"); // A steps the first kind of message to its next setting
    CHECK(s.conn.chat_filters().settings != settings);
    f.press("rb"); // Chat Colors
    f.click_row("chat-color:0");
    CHECK(s.api.shown("ColorPickerWnd"));
    CHECK(f.no_errors());
}

// The stock Friends and Raid windows' lists, as the tell list reads them (hs.ListInfo / hs.ListRow).
constexpr const char* kSocialLists = R"lua(
local info, row = hs.ListInfo, hs.ListRow
FRIENDS = { { "Aldric" }, { "srv.Brenna" } }
RAID = { RAID_PlayerList = { { "1", "Caldor" }, { "1", "Dara" } }, RAID_NotInGroupPlayerList = { { "", "Eldon" } } }
hs.ListInfo = function(w, l, ...)
  if w == "FriendsWindow" and l == "FriendsList" then return #FRIENDS, 1, -1 end
  if w == "RaidWindow" and RAID[l] then return #RAID[l], 6, -1 end
  return info(w, l, ...)
end
hs.ListRow = function(w, l, r, ...)
  if w == "FriendsWindow" and l == "FriendsList" then return FRIENDS[r + 1] end
  if w == "RaidWindow" and RAID[l] then return RAID[l][r + 1] end
  return row(w, l, r, ...)
end
chatInput = nil
local input = ui.InputText
ui.InputText = function(id, text, ...)
  if id == "##chatinput" then chatInput = text end
  return input(id, text, ...)
end
)lua";

TEST_CASE("UI packs (gamepad): the Chat Log's Tell lists friends and raid members to start a tell to") {
    PackFixture f;
    auto& s = *f.s;
    f.run(kSocialLists);
    f.run("GPSTATE.chatOpen = true");
    s.frames(4);
    REQUIRE(ImGui::FindWindowByName("Chat Log") != nullptr);

    // Tell (beside Reply) lists the friends, then the raid's members (both of its lists); nobody told us yet.
    f.click("##tell");
    CHECK(f.run("return tostring(drewRecently('Send a tell to'))") == "true");
    CHECK(f.run("return tostring(drewRecently('Friend: Aldric'))") == "true");
    CHECK(f.run("return tostring(drewRecently('Raid: Caldor'))") == "true");
    CHECK(f.run("return tostring(drewRecently('Raid: Eldon'))") == "true");
    f.click_row("##tells:1"); // Aldric
    s.frames(1);
    CHECK(f.run("return chatInput or ''") == "/tell Aldric ");

    // A name from another server goes by ";tell", as the chat window's menu puts it (game::tell_menu_text).
    f.press("y"); // (the keys back to the quick chat)
    f.click("##tell");
    f.click_row("##tells:2"); // srv.Brenna
    s.frames(1);
    CHECK(f.run("return chatInput or ''") == ";tell srv.Brenna ");

    // X's list reaches it too (its last row), from the keys.
    f.press("x");
    const std::string last = f.run("return tostring(#select(2, hs.UI.chat.ManagerState(-1)).channels + 3)");
    f.click_row("##channels:" + last);
    CHECK(f.run("return tostring(drewRecently('Raid: Dara'))") == "true");
    f.click_row("##tells:4"); // Dara
    s.frames(1);
    CHECK(f.run("return chatInput or ''") == "/tell Dara ");

    // With no tells, no friends and no raid it says so; the row does nothing.
    f.run("FRIENDS = {} RAID = { RAID_PlayerList = {}, RAID_NotInGroupPlayerList = {} }");
    f.press("x");
    f.click_row("##channels:" + last);
    CHECK(f.run("return tostring(drewRecently('No tells, friends or raid members'))") == "true");
    f.click_row("##tells:1");
    CHECK(f.run("return tostring(drewRecently('Send a tell to'))") == "true");
    CHECK(f.no_errors());
}

// A tell to the player from `from` (OP_ChannelMessage on the tell channel): it joins the players to reply to.
void tell_from(Session& s, const char* from) {
    net::ChannelMessage tell;
    tell.sender = from;
    tell.target = "Me";
    tell.channel = 7;
    tell.language_skill = 100;
    tell.message = "hi";
    s.conn.receive_zone_packet_for_test(net::encode(tell));
}

TEST_CASE("UI packs (gamepad): the Chat Log's Tell list heads with the players to reply to, by name") {
    PackFixture f;
    auto& s = *f.s;
    f.run(kSocialLists);
    for (const char* from : {"Gorin", "Hela", "Ivo"}) tell_from(s, from);
    s.conn.last_tell_index() = 1; // Reply stepped back once
    f.run("GPSTATE.chatOpen = true");
    s.frames(4);
    REQUIRE(ImGui::FindWindowByName("Chat Log") != nullptr);

    // Newest first, as the chat window's Reply to... menu lists them, then the friends and the raid.
    f.click("##tell");
    CHECK(f.run(R"lua(
local order = {}
for _, text in ipairs({ "Reply: Ivo", "Reply: Hela", "Reply: Gorin", "Friend: Aldric", "Raid: Caldor" }) do
  order[#order + 1] = drewRecently(text) and text or "-"
end
return table.concat(order, ",")
)lua") == "Reply: Ivo,Reply: Hela,Reply: Gorin,Friend: Aldric,Raid: Caldor");
    // Listing them leaves Reply's place where it was.
    CHECK(s.conn.last_tell_index() == 1);

    // Picking one starts the tell line, as a friend's name does; Reply's place still stays.
    f.click_row("##tells:2"); // Hela
    s.frames(1);
    CHECK(f.run("return chatInput or ''") == "/tell Hela ");
    CHECK(s.conn.last_tell_index() == 1);
    f.press("y");
    f.click("##tell");
    f.click_row("##tells:4"); // Aldric, after the three
    s.frames(1);
    CHECK(f.run("return chatInput or ''") == "/tell Aldric ");

    // A new tell heads the list the next time it opens (a tell already there moves up).
    tell_from(s, "Gorin");
    f.press("y");
    f.click("##tell");
    f.click_row("##tells:1");
    s.frames(1);
    CHECK(f.run("return chatInput or ''") == "/tell Gorin ");
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): the Chat Log's Tell list allocates little a frame") {
    PackFixture f;
    auto& s = *f.s;
    f.run(kSocialLists);
    for (const char* from : {"Gorin", "Hela", "Ivo"}) tell_from(s, from);
    const auto per_frame = [&] {
        s.frames(60);
        const std::size_t before = s.lua.allocated_bytes();
        s.frames(120);
        return (s.lua.allocated_bytes() - before) / 120;
    };
    f.run("GPSTATE.chatOpen = true");
    s.frames(4);
    const std::size_t quick = per_frame();
    f.click("##tell");
    REQUIRE(f.run("return tostring(drewRecently('Friend: Aldric'))") == "true");
    REQUIRE(f.run("return tostring(drewRecently('Reply: Ivo'))") == "true");
    const std::size_t tells = per_frame();
    INFO("Lua bytes per frame: quick chat " << quick << ", tell list " << tells);
    CHECK(tells < quick + 1500);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Chat Settings combines chat windows, and a tab detaches again") {
    namespace tabs = app::chat_tabs;
    PackFixture f;
    auto& s = *f.s;
    REQUIRE(s.lua.set_setting("test.chatsettings.page", "Windows"));
    const int second = tabs::new_window();
    const int third = tabs::new_window();
    REQUIRE(second != 0);
    REQUIRE(third != 0);
    REQUIRE(tabs::new_tab(second, "Trade") != 0);
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());

    // The second window's Combine into (its first other window, until left / right picks another): A moves every
    // tab there (Modern's Combine into window..., the manager's combine-window).
    const auto from = tabs::group(second).tabs;
    const std::vector<int> moved(from.begin(), from.end());
    REQUIRE(moved.size() == 2);
    const int into = std::stoi(f.run("local _, st = hs.UI.chat.ManagerState(-1) "
                                     "for _, w in ipairs(st.windows) do if w.slot ~= " + std::to_string(second) +
                                     " then return tostring(w.slot) end end"));
    const auto into_before = tabs::group(into).tabs.size();
    f.wheel(-3); // past the main window's appearance rows
    f.click_row("wcombine:" + std::to_string(second));
    CHECK_FALSE(tabs::group(second).slot);
    CHECK(tabs::group(into).tabs.size() == into_before + 2);
    const auto now = tabs::group(into).tabs;
    for (int tab : moved) CHECK(std::find(now.begin(), now.end(), tab) != now.end());

    // Combine every window into the main one (asked first): every tab ends up there.
    f.wheel(20);
    f.click_row("wcombineall:1");
    f.click("##confirmyes");
    s.frames(2);
    int used = 0;
    for (int slot = 1; slot <= 32; ++slot) used += tabs::group(slot).slot ? 1 : 0;
    CHECK(used == 1);

    // Split back: the Tab page's Detach puts a tab in a window of its own again.
    s.api.show("ChatWindowManagerWindow", false);
    s.frames(2);
    REQUIRE(s.lua.set_setting("test.chatsettings.page", "Tab"));
    f.run("GPSTATE.chatSettingsTab = " + std::to_string(moved.back()));
    s.api.show("ChatWindowManagerWindow", true);
    s.frames(3);
    f.wheel(-20);
    f.click_row("detach");
    used = 0;
    for (int slot = 1; slot <= 32; ++slot) used += tabs::group(slot).slot ? 1 : 0;
    CHECK(used == 2);
    CHECK(f.no_errors());
}
