// The gamepad pack's chat (ui/gamepad/chat.lua, chatsettings.lua, the chat pages of options.lua) over Dear ImGui
// with no renderer: tabs, the channel list, reply and history, the links on screen, paging, Chat Settings (which
// stands in for the Chat Window Manager) and the Options pages for the chat's filters and colours.
#include <doctest/doctest.h>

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
