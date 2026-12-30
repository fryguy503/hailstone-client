// The gamepad pack's guild officer tools (ui/gamepad/guild.lua), the large dialog's voice controls, the social
// editor's suggestions and line moves, the browser's Open in your own browser, the searches typed on the keys, the
// map's markers and exits, and the login screen's box set pages, driven with a stand-in pad in menu mode over the
// shared Session.
#include <doctest/doctest.h>

#include "core/file_writer.h"
#include "platform/credentials.h"
#include "ui_pack_session.h"

namespace {

// The pad as hs.gamepad gives it: menu mode, `padPress` the button down this frame, the cross hotbar's slots bars 1..3,
// buttons 1..8. Text the pack draws is kept in `drawn`; buttons a test wants focused are focused as they are drawn
// (`focusId`, the focusNth-th of that id in a frame).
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
  local n = select('#', ...)
  drawn[#drawn + 1] = tostring(select(n, ...))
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
  for _, t in ipairs(drawn) do
    if t:find(text, 1, true) then return 'yes' end
  end
  return 'no'
end
)lua";

struct GamepadFixture {
    test::ScratchDir scratch;
    ImGuiContext* ctx = nullptr;
    std::unique_ptr<Session> s;

    explicit GamepadFixture(const char* name) : scratch(name) {
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
                 fs::copy_options::recursive);
        ctx = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        s = std::make_unique<Session>(dir, "gamepad");
        s->display_size = ImVec2(1920.0f, 1080.0f);
        run(kPadStub);
    }
    ~GamepadFixture() {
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
    // A, as ImGui's navigation takes it (the focused item's activation)
    void press_a() {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
        s->frames(1);
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
        s->frames(2);
    }
    // One frame's text, drawn afresh.
    std::string drawn_now(const char* text) {
        run("drawn = {}");
        s->frames(1);
        return run((std::string("return wasDrawn([[") + text + "]])").c_str());
    }
};

// A stock GuildManagementWnd: three members (Caldor offline), the eight ranks, two permissions (rank 2's Invite may
// not be changed), the Information page's channel; clicks, typed texts, list clicks and the tab page are recorded.
constexpr const char* kGuildStub = R"lua(
G = { clicks = {}, texts = {}, lclicks = {}, tab = 0 }
local MEMBERS = {
  { "Aldric", "60", "Warrior", "Officer", "", "", "qeynos", "Tank" },
  { "Brenna", "45", "Cleric", "Member", "A", "", "freport", "" },
  { "Caldor", "59", "Wizard", "Member", "", "01/02/26", "", "Nukes" },
}
local PERMS = { { "Invite", "X", "", colors = { [3] = { 0.5, 0.5, 0.5 } } }, { "Remove", "X", "X" } }
local shown, text, info, row, state, click, set, lclick, tab, settab = hs.WindowShown, hs.WindowText, hs.ListInfo,
  hs.ListRow, hs.ChildState, hs.ClickChild, hs.SetWindowText, hs.ListClick, hs.TabPage, hs.SetTabPage
local W = "GuildManagementWnd"
hs.WindowShown = function(w, ...) if w == W then return true end return shown(w, ...) end
hs.WindowText = function(w, c, ...)
  if w ~= W then return text(w, c, ...) end
  if c == "GuildName" then return "The Guild" end
  return G.texts[c] or (c == "ChannelInput" and "guildchat" or "")
end
hs.ListInfo = function(w, l, ...)
  if w ~= W then return info(w, l, ...) end
  if l == "MemberList" or l == "NoteList" or l == "TributeList" then return #MEMBERS, 8, G.selected or -1 end
  if l == "GT_Rank_List" then return 8, 3, -1 end
  if l == "GT_Permissions_List" then return #PERMS, 9, -1 end
  return 0, 0, -1
end
hs.ListRow = function(w, l, r, ...)
  if w ~= W then return row(w, l, r, ...) end
  if l == "MemberList" then return MEMBERS[r + 1] end
  if l == "NoteList" then return { MEMBERS[r + 1][1], "", "" } end
  if l == "TributeList" then return { MEMBERS[r + 1][1], "On", "On", "0", "" } end
  if l == "GT_Rank_List" then return { tostring(r + 1), "Rank" .. (r + 1), tostring(r) } end
  if l == "GT_Permissions_List" then return PERMS[r + 1] end
  return nil
end
hs.ChildState = function(w, c, ...)
  if w ~= W then return state(w, c, ...) end
  if c == "ShowOfflineButton" then return true, true end
  if c == "AltFlagButton" then return G.selected ~= nil, false end
  return true, false
end
hs.ClickChild = function(w, c, ...)
  if w ~= W then return click(w, c, ...) end
  G.clicks[#G.clicks + 1] = c
  return true
end
hs.SetWindowText = function(w, c, t, ...)
  if w ~= W then return set(w, c, t, ...) end
  G.texts[c] = t
  return true
end
hs.ListClick = function(w, l, r, b, col, ...)
  if w ~= W then return lclick(w, l, r, b, col, ...) end
  G.lclicks[#G.lclicks + 1] = l .. ":" .. r .. ":" .. b .. ":" .. tostring(col)
  if l == "MemberList" and b == "left" then G.selected = r end
  return true
end
hs.TabPage = function(w, c, ...) if w == W then return G.tab end return tab(w, c, ...) end
hs.SetTabPage = function(w, c, i, ...) if w == W then G.tab = i return true end return settab(w, c, i, ...) end
function clicked(c) for _, x in ipairs(G.clicks) do if x == c then return 'yes' end end return 'no' end
function listClicked(c) for _, x in ipairs(G.lclicks) do if x == c then return 'yes' end end return 'no' end
)lua";

// Types `keys` (the on-screen keyboard's key ids) and Done.
void type_keys(GamepadFixture& f, std::initializer_list<const char*> keys) {
    for (const char* key : keys) {
        f.run((std::string("focusId = '") + key + "'").c_str());
        f.s->frames(3);
        f.press_a();
    }
    f.run("focusId = '##kbok'");
    f.s->frames(3);
    f.press_a();
}

// Focuses the button `id` (the nth of that id in a frame) and presses A on it; the navigation cursor is shown, as a
// pad's earlier D-pad press would have shown it (ImGui takes the first A without it as showing it).
void focus_a(GamepadFixture& f, const char* id, int nth = 1) {
    f.run((std::string("focusId, focusNth = '") + id + "', " + std::to_string(nth) + " ui.SetNavCursorVisible(true)").c_str());
    f.s->frames(3);
    f.press_a();
}

} // namespace

TEST_CASE("UI packs (gamepad): the guild roster searches and sorts, flags an alt, and sets a public note") {
    GamepadFixture f("ui_gamepad_guild_roster_test");
    f.run(kGuildStub);
    f.s->frames(240);
    f.s->frames(10);
    REQUIRE(ImGui::FindWindowByName("Guild") != nullptr);
    CHECK(f.drawn_now("Caldor") == "yes");
    // Search: "al" (Aldric and Caldor)
    focus_a(f, "##vsearchguildroster");
    CHECK(f.drawn_now("Show only the members with") == "yes");
    type_keys(f, {"##kb3_1", "##kb3_9"});
    CHECK(f.drawn_now("Aldric") == "yes");
    CHECK(f.drawn_now("Caldor") == "yes");
    CHECK(f.drawn_now("Brenna") == "no");
    // Sort: Name, then Level: highest
    focus_a(f, "##vsortguildroster");
    CHECK(f.drawn_now("Name") == "yes");
    focus_a(f, "##vsortguildroster");
    CHECK(f.drawn_now("Level: highest") == "yes");
    // the Search back to everything, Brenna picked: her Alt flag and public note
    focus_a(f, "##vsearchguildroster");
    type_keys(f, {"##kbdel", "##kbdel"});
    f.run("G.selected = 1");
    f.s->frames(2);
    focus_a(f, "##alt");
    CHECK(f.run("return clicked('AltFlagButton')") == "yes");
    focus_a(f, "##public");
    CHECK(f.drawn_now("Public note on Brenna") == "yes");
    type_keys(f, {"##kb3_1"});
    CHECK(f.run("return G.texts.PublicInput") == "a");
    CHECK(f.run("return clicked('UpdatePublicButton')") == "yes");
    focus_a(f, "##GuildManagementWndDumpButton");
    CHECK(f.run("return clicked('DumpButton')") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the guild's Information page sets and joins the channel, Ranks changes a permission") {
    GamepadFixture f("ui_gamepad_guild_pages_test");
    f.run(kGuildStub);
    f.s->frames(250);
    REQUIRE(ImGui::FindWindowByName("Guild") != nullptr);
    f.press("rb");
    CHECK(f.run("return tostring(G.tab)") == "3");
    CHECK(f.drawn_now("guildchat") == "yes");
    focus_a(f, "##GuildManagementWndJoinChannel");
    CHECK(f.run("return clicked('JoinChannel')") == "yes");
    focus_a(f, "##editguildchannel");
    type_keys(f, {"##kb3_1"});
    CHECK(f.run("return G.texts.ChannelInput") == "guildchata");
    CHECK(f.run("return clicked('UpdateChannel')") == "yes");
    f.press("rb");
    CHECK(f.run("return tostring(G.tab)") == "5");
    CHECK(f.drawn_now("3 members") == "yes");
    // rank 1's permissions (the first rank row has the focus): Remove (the second permission) changes
    CHECK(f.drawn_now("PERMISSIONS OF RANK 1  RANK1") == "yes");
    focus_a(f, "##row", 10);
    CHECK(f.run("return listClicked('GT_Permissions_List:1:left:1')") == "yes");
    // rank 2 focused: its Invite is greyed, so A asks nothing
    f.run("focusId, focusNth = '##row', 2");
    f.s->frames(3);
    CHECK(f.drawn_now("PERMISSIONS OF RANK 2  RANK2") == "yes");
    focus_a(f, "##row", 9);
    CHECK(f.run("return listClicked('GT_Permissions_List:0:left:2')") == "no");
    // A on a rank renames it (the stock text entry)
    focus_a(f, "##row", 2);
    CHECK(f.run("return listClicked('GT_Rank_List:1:double:nil')") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the large dialog's voice controls replay, mute and set the volume") {
    GamepadFixture f("ui_gamepad_largedialog_sound_test");
    f.run(R"lua(
LD = { clicks = {}, slider = nil }
local W = "LargeDialogWindow"
local shown, cshown, state, click, slider, text = hs.WindowShown, hs.ChildShown, hs.ChildState, hs.ClickChild,
  hs.SetSlider, hs.WindowText
hs.WindowShown = function(w, ...) if w == W then return true end return shown(w, ...) end
hs.ChildShown = function(w, c, ...)
  if w ~= W then return cshown(w, c, ...) end
  return c ~= "LDW_YesButton" and c ~= "LDW_NoButton"
end
hs.ChildState = function(w, c, ...)
  if w ~= W then return state(w, c, ...) end
  if c == "LDW_SoundVolumeSlider" then return true, false, 50, 101 end
  return true, false
end
hs.WindowText = function(w, c, ...)
  if w ~= W then return text(w, c, ...) end
  if c == "LDW_TextBox" then return "Welcome, traveller." end
  if c == "LDW_SoundVolumeValueLabel" then return "Vol. 50 %" end
  return ""
end
hs.ClickChild = function(w, c, ...) if w ~= W then return click(w, c, ...) end LD.clicks[#LD.clicks + 1] = c return true end
hs.SetSlider = function(w, c, v, ...) if w ~= W then return slider(w, c, v, ...) end LD.slider = c .. "=" .. v return true end
function ldClicked(c) for _, x in ipairs(LD.clicks) do if x == c then return 'yes' end end return 'no' end
)lua");
    f.s->frames(250);
    REQUIRE(ImGui::FindWindowByName("Message") != nullptr);
    CHECK(f.drawn_now("Vol. 50 %") == "yes");
    f.press("x");
    CHECK(f.run("return ldClicked('LDW_ReplayButton')") == "yes");
    f.press("y");
    CHECK(f.run("return ldClicked('LDW_MuteButton')") == "yes");
    f.press("rb");
    CHECK(f.run("return LD.slider") == "LDW_SoundVolumeSlider=60");
    f.press("lb");
    CHECK(f.run("return LD.slider") == "LDW_SoundVolumeSlider=40");
    CHECK(f.run("return ldClicked('LDW_OkButton')") == "no");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the social editor moves lines, suggests slash commands and fills in an example") {
    GamepadFixture f("ui_gamepad_socialedit_test");
    f.run(R"lua(
SE = { texts = { SEW_NameInput = "Mine", SEW_Line0Input = "/sit", SEW_Line1Input = "/stand", SEW_Line2Input = "/as" } }
local W = "SocialEditWnd"
local shown, text, set, slash, editor, lsocial = hs.WindowShown, hs.WindowText, hs.SetWindowText, hs.SlashCommands,
  hs.SocialEditorSocial, hs.LuaSocial
hs.WindowShown = function(w, ...) if w == W then return true end return shown(w, ...) end
hs.WindowText = function(w, c, ...) if w ~= W then return text(w, c, ...) end return SE.texts[c] or "" end
hs.SetWindowText = function(w, c, t, ...) if w ~= W then return set(w, c, t, ...) end SE.texts[c] = t return true end
hs.SlashCommands = function(word)
  local out = {}
  for _, c in ipairs({ "/assist", "/attack", "/auction" }) do
    if c:sub(1, #word) == word then out[#out + 1] = c end
  end
  return out
end
hs.SocialEditorSocial = function() return 3 end
hs.LuaSocial = function() return nil end
)lua");
    f.s->frames(250);
    REQUIRE(ImGui::FindWindowByName("Edit Social") != nullptr);
    // X on line 2 moves it up
    f.run("focusId = '##editSocialEditWndSEW_Line1Input'");
    f.s->frames(3);
    f.press("x");
    CHECK(f.run("return SE.texts.SEW_Line0Input") == "/stand");
    CHECK(f.run("return SE.texts.SEW_Line1Input") == "/sit");
    // line 3 holds "/as": its keys suggest /assist, which types the rest
    focus_a(f, "##editSocialEditWndSEW_Line2Input");
    CHECK(f.drawn_now("/assist") == "yes");
    CHECK(f.drawn_now("/auction") == "no");
    type_keys(f, {"##xkey1"});
    CHECK(f.run("return SE.texts.SEW_Line2Input") == "/assist ");
    // More > Examples > Assist and attack
    f.run("focusId = '##sewmore'");
    f.s->frames(30);
    f.press_a();
    f.run("focusId, focusNth = '##row', 5");
    f.s->frames(30);
    f.press_a();
    CHECK(f.drawn_now("Camp out") == "yes");
    f.run("focusId, focusNth = '##row', 1");
    f.s->frames(30);
    f.press_a();
    CHECK(f.run("return SE.texts.SEW_NameInput") == "Assist");
    CHECK(f.run("return SE.texts.SEW_Line1Input") == "/attack on");
    CHECK(f.run("return SE.texts.SEW_Line2Input") == "");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the browser opens the page in your own browser") {
    GamepadFixture f("ui_gamepad_browser_external_test");
    f.run(R"lua(
BR = { opened = nil }
local shown = hs.WindowShown
hs.WindowShown = function(w, ...) if w == "BrowserWnd" then return true end return shown(w, ...) end
hs.WebAvailable = function() return true end
hs.WebTabs = function() return { 1 } end
hs.WebState = function() return { url = "https://example.org/", title = "Example", canBack = false,
  canForward = false, loading = false, closed = false, why = "" } end
hs.WebView = function() end
hs.WebOpenExternal = function(url) BR.opened = url return true end
)lua");
    f.s->frames(250);
    REQUIRE(ImGui::FindWindowByName("Web Browser") != nullptr);
    CHECK(f.drawn_now("Open in your own browser") == "yes");
    focus_a(f, "##webexternal");
    CHECK(f.run("return BR.opened") == "https://example.org/");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

// A stock list window stub: `win` shown, its lists' rows from LISTS[list] (texts tables), list clicks recorded.
constexpr const char* kListStub = R"lua(
LISTS, LCLICKS, SHOWN = {}, {}, {}
local shown, info, row, lclick = hs.WindowShown, hs.ListInfo, hs.ListRow, hs.ListClick
hs.WindowShown = function(w, ...) if SHOWN[w] then return true end return shown(w, ...) end
hs.ListInfo = function(w, l, ...)
  if not SHOWN[w] then return info(w, l, ...) end
  return #(LISTS[l] or {}), 6, -1
end
hs.ListRow = function(w, l, r, ...)
  if not SHOWN[w] then return row(w, l, r, ...) end
  return (LISTS[l] or {})[r + 1]
end
hs.ListClick = function(w, l, r, b, ...)
  if not SHOWN[w] then return lclick(w, l, r, b, ...) end
  LCLICKS[#LCLICKS + 1] = l .. ":" .. r .. ":" .. b
  return true
end
function lclicked(c) for _, x in ipairs(LCLICKS) do if x == c then return 'yes' end end return 'no' end
)lua";

TEST_CASE("UI packs (gamepad): mail, friends and Lua scripts search on the keys") {
    GamepadFixture f("ui_gamepad_list_searches_test");
    f.run(kListStub);
    f.run(R"lua(
SHOWN.MailWindow = true
LISTS.InboxList = { { "Aldric", "Raid tonight", "1/1" }, { "Brenna", "Selling ore", "1/2" }, { "Caldor", "Re: raid", "1/3" } }
)lua");
    f.s->frames(250);
    REQUIRE(ImGui::FindWindowByName("Mail") != nullptr);
    CHECK(f.drawn_now("Selling ore") == "yes");
    focus_a(f, "##vsearchmailinbox");
    type_keys(f, {"##kb2_4", "##kb3_1", "##kb2_8", "##kb3_3"}); // "raid"
    CHECK(f.drawn_now("Selling ore") == "no");
    CHECK(f.drawn_now("Re: raid") == "yes");
    // the second message shown is Caldor's, the stock list's third row
    focus_a(f, "##row", 2);
    CHECK(f.run("return lclicked('InboxList:2:left')") == "yes");
    f.run("SHOWN.MailWindow = nil SHOWN.FriendsWindow = true LISTS.FriendsList = { { 'Aldric' }, { 'Brenna' } }");
    f.s->frames(30);
    REQUIRE(ImGui::FindWindowByName("Friends") != nullptr);
    CHECK(f.drawn_now("Aldric") == "yes");
    focus_a(f, "##frsearch");
    type_keys(f, {"##kb4_5", "##kb2_4"}); // "br"
    CHECK(f.drawn_now("Aldric") == "no");
    CHECK(f.drawn_now("Brenna") == "yes");
    focus_a(f, "##row");
    CHECK(f.run("return lclicked('FriendsList:1:left')") == "yes");
    f.run(R"lua(
SHOWN.FriendsWindow = nil SHOWN.ScriptsWnd = true
hs.Scripts = function() return { { name = "autocombat", status = "stopped", allowed = true, found = true, caps = "",
  error = "", why = "" }, { name = "buffbot", status = "stopped", allowed = true, found = true, caps = "", error = "",
  why = "" } }, { folders = {} } end
)lua");
    f.s->frames(30);
    REQUIRE(ImGui::FindWindowByName("Lua Scripts") != nullptr);
    CHECK(f.drawn_now("autocombat") == "yes");
    focus_a(f, "##vsearchscripts");
    type_keys(f, {"##kb4_5", "##kb2_7"}); // "bu"
    CHECK(f.drawn_now("autocombat") == "no");
    CHECK(f.drawn_now("buffbot") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the zone guide, lockouts and leaderboards search, and a leaderboard sorts") {
    GamepadFixture f("ui_gamepad_board_searches_test");
    f.run(kListStub);
    f.run(R"lua(
SHOWN.ZoneGuideWnd = true
LISTS.ZGW_Zones_ListBox = { { "East Commonlands" }, { "North Qeynos" }, { "West Commonlands" } }
)lua");
    f.s->frames(250);
    REQUIRE(ImGui::FindWindowByName("Zone Guide") != nullptr);
    focus_a(f, "##vsearchzoneguide");
    type_keys(f, {"##kb2_1", "##kb2_3"}); // "qe"
    CHECK(f.drawn_now("East Commonlands") == "no");
    CHECK(f.drawn_now("North Qeynos") == "yes");
    focus_a(f, "##row");
    CHECK(f.run("return lclicked('ZGW_Zones_ListBox:1:left')") == "yes");
    f.run(R"lua(
SHOWN.ZoneGuideWnd = nil SHOWN.DynamicZoneWnd = true
LISTS.DZ_TimerList = { { "2d 3h", "Miragul's Menagerie", "Replay" }, { "5h", "Crypt of Nadox", "Event" } }
)lua");
    f.s->frames(30);
    REQUIRE(ImGui::FindWindowByName("Expedition") != nullptr);
    CHECK(f.drawn_now("Crypt of Nadox") == "yes");
    focus_a(f, "##vsearchdzlockouts");
    type_keys(f, {"##kb4_3", "##kb2_4"}); // "cr"
    CHECK(f.drawn_now("Miragul") == "no");
    CHECK(f.drawn_now("Crypt of Nadox") == "yes");
    f.run(R"lua(
SHOWN.DynamicZoneWnd = nil SHOWN.PvpLeaderboardWnd = true
LISTS.PvpLeaderboard_LeaderList = { { "1", "Aldric", "10", "2", "100", "5" }, { "2", "Brenna", "30", "1", "90", "1" },
  { "3", "Caldor", "20", "9", "80", "2" } }
)lua");
    f.s->frames(30);
    REQUIRE(ImGui::FindWindowByName("PvP Leaderboard") != nullptr);
    // Sort: Name, then Kills (most first): Brenna's row first
    focus_a(f, "##vsortPvpLeaderboardWnd");
    focus_a(f, "##vsortPvpLeaderboardWnd");
    CHECK(f.drawn_now("Kills") == "yes");
    focus_a(f, "##row");
    CHECK(f.run("return lclicked('PvpLeaderboard_LeaderList:1:left')") == "yes");
    focus_a(f, "##vsearchPvpLeaderboardWnd");
    type_keys(f, {"##kb4_3", "##kb3_1"}); // "ca"
    CHECK(f.drawn_now("Brenna") == "no");
    CHECK(f.drawn_now("Caldor") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the crosshair selects saved labels and lines on the active layer") {
    GamepadFixture f("ui_gamepad_map_layers_test");
    auto& s = *f.s;
    const auto dir = f.scratch.path();
    const auto maps = dir / "server" / "maps";
    fs::create_directories(maps);
    const auto base = maps / "qeynos2.txt";
    const auto layer = maps / "qeynos2_1.txt";
    std::ofstream(base) << "P 0, 0, 0,  0, 0, 0,  3,  Base\n";
    std::ofstream(layer) << "L -100, -100, 0,  100, 100, 0,  0, 255, 0\n"
                            "P 0, 0, 0,  0, 0, 0,  3,  Active\n";
    s.host.zone_short_name = "qeynos2";
    s.host.maps_dir = maps;
    s.host.feet_valid = true;
    s.api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
    s.api.show("MapViewWnd", true);
    s.frames(1);
    core::file_writer().read([] {}).get();
    s.frames(250);
    focus_a(f, "##edit");
    REQUIRE(s.api.shown("MapToolbarWnd"));
    auto select_center = [&] {
        f.run("focusId = '##maparea' ui.SetNavCursorVisible(true)");
        s.frames(3);
        f.press("a");
    };
    select_center();
    REQUIRE(s.api.click_child("MapToolbarWnd", "MTW_EditLabelButton"));
    REQUIRE(s.api.shown("EditLabelWnd"));
    CHECK(s.api.child_text("EditLabelWnd", "ELW_LabelTextEditbox") == "Active");
    REQUIRE(s.api.set_child_text("EditLabelWnd", "ELW_LabelTextEditbox", "Changed"));
    REQUIRE(s.api.click_child("EditLabelWnd", "ELW_DoneButton"));
    f.press("x");
    select_center();
    REQUIRE(s.api.click_child("MapToolbarWnd", "MTW_RemoveLineButton"));
    REQUIRE(s.api.click_child("MapToolbarWnd", "MTW_ClearLayerButton"));
    REQUIRE(s.host.confirm);
    auto clear = std::move(s.host.confirm->done);
    s.host.confirm.reset();
    REQUIRE(s.api.click_child("MapViewWnd", "MVW_Layer0ActiveButton"));
    clear(true); // a confirmation from layer 1 must never clear layer 0
    focus_a(f, "##savemap");
    for (const auto& file : {base, layer, maps / "qeynos2_2.txt", maps / "qeynos2_3.txt"})
        core::file_writer().settle(file);
    auto contents = [](const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        REQUIRE(in.is_open());
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    const auto edited = contents(layer);
    CHECK(edited.find("L ") == std::string::npos);
    CHECK(edited.find("Changed") != std::string::npos);
    CHECK(contents(base).find("Base") != std::string::npos);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the map marks the centre, lists markers, shows exits and follows a route") {
    GamepadFixture f("ui_gamepad_map_extras_test");
    f.run(R"lua(
MP = { walked = nil, found = nil }
local shown = hs.WindowShown
hs.WindowShown = function(w, ...) if w == "MapViewWnd" then return true end return shown(w, ...) end
hs.ZoneName = function() return "Qeynos Hills", "qeytoqrg", 1 end
hs.DrawZoneMap = function() return 1, 10, 20, 10, 20 end
hs.ZoneExits = function() return { { id = 2, zone = "qeynos2", name = "North Qeynos", x = 50, y = 60, x0 = 45,
  y0 = 55, x1 = 55, y1 = 65 } } end
hs.ZoneLinks = function() return false, 3, nil, nil end
hs.AtlasIndex = function() return { pages = {}, zones = { { zone = "qeynos2", name = "North Qeynos", page = "p",
  allowed = true }, { zone = "blackburrow", name = "Blackburrow", page = "p", allowed = true } } } end
hs.ZoneRoute = function(to) if to == "blackburrow" then return { { zone = "qeytoqrg", name = "Qeynos Hills" },
  { zone = "qeynos2", name = "North Qeynos" }, { zone = "blackburrow", name = "Blackburrow" } } end return nil end
hs.ZoneExitWalk = function(z) MP.walked = z return 1, 2 end
hs.FindMapLocation = function(x, y) MP.found = x .. "," .. y return true end
)lua");
    f.s->frames(250);
    REQUIRE(ImGui::FindWindowByName("Map") != nullptr);
    CHECK(f.drawn_now("North Qeynos") == "yes"); // the exit's label
    focus_a(f, "##mapmark");
    CHECK(f.run("return ui.GetSetting('map.markers.qeytoqrg')") == "Marker 1|10.0|20.0|1");
    CHECK(f.drawn_now("Marker 1") == "yes");
    // Markers > Marker 1 > Find a path to it
    f.run("focusId = '##mapmarks' ui.SetNavCursorVisible(true)");
    f.s->frames(30);
    f.press_a();
    f.run("focusId, focusNth = '##row', 1");
    f.s->frames(30);
    f.press_a();
    CHECK(f.drawn_now("Find a path to it") == "yes");
    f.run("focusId, focusNth = '##row', 2");
    f.s->frames(30);
    f.press_a();
    CHECK(f.run("return tostring(MP.found)") == "10.0,20.0");
    // Route: "black" on the keys, Blackburrow picked; the banner names the next zone and Walk goes through its line
    focus_a(f, "##maproute");
    type_keys(f, {"##kb4_5", "##kb3_9", "##kb3_1", "##kb4_3", "##kb3_8"}); // "black"
    f.run("focusId, focusNth = '##row', 1");
    f.s->frames(30);
    f.press_a();
    CHECK(f.run("return ui.GetSetting('atlas.route')") == "blackburrow");
    CHECK(f.drawn_now("next: North Qeynos") == "yes");
    focus_a(f, "##mapwalk");
    CHECK(f.run("return tostring(MP.walked)") == "qeynos2");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("Gamepad login: the box set pages make, copy and delete sets, add, move and remove accounts and set the launch options") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad";
    test::ScratchDir scratch("gamepad_login_boxsets");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "gamepad", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Session s(dir, "gamepad");
    s.host.in_game = s.host.ui_ready = false;
    REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame") == LUA_OK);
    platform::MemoryCredentials keyring;
    ui::LoginView login;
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
    s.host.login = &login;
    lua_State* L = s.lua.state();
    // A button whose id is CLICK reports a click, past the first SKIP of them (the pick list's rows share one id).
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
    auto click = [&](const char* id, int skip = 0) {
        REQUIRE(luaL_dostring(L, (std::string("CLICK, SKIP = [[") + id + "]], " + std::to_string(skip)).c_str()) == LUA_OK);
        s.frames(2);
        CHECK_MESSAGE(s.lua.run_for_test("", "return CLICK == nil") == "true", id);
        s.frames(1);
    };
    REQUIRE(luaL_dostring(L, "ui.SetSetting('test.login', 'boxset')") == LUA_OK);
    s.frames(3);
    auto& sets = login.box.sets.sets;
    REQUIRE(sets.size() == 1); // the old ticks made the first set
    REQUIRE(sets[0].entries.size() == 1);

    // Add an account: only the one not in the set is offered.
    click("##boxadd");
    click("##row");
    REQUIRE(sets[0].entries.size() == 2);
    CHECK(sets[0].entries[1].username == "second");
    // An entry's Plays list: its character, Character select on the last world and on each world, its tag, Start
    // minimized, then its place, Take out of the set last. Nine rows for second, eight shown, scrolled to the one it
    // plays (Character select): Move up is the seventh shown.
    click("##plays2");
    click("##row", 6);
    REQUIRE(sets[0].entries.size() == 2);
    CHECK(sets[0].entries[0].username == "second");
    // second, now first: Move down, then Take out of the set (its eighth row; nothing scrolled)
    click("##plays1");
    click("##row", 7);
    REQUIRE(sets[0].entries.size() == 1);
    CHECK(sets[0].entries[0].username == "first");
    click("##boxadd");
    click("##row");
    REQUIRE(sets[0].entries.size() == 2);
    // The launch options: the background frame rate (its third choice, 10) and starting again after a crash.
    click("##boxbgfps");
    click("##row", 2);
    CHECK(sets[0].background_fps == 10);
    CHECK_FALSE(sets[0].relaunch);
    click("##boxrelaunch");
    CHECK(sets[0].relaunch);

    // The Set field: the set, New set..., Rename, Make a copy, Delete. A new set is named on the keys (left blank:
    // "New set").
    click("##boxsetpick");
    click("##row", 1);
    click("##kdone");
    REQUIRE(sets.size() == 2);
    CHECK(sets[1].name == "New set");
    // A copy of the picked set (now the new one: two sets, New, Rename, then Make a copy; nine rows, eight shown from
    // the second).
    click("##boxsetpick");
    click("##row", 3);
    REQUIRE(sets.size() == 3);
    // Delete asks first (after Export and both Imports: ten rows, eight shown from the third); Delete is the
    // confirmation's first row.
    click("##boxsetpick");
    click("##row", 7);
    REQUIRE(sets.size() == 3);
    click("##row");
    CHECK(sets.size() == 2);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}
