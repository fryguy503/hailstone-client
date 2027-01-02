// The chat windows over the hs API (app/lua_ui_chat.cpp): new windows, per-window channels, default channel,
// clear, close, and the settings kept in the character's UI ini.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <sstream>

#include <imgui.h>
#include <lua.hpp>

#include "seed_defaults.h"
#include "lua_ui_api_mock.h"

#include "app/chat_context_menu.h"
#include "app/chat_tabs.h"
#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "core/character_files.h"
#include "core/file_writer.h"
#include "core/ini_file.h"
#include "core/path_utf8.h"
#include "game/accessibility.h"
#include "game/chat_windows.h"
#include "game/combat.h"
#include "game/item_links.h"
#include "game/server_ext.h"
#include "game/social.h"
#include "mq/chat_text_filter.h"
#include "ui/ui_ini.h"
#include "core/game_dir.h"
#include "connection/game_connection.h"
#include "net/spell_packets.h"
#include "net/zone_packets.h"
#include "platform/local_time.h"
#include "plugin/hooks.h"
#include "plugin/policy.h"
#include "ui/dev_screens.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "scratch_dir.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace hailstone::app {
void chat_layout_loaded(ui::UiIni& ini, UiHost& host, const fs::path& user_dir, bool profile_change);
void chat_host_gone(const UiHost& host, const ui::UiIni& ini);
}

namespace {

struct Lua {
    lua_State* L = luaL_newstate();
    explicit Lua(app::UiApi& api) {
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
    }
    ~Lua() { lua_close(L); }
    // Runs `code` (which returns one value) and gives it as text.
    std::string run(const std::string& code) {
        if (luaL_dostring(L, code.c_str()) != LUA_OK) {
            std::string e = lua_tostring(L, -1);
            lua_pop(L, 1);
            return "error: " + e;
        }
        std::string out = lua_isnil(L, -1) ? "nil" : luaL_tolstring(L, -1, nullptr);
        lua_settop(L, 0);
        return out;
    }
};

// The texts of a window's lines, joined with '|' (the STML tags stripped).
const char* kLines = R"(
local function lines(slot)
  local _, l = hs.ChatText(slot)
  local out = {}
  for _, s in ipairs(l or {}) do out[#out + 1] = (s:gsub("<[^>]*>", "")) end
  return table.concat(out, "|")
end
)";

} // namespace

TEST_CASE("Chat text recolors existing class labels when the character palette changes") {
    test::ScratchDir scratch("chat_class_colors");
    ui::ChatView chat;
    app::UiHost host;
    host.chat = &chat;
    app::UiApi api(host);
    api.load_layout({}, scratch.path() / "UI.ini", {});
    Lua lua(api);

    ChatPresentation presentation;
    presentation.who_class = WhoClassSpan{1, 4, 7};
    chat.add(ui::ChatChannel::System, "[60 Warrior] Matched", 0, 0, {}, false, -1, presentation);
    chat.add(ui::ChatChannel::System, "[ANONYMOUS] Hidden");
    CHECK(lua.run(R"lua(
local version, lines = hs.ChatText(1)
kept = version
return lines[1]:find('<c "#dba774">Warrior</c>', 1, true) ~= nil
   and lines[2]:find('#dba774', 1, true) == nil
)lua") == "true");

    REQUIRE(host.class_colors.set(1, 0));
    CHECK(lua.run(R"lua(
local version, lines, reset = hs.ChatText(1, kept, false, false, true)
return version ~= kept and reset and lines[1]:find('<c "#000000">Warrior</c>', 1, true) ~= nil
)lua") == "true");
}

TEST_CASE("Chat windows: color vision restyles existing lines without changing channels or saved colors") {
    struct Restore {
        game::Accessibility before = game::accessibility();
        ~Restore() { game::set_accessibility(before); }
    } restore;
    game::Accessibility options;
    game::set_accessibility(options);
    test::ScratchDir scratch("chat_colour_vision");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    std::ofstream(dir / "game" / "eqclient.ini") << "[TextColors]\nUser_3_Red=1\nUser_3_Green=2\nUser_3_Blue=3\n";
    GameDir game_dir(dir / "game");
    test::seed_defaults(game_dir);
    ui::ChatView chat;
    app::UiHost host;
    host.game = &game_dir;
    host.chat = &chat;
    app::UiApi api(host);
    api.load_layout({}, dir / "UI.ini", {});
    Lua lua(api);
    REQUIRE(app::user_color_rgb(2) == 0x010203u);
    ChatPresentation guild;
    guild.channel = 0;
    guild.speaker = "Mira";
    guild.body = "Ready.";
    chat.add(ui::ChatChannel::Raid, "R", 0, 327);
    chat.add(ui::ChatChannel::Group, "P", 0, 258);
    chat.add(ui::ChatChannel::Tell, "T", 0, 308);
    chat.add(ui::ChatChannel::Guild, "Mira tells the guild, 'Ready.'", 0, 259, "Mira", false, -1, guild);
    chat.add(ui::ChatChannel::System, "Script", 0, 258, {}, true);
    chat.add(ui::ChatChannel::Say, "S", 0x123456);
    REQUIRE(lua.run(R"lua(
function refresh()
  local version, rows, reset, count = hs.ChatText(1, kept, false, false, true, true, true)
  assert(reset and count == 6 and version ~= kept)
  kept, shown = version, rows
  return table.concat(rows, "|")
end
return true
)lua") == "true");
    const auto original = lua.run("return refresh()");
    CAPTURE(original);
    REQUIRE(original.find("<c \"#010203\">P</c>") != std::string::npos);

    using Mode = game::ColourVision;
    struct Preset {
        Mode mode;
        const char *raid, *group, *tell, *guild;
    };
    constexpr Preset presets[] = {
        {Mode::Deuteranopia, "ffb45e", "8bd6ff", "eca9de", "63dfbf"},
        {Mode::Protanopia, "ffea74", "65c4ff", "ffb889", "d4baff"},
        {Mode::Tritanopia, "ff9a9f", "64c7fc", "ffd1ef", "59e0cb"},
        {Mode::HighContrast, "ffed5a", "66eeff", "ffffff", "ffb8eb"},
    };
    for (const auto& preset : presets) {
        options.colour_vision = preset.mode;
        game::set_accessibility(options);
        CHECK(lua.run("return refresh()") == std::format(
            "<c \"#{}\">[! Raid] R</c>|<c \"#{}\">[+ Group] P</c>|<c \"#{}\">[@ Tell] T</c>|"
            "<c \"#{}\">[# Guild] Mira tells the guild, 'Ready.'</c>|<c \"#010203\">Script</c>|<c \"#123456\">S</c>",
            preset.raid, preset.group, preset.tell, preset.guild));
    }
    options.vision_symbols = false;
    game::set_accessibility(options);
    CHECK(lua.run("refresh(); return shown[2]") == "<c \"#66eeff\">P</c>");
    options.vision_symbols = true;
    options.vision_chat = false;
    game::set_accessibility(options);
    CHECK(lua.run("refresh(); return shown[2]") == "<c \"#010203\">[+ Group] P</c>");
    options.colour_vision = Mode::Off;
    game::set_accessibility(options);
    CHECK(lua.run("return refresh()") == original);
    CHECK(app::user_color_rgb(2) == 0x010203u);

    app::chat_tabs::Formatting style;
    style.tags = app::chat_tabs::ChannelTags::Short;
    REQUIRE(app::chat_tabs::set_formatting(1, style));
    options.colour_vision = Mode::Protanopia;
    game::set_accessibility(options);
    CHECK(lua.run("refresh(); return shown[4]:gsub('<[^>]*>', ''):sub(1)") == "[# G] Mira: Ready.");
}

// The eqstr texts the chat window manager's menus and answers use (as in eqstr_us.txt).
void write_strings(const fs::path& game) {
    std::ofstream(game / "eqstr_us.txt") << "EQST0002\n"
                                          << "6623 Main Chat\n6624 Chat\n6630 Say\n6631 Tell\n6632 Group\n"
                                          << "6633 Guild\n6634 OOC\n6635 Auction\n6636 Shout\n6637 Emotes\n"
                                          << "5113 Raid\n6638 Chat Channel\n6639 Melee\n6640 Spells\n6645 Filters\n"
                                          << "3135 will go to this window.\n3136 will go to the main window.\n"
                                          << "3138  is now the default channel for this window.\n"
                                          << "6041 All melee channels will now filter to this window.\n"
                                          << "15014 Your Hits\n15015 Your Misses\n15016 You Being Hit\n"
                                          << "15017 You Being Missed\n15018 Others' Hits\n15019 Others' Misses\n"
                                          << "15026 My Death\n15034 Normal\n15035 Abbreviated\n"
                                          << "15036 Number Only\n15037 Miss Only\n15038 Hit Modes\n"
                                          << "13205 ALL\n6300 Bad Word\n6306 Guild Chat\n6301 PC Spells\n";
}

TEST_CASE("Chat windows: lines go to the window of their colour's channel (ChannelMap), kept in the UI ini") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_windows_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    std::vector<std::string> submitted;
    {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        host.submit_chat = [&](const std::string& t) { submitted.push_back(t); };
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));

        view.add(ui::ChatChannel::Say, "hello");
        view.add(ui::ChatChannel::Tell, "psst");
        view.add(ui::ChatChannel::System, "You have been slain", 0, 277); // My Death (channel 28)
        CHECK(lua.run("return #hs.ChatWindows()") == "1");
        CHECK(lua.run("return hs.ChatWindows()[1].title") == "Main Chat");
        CHECK(lua.run("return lines(1)") == "hello|psst|You have been slain"); // every channel starts in the main one

        // A new window is a stock window that shows (hs.ReplaceWindow), empty, with no channels.
        CHECK(lua.run("return tostring(hs.ReplaceWindow('Chat2'))") == "false");
        CHECK(lua.run("return hs.ChatNewWindow()") == "2");
        CHECK(lua.run("return hs.ChatWindows()[2].title") == "Chat 1");
        CHECK(lua.run("return tostring(hs.ReplaceWindow('Chat2'))") == "true");
        CHECK(lua.run("return lines(2)") == "");
        // Melee's ALL: its 18 channels come here, and the window says so; lines already shown stay where they are.
        lua.run("hs.ChatSetFilter(2, 'Melee', true)");
        CHECK(lua.run("return lines(2)") == "All melee channels will now filter to this window.");
        CHECK(lua.run("local n = 0; for _, f in ipairs(hs.ChatFilters(2)) do if f.on then n = n + 1 end end; return n") == "18");
        view.add(ui::ChatChannel::System, "You have been slain", 0, 277);
        view.add(ui::ChatChannel::Combat, "You hit a rat for 3 points of damage.", 0, 265); // Your Hits (9)
        CHECK(lua.run("return lines(2)") ==
              "All melee channels will now filter to this window.|You have been slain|You hit a rat for 3 points of damage.");
        CHECK(lua.run("return lines(1)") == "hello|psst|You have been slain");
        // One channel back to the main window (its item a second time).
        lua.run("hs.ChatSetFilter(2, 28, false)");
        CHECK(lua.run("local _, l = hs.ChatText(2); return #l") == "4"); // "My Death will go to the main window."
        view.add(ui::ChatChannel::System, "You died.", 0, 277);
        CHECK(lua.run("return lines(1)") == "hello|psst|You have been slain|You died.");

        // A tab in the main window: a chat window of its own (Say comes to it).
        CHECK(lua.run("return hs.ChatNewTab(1, 'Social')") == "2");
        lua.run("hs.ChatSetFilter(1, 0, true)");
        CHECK(lua.run("local w = hs.ChatWindows()[1]; return w.tab .. #w.tabs .. w.title") == "22Social");
        view.add(ui::ChatChannel::Say, "news");
        CHECK(lua.run("return lines(1)") == "Say will go to this window.|news");
        view.add(ui::ChatChannel::Tell, "psst again");
        CHECK(lua.run("return tostring(hs.ChatWindows()[1].tabs[1].unread)") == "true"); // the tab not up
        lua.run("hs.ChatSelectTab(1, 1)");
        CHECK(lua.run("return lines(1)") == "hello|psst|You have been slain|You died.|psst again");

        // Plain text goes to the window's channel (the Channel menu); commands as typed.
        lua.run("hs.ChatSetDefault(2, 2)"); // Group
        lua.run("hs.ChatSubmit(2, 'inc')");
        lua.run("hs.ChatSubmit(2, '/who')");
        lua.run("hs.ChatSubmit(1, 'hi')");
        CHECK(submitted == std::vector<std::string>{"/gsay inc", "/who", "hi"});
        CHECK(lua.run("local _, active, d = hs.ChatInfo(1); return tostring(active) .. d") == "trueSay");
        lua.run("hs.ChatSetDefault(2, 1)"); // Tell: disabled in the menu
        CHECK(lua.run("local _, _, d = hs.ChatInfo(2); return d") == "Group");

        // Clear empties one window only.
        lua.run("hs.ChatClear(2)");
        CHECK(lua.run("return lines(2)") == "");
        CHECK(lua.run("return lines(1)") != "");

        // Tell windows: a tell goes to its player's tell window, typed text back to that player.
        lua.run("hs.ChatSetTellWindows(true)");
        view.add(ui::ChatChannel::Tell, "Bob tells you, 'hi'", 0, 257, "Bob");
        CHECK(lua.run("local w = hs.ChatWindows(); return #w .. tostring(w[3].tells) .. w[3].title") == "3trueBob");
        CHECK(lua.run("return lines(hs.ChatWindows()[3].slot)") == "Bob tells you, 'hi'");
        CHECK(lua.run("return hs.ChatWindows()[3].tellsIn") == "1"); // (the modern tell window flashes)
        view.add(ui::ChatChannel::Tell, "You told Ann, 'yo'", 0, 308, "Ann");
        CHECK(lua.run("return #hs.ChatWindows()[3].tabs") == "2"); // Ann's is a tab of Bob's
        CHECK(lua.run("return hs.ChatWindows()[3].tellsIn") == "1"); // our own tell's echo is not one
        view.add(ui::ChatChannel::Tell, "Ann tells you, 'ok'", 0, 257, "Ann");
        CHECK(lua.run("return hs.ChatWindows()[3].tellsIn") == "2"); // Ann's tab counts for the window
        // Timestamps: "[hh:mm:ss] " before each line, another version than without.
        CHECK(lua.run("local s = hs.ChatWindows()[3].slot; local _, l = hs.ChatText(s, nil, false, true) "
                      "return (l[1]:gsub('<[^>]*>', '')):match('^%[%d%d:%d%d:%d%d%] Bob tells you') ~= nil") == "true");
        CHECK(lua.run("local s = hs.ChatWindows()[3].slot; return hs.ChatText(s) ~= hs.ChatText(s, nil, false, true)") ==
              "true");
        // A stamped window that holds the current version gets only the version back, as an unstamped one does.
        CHECK(lua.run("local s = hs.ChatWindows()[3].slot; local v = hs.ChatText(s, nil, false, true) "
                      "local v2, l = hs.ChatText(s, v, false, true) return tostring(v2 == v) .. tostring(l)") ==
              "truenil");
        // The stamp is the line's local time, worked out once a minute: seconds within a minute, the next minute.
        for (std::int64_t t : {std::int64_t{1700000040}, std::int64_t{1700000041}, std::int64_t{1700000099},
                               std::int64_t{1700000100}, std::int64_t{1700003640}}) {
            for (auto& l : view.lines)
                if (l.peer == "Bob") l.time = t;
            auto tm = platform::local_time(static_cast<std::time_t>(t));
            REQUIRE(tm);
            CHECK(lua.run("local s = hs.ChatWindows()[3].slot; local _, l = hs.ChatText(s, nil, false, true) "
                          "return (l[1]:gsub('<[^>]*>', '')):sub(1, 10)") ==
                  std::format("[{:02d}:{:02d}:{:02d}]", tm->tm_hour, tm->tm_min, tm->tm_sec));
            CHECK(lua.run("local s = hs.ChatWindows()[3].slot; local _, l = hs.ChatText(s, nil, false, '24h-minutes') "
                          "return (l[1]:gsub('<[^>]*>', '')):sub(1, 7)") ==
                  std::format("[{:02d}:{:02d}]", tm->tm_hour, tm->tm_min));
            const int hour12 = (tm->tm_hour + 11) % 12 + 1;
            CHECK(lua.run("local s = hs.ChatWindows()[3].slot; local _, l = hs.ChatText(s, nil, false, '12h-seconds') "
                          "return (l[1]:gsub('<[^>]*>', '')):sub(1, 13)") ==
                  std::format("[{:02d}:{:02d}:{:02d} {}]", hour12, tm->tm_min, tm->tm_sec,
                              tm->tm_hour < 12 ? "AM" : "PM"));
        }
        for (auto& l : view.lines)
            if (l.peer == "Bob") l.time = 0; // older chat history can lack a recorded time
        CHECK(lua.run("local s = hs.ChatWindows()[3].slot; local _, l = hs.ChatText(s, nil, false, '12h-seconds') "
                      "return (l[1]:gsub('<[^>]*>', ''))") == "Bob tells you, 'hi'");
        CHECK(lua.run("return hs.ChatWindows()[3].title") == "Bob");
        lua.run("local s = hs.ChatWindows()[3].slot; hs.ChatSubmit(s, 'back')");
        CHECK(submitted.back() == "/tell Bob back");

        // Hit modes: 0..2, ALL sets them all.
        lua.run("hs.ChatSetHitMode(1, 1)");
        CHECK(conn.hit_modes()[0] == 1);
        lua.run("hs.ChatSetHitMode(7, 2)");
        CHECK(conn.hit_modes()[5] == 2);

        // The Options window's chat page lists the filter table's 33 rows (the original's order and names).
        auto filters = api.list_texts("OptionsWindow", "FilterList");
        REQUIRE(filters.size() == 33);
        CHECK(filters[0] == "Bad Word");
        CHECK(filters[1] == "Guild Chat");
        CHECK(filters[7] == "PC Spells");

        lua.run("hs.ChatSetFont(2, 5); hs.ChatSetTitle(2, 'Fights')");
        api.save_layout();
        // the original's keys
        ui::UiIni* ini = app::chat_ui_ini();
        REQUIRE(ini);
        CHECK(ini->get("ChatManager", "NumWindows") == "2");
        CHECK(ini->get("ChatManager", "ChatWindow1_Name") == "Fights");
        CHECK(ini->get("ChatManager", "ChatWindow1_DefaultChannel") == "2");
        CHECK(ini->get("ChatManager", "ChatWindow1_FontStyle") == "5");
        CHECK(ini->get("ChatManager", "ChannelMap9") == "1");
        CHECK(ini->get("ChatManager", "ChannelMap28") == "0");
        CHECK(ini->get("ChatManager", "ChannelMap0") == "2");
        CHECK(ini->get("ChatManager", "HitMode0") == "2");
        // /channel on a chat server channel (Cmd_channel: ChatChannel 0x14, its name at +0x234 and its index at
        // +0x230) is kept too: the exe's "%s_ChatChannel" / "%s_TellTarget" / "%s_DefaultChannel" keys
        lua.run("hs.ChatSetAlwaysHere(1, false)"); // (the main window's lock first: the last-clicked window)
        lua.run("hs.ChatActivate(2)");
        REQUIRE(app::set_active_chat_default(0x14, "nmsguild", 1));
        api.save_layout();
        CHECK(ini->get("ChatManager", "ChatWindow1_DefaultChannel") == "20");
        CHECK(ini->get("ChatManager", "ChatWindow1_ChatChannel") == "1");
        CHECK(ini->get("ChatManager", "ChatWindow1_TellTarget") == "nmsguild");
    }
    {
        // The next session reads the windows back (not the tell windows).
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        CHECK(lua.run("local w = hs.ChatWindows(); return #w .. w[2].title .. #w[1].tabs") == "2Fights2");
        CHECK(lua.run("return (hs.ChatInfo(2))") == "5");
        CHECK(lua.run("return (select(3, hs.ChatInfo(2)))") == "nmsguild"); // the chat channel default, read back
        CHECK(lua.run("return tostring(hs.ChatTellWindows())") == "true");
        CHECK(conn.hit_modes()[0] == 2);
        view.add(ui::ChatChannel::System, "a rat hits YOU for 3 points of damage.", 0, 266); // You Being Hit (24)
        view.add(ui::ChatChannel::Say, "chatter");
        view.add(ui::ChatChannel::OOC, "ooc");
        CHECK(lua.run("return lines(2)") == "a rat hits YOU for 3 points of damage.");
        lua.run("hs.ChatSelectTab(1, 2)");
        CHECK(lua.run("return lines(1)") == "chatter");
        lua.run("hs.ChatSelectTab(1, 1)");
        CHECK(lua.run("return lines(1)") == "ooc");
        // Closing a window sends its channels back to the main window; the main window stays.
        lua.run("hs.ChatCloseWindow(2)");
        CHECK(lua.run("return #hs.ChatWindows()") == "1");
        view.add(ui::ChatChannel::System, "a rat hits YOU for 4 points of damage.", 0, 266);
        CHECK(lua.run("return lines(1)") == "ooc|a rat hits YOU for 4 points of damage.");
        lua.run("hs.ChatCloseTab(1, 2); hs.ChatCloseWindow(1)");
        CHECK(lua.run("return #hs.ChatWindows()[1].tabs") == "1");
    }
    ImGui::DestroyContext(ctx);
    fs::remove_all(dir);
}

// Hailstone: a character with no chat windows of its own takes defaults.ini's as tabs of the main window (the game's
// defaults.ini makes "Other Chat", ChatWindow1, a window of its own). After that its own are read alone: through
// defaults.ini, a window the player closed came back at the next start.
TEST_CASE("Chat windows: defaults.ini's extra windows are tabs of the main window; a closed one stays closed") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_windows_defaults_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    std::ofstream(dir / "defaults.ini") << "[ChatManager]\nNumWindows=2\nChatWindow0_LanguageId=0\n"
                                        << "ChatWindow0_Name=Main Chat\nChatWindow1_LanguageId=0\n"
                                        << "ChatWindow1_ChatChannel=-1\nChatWindow1_Name=Other Chat\nChannelMap10=1\n";
    GameDir game(dir / "game");
    fs::path layout = dir / "UI_Test_Server.ini";
    {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        Lua lua(api);
        const std::string tabs = "local t = {} for _, w in ipairs(hs.UI.chat.Windows()) do local n = {} "
                                 "for _, x in ipairs(w.tabs) do n[#n + 1] = x.title end "
                                 "t[#t + 1] = table.concat(n, '+') end return table.concat(t, '|')";
        // A new character: one window, Other Chat a tab of it; again so at the next start.
        api.load_layout(dir / "defaults.ini", layout, {});
        CHECK(lua.run(tabs) == "Main Chat+Other Chat");
        api.save_layout();
        api.load_layout(dir / "defaults.ini", layout, {});
        CHECK(lua.run(tabs) == "Main Chat+Other Chat");
        // The tab closed: it stays closed.
        lua.run("hs.UI.chat.CloseTab(1, 2)");
        CHECK(lua.run(tabs) == "Main Chat");
        api.save_layout();
        api.load_layout(dir / "defaults.ini", layout, {});
        CHECK(lua.run(tabs) == "Main Chat");
        // A window of the player's own is kept, and closed stays closed.
        CHECK(lua.run("return hs.UI.chat.NewWindow()") == "2");
        api.save_layout();
        api.load_layout(dir / "defaults.ini", layout, {});
        CHECK(lua.run("return #hs.UI.chat.Windows()") == "2");
        lua.run("hs.UI.chat.CloseWindow(2)");
        api.save_layout();
        api.load_layout(dir / "defaults.ini", layout, {});
        CHECK(lua.run(tabs) == "Main Chat");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat hit modes: spell categories persist independently, ALL keeps index 7 and menus put it last") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("chat_spell_hit_modes");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    const auto layout = dir / "UI_Test_Server.ini";
    std::ofstream(layout) << "[ChatManager]\nHitMode0=1\nHitMode6=2\nHitMode7=1\n";
    const game::SpellHitModes expected{1, 2, 0, 1};
    for (int session = 0; session < 2; ++session) {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", layout, {});
        Lua lua(api);
        REQUIRE(lua.run("return #hs.ChatHitModes()") == "11");
        CHECK(lua.run("return hs.ChatHitModes()[7].id .. ':' .. hs.ChatHitModes()[7].name") == "7:ALL");
        CHECK(lua.run("return hs.ChatHitModes()[8].name") == "Direct Spell Damage");
        CHECK(lua.run("return hs.ChatHitModes()[9].name") == "Damage Over Time");
        CHECK(lua.run("return hs.ChatHitModes()[10].name") == "Healing");
        CHECK(lua.run("return hs.ChatHitModes()[11].name") == "Healing Over Time");
        CHECK(lua.run("return table.concat(hs.ChatHitModes()[8].modes, '|')") == "Normal|Abbreviated|Number Only");
        CHECK(lua.run("return hs.ChatHitModes()[2].modes[3]") == "Miss Only");
        if (session == 0) {
            // Older layouts' unused native modes 6/7 are not spell settings.
            CHECK(conn.hit_modes()[0] == 1);
            CHECK(conn.spell_hit_modes() == game::SpellHitModes{});
            for (std::size_t i = 0; i < expected.size(); ++i)
                lua.run(std::format("hs.ChatSetHitMode({}, {})", i + 8, expected[i]));
            CHECK(conn.hit_modes()[0] == 1);
            CHECK(conn.spell_hit_modes() == expected);
            CHECK(app::chat_ui_ini()->get("ChatManager", "HitMode6") == "2");
            CHECK(app::chat_ui_ini()->get("ChatManager", "HitMode7") == "1");

            // Stock Modern's native menu and hs.ChatMenu use the same rows.
            lua.run("hs.ChatMenu(1)");
            REQUIRE(host.menus.size() == 1);
            const auto native = app::chat_context_rows(1);
            const auto& bound = host.menus[0].rows;
            CHECK(std::equal(native.begin(), native.end(), bound.begin(), bound.end(), [](const auto& a, const auto& b) {
                return a.text == b.text && a.enabled == b.enabled && a.check == b.check && a.separator == b.separator;
            }));
            auto hit = std::find_if(native.begin(), native.end(),
                                    [](const auto& row) { return row.text == "Hit Modes"; });
            REQUIRE(hit != native.end());
            REQUIRE(hit->submenu);
            auto rows = hit->submenu();
            REQUIRE(rows.size() == 11);
            CHECK(rows.back().text == "ALL");
            for (std::size_t i = 0; i < expected.size(); ++i) {
                CAPTURE(i);
                CHECK(rows[i + 6].text == game::spell_hit_category_name(static_cast<int>(i)));
                REQUIRE(rows[i + 6].submenu);
                auto choices = rows[i + 6].submenu();
                REQUIRE(choices.size() == 3);
                CHECK(choices[static_cast<std::size_t>(expected[i])].check);
                choices[2].act();
                CHECK(conn.spell_hit_modes()[i] == 2);
            }

            // Existing scripts' ALL index also sets every spell category.
            lua.run("hs.ChatSetHitMode(7, 2)");
            CHECK(conn.hit_modes() == game::HitModes{2, 2, 2, 2, 2, 2});
            CHECK(conn.spell_hit_modes() == game::SpellHitModes{2, 2, 2, 2});
            CHECK(lua.run("return hs.ChatHitModes()[7].mode") == "2");
            for (std::size_t i = 0; i < expected.size(); ++i)
                lua.run(std::format("hs.ChatSetHitMode({}, {})", i + 8, expected[i]));
            CHECK(lua.run("return hs.ChatHitModes()[7].mode") == "-1");
            lua.run("hs.ChatSetHitMode(0, 0); hs.ChatSetHitMode(-1, 0); hs.ChatSetHitMode(12, 0); "
                    "hs.ChatSetHitMode(math.mininteger, 0); hs.ChatSetHitMode(math.maxinteger, 0); "
                    "hs.ChatSetHitMode(8, -1); hs.ChatSetHitMode(11, 3)");
            CHECK(conn.spell_hit_modes() == expected);
            CHECK(conn.hit_modes() == game::HitModes{2, 2, 2, 2, 2, 2});
            api.save_layout();
            for (std::size_t i = 0; i < expected.size(); ++i)
                CHECK(app::chat_ui_ini()->get("ChatManager", std::format("SpellHitMode{}", i)) ==
                      std::to_string(expected[i]));
        } else {
            CHECK(conn.spell_hit_modes() == expected);
            for (std::size_t i = 0; i < expected.size(); ++i)
                CHECK(lua.run(std::format("return hs.ChatHitModes()[{}].mode", i + 8)) == std::to_string(expected[i]));
            // Changing character/layout resets absent or invalid spell modes to Normal.
            const auto other = dir / "UI_Other_Server.ini";
            std::ofstream(other) << "[ChatManager]\nSpellHitMode0=-1\nSpellHitMode1=3\nSpellHitMode2=bad\n";
            api.load_layout(dir / "defaults.ini", other, {});
            CHECK(conn.spell_hit_modes() == game::SpellHitModes{});
            CHECK(conn.hit_modes() == game::HitModes{});
        }
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat hit mode UI: gamepad controls use stable spell indices and put ALL last") {
    const auto root = fs::path(__FILE__).parent_path().parent_path();
    const char* fixture = R"lua(
calls = {}
local modes = {}
for i = 1, 11 do
  modes[i] = {id=i, name='Category ' .. i, mode=0, modes={'Normal', 'Abbreviated', 'Number Only'}}
end
modes[7].name, modes[7].mode = 'ALL', -1
modes[11].name, modes[11].mode = 'Healing Over Time', 1
hs = {
  ChatHitModes=function() return modes end,
  ChatSetHitMode=function(id, mode) calls[#calls+1] = {id, mode} end,
  Option=function() return nil end,
  OptionChoices=function() return {} end,
  ComboInfo=function() return nil end,
}
)lua";
    std::ifstream input(root / "ui/gamepad/options.lua");
    REQUIRE(input.good());
    const std::string source(std::istreambuf_iterator<char>{input}, {});
    lua_State* state = luaL_newstate();
    REQUIRE(state);
    struct CloseLua { lua_State* state; ~CloseLua() { lua_close(state); } } close{state};
    luaL_openlibs(state);
    REQUIRE(luaL_dostring(state, fixture) == LUA_OK);
    REQUIRE(hailstone::test::attach_mock_ui_api(state) == LUA_OK);
    const char* setup = R"lua(
ui = {window=function() end, GetSetting=function() end}
local theme = {C={}, palettes={list={{id='test', name='Test'}}}, palette='test'}
local libs = {['lib/theme.lua']=theme, ['lib/vitals.lua']={addOptions=function() end},
              ['lib/vibration.lua']={events={}},
              ['lib/keyboard.lua']={new=function() return {open=false} end}}
dofile = function(name) return libs[name] or {} end
)lua";
    const char* checks = R"lua(
local rows
for _, page in ipairs(PAGES) do if page[1] == "Interface" then rows = page[2]() end end
assert(rows, "Interface page missing")
assert(rows[#rows][1] == 'Hit mode: ALL')
local hot
for _, row in ipairs(rows) do if row[1] == 'Hit mode: Healing Over Time' then hot = row end end
assert(hot and hot[2] == 'Abbreviated')
hot[3](1)
rows[#rows][3](-1)
assert(#calls == 2 and calls[1][1] == 11 and calls[1][2] == 2)
assert(calls[2][1] == 7 and calls[2][2] == 2)
)lua";
    const auto code = std::string("local API = hs.UI\n") + setup + source + checks;
    const int result = luaL_dostring(state, code.c_str());
    INFO((result == LUA_OK ? "" : lua_tostring(state, -1)));
    CHECK(result == LUA_OK);
}

TEST_CASE("Layout profiles: chat reload reroutes visible scrollback and keeps cleared messages hidden") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir scratch("layout_profile_scrollback");
    {
        GameDir game(scratch.path());
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout({}, scratch.path() / "UI.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        view.add(ui::ChatChannel::Say, "cleared");
        CHECK(lua.run("return lines(1)") == "cleared");
        lua.run("hs.ChatClear(1)");
        view.add(ui::ChatChannel::Say, "visible main");
        view.add(ui::ChatChannel::Group, "visible group");
        CHECK(lua.run("return lines(1)") == "visible main|visible group");
        view.add(ui::ChatChannel::Group, "pending group");

        IniFile saved;
        saved.set_int("ChatManager", "NumWindows", 1);
        saved.set_int("ChatManager", "ChatWindow1_LanguageId", 0);
        saved.set_int("ChatManager", "ChatWindow1_FontStyle", 9);
        saved.set_int("ChatManager", std::format("ChannelMap{}", game::chat_channel_of_color(258)), 1);
        const auto layout_file = scratch.path() / "profile-test.ini";
        REQUIRE(saved.save(layout_file));
        ui::UiIni layout;
        layout.load({}, layout_file);
        app::chat_layout_loaded(layout, host, scratch.path(), true);
        CHECK(lua.run("return lines(1)") == "visible main");
        CHECK(lua.run("return lines(2)") == "visible group|pending group");
        CHECK(lua.run("local font = hs.ChatInfo(2); return font") == "9");
        app::chat_layout_loaded(layout, host, scratch.path(), false);
        CHECK(lua.run("local font = hs.ChatInfo(2); return font") == "3");
        app::chat_host_gone(host, layout);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat search: the button follows the character across windows and layout reloads") {
    test::ScratchDir scratch("chat_search_preference");
    const auto first = scratch.path() / "First.ini";
    const auto second = scratch.path() / "Second.ini";
    std::ofstream(first) << "[ChatManager]\nFullContextMenus=1\n"; // existing layout without the new preference
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout({}, first, {});
    Lua lua(api);
    REQUIRE(app::chat_tabs::new_window("Other") != 0);
    REQUIRE(lua.run(R"lua(
        chat = hs.UI.chat
        local version, state = chat.ManagerState()
        local windows = chat.Windows()
        assert(state.fullMenus and state.showSearchButton and #windows == 2)
        assert(windows[1].showSearchButton and windows[2].showSearchButton)
        assert(not chat.ManagerAction("search-button", 0, 0, "false"))
        assert(not chat.ManagerAction("search-button", 1, state.tabs[1].serial, false))
        assert(chat.ManagerAction("search-button", 0, 0, false))
        local updated, nextState = chat.ManagerState(version, state)
        assert(updated ~= version and nextState == state and state.showSearchButton == false and state.fullMenus)
        chat.Windows(windows)
        assert(windows[1].showSearchButton == false and windows[2].showSearchButton == false)
        assert(chat.ManagerAction("search-button", 0, 0, false))
        return select("#", chat.ManagerState(updated)) == 1
    )lua") == "true");
    REQUIRE(api.save_layout());
    api.load_layout({}, second, {});
    CHECK(lua.run("return select(2, chat.ManagerState()).showSearchButton") == "true");
    api.load_layout({}, first, {});
    CHECK(lua.run("return chat.Windows()[1].showSearchButton") == "false");
    CHECK(lua.run("return chat.ManagerAction('search-button', 0, 0, true)") == "true");
    REQUIRE(api.save_layout());
    api.load_layout({}, first, {});
    CHECK(lua.run("return chat.Windows()[1].showSearchButton") == "true");
}

TEST_CASE("Chat search: a paged search keeps unread tabs until jumping and follows a tab across frames") {
    namespace tabs = app::chat_tabs;
    test::ScratchDir scratch("chat_search_tabs");
    ui::ChatView view;
    app::UiHost host;
    std::vector<std::string> sent;
    host.submit_chat = [&](const std::string& text) { sent.push_back(text); };
    host.in_game = host.ui_ready = true;
    host.chat = &view;
    const auto layout = scratch.path() / "UI.ini";
    std::ofstream(layout) << "[ChatManager]\nNumWindows=1\nChatWindow1_LanguageId=0\n"
                          << "ChatWindow1_Group=1\nChatWindow1_Name=Guild\nChatWindow1_DefaultChannel=0\n"
                          << "ChatGroup1_Selected=1\nChannelMap"
                          << game::chat_channel_of_color(259) << "=1\n";
    app::UiApi api(host);
    api.load_layout({}, layout, {});
    Lua lua(api);
    view.add(ui::ChatChannel::Say, "An old bridge [1]");
    view.lines.back().restored = true;
    view.lines.back().time = 0;
    view.add(ui::ChatChannel::Guild, "No match");
    view.add(ui::ChatChannel::Guild, "Ada says, 'Bridge [2]'");
    view.add(ui::ChatChannel::Say, "Another BRIDGE [3]");
    REQUIRE(lua.run(R"lua(
local chat = hs.UI.chat
rows = {}
local v, page, total = chat.Search("bRiDgE [", nil, rows, 1, 2)
assert(page == rows and #rows == 2 and total == 3)
assert(rows[1].text == "Another BRIDGE [3]" and rows[1].slot == 1 and rows[1].part == 0)
assert(rows[2].tab == "Guild" and rows[2].text:sub(rows[2].start, rows[2].start + 5) == "Bridge")
serial, seq, entry = rows[2].serial, rows[2].seq, rows[1]
mainSerial, mainSeq = entry.serial, entry.seq
assert(chat.Windows()[1].tabs[1].serial == mainSerial)
local repeatV, unchanged, count, pos = chat.Search("bRiDgE [", v, rows, 1, 2, serial, seq, 0)
assert(repeatV == v and unchanged == nil and count == total and pos == 2)
local nextV, last = chat.Search("bRiDgE [", v, rows, 3, 2)
assert(nextV ~= v and last == rows and #rows == 1 and rows[1] == entry and rows[1].time == "")
assert(rows[1].text == "An old bridge [1]")
local w, tab, index, part = chat.Locate(serial, seq, 0)
return w == 1 and tab == 2 and index == 2 and part == 0
)lua") == "true");
    CHECK(tabs::group(1).selected == 1);
    CHECK(tabs::tab(2).unread);
    view.add(ui::ChatChannel::Guild, "A new bridge [4]");
    REQUIRE(lua.run(R"lua(
local chat = hs.UI.chat
local _, _, total, pos = chat.Search("bRiDgE [", nil, rows, 1, 1, serial, seq, 0)
assert(#rows == 1 and total == 4 and pos == 3)
local w, tab, index, part = chat.Jump(serial, seq, 0)
return w == 1 and tab == 2 and index == 2 and part == 0
)lua") == "true");
    CHECK(tabs::group(1).selected == 2);
    CHECK_FALSE(tabs::tab(2).unread);
    CHECK(lua.run("return hs.UI.chat.SubmitDraft(mainSerial, 'say draft')") == "true");
    CHECK(tabs::group(1).selected == 2);
    REQUIRE(tabs::detach(2) == 2);
    CHECK(lua.run("return hs.UI.chat.SubmitDraft(serial, 'guild draft')") == "true");
    CHECK(lua.run("local w, t, i = hs.ChatJump(serial, seq) return w == 2 and t == 2 and i == 2") == "true");
    REQUIRE(tabs::close(2));
    REQUIRE(tabs::new_tab(1, "Reused slot") == 2);
    CHECK(lua.run("return hs.UI.chat.SubmitDraft(serial, 'stale draft')") == "false");
    CHECK(sent == std::vector<std::string>{"say draft", "/guildsay guild draft"});
    CHECK(lua.run("return hs.ChatJump(serial, seq)") == "nil");
    CHECK(lua.run("local _, _, n = hs.ChatSearch('bridge') return n") == "2");
    REQUIRE(tabs::clear(1));
    CHECK(lua.run("local _, _, n = hs.ChatSearch('bridge') return n") == "0");
    CHECK(lua.run("return hs.ChatLocate(mainSerial, mainSeq)") == "nil");
    CHECK(lua.run("return hs.ChatJump(mainSerial, mainSeq)") == "nil");
}

TEST_CASE("Chat search: a draft cannot follow a change of default channel or recipient") {
    test::ScratchDir scratch("chat_draft_destination");
    ui::ChatView view;
    app::UiHost host;
    std::vector<std::string> sent;
    host.submit_chat = [&](const std::string& text) { sent.push_back(text); };
    host.in_game = host.ui_ready = true;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout({}, scratch.path() / "UI.ini", {});
    Lua lua(api);
    REQUIRE(lua.run(R"lua(
chat = hs.UI.chat
local serial = chat.Windows()[1].tabs[1].serial
assert(chat.ManagerAction("channel", 1, serial, 2))
local draft = chat.Windows()[1].tabs[1].draftSerial
assert(chat.ManagerAction("channel", 1, serial, 8))
assert(chat.Windows()[1].tabs[1].serial == serial)
return not chat.SubmitDraft(draft, "group only")
)lua") == "true");
    REQUIRE(app::set_active_chat_default(7, "Ada", 0));
    REQUIRE(lua.run("tellDraft = chat.Windows()[1].tabs[1].draftSerial return tellDraft ~= nil") == "true");
    REQUIRE(app::set_active_chat_default(7, "Bea", 0));
    CHECK(lua.run("return chat.SubmitDraft(tellDraft, 'for Ada')") == "false");
    CHECK(sent.empty());
    CHECK(lua.run("return chat.SubmitDraft(chat.Windows()[1].tabs[1].draftSerial, 'for Bea')") == "true");
    CHECK(sent == std::vector<std::string>{"/tell Bea for Bea"});
}

TEST_CASE("Chat search: item labels and compact speaker names are searchable, metadata and markup are not") {
    test::ScratchDir scratch("chat_search_links");
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout({}, scratch.path() / "UI.ini", {});
    Lua lua(api);
    const auto link = game::make_item_link(1001, "Cloth Cap", false);
    ChatPresentation speaker;
    speaker.channel = 2;
    speaker.speaker = "Rinna";
    speaker.body = "Selling " + link;
    view.add(ui::ChatChannel::Group, "Rinna tells the group, 'Selling " + link + "'", 0, 0, "Rinna", false, -1, speaker);
    CHECK(lua.run(R"lua(
local chat = hs.UI.chat
local _, page = chat.Search("Cloth Cap")
assert(#page == 1 and page[1].text == "Rinna tells the group, 'Selling Cloth Cap'")
local _, _, markup = chat.Search("WndNotify")
local _, _, metadata = chat.Search("000000")
return markup == 0 and metadata == 0
)lua") == "true");
    app::chat_tabs::Formatting format;
    format.tags = app::chat_tabs::ChannelTags::Short;
    REQUIRE(app::chat_tabs::set_formatting(1, format));
    CHECK(lua.run("local _, r = hs.ChatSearch('rinna: selling') return r[1].text") == "[P] Rinna: Selling Cloth Cap");
}

TEST_CASE("Chat search: group children, literal text and stale offsets after trimming") {
    test::ScratchDir scratch("chat_search_groups");
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout({}, scratch.path() / "UI.ini", {});
    Lua lua(api);
    view.add(ui::ChatChannel::Say, "bridge on the hill");
    view.add_chat_group("Notes", {"left", "east \agbridge\ax & <gates>", "right"});
    REQUIRE(lua.run(R"lua(
local chat = hs.UI.chat
v, rows, count = chat.Search("bridge")
assert(count == 2 and rows[1].part == 2 and rows[1].text == "east bridge & <gates>")
serial, seq, old = rows[1].serial, rows[1].seq, rows[2].seq
assert(chat.Locate(serial, seq, 2) == nil and chat.Jump(serial, seq, 4) == nil)
assert(chat.Jump(serial, old, 1) == nil)
local _, before = chat.Text(1, nil, false, false, false, true)
assert(not before[2]:find("bridge", 1, true))
local w, tab, index, part = chat.Jump(serial, seq, 2)
assert(w == 1 and tab == 1 and index == 2 and part == 2)
local _, after = chat.Text(1, nil, false, false, false, true)
return after[index]:find("bridge", 1, true) ~= nil and chat.Locate(serial, seq, 2) == 1
)lua") == "true");
    view.max_lines = 2;
    view.add(ui::ChatChannel::Say, "unrelated");
    CHECK(lua.run(R"lua(
local chat = hs.UI.chat
local _, page, total, pos = chat.Search("bridge", v, rows, 1, 50, serial, seq, 2)
assert(page == rows and #rows == 1 and total == 1 and pos == 1)
assert(chat.Jump(serial, old) == nil)
local w, tab, index = chat.Locate(serial, seq, 2)
return w == 1 and tab == 1 and index == 1
)lua") == "true");
    view.add(ui::ChatChannel::Say, "new bridge");
    CHECK(lua.run("return hs.ChatJump(serial, seq, 2)") == "nil");
    CHECK(lua.run("local _, r = hs.ChatSearch('bridge') return #r == 1 and r[1].text == 'new bridge'") == "true");
    CHECK(lua.run("local _, r, n = hs.ChatSearch('') return #r == 0 and n == 0") == "true");
    host.in_game = false;
    CHECK(lua.run("local _, r = hs.ChatSearch('bridge') return #r") == "0");
}

TEST_CASE("Chat windows: each window keeps its own last 1000 lines; a busy one does not push out a quiet one's") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_window_lines_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        const char* count2 = "local _, l = hs.ChatText(2) return #l";
        const char* first2 = "local _, l = hs.ChatText(2) return (l[1]:gsub('<[^>]*>', ''))";

        view.add(ui::ChatChannel::Tell, "psst");
        view.add(ui::ChatChannel::Say, "hello");
        CHECK(lua.run("return hs.ChatNewWindow()") == "2");
        lua.run("hs.ChatSetFilter(2, 'Melee', true)"); // (and its line "All melee channels ...")
        for (int i = 1; i <= 3500; ++i) { // (more than the whole buffer once held)
            view.add(ui::ChatChannel::Combat, std::format("hit {}", i), 0, 265); // Your Hits: window 2
            if (i % 100 == 0) lua.run("return #hs.ChatWindows()"); // routed (and trimmed) as the scripts look
        }
        CHECK(lua.run(count2) == "1000");
        CHECK(lua.run(first2) == "hit 2501");
        CHECK(lua.run("return lines(1)") == "psst|hello"); // the main window's lines all stay
        CHECK(view.lines.size() == 1002);

        // Clearing still goes by each line's number, with lines gone from the middle of the buffer.
        lua.run("hs.ChatClear(1)");
        CHECK(lua.run("return lines(1)") == "");
        view.add(ui::ChatChannel::Say, "again");
        CHECK(lua.run("return lines(1)") == "again");
        CHECK(lua.run(count2) == "1000");
        view.add(ui::ChatChannel::Combat, "hit 3501", 0, 265);
        CHECK(lua.run(first2) == "hit 2502");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: full interleaved tabs trim only the destination, including when a slot is reused") {
    namespace tabs = app::chat_tabs;
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        test::ScratchDir scratch("chat_tabs_full");
        GameDir game(scratch.path());
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout({}, scratch.path() / "UI.ini", {});
        Lua lua(api);
        for (int slot = 2; slot <= tabs::kMaxSlots; ++slot)
            REQUIRE(tabs::new_tab(1) == slot);
        REQUIRE(tabs::select(1, 2));
        lua.run(std::format("hs.ChatSetFilter(1, {}, true)", game::chat_channel_of_color(265)));
        view.lines.clear(); // skip the filter change notice
        for (int i = 0; i < 1000; ++i) {
            for (int slot = 1; slot <= tabs::kMaxSlots; ++slot) {
                view.add(ui::ChatChannel::System, "history");
                view.lines.back().window = tabs::tab(slot).serial;
            }
        }
        CHECK(lua.run("busy = hs.ChatText(1); return #select(2, hs.ChatText(1))") == "1000");
        REQUIRE(tabs::select(1, 1));
        CHECK(lua.run("quiet = hs.ChatText(1); return #select(2, hs.ChatText(1))") == "1000");
        REQUIRE(view.lines.size() == 32000);
        const auto first = view.lines.front().seq;
        view.add(ui::ChatChannel::Combat, "hit", 0, 265);
        CHECK(lua.run("return hs.ChatText(1) == quiet") == "true");
        REQUIRE(view.lines.size() == 32000);
        CHECK(view.lines.front().seq == first);
        REQUIRE(tabs::select(1, 2));
        CHECK(lua.run(R"(
local v, delta, reset, count = hs.ChatText(1, busy, false, false, true)
return not reset and #delta == 1 and count == 1000 and delta[1]:find("hit") ~= nil
)") == "true");
        const auto retired = tabs::tab(2).serial;
        REQUIRE(tabs::close(2));
        REQUIRE(tabs::new_tab(1) == 2);
        CHECK(lua.run("return #select(2, hs.ChatText(1))") == "0");
        view.add_chat_group("New", {"a", "b", "c"});
        view.lines.back().window = tabs::tab(2).serial;
        CHECK(lua.run(R"(
local _, rows, _, count = hs.ChatText(1, nil, false, false, true)
return #rows == 3 and count == 3
)") == "true");
        CHECK(view.lines.size() == 32000);
        CHECK(view.lines.front().seq == first);
        CHECK(view.lines.tab(retired).size() == 999);
        CHECK(view.lines.tab(tabs::tab(2).serial).size() == 1);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: a pending burst stays bounded before a reader exists") {
    ui::ChatView view;
    view.max_lines = 2;
    view.add(ui::ChatChannel::Say, "a");
    view.add(ui::ChatChannel::Say, "b");
    view.add(ui::ChatChannel::Say, "c");
    REQUIRE(view.lines.size() == 2);
    CHECK(view.lines.front().text == "b");
    CHECK(view.lines.back().text == "c");
    view.max_lines = 0;
    view.add(ui::ChatChannel::Say, "d");
    CHECK(view.lines.empty());
    CHECK_FALSE(view.lines.pending());
}

TEST_CASE("Chat windows: hs.ChatText's version is the window's own; the incremental form sends only the new lines") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_text_since_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        // A script's copy of a window's lines, kept up with the incremental form as the modern chat keeps it.
        lua.run(R"(
_G.held = {}
function _G.follow(slot)
  local h = held[slot] or { version = -1, lines = {} }
  held[slot] = h
  local v, l, reset, count = hs.ChatText(slot, h.version, false, false, true)
  if v == h.version then return "same" end
  h.version = v
  if reset then h.lines = {} end
  for _, s in ipairs(l) do h.lines[#h.lines + 1] = (s:gsub("<[^>]*>", "")) end
  while #h.lines > count do table.remove(h.lines, 1) end
  return (reset and "reset:" or "add:") .. #l
end
function _G.text(slot) return table.concat(held[slot].lines, "|") end
function _G.all(slot)
  local _, l = hs.ChatText(slot)
  local out = {}
  for _, s in ipairs(l) do out[#out + 1] = (s:gsub("<[^>]*>", "")) end
  return table.concat(out, "|")
end
)");
        view.add(ui::ChatChannel::Say, "hello");
        CHECK(lua.run("return hs.ChatNewWindow()") == "2");
        lua.run("hs.ChatSetFilter(2, 'Melee', true)");
        CHECK(lua.run("return follow(1)") == "reset:1");
        CHECK(lua.run("return follow(2)") == "reset:1"); // (its "All melee channels ..." line)
        CHECK(lua.run("return follow(1)") == "same");

        // A line in one window leaves the other's version as it was; the window it went to gets that line alone.
        CHECK(lua.run("_G.v1 = hs.ChatText(1) return 'ok'") == "ok");
        view.add(ui::ChatChannel::Combat, "hit 1", 0, 265);
        CHECK(lua.run("return tostring(hs.ChatText(1) == v1)") == "true");
        CHECK(lua.run("return follow(1)") == "same");
        CHECK(lua.run("return follow(2)") == "add:1");
        view.add(ui::ChatChannel::Say, "again");
        view.add(ui::ChatChannel::Say, "and again");
        CHECK(lua.run("return follow(1)") == "add:2");
        CHECK(lua.run("return text(1)") == "hello|again|and again");
        CHECK(lua.run("return text(1) == all(1)") == "true");
        // The old form still gives every line when the version differs, and the version alone when it is the same.
        CHECK(lua.run("local v, l = hs.ChatText(1, -1) return #l") == "3");
        CHECK(lua.run("local v = hs.ChatText(1) local v2, l = hs.ChatText(1, v) return tostring(l)") == "nil");

        // Past 1000 lines the oldest leave the front: the script drops them by the count.
        for (int i = 2; i <= 1003; ++i) view.add(ui::ChatChannel::Combat, std::format("hit {}", i), 0, 265);
        CHECK(lua.run("return follow(2)") == "add:1000"); // (hit 2 and 3 left the buffer before the script looked)
        CHECK(lua.run("return #held[2].lines .. ' ' .. held[2].lines[1]") == "1000 hit 4");
        CHECK(lua.run("return text(2) == all(2)") == "true");

        // Clear: everything again (none), and from there new lines only.
        lua.run("hs.ChatClear(1)");
        CHECK(lua.run("return follow(1)") == "reset:0");
        view.add(ui::ChatChannel::Say, "after");
        CHECK(lua.run("return follow(1)") == "add:1");
        CHECK(lua.run("return text(1)") == "after");
        // Another stamp setting, another window's version: everything again.
        CHECK(lua.run("local v, l, reset = hs.ChatText(1, held[1].version, false, true, true) return tostring(reset)") ==
              "true");
        CHECK(lua.run("local v, l, reset = hs.ChatText(2, held[1].version, false, false, true) return tostring(reset)") ==
              "true");
        CHECK(lua.run(R"(
local seconds = hs.ChatText(1, nil, false, true)
assert(seconds == hs.ChatText(1, nil, false, "24h-seconds"))
local v, lines, reset, count = hs.ChatText(1, seconds, false, "24h-minutes", true)
assert(v ~= seconds and reset and #lines == 1 and count == 1)
_G.stampedVersion = v
return true
)") == "true");
        view.add(ui::ChatChannel::Say, "with timestamps");
        CHECK(lua.run(R"(
local v, lines, reset, count = hs.ChatText(1, stampedVersion, false, "24h-minutes", true)
assert(v ~= stampedVersion and not reset and #lines == 1 and count == 2)
return (lines[1]:gsub("<[^>]*>", "")):match("^%[%d%d:%d%d%] with timestamps$") ~= nil
)") == "true");

        // The buffer emptied (a camp): with no line since, everything again (none); with lines since, those, and
        // the lines gone are dropped by the count.
        view.lines.clear();
        ++view.revision;
        CHECK(lua.run("return follow(2)") == "reset:0");
        CHECK(lua.run("return text(2)") == "");
        CHECK(lua.run("return follow(1)") == "reset:0");
        view.add(ui::ChatChannel::Say, "new");
        CHECK(lua.run("return follow(1)") == "add:1");
        CHECK(lua.run("return text(1)") == "new");
        view.lines.clear();
        ++view.revision;
        view.add(ui::ChatChannel::Say, "fresh");
        CHECK(lua.run("return follow(1)") == "add:1");
        CHECK(lua.run("return text(1)") == "fresh");
    }
    ImGui::DestroyContext(ctx);
}

// The first extended colour (355..408) that goes to `channel`, 0 when none does.
int extended_color_of(int channel) {
    for (int color = 355; color <= 408; ++color)
        if (game::chat_channel_of_color(color) == channel) return color;
    return 0;
}

TEST_CASE("Chat windows: extended channels take only the extended colours and keep their own filter menu") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("chat_extended_routes");
    fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game_dir(dir / "game");
    {
        net::GameConnection conn(game_dir);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game_dir;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        CHECK(lua.run("return hs.ChatNewWindow('Extended')") == "2");
        const auto original_server_settings = conn.chat_filters().settings;
        for (const auto& item : game::chat_filter_items()) {
            if (item.channel < game::kChatChannelCountRoF2 || item.channel == game::kChatChannelCode) continue;
            CAPTURE(item.channel);
            int color = extended_color_of(item.channel);
            REQUIRE(color != 0); // every extended channel in the menu is reached by an extended colour
            lua.run(std::format("hs.ChatSetFilter(2, {}, true); hs.ChatClear(2)", item.channel));
            const std::string text = std::format("route {}", item.channel);
            view.add(ui::ChatChannel::System, text, 0, static_cast<std::uint32_t>(color));
            CHECK(lua.run("return lines(2)") == text);
        }
        CHECK(lua.run("for _, f in ipairs(hs.ChatFilters(2)) do if f.id == 107 then return f.name end end") == "Alerts");
        CHECK(lua.run("return #hs.ChatFilterGroups()") == "11");
        CHECK(lua.run("for _, g in ipairs(hs.ChatFilterGroups()) do if g.name == 'Healing' then return g.parent end end") ==
              std::to_string(static_cast<int>(game::ChatFilterMenu::Extended)));
        CHECK(lua.run("for _, f in ipairs(hs.ChatFilters(2)) do if f.id == 101 then return f.menu end end") ==
              std::to_string(static_cast<int>(game::ChatFilterMenu::Healing)));

        CHECK(lua.run("return hs.ChatNewWindow('Healing')") == "3");
        lua.run("hs.ChatSetFilter(3, 'Healing', true); hs.ChatClear(3); hs.ChatClear(2)");
        view.add(ui::ChatChannel::System, "received heal", 0, 402);
        view.add(ui::ChatChannel::System, "other direct damage", 0, 379);
        CHECK(lua.run("return lines(3)") == "received heal");
        CHECK(lua.run("return lines(2)") == "other direct damage");
        CHECK(conn.chat_filters().settings == original_server_settings);

        // The Filters menu is InitContextMenu's (Randoms, Other and the Melee and Spells items where they were, ALL
        // last), then Hailstone's Hide All, then Extended (server). Every submenu ends in ALL and Hide All.
        lua.run("hs.ChatMenu(2)");
        REQUIRE(host.menus.size() == 1);
        auto find = [](const std::vector<app::UiHost::MenuRow>& rows, const char* name) {
            return std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.text == name; });
        };
        auto filters = find(host.menus[0].rows, "Filters");
        REQUIRE(filters != host.menus[0].rows.end());
        REQUIRE(filters->submenu);
        auto filter_rows = filters->submenu();
        auto check_bulk_controls = [](const std::vector<app::UiHost::MenuRow>& rows) {
            REQUIRE(rows.size() >= 2);
            CHECK(rows[rows.size() - 2].text == "ALL");
            CHECK(rows.back().text == "Hide All");
        };
        REQUIRE(filter_rows.size() >= 3);
        CHECK(filter_rows[filter_rows.size() - 3].text == "ALL");
        CHECK(filter_rows[filter_rows.size() - 2].text == "Hide All");
        CHECK(filter_rows.back().text == "Extended (server)");
        auto spells = find(filter_rows, "Spells");
        REQUIRE(spells != filter_rows.end());
        REQUIRE(spells->submenu);
        const auto spell_rows = spells->submenu();
        check_bulk_controls(spell_rows);
        CHECK(spell_rows.size() == 10); // the eight RoF2 items, ALL and Hide All
        auto melee = find(filter_rows, "Melee");
        REQUIRE(melee != filter_rows.end());
        REQUIRE(melee->submenu);
        const auto melee_rows = melee->submenu();
        check_bulk_controls(melee_rows);
        CHECK(melee_rows.size() == 20); // the 18 RoF2 items, ALL and Hide All
        REQUIRE(filter_rows.back().submenu);
        auto extended_rows = filter_rows.back().submenu();
        auto healing = find(extended_rows, "Healing");
        REQUIRE(healing != extended_rows.end());
        REQUIRE(healing->submenu);
        auto healing_rows = healing->submenu();
        check_bulk_controls(healing_rows);
        CHECK(healing_rows.size() == 7); // five channels, ALL and Hide All
        api.save_layout();
    }
    {
        net::GameConnection conn(game_dir);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game_dir;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        for (const auto& item : game::chat_filter_items()) {
            if (item.channel < game::kChatChannelCountRoF2 || item.channel == game::kChatChannelCode) continue;
            const int window = item.menu == game::ChatFilterMenu::Healing ? 3 : 2;
            CHECK(lua.run(std::format("for _, f in ipairs(hs.ChatFilters({})) do if f.id == {} then return f.on end end",
                                      window, item.channel)) == "true");
        }
        view.add(ui::ChatChannel::System, "alert after reload", 0, 408);
        view.add(ui::ChatChannel::System, "heal after reload", 0, 402);
        CHECK(lua.run("return lines(2)") == "alert after reload");
        CHECK(lua.run("return lines(3)") == "heal after reload");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: a layout and colours saved before the extended channels load as they were") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("chat_main_era_layout");
    fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    // User_1..99 only, as the original and the client before the extended colours keep them.
    std::string colors = "[TextColors]\n";
    for (int n = 1; n <= game::kChatUserColorCountRoF2; ++n)
        colors += std::format("User_{0}_Red={0}\nUser_{0}_Green=1\nUser_{0}_Blue=2\n", n);
    std::ofstream(dir / "game" / "eqclient.ini", std::ios::binary) << colors;
    GameDir game_dir(dir / "game");
    test::seed_defaults(game_dir);
    {
        net::GameConnection conn(game_dir);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game_dir;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        CHECK(lua.run("return hs.ChatNewWindow('Combat')") == "2");
        lua.run("hs.ChatSetFilter(2, 22, true); hs.ChatSetFilter(2, 40, true); hs.ChatSetFilter(2, 56, true)");
        api.save_layout();
    }
    // As the client before the extended channels wrote it: ChannelMap0..56 only.
    {
        std::ifstream in(dir / "UI_Test_Server.ini", std::ios::binary);
        std::string saved{std::istreambuf_iterator<char>(in), {}}, kept, line;
        bool had_56 = false;
        for (std::size_t at = 0; at < saved.size();) {
            std::size_t end = saved.find('\n', at);
            line = saved.substr(at, end == std::string::npos ? std::string::npos : end + 1 - at);
            at = end == std::string::npos ? saved.size() : end + 1;
            int n = -1;
            if (line.starts_with("ChannelMap")) n = std::atoi(line.c_str() + 10);
            if (n == 56) had_56 = true;
            if (n < game::kChatChannelCountRoF2) kept += line;
        }
        REQUIRE(had_56);
        std::ofstream(dir / "UI_Test_Server.ini", std::ios::binary | std::ios::trunc) << kept;
    }
    {
        net::GameConnection conn(game_dir);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game_dir;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        CHECK(lua.run("return #hs.ChatWindows()") == "2");
        view.add(ui::ChatChannel::System, "non melee", 0, 283); // Chat::NonMelee: Non Melee Hits (40)
        view.add(ui::ChatChannel::System, "red", 0, 13);        // Other (22)
        view.add(ui::ChatChannel::System, "pvp", 0, 350);       // PvP Messages (56)
        view.add(ui::ChatChannel::System, "alert", 0, 408);     // an extended channel: the main window still
        CHECK(lua.run("return lines(2)") == "non melee|red|pvp");
        CHECK(lua.run("return lines(1)") == "alert");
        for (int index = 0; index < game::kChatUserColorCountRoF2; ++index)
            CHECK(app::user_color_rgb(index) == (static_cast<std::uint32_t>(index + 1) << 16 | 0x0102u));
        for (int index = game::kChatUserColorCountRoF2; index < game::kChatUserColorCount; ++index)
            CHECK(app::user_color_rgb(index) == app::default_user_color_rgb(index));
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat palette: extended colours load, edit, persist and reset without writing game assets") {
    constexpr std::array considers{game::Con::Red, game::Con::Yellow, game::Con::White,
                                   game::Con::DarkBlue, game::Con::LightBlue, game::Con::Green, game::Con::Gray};
    for (std::size_t index = 0; index < considers.size(); ++index)
        CHECK(app::default_user_color_rgb(390 - 256 + static_cast<int>(index)) == game::con_rgb(considers[index]));
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("chat_extended_colors");
    fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    const std::string asset_ini = "[TextColors]\nUser_3_Red=7\nUser_3_Green=8\nUser_3_Blue=9\n"
                                  "User_100_Red=1\nUser_100_Green=2\nUser_100_Blue=3\n"
                                  "User_153_Red=4\nUser_153_Green=5\nUser_153_Blue=6\n";
    std::ofstream(dir / "game" / "eqclient.ini", std::ios::binary) << asset_ini;
    GameDir game_dir(dir / "game");
    test::seed_defaults(game_dir);
    auto chosen_color = [](int index) { return 0x010000u + static_cast<std::uint32_t>(index) * 0x0101u; };
    for (int session = 0; session < 2; ++session) {
        net::GameConnection conn(game_dir);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game_dir;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        auto names = api.list_texts("OptionsWindow", "ColorChooseList");
        CHECK(names.size() == 151); // 97 existing visible rows plus all 54 extended colours
        for (int index = 99; index < game::kChatUserColorCount; ++index) {
            CHECK_FALSE(app::extended_chat_color_name(index).empty());
            CHECK(std::count(names.begin(), names.end(), app::extended_chat_color_name(index)) == 1);
        }
        if (session == 0) {
            CHECK(app::user_color_rgb(99) == 0x010203u);
            CHECK(app::user_color_rgb(152) == 0x040506u);
            auto alerts = std::find(names.begin(), names.end(), "Alerts");
            REQUIRE(alerts != names.end());
            CHECK(api.click_list("OptionsWindow", "ColorChooseList", static_cast<int>(alerts - names.begin()), 0));
            CHECK(api.click_child("OptionsWindow", "UserColorChange"));
            REQUIRE(host.color_pick);
            host.color_pick->done(0xff123456u);
            CHECK(app::user_color_rgb(152) == 0x123456u);
            for (int index = 99; index < game::kChatUserColorCount; ++index)
                app::set_user_color(host, index, chosen_color(index));
            app::set_user_color(host, 153, 0xabcdefu); // outside the palette
            IniFile saved;
            REQUIRE(saved.load(dir / "chat.ini"));
            CHECK_FALSE(saved.get("TextColors", "User_154_Red"));
            for (int index = 99; index < game::kChatUserColorCount; ++index)
                CHECK(saved.get_int("TextColors", std::format("User_{}_Red", index + 1), -1) ==
                      static_cast<int>((chosen_color(index) >> 16) & 0xffu));
        } else {
            for (int index = 99; index < game::kChatUserColorCount; ++index)
                CHECK(app::user_color_rgb(index) == chosen_color(index));
            CHECK(app::user_color_rgb(2) == 0x070809u); // unchanged read-only asset default
            CHECK(api.click_child("OptionsWindow", "UserColorDefault"));
            REQUIRE(host.confirm);
            host.confirm->done(false);
            CHECK(app::user_color_rgb(152) == chosen_color(152));
            host.confirm->done(true);
            for (int index = 0; index < game::kChatUserColorCount; ++index)
                CHECK(app::user_color_rgb(index) == app::default_user_color_rgb(index));
            CHECK(app::user_color_rgb(153) == app::user_color_rgb(0));
            IniFile saved;
            REQUIRE(saved.load(dir / "chat.ini"));
            CHECK(saved.get_int("TextColors", "User_153_Red", -1) ==
                  static_cast<int>((app::default_user_color_rgb(152) >> 16) & 0xffu));
        }
    }
    std::ifstream unchanged(dir / "game" / "eqclient.ini", std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(unchanged), {}) == asset_ini);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: GetChannelFromColor, the Filters menu, the tell menus' text, LastTell_Add") {
    CHECK(game::chat_channel_of_color(256) == 0);  // say
    CHECK(game::chat_channel_of_color(307) == 0);  // our say
    CHECK(game::chat_channel_of_color(257) == 1);  // tell
    CHECK(game::chat_channel_of_color(308) == 1);  // the tell echo
    CHECK(game::chat_channel_of_color(327) == 3);  // raid
    CHECK(game::chat_channel_of_color(345) == 4);  // guild
    CHECK(game::chat_channel_of_color(291) == 12); // chat channel 1
    CHECK(game::chat_channel_of_color(324) == 21); // our chat channel 10
    CHECK(game::chat_channel_of_color(277) == 28); // my death
    CHECK(game::chat_channel_of_color(350) == 56); // PvP (0x15e)
    CHECK(game::chat_channel_of_color(13) == 22);  // the basic colours: Other
    CHECK(game::chat_channel_of_color(351) == 22);
    // every channel but the unused 48 is in a menu once
    std::array<int, game::kChatChannelCount> seen{};
    for (const auto& it : game::chat_filter_items()) ++seen[it.channel];
    for (int ch = 0; ch < game::kChatChannelCountRoF2; ++ch) CHECK(seen[static_cast<std::size_t>(ch)] == (ch == 48 ? 0 : 1));

    CHECK(game::tell_menu_text("Bob", "tell") == "/tell Bob ");
    CHECK(game::tell_menu_text("server.Bob", "tell") == ";tell server.Bob ");
    CHECK(game::tell_menu_text(".Bob", "tell") == ";tell Bob ");
    CHECK(game::tell_menu_text("[Bob", "tell") == "[tell Bob ");

    std::vector<std::string> names;
    for (int i = 0; i < 55; ++i) game::add_last_tell(names, "p" + std::to_string(i));
    CHECK(names.size() == 50);
    CHECK(names.front() == "p54");
    game::add_last_tell(names, "P50");
    CHECK(names.size() == 50);
    CHECK(names[0] == "P50");
    CHECK(names[1] == "p54");
    CHECK(std::count_if(names.begin(), names.end(), [](const std::string& n) { return n == "p50"; }) == 0);

    CHECK(game::hit_mode_eqstr(0, 2) == 15036); // Number Only
    CHECK(game::hit_mode_eqstr(1, 2) == 15037); // Miss Only
    CHECK(game::hit_mode_eqstr(6, 2) == 15036); // ALL's
}

TEST_CASE("Chat windows: the reply keys' index (LastTell_CycleIndex) and CYCLEREPLY's text") {
    std::vector<std::string> names;
    int index = 0;
    CHECK_FALSE(game::cycle_last_tell(names, index, false)); // no names: 12364, the index stays
    CHECK(index == 0);
    names = {"Cara", "Bob", "Ann"}; // the newest first
    // CYCLEREPLY: one older while there is one, then back to the newest
    CHECK(game::cycle_last_tell(names, index, false));
    CHECK(index == 1);
    game::cycle_last_tell(names, index, false);
    CHECK(index == 2);
    game::cycle_last_tell(names, index, false);
    CHECK(index == 0);
    // CYCLEREPLY_BACK: one newer, from the newest round to the oldest
    game::cycle_last_tell(names, index, true);
    CHECK(index == 2);
    game::cycle_last_tell(names, index, true);
    CHECK(index == 1);
    std::vector<std::string> full;
    for (int i = 0; i < 50; ++i) full.push_back("p" + std::to_string(i));
    index = 0;
    game::cycle_last_tell(full, index, true);
    CHECK(index == 49);
    game::cycle_last_tell(full, index, false);
    CHECK(index == 0); // past the 50th: the newest

    CHECK(game::reply_target_text("Bob", "/rtarget") == "/rtarget Bob");
    CHECK(game::reply_target_text("[Bob", "/rtarget") == "/rtarget Bob");
    CHECK(game::reply_target_text(";Bob", "/rtarget") == "/rtarget Bob");

    // The chat input's text decides: past its first character "rtarget", else "tell" (case-sensitive), else nothing.
    index = 0;
    auto r = game::cycle_reply("/tell ", names, index, false, "/tell", "/rtarget");
    CHECK(index == 1);
    CHECK(r.text == "/tell Bob ");
    CHECK(r.messages.empty());
    r = game::cycle_reply(";tell Bob hi", names, index, false, "/tell", "/rtarget");
    CHECK(r.text == "/tell Ann ");
    r = game::cycle_reply("/rtarget Ann", names, index, true, "/tell", "/rtarget");
    CHECK(index == 1);
    CHECK(r.text == "/rtarget Bob");
    names[1] = "[Bob";
    r = game::cycle_reply("/tell x", names, index, true, "/tell", "/rtarget");
    CHECK(r.text == "/tell Cara ");
    r = game::cycle_reply("/tell x", names, index, false, "/tell", "/rtarget");
    CHECK(r.text == "[tell Bob ");
    r = game::cycle_reply("/TELL x", names, index, false, "/tell", "/rtarget");
    CHECK(r.text.empty());
    CHECK(index == 1); // not a reply line: the index stays
    r = game::cycle_reply("hello", names, index, false, "/tell", "/rtarget");
    CHECK(r.text.empty());
    CHECK(r.messages.empty());
    // Nobody to reply to: 12364 (the index's) and 12365, the input stays.
    names.clear();
    index = 0;
    r = game::cycle_reply("/tell ", names, index, false, "/tell", "/rtarget");
    CHECK(r.text.empty());
    CHECK(r.messages == std::vector<std::uint32_t>{12364, 12365});

    // Each new name puts the index back on the newest.
    game::SocialState social;
    game::add_last_tell(social, "Ann");
    game::add_last_tell(social, "Bob");
    social.last_tell_index = 1;
    game::add_last_tell(social, "Cara");
    CHECK(social.last_tell_index == 0);
    CHECK(social.last_tells.front() == "Cara");
}

TEST_CASE("Chat windows: the chat keys fill the active window's input (TELL, CMDMODE_*, HISTORY_*) and page it") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_keys_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    std::vector<std::string> submitted;
    {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        host.submit_chat = [&](const std::string& t) { submitted.push_back(t); };
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        const char* take = "local t, r = hs.ChatTakeFocus(1, 'typed'); return tostring(t) .. '|' .. tostring(r)";
        CHECK(lua.run(take) == "nil|nil");
        app::tell_key(); // (no eqstr 13974 here: the English word)
        CHECK(lua.run(take) == "/tell |true");
        CHECK(lua.run(take) == "nil|nil"); // once
        app::put_chat_input("'");
        CHECK(lua.run(take) == "'|true");

        // HISTORY_UP / HISTORY_DOWN: the lines sent before, as the input's Up / Down
        lua.run("hs.ChatSubmit(1, 'one')");
        lua.run("hs.ChatSubmit(1, 'two')");
        app::chat_history_key(true);
        CHECK(lua.run(take) == "two|true");
        app::chat_history_key(true);
        CHECK(lua.run(take) == "one|true");
        app::chat_history_key(false);
        CHECK(lua.run(take) == "two|true");

        // PAGEUP / PAGEDOWN: once, for the active window
        CHECK(lua.run("return hs.ChatPage(1)") == "nil");
        CHECK(lua.run("return hs.ChatNewWindow()") == "2");
        app::chat_page_key(-1);
        CHECK(lua.run("return hs.ChatPage(2)") == "nil");
        CHECK(lua.run("return hs.ChatPage(1)") == "-1");
        CHECK(lua.run("return hs.ChatPage(1)") == "nil");
        lua.run("hs.ChatSetAlwaysHere(1, false)");
        lua.run("hs.ChatActivate(2)");
        app::chat_page_key(1);
        CHECK(lua.run("return hs.ChatPage(2)") == "1");

        // The chat input's Tab with nobody to reply to, or on another line: the input stays.
        CHECK(lua.run("return hs.ChatCycleReply('/tell ', false)") == "nil");
        CHECK(lua.run("return hs.ChatCycleReply('hello', true)") == "nil");

        // hs.ChatReplyNames: the players to reply to, newest first (the Reply to... menu's), read without moving the
        // reply keys' index.
        const char* reply_names = "return table.concat(hs.UI.chat.ReplyNames(), ',')";
        CHECK(lua.run(reply_names) == "");
        for (const char* from : {"Ann", "Bob", "Cara", "bob"}) {
            net::ChannelMessage tell;
            tell.sender = from;
            tell.target = "Me";
            tell.channel = 7;
            tell.language_skill = 100;
            tell.message = "hi";
            conn.receive_zone_packet_for_test(net::encode(tell));
        }
        CHECK(lua.run(reply_names) == "bob,Cara,Ann");
        CHECK(lua.run("return table.concat(hs.ChatReplyNames(), ',')") == "bob,Cara,Ann"); // the flat name alike
        conn.last_tell_index() = 2;
        CHECK(lua.run(reply_names) == "bob,Cara,Ann");
        CHECK(conn.last_tell_index() == 2);
        conn.last_tell_index() = 0;

        // ':' and "'" lines are the emote and say commands whatever the window's channel (CMDMODE_EMOTE / _SAY).
        lua.run("hs.ChatSetDefault(1, 2)"); // Group
        lua.run("hs.ChatSubmit(1, ':waves')");
        lua.run("hs.ChatSubmit(1, \"'hi\")");
        lua.run("hs.ChatSubmit(1, 'inc')");
        REQUIRE(submitted.size() >= 3);
        CHECK(std::vector<std::string>(submitted.end() - 3, submitted.end()) ==
              std::vector<std::string>{":waves", "'hi", "/gsay inc"});

        // Left untaken as the session ends: a page and a focus request.
        app::chat_page_key(1);
        app::tell_key();
    }
    {
        // The next session's chat does not get them.
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        CHECK(lua.run("local t, r = hs.ChatTakeFocus(1, 'typed'); return tostring(t) .. '|' .. tostring(r)") ==
              "nil|nil");
        CHECK(lua.run("return hs.ChatPage(1)") == "nil");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: Always Chat Here takes the chat keys; the main window has it by default") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_here_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    auto takes = [](Lua& lua, int slot) {
        return lua.run(std::format("local t = hs.ChatTakeFocus({}); return tostring(t)", slot));
    };
    const char* here = "local s = '' for i = 1, 3 do s = s .. tostring(select(5, hs.ChatInfo(i))):sub(1, 1) end return s";
    {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        CHECK(lua.run("return hs.ChatNewWindow()") == "2");
        CHECK(lua.run("return hs.ChatNewWindow()") == "3");
        CHECK(lua.run(here) == "tff"); // a new character: the main window's
        // Another window clicked: the keys still start a line in the main window.
        lua.run("hs.ChatActivate(2)");
        app::tell_key();
        CHECK(takes(lua, 2) == "nil");
        CHECK(takes(lua, 1) == "/tell ");
        CHECK(lua.run("return tostring(select(2, hs.ChatInfo(1)))") == "true");

        // Ticked on window 3: it takes the keys (and says so in itself).
        std::string before = lua.run("return lines(3)");
        lua.run("hs.ChatSetAlwaysHere(3, true)");
        CHECK(lua.run(here) == "fft");
        CHECK(lua.run("return lines(3)") != before);
        app::tell_key();
        CHECK(takes(lua, 1) == "nil");
        CHECK(takes(lua, 3) == "/tell ");
        api.save_layout();
        ui::UiIni* ini = app::chat_ui_ini();
        REQUIRE(ini);
        CHECK(ini->get("ChatManager", "LockedActiveWindow") == "2");

        // Unticked there: back to the main window.
        lua.run("hs.ChatSetAlwaysHere(3, false)");
        CHECK(lua.run(here) == "tff");
        // Window 2 locked and closed: the main window again.
        lua.run("hs.ChatSetAlwaysHere(2, true)");
        lua.run("hs.ChatCloseWindow(2)");
        CHECK(lua.run("return tostring(select(5, hs.ChatInfo(1)))") == "true");
        // Unticked on the main window: no lock, the last-clicked window has the keys (the original's way).
        lua.run("hs.ChatSetAlwaysHere(1, false)");
        CHECK(lua.run("return tostring(select(5, hs.ChatInfo(1)))") == "false");
        lua.run("hs.ChatActivate(3)");
        app::tell_key();
        CHECK(takes(lua, 3) == "/tell ");
        api.save_layout();
        CHECK(ini->get("ChatManager", "LockedActiveWindow") == "-1");
    }
    {
        // The next session keeps "no lock".
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        CHECK(lua.run("return tostring(select(5, hs.ChatInfo(1)))") == "false");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: Plugins and Scripts takes every line a plugin or script wrote, whatever its colour") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("chat_code_lines");
    fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game_dir(dir / "game");
    {
        net::GameConnection conn(game_dir);
        // The connection marks a line written while a plugin's or script's code runs, and no other.
        conn.ui_message("from the client");
        {
            plugin::CallerScope scope(~0u, "lua:helper");
            conn.ui_message("from a script", 0, 257); // a tell's colour: the channel still wins
        }
        auto client_line = conn.poll_chat();
        auto code_line = conn.poll_chat();
        REQUIRE(client_line);
        REQUIRE(code_line);
        CHECK_FALSE(client_line->from_code);
        CHECK(code_line->from_code);

        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game_dir;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));

        // Until it is moved, the channel is in the main window, as every channel starts.
        view.add(ui::ChatChannel::System, "early script line", 0, 273, {}, true);
        CHECK(lua.run("return lines(1)") == "early script line");

        CHECK(lua.run("return hs.ChatNewWindow('Scripts')") == "2");
        lua.run(std::format("hs.ChatSetFilter(2, {}, true); hs.ChatClear(2)", game::kChatChannelCode));
        CHECK(lua.run(std::format("for _, f in ipairs(hs.ChatFilters(2)) do if f.id == {} then return f.name end end",
                                  game::kChatChannelCode)) == "Plugins and Scripts");
        view.add(ui::ChatChannel::System, "client line", 0, 273);
        view.add(ui::ChatChannel::System, code_line->text, 0, code_line->color, {}, code_line->from_code);
        view.add(ui::ChatChannel::Say, "script say", 0, 0, {}, true);
        CHECK(lua.run("return lines(2)") == "from a script|script say");
        view.add_chat_group("script group", {"row"}, true); // a group's title line keeps the mark too
        CHECK(view.lines.back().from_code);
        CHECK(lua.run("return lines(1)") == "early script line|client line");

        // The Filters menu has it after System Messages, before the Chat Channel, Melee and Spells submenus.
        lua.run("hs.ChatMenu(2)");
        REQUIRE(host.menus.size() == 1);
        const auto& menu = host.menus[0].rows;
        auto filters = std::find_if(menu.begin(), menu.end(), [](const auto& row) { return row.text == "Filters"; });
        REQUIRE(filters != menu.end());
        REQUIRE(filters->submenu);
        const auto rows = filters->submenu();
        auto at = [&](const char* name) {
            return std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.text == name; });
        };
        REQUIRE(at("Plugins and Scripts") != rows.end());
        CHECK(at("Plugins and Scripts")->check);
        CHECK(at("Plugins and Scripts") + 1 == at("Chat Channel"));
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: Spells Mine and Others separate cast announcements by caster") {
    test::Rig rig;
    const auto& dir = rig.dir.path();
    std::ofstream(dir / "eqstr_us.txt", std::ios::app) << "12205 SELF\n12206 CAST %1\n";
    rig.conn.reload_game_files();
    rig.server.config.zones.at(2).spawns.push_back(test::make_spawn("Caster", 103, 0, 1, -285, -148, 3.5f));
    REQUIRE(rig.to_zone());
    rig.chat();

    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &rig.game;
    host.conn = &rig.conn;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout(dir / "defaults.ini", dir / "UI.ini", {});
    Lua lua(api);
    lua.run(kLines + std::string("_G.lines = lines"));
    REQUIRE(lua.run("return hs.ChatNewWindow('Mine')") == "2");
    REQUIRE(lua.run("return hs.ChatNewWindow('Others')") == "3");
    lua.run("hs.ChatSetFilter(2, 10, true); hs.ChatClear(2)"); // Spells > Mine
    lua.run("hs.ChatSetFilter(3, 36, true); hs.ChatClear(3)"); // Spells > Others

    auto cast = [&](std::uint16_t caster) {
        rig.conn.receive_zone_packet_for_test(net::encode(net::BeginCast{10, caster, 1500}));
        auto line = rig.conn.poll_chat();
        REQUIRE(line);
        REQUIRE(line->kind == net::ChatEvent::Kind::Spell);
        view.add(ui::ChatChannel::Spell, line->text, line->rgb, line->color, line->peer, line->from_code);
    };
    cast(static_cast<std::uint16_t>(rig.server.config.own_spawn_id));
    cast(103);
    CHECK(lua.run("return lines(2)") == "SELF");
    CHECK(lua.run("return lines(3)") == "CAST Caster");
}

TEST_CASE("Chat windows: raid echoes from add-on commands stay in Raid") {
    plugin::Hooks hooks;
    auto options = test::quick_options();
    options.hooks = &hooks;
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    net::GameConnectionTestAccess::raid(rig.conn).active = true;
    rig.chat();

    const auto owner = hooks.new_owner("raid echo test");
    std::vector<plugin::ChatLine> observed;
    hooks.on_chat(owner, [&](plugin::ChatLine& line) {
        observed.push_back(line);
        return plugin::Flow::Continue;
    });

    ImGuiContext* ctx = ImGui::CreateContext();
    {
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &rig.game;
        host.conn = &rig.conn;
        host.chat = &view;
        app::UiApi api(host);
        const auto& dir = rig.dir.path();
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        REQUIRE(lua.run("return hs.ChatNewWindow('Raid')") == "2");
        REQUIRE(lua.run("return hs.ChatNewWindow('Scripts')") == "3");
        lua.run(std::format("hs.ChatSetFilter(2, {}, true); hs.ChatClear(2)", game::chat_channel_of_color(327)));
        lua.run(std::format("hs.ChatSetFilter(3, {}, true); hs.ChatClear(3)", game::kChatChannelCode));

        auto check_echo = [&](const std::string& expected_body) {
            const auto echo = rig.conn.poll_chat();
            REQUIRE(echo);
            CHECK(echo->kind == net::ChatEvent::Kind::Raid);
            CHECK(echo->color == 327);
            CHECK(echo->text == "You tell your raid, '" + expected_body + "'");
            CHECK_FALSE(echo->from_code);
            CHECK_FALSE(rig.conn.poll_chat());
            view.add(ui::ChatChannel::Raid, echo->text, echo->rgb, echo->color, echo->peer, echo->from_code);
        };

        rig.conn.send_command("/rsay Typed raid line");
        check_echo("Typed raid line");
        const std::string announcement = "Loot roll open for " + game::make_item_link(1001, "Cloth Cap", false);
        {
            plugin::CallerScope scope(plugin::kCapChat, "Dicewatch");
            rig.conn.send_command("/rsay " + announcement);
            check_echo(announcement);
            rig.conn.ui_message("Dicewatch diagnostic", 0, 327);
        }
        const auto diagnostic = rig.conn.poll_chat();
        REQUIRE(diagnostic);
        CHECK(diagnostic->from_code);
        view.add(ui::ChatChannel::System, diagnostic->text, diagnostic->rgb, diagnostic->color, diagnostic->peer,
                 diagnostic->from_code);

        REQUIRE(observed.size() == 3);
        CHECK_FALSE(observed[0].from_code);
        CHECK(observed[1].from_code);
        CHECK(observed[1].origin_caps == plugin::kCapChat);
        CHECK(lua.run("return lines(2)") == "You tell your raid, 'Typed raid line'|You tell your raid, 'Loot roll open for Cloth Cap'");
        CHECK(lua.run("return lines(3)") == "Dicewatch diagnostic");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: emote echoes from add-on commands are emotes, not the add-on's lines") {
    plugin::Hooks hooks;
    auto options = test::quick_options();
    options.hooks = &hooks;
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    rig.chat();

    const auto owner = hooks.new_owner("emote echo test");
    std::vector<plugin::ChatLine> observed;
    hooks.on_chat(owner, [&](plugin::ChatLine& line) {
        observed.push_back(line);
        return plugin::Flow::Continue;
    });

    // The echo routes as an emote (not Plugins and Scripts, channel 108); hooks still see the add-on's origin.
    auto check_echo = [&](const std::string& contains) {
        const auto echo = rig.conn.poll_chat();
        REQUIRE(echo);
        CAPTURE(echo->text);
        CHECK(echo->kind == net::ChatEvent::Kind::Emote);
        CHECK(echo->text.find(contains) != std::string::npos);
        CHECK_FALSE(echo->from_code);
        CHECK_FALSE(rig.conn.poll_chat());
        REQUIRE_FALSE(observed.empty());
        CHECK(observed.back().from_code);
        CHECK(observed.back().origin_caps == plugin::kCapChat);
    };
    {
        plugin::CallerScope scope(plugin::kCapChat, "Dicewatch");
        rig.conn.send_command("/emote rolls the bones");
        check_echo("rolls the bones");
        rig.conn.send_command("/wave"); // its text is the string table's (a placeholder without the game folder)
        check_echo("");
    }
    // Typed, the same echo has no add-on origin either way.
    rig.conn.send_command("/emote stretches");
    const auto typed = rig.conn.poll_chat();
    REQUIRE(typed);
    CHECK_FALSE(typed->from_code);
    CHECK_FALSE(observed.back().from_code);
}

TEST_CASE("Chat windows: managed player formatting preserves legacy text and follows the tab") {
    test::ScratchDir scratch("chat_managed_formatting");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game_dir(dir / "game");
    net::GameConnection conn(game_dir);
    const auto ui_path = dir / "UI_Test_Server.ini";
    app::chat_tabs::Formatting edited;
    edited.tags = app::chat_tabs::ChannelTags::Short;
    edited.class_label = app::chat_tabs::ClassLabel::Abbreviation;
    edited.class_color = true;
    edited.show_level = true;
    edited.mentions = true;
    edited.stamp_color = 0x1099c9;
    int tab = 0;
    int window = 0;
    {
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game_dir;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", ui_path, {});
        Lua lua(api);
        tab = app::chat_tabs::new_tab(1, "Guild");
        REQUIRE(tab > 1);
        CHECK(app::chat_tabs::formatting(tab) == app::chat_tabs::Formatting{});
        lua.run(std::format("hs.ChatSetFilter(1, {}, true)", game::chat_channel_of_color(259)));
        ChatPresentation mira;
        mira.channel = 0;
        mira.speaker = "Mira";
        mira.body = "Alden, bring a map <please>.";
        mira.class_id = 2;
        mira.level = 65;
        mira.mention = "Alden";
        const std::string original = "Mira tells the guild, 'Alden, bring a map <please>.'";
        view.add(ui::ChatChannel::Guild, original, 0, 259, "Mira", false, -1, mira);
        view.lines.back().time = 1740000000;
        CHECK(lua.run("old = hs.ChatText(1,nil,true,nil,true,true,true); return old ~= nil") == "true");
        REQUIRE(app::chat_tabs::set_formatting(tab, edited));
        REQUIRE(app::chat_tabs::set_timestamps(tab, "24h-minutes"));
        CHECK(app::chat_tabs::formatting(1) == app::chat_tabs::Formatting{});
        CHECK(lua.run(R"lua(
local v, rows, reset = hs.ChatText(1,old,true,nil,true,true,true)
local line = rows[#rows]
return reset and v ~= old and line:find('#1099c9',1,true) ~= nil
   and line:find('[G] [65 CLR] <a WndNotify="1001,Mira" Color="#e9d1a8">Mira</a>',1,true) ~= nil
   and line:find('<c "#ffcf70" Bg="#614721">Alden</c>, bring a map',1,true) ~= nil
   and line:find('&lt;please&gt;',1,true) ~= nil
)lua") == "true");
        CHECK(lua.run(R"lua(
local _, rows = hs.ChatText(1,nil,true,false)
return (rows[#rows]:gsub('<[^>]*>',''))
)lua") == "Mira tells the guild, 'Alden, bring a map &lt;please&gt;.'");
        CHECK(view.lines.back().text == original);

        auto fenwick = mira;
        fenwick.speaker = "Fenwick";
        fenwick.body = "I will meet you at the gate.";
        fenwick.class_id = fenwick.level = 0;
        fenwick.mention.clear();
        lua.run("at = hs.ChatText(1,nil,false,nil,true,true,true)");
        view.add(ui::ChatChannel::Guild, "Fenwick tells the guild", 0, 259, "Fenwick", false, -1, fenwick);
        CHECK(lua.run(R"lua(
local _, rows, reset = hs.ChatText(1,at,false,nil,true,true,true)
return not reset and #rows == 1 and rows[1]:find('[G] Fenwick: I will meet you at the gate.',1,true) ~= nil
)lua") == "true");
        window = app::chat_tabs::detach(tab);
        REQUIRE(window > 1);
        CHECK(app::chat_tabs::formatting(tab) == edited);
        CHECK(app::chat_tabs::timestamps(tab) == "24h-minutes");
        api.save_layout();
    }
    {
        app::UiHost host;
        host.game = &game_dir;
        host.conn = &conn;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", ui_path, {});
        CHECK(app::chat_tabs::group_of(tab) == window);
        CHECK(app::chat_tabs::formatting(tab) == edited);
        CHECK(app::chat_tabs::timestamps(tab) == "24h-minutes");
        CHECK(app::chat_tabs::formatting(1) == app::chat_tabs::Formatting{});
        const auto preview = app::chat_tabs::formatting_preview(tab);
        REQUIRE(preview.size() == 4);
        CHECK(preview[0].find("#1099c9") != std::string::npos);
        CHECK(preview[2].find("Fenwick:") != std::string::npos);
        CHECK(preview[3].find("[65") == std::string::npos);
    }
}

TEST_CASE("Chat windows: each tab keeps its own timestamp format; one without follows the old shared setting") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("chat_tab_timestamps");
    fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game_dir(dir / "game");
    std::string shared = "12h-seconds"; // the pack's old chat.timestamps, one format for every tab
    auto run = [&](auto&& body) {
        net::GameConnection conn(game_dir);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game_dir;
        host.conn = &conn;
        host.chat = &view;
        host.layout_setting = [&](std::string_view key) { return key == "chat.timestamps" ? shared : std::string(); };
        host.set_layout_setting = [&](std::string_view key, std::string_view value) {
            if (key == "chat.timestamps") shared = value;
        };
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        body(lua, view, api);
    };
    const char* stamped = R"lua(
local _, l = hs.ChatText(%d, nil, false, hs.ChatTimestamps(%d))
return ((l[#l] or ''):gsub('<[^>]*>', ''))
)lua";
    auto last_line = [&](Lua& lua, int slot) {
        std::string code = stamped;
        for (std::size_t at; (at = code.find("%d")) != std::string::npos;) code.replace(at, 2, std::to_string(slot));
        return lua.run(code);
    };
    run([&](Lua& lua, ui::ChatView& view, app::UiApi& api) {
        CHECK(lua.run("return hs.ChatNewWindow('Fights')") == "2");
        // Neither tab has its own yet: both follow the shared setting.
        CHECK(lua.run("return hs.ChatTimestamps(1)") == "12h-seconds");
        CHECK(lua.run("return hs.ChatTimestamps(2)") == "12h-seconds");

        lua.run("hs.ChatSetTimestamps(2, '24h-minutes')");
        CHECK(lua.run("return hs.ChatTimestamps(2)") == "24h-minutes");
        CHECK(lua.run("return hs.ChatTimestamps(1)") == "12h-seconds");
        lua.run("hs.ChatSetTimestamps(1, 'off')");
        CHECK(lua.run("return hs.ChatTimestamps(1)") == "off");
        CHECK(shared == "12h-seconds"); // the tabs' own formats leave the shared setting as it was

        // The menu sets the format of the tab it was opened on only.
        const auto rows = app::chat_context_rows(2);
        const auto item = std::find_if(rows.begin(), rows.end(), [](const auto& row) { return row.text == "Timestamps"; });
        REQUIRE(item != rows.end());
        REQUIRE(item->submenu);
        const auto formats = item->submenu();
        REQUIRE(formats.size() == 4);
        CHECK(formats[2].check); // [21:07], the tab's own
        REQUIRE(formats[3].act);
        formats[3].act();        // [21:07:43]
        CHECK(lua.run("return hs.ChatTimestamps(2)") == "24h-seconds");
        CHECK(lua.run("return hs.ChatTimestamps(1)") == "off");

        lua.run(std::format("hs.ChatSetFilter(2, {}, true); hs.ChatClear(2)", game::chat_channel_of_color(277)));
        view.add(ui::ChatChannel::Say, "hello");
        view.add(ui::ChatChannel::System, "You have been slain", 0, 277); // My Death, to window 2
        CHECK(last_line(lua, 1) == "hello");
        const std::string fights = last_line(lua, 2);
        CHECK(fights.size() == std::string("[21:07:43] You have been slain").size());
        CHECK(fights.starts_with("["));
        CHECK(fights.ends_with("] You have been slain"));
        api.save_layout();
    });
    // Kept with each tab in the UI ini; a change to the shared setting no longer moves a tab that has its own.
    shared = "24h-minutes";
    run([&](Lua& lua, ui::ChatView&, app::UiApi&) {
        CHECK(lua.run("return hs.ChatTimestamps(1)") == "off");
        CHECK(lua.run("return hs.ChatTimestamps(2)") == "24h-seconds");
        lua.run("hs.ChatSetTimestamps(2, true)"); // true is 24h-seconds, as hs.ChatText takes it
        CHECK(lua.run("return hs.ChatTimestamps(2)") == "24h-seconds");
        lua.run("hs.ChatSetTimestamps(2, 'nonsense')");
        CHECK(lua.run("return hs.ChatTimestamps(2)") == "off");
    });
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: each tab keeps its own font face, which the client is told to load") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("chat_tab_font_face");
    fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game_dir(dir / "game");
    std::vector<std::vector<std::string>> told; // what chat_font_faces was told, in order
    auto run = [&](auto&& body) {
        net::GameConnection conn(game_dir);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game_dir;
        host.conn = &conn;
        host.chat = &view;
        host.option_choices = [](std::string_view option) {
            return option == "font_face" ? std::vector<std::string>{"Default", "DejaVu Sans", "Roboto"}
                                         : std::vector<std::string>{};
        };
        host.chat_font_faces = [&](const std::vector<std::string>& faces) { told.push_back(faces); };
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        body(lua, api);
    };
    run([&](Lua& lua, app::UiApi& api) {
        REQUIRE_FALSE(told.empty());
        CHECK(told.back().empty()); // loaded: no tab has a face of its own
        CHECK(lua.run("return hs.ChatNewWindow('Fights')") == "2");
        CHECK(lua.run("return hs.ChatFontFace(1)") == "");
        lua.run("hs.ChatSetFontFace(2, 'Roboto')");
        CHECK(lua.run("return hs.ChatFontFace(2)") == "Roboto");
        CHECK(lua.run("return hs.ChatFontFace(1)") == "");
        CHECK(told.back() == std::vector<std::string>{"Roboto"});

        // The menu's Font sets the face of the tab it was opened on: Same as UI, then the UI font list's families.
        const auto rows = app::chat_context_rows(1);
        const auto item = std::find_if(rows.begin(), rows.end(), [](const auto& row) { return row.text == "Font"; });
        REQUIRE(item != rows.end());
        REQUIRE(item->submenu);
        const auto faces = item->submenu();
        REQUIRE(faces.size() == 3);
        CHECK(faces[0].text == "Same as UI");
        CHECK(faces[0].check);
        CHECK(faces[1].text == "DejaVu Sans");
        REQUIRE(faces[1].act);
        faces[1].act();
        CHECK(lua.run("return hs.ChatFontFace(1)") == "DejaVu Sans");
        CHECK(told.back() == std::vector<std::string>{"DejaVu Sans", "Roboto"});
        lua.run("hs.ChatSetFontFace(2, 'dejavu sans')"); // one face, whatever its case: told once
        CHECK(told.back() == std::vector<std::string>{"DejaVu Sans"});
        lua.run("hs.ChatSetFontFace(2, 'Roboto')");
        lua.run("hs.ChatSetFontFace(1, '\1bad')"); // a control character: none
        CHECK(lua.run("return hs.ChatFontFace(1)") == "");
        api.save_layout();
    });
    // Kept with the tab in the UI ini, and the client told again when the settings load.
    told.clear();
    run([&](Lua& lua, app::UiApi&) {
        CHECK(lua.run("return hs.ChatFontFace(2)") == "Roboto");
        CHECK(lua.run("return hs.ChatFontFace(1)") == "");
        REQUIRE_FALSE(told.empty());
        CHECK(told.back() == std::vector<std::string>{"Roboto"});
    });
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: named chat groups route, expand, and keep ungrouped readers working") {
    hailstone::test::ScratchDir dir_scratch("chat_client_messages_test");
    const fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &game;
    host.chat = &view;
    const fs::path layout = dir / "UI_Test_Server.ini";
    std::ofstream(layout) << "[ChatManager]\nNumWindows=1\nChatWindow1_LanguageId=0\n"
                          << "ChatWindow1_Name=System\nChatWindow1_Dock=-1\nChannelMap"
                          << game::chat_channel_of_color(273) << "=1\n";
    app::UiApi api(host);
    api.load_layout(dir / "defaults.ini", layout, {});
    Lua lua(api);

    view.add(ui::ChatChannel::System, "[Lua] initial sign-in");
    view.add(ui::ChatChannel::System, "You have entered The Skyfire Mountains.");
    view.add_client_messages({});
    view.add_client_messages({"[Lua] stow <stopped>", "[Plugin] crest loaded"});
    view.add(ui::ChatChannel::Say, "Hello!");
    CHECK(lua.run(kLines + std::string("return lines(1)")) == "Hello!");
    CHECK(lua.run(kLines + std::string("return lines(2)")) ==
          "[Lua] initial sign-in|You have entered The Skyfire Mountains.|[Lua] stow &lt;stopped&gt;|[Plugin] crest loaded");
    CHECK(lua.run(R"lua(
local lines, reset, count
version, lines, reset, count = hs.ChatText(2, nil, false, false, true, true)
id = lines[3]:match('WndNotify="1003,(%d+)"')
return reset and count == 3 and #lines == 3 and id ~= nil
   and lines[3]:find('#edc375', 1, true) ~= nil
   and lines[3]:find('+ Client System Messages [2]', 1, true) ~= nil
   and not lines[3]:find('crest', 1, true)
)lua") == "true");
    CHECK(lua.run("hs.ChatLink(1, 1003, id); return select(2, hs.ChatText(2, version, false, false, true, true)) == nil") ==
          "true");
    CHECK(lua.run(R"(
hs.ChatLink(2, 1003, id)
local nextVersion, lines, reset, count = hs.ChatText(2, version, false, false, true, true)
version = nextVersion
return reset and count == 3 and #lines == 3
   and lines[3]:find('- Client System Messages [2]', 1, true) ~= nil
   and lines[3]:find('[Lua] stow &lt;stopped&gt;', 1, true) ~= nil
   and lines[3]:find('[Plugin] crest loaded', 1, true) ~= nil
)") == "true");
    CHECK(lua.run(R"(
hs.ChatLink(2, 1003, id)
local lines, reset
version, lines, reset = hs.ChatText(2, version, false, false, true, true)
return reset and lines[3]:find('+ Client System Messages [2]', 1, true) ~= nil and not lines[3]:find('crest', 1, true)
)") == "true");
    view.add_chat_group("Raid <Plan> & Ready", {"First", "Second"});
    CHECK(lua.run(R"lua(
local _, lines, reset, count = hs.ChatText(2, version, false, false, true, true)
local raidId = lines[1]:match('WndNotify="1003,(%d+)"')
assert(not reset and count == 4 and #lines == 1 and raidId ~= id)
assert(lines[1]:find('+ Raid &lt;Plan&gt; &amp; Ready [2]', 1, true))
hs.ChatLink(2, 1003, raidId)
local _, opened = hs.ChatText(2, nil, false, false, true, true)
return opened[3]:find('+ Client System Messages [2]', 1, true) ~= nil
   and opened[4]:find('- Raid &lt;Plan&gt; &amp; Ready [2]', 1, true) ~= nil
   and opened[4]:find('First', 1, true) ~= nil and opened[4]:find('Second', 1, true) ~= nil
)lua") == "true");
    CHECK(lua.run("hs.ChatClear(2); hs.ChatLink(2, 1003, id); return #select(2, hs.ChatText(2))") == "0");
}

TEST_CASE("Chat windows: hs.ChatTextFilters and its setters edit /filter name's texts") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_text_filters_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    net::GameConnection conn(game);
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &game;
    host.conn = &conn;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
    Lua lua(api);
    // Without the client's automation there is no list.
    CHECK(lua.run("return select('#', hs.ChatTextFilters())") == "0");
    mq::ChatTextFilters filters;
    host.chat_text_filters = &filters;
    CHECK(lua.run("local on, t = hs.ChatTextFilters() return tostring(on) .. #t") == "true0");
    CHECK(lua.run("return tostring(hs.ChatAddTextFilter('*beams a smile at'))") == "true");
    CHECK(lua.run("return tostring(hs.ChatAddTextFilter('*BEAMS a smile at'))") == "false"); // listed (case ignored)
    CHECK(lua.run("return tostring(hs.ChatAddTextFilter(''))") == "false");
    CHECK(lua.run("hs.ChatSetTextFiltersOn(false) local on, t = hs.ChatTextFilters() return tostring(on) .. t[1]") ==
          "false*beams a smile at");
    CHECK_FALSE(filters.enabled());
    CHECK(lua.run("return tostring(hs.ChatRemoveTextFilter('*Beams A Smile At'))") == "true");
    CHECK(lua.run("return tostring(hs.ChatRemoveTextFilter('*beams a smile at'))") == "false");
    CHECK(filters.names().empty());
    // The versioned names reach the same calls.
    CHECK(lua.run("return tostring(hs.UI.chat.AddTextFilter('You give '))") == "true");
    CHECK(filters.names() == std::vector<std::string>{"You give "});
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat Window Manager edits logical tabs without taking a chat strip's selection") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir scratch("chat_manager_view");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    net::GameConnection conn(game);
    ui::ChatView view;
    mq::ChatTextFilters text_filters;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &game;
    host.conn = &conn;
    host.chat = &view;
    host.chat_text_filters = &text_filters;
    app::UiApi api(host);
    api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
    Lua lua(api);
    CHECK(lua.run(R"lua(
local c = hs.UI.chat
local rev, state = c.ManagerState()
assert(state.windows[1].main and state.tabs[1].main)
assert(select("#", c.ManagerState(rev, state)) == 1)
local main = state.windows[1]
local ok, slot, serial = c.ManagerAction("new-tab", main.slot, main.serial, "Guild")
assert(ok and slot == 2 and serial > 0)
local nextRev, reused = c.ManagerState(rev, state)
assert(nextRev ~= rev and rawequal(reused, state) and state.tabs[slot].name == "Guild")
assert(state.windows[1].selected == slot and state.windows[1].tabs[2] == slot)
local _, available = c.ManagerFilters(slot, serial, 0, "")
local guildId = 4
local function has(items, id)
    for _, item in ipairs(items) do if item.id == id then return item end end
end
assert(has(available, guildId).tab == 1)
assert(c.ManagerAction("filter", slot, serial, guildId, true))
local receives, rest = c.ManagerFilters(slot, serial, 0, "")
assert(has(receives, guildId).tab == slot and not has(rest, guildId))
local mainReceives, mainRest = c.ManagerFilters(1, state.tabs[1].serial, 0, "")
assert(not has(mainReceives, guildId) and has(mainRest, guildId).destination == "Guild")
assert(c.ManagerAction("filter", slot, serial, guildId, false))
local _, returned = c.ManagerFilters(slot, serial, 0, "")
assert(has(returned, guildId).tab == 1)
assert(not c.ManagerAction("filter", 1, state.tabs[1].serial, guildId, false))
assert(not c.ManagerAction("rename-tab", slot, serial + 1, "Stale"))
local empty, all = c.ManagerFilters(slot, serial, 0, "unlikely matches")
assert(#empty == 0 and #all == 0)
local a, b = c.ManagerFilters(slot, serial, 0, "", receives, rest)
assert(rawequal(a, receives) and rawequal(b, rest) and #a == 0 and #b > 0)
assert(c.ManagerAction("text-add", 0, 0, "*beams a smile at"))
assert(c.ManagerAction("text-add", 0, 0, "You have become better at "))
assert(c.ManagerAction("text-enabled", 0, 0, false))
rev, state = c.ManagerState(nextRev, state)
assert(not state.textEnabled and #state.textFilters == 2)
assert(c.ManagerAction("text-remove", 0, 0, "You have become better at "))
assert(c.ManagerAction("channel", slot, serial, 0))
assert(c.ManagerAction("format-compact", slot, serial))
local rows = c.ManagerPreview(slot, serial)
assert(#rows == 4)
local line = ""
for _, run in ipairs(rows[1]) do
    assert(type(run.color) == "number")
    line = line .. run.text
end
assert(line:find("[20:41:05] [G] [65 CLR] Mira", 1, true))
assert(c.ManagerAction("format-standard", slot, serial))
storedRevision = select(1, c.ManagerState())
return true
)lua") == "true");
    CHECK(app::chat_tabs::group(1).select);
    CHECK(app::chat_tabs::group(1).selected == 2);
    CHECK_FALSE(text_filters.enabled());
    CHECK(text_filters.names() == std::vector<std::string>{"*beams a smile at"});
    view.add(ui::ChatChannel::Say, "Ordinary chat doesn't change the manager view.");
    CHECK(lua.run(R"lua(
local c = hs.UI.chat
assert(select("#", c.ManagerState(storedRevision)) == 1)
local _, state = c.ManagerState()
local main = state.windows[1]
local ok, tab, serial = c.ManagerAction("new-window", 0, 0, "Combat Log")
assert(ok and tab > 2)
local _, state = c.ManagerState()
local other = state.windows[2]
assert(not other.main and state.tabs[tab].window == other.slot)
assert(c.ManagerAction("combine-window", other.slot, other.serial, main.slot, main.serial))
local _, state = c.ManagerState()
assert(#state.windows == 1 and #state.windows[1].tabs == 3 and state.tabs[tab].window == main.slot)
assert(not c.ManagerAction("close-window", main.slot, main.serial))
assert(c.ManagerAction("close-tab", tab, serial))
local okAgain, tabAgain, serialAgain = c.ManagerAction("new-tab", main.slot, main.serial)
assert(okAgain and tabAgain == tab and serialAgain ~= serial)
assert(not c.ManagerAction("close-tab", tabAgain, serial))
return true
)lua") == "true");
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat Window Manager: window appearance follows the current tabs and survives a layout reload") {
    namespace tabs = app::chat_tabs;
    test::ScratchDir scratch("chat_window_appearance");
    const auto layout = scratch.path() / "UI.ini";
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout({}, layout, {});
    Lua lua(api);

    // Window 3 now holds tabs 4 and 2. Tab 3 is in a different window despite sharing the same name.
    REQUIRE(tabs::new_tab(1, "Guild") == 2);
    REQUIRE(tabs::new_window("Guild") == 3);
    REQUIRE(tabs::new_tab(3, "Guild") == 4);
    REQUIRE(tabs::move(3, 1));
    REQUIRE(tabs::move(2, 3));
    REQUIRE(tabs::select(1, 1));
    REQUIRE(lua.run(R"lua(
local c = hs.UI.chat
local rev, state = c.ManagerState()
local w = state.windows[2]
assert(w.slot == 3 and w.selected == 2 and w.color == 0xff0000)
local fonts = state.fontSizes
assert(fonts[6].id == 5 and fonts[6].size == fonts[8].size and fonts[6].bold and not fonts[8].bold)
local before = select(2, c.ManagerState()).tabs
local expected = {font=5, face="Roboto", time="24h-minutes", scrollbar=false, highlight=false, color=0x2468ac}
for key, value in pairs(expected) do
    assert(c.ManagerAction(key, 2, state.tabs[2].serial, value))
end
rev, state = c.ManagerState(rev, state)
assert(state.windows[2] == w)
for key in pairs(expected) do assert(w[key] == nil, key) end
function edit(key, value) return c.ManagerAction("window-" .. key, w.slot, w.serial, value) end
assert(not edit("font", -1) and not edit("font", 11) and not edit("time", "invalid"))
assert(not edit("face", "bad\nface") and not edit("face", false) and not edit("color", 0x1000000))
assert(not edit("scrollbar", "false") and not edit("highlight", 0))
assert(c.ManagerState() == rev)
assert(edit("font", 6))
rev, state = c.ManagerState(rev, state)
assert(w.font == 6 and state.tabs[2].font == 6 and state.tabs[4].font == 6)
for key, value in pairs(expected) do
    if key ~= "font" then
        assert(w[key] == nil and state.tabs[2][key] == value, key)
        assert(edit(key, value))
    end
end
expected.font = 6
function checkAppearance()
    local _, saved = c.ManagerState()
    local window = saved.windows[2]
    assert(window.slot == 3 and window.selected == 2 and saved.windows[1].selected == 1)
    for key, value in pairs(expected) do
        assert(window[key] == value and saved.tabs[2][key] == value and saved.tabs[4][key] == value, key)
        assert(saved.tabs[1][key] == before[1][key] and saved.tabs[3][key] == before[3][key], key)
    end
    return true
end
return checkAppearance()
)lua") == "true");
    CHECK(tabs::active_tab() == 1);
    REQUIRE(api.save_layout());
    api.load_layout({}, layout, {});
    CHECK(lua.run(R"lua(
assert(not edit("font", 4)) -- same slot, stale window serial
assert(checkAppearance())
local c = hs.UI.chat
local w = select(2, c.ManagerState()).windows[2]
assert(c.ManagerAction("window-color", w.slot, w.serial, nil))
local _, state = c.ManagerState()
return state.windows[2].color == 0xff0000 and state.tabs[2].color == nil and state.tabs[4].color == nil
)lua") == "true");
}

TEST_CASE("Chat Window Manager: the full filter catalog supports atomic moves and undo across tabs") {
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    test::ScratchDir scratch("chat_manager_moves");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    net::GameConnection conn(game);
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &game;
    host.conn = &conn;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
    Lua lua(api);
    const auto original = conn.chat_filters().settings;
    REQUIRE(lua.run(R"lua(
local c = hs.UI.chat
local _, state = c.ManagerState()
local main, group = state.tabs[1], state.windows[1]
local all, elsewhere = c.ManagerFilters(main.slot, main.serial, -1, "")
assert(#all == 88 and #elsewhere == 0) -- no joined channels
local catalog, last = {}, 0
for _, row in ipairs(all) do
    assert(row.order > last and row.tab == 1 and not catalog[row.id])
    catalog[row.id], last = row, row.order
end
assert(catalog[4].category == 0 and catalog[4].name == "Guild")
assert(catalog[9].category == 2 and catalog[10].category == 3)
assert(catalog[101].category == 7 and catalog[108].category == 12)
assert(not catalog[12] and not catalog[48] and not catalog[82])
local invalid, rest = c.ManagerFilters(main.slot, main.serial, -2, "")
assert(#invalid == 0 and #rest == 0)

local ok, tab, serial = c.ManagerAction("new-tab", group.slot, group.serial, "Social")
assert(ok and c.ManagerAction("filter", tab, serial, 4, true))
local created, log, token = c.ManagerAction("new-window", 0, 0, "Log")
assert(created)
local function move(batch) return c.ManagerAction("move-filters", 0, 0, batch) end
local guild = {4, tab, serial, log, token, "Guild"}
local heal = {101, main.slot, main.serial, log, token, catalog[101].name}
local before = c.ManagerState()
assert(not move({}) and not move("bad input"))
assert(not move({guild, [3] = heal}) and not move({guild, extra = heal}))
for _, bad in ipairs({
    guild, false, {}, -- duplicate route, malformed rows
    {101, tab, serial, log, token}, -- this filter belongs to Main
    {101, 1, main.serial + 1, log, token}, {101, 1, main.serial, log, token + 1},
    {101, 1, main.serial, 1, main.serial}, {101, 1, main.serial, 33, token},
    {12, 1, main.serial, log, token, "Unjoined"}, {48, 1, main.serial, log, token},
    {-1, 1, main.serial, log, token}, {109, 1, main.serial, log, token}
}) do
    assert(not move({guild, bad}))
end
assert(c.ManagerState() == before and #c.ManagerFilters(log, token, -1, "") == 0)
assert(move({guild, heal}) and c.ManagerState() ~= before)
local here, other = c.ManagerFilters(log, token, -1, "")
assert(#here == 2 and #other == 86 and here[1].id == 4 and here[2].id == 101)
assert(here[1].order == catalog[4].order and here[2].order == catalog[101].order)
assert(not move({guild, heal})) -- replaying the move has stale sources
local undo = {}
for i, row in ipairs({guild, heal}) do
    undo[i] = {row[1], row[4], row[5], row[2], row[3], row[6]}
end
assert(move(undo))
local received = c.ManagerFilters(tab, serial, -1, "")
assert(#received == 1 and received[1].id == 4)
assert(#c.ManagerFilters(1, main.serial, -1, "") == 87)
assert(c.ManagerAction("close-tab", log, token))
local again, replacement, newToken = c.ManagerAction("new-window", 0, 0, "Replacement")
assert(again and replacement == log and newToken ~= token)
return not move({guild, heal}) and #c.ManagerFilters(replacement, newToken, -1, "") == 0
)lua") == "true");
    CHECK(conn.chat_filters().settings == original);
}

TEST_CASE("Chat windows: a line with a route of its own goes by it, and the chat history keeps it") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_route_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    auto session = [&](const std::function<void(Lua&, ui::ChatView&)>& check) {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        check(lua, view);
        app::save_chat_history(true);
        core::file_writer().flush(); // (the file thread writes it)
        api.save_layout(); // the second window and its channel, for the next session
    };
    session([&](Lua& lua, ui::ChatView& view) {
        CHECK(lua.run("return hs.ChatNewWindow()") == "2");
        lua.run("hs.ChatSetFilter(2, 77, true)"); // Your damage over time
        const auto before = lua.run("return lines(2)");
        // Colour 325 with the DoT route goes to window 2; without it, to Other (still the main window).
        view.add(ui::ChatChannel::System, "a rat has taken 5 damage from your Poison Bolt.", 0, 325, {}, false, 77);
        view.add(ui::ChatChannel::System, "a dot line with no route", 0, 325);
        CHECK(lua.run("return lines(2)") == before + "|a rat has taken 5 damage from your Poison Bolt.");
        CHECK(lua.run("return lines(1):find('no route', 1, true) ~= nil") == "true");
        CHECK(lua.run("return lines(1):find('Poison Bolt', 1, true) == nil") == "true");
    });
    // The next session: the routed line comes back to window 2 from the history, kept as "325:77".
    fs::path file;
    for (const auto& e : fs::recursive_directory_iterator(dir))
        if (e.path().filename() == "chat_history.txt") file = e.path();
    REQUIRE_FALSE(file.empty());
    {
        std::ifstream saved(file);
        std::stringstream all;
        all << saved.rdbuf();
        CHECK(all.str().find("\t325:77\t") != std::string::npos);
    }
    session([&](Lua& lua, ui::ChatView& view) {
        bool restored = false;
        for (const auto& l : view.lines)
            if (l.text.find("Poison Bolt") != std::string::npos) restored = l.route == 77 && l.color == 325;
        CHECK(restored);
        CHECK(lua.run("return lines(2):find('Poison Bolt', 1, true) ~= nil") == "true");
    });
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: a routed line follows Other Messages while its own channel is on the main window") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_route_other_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    net::GameConnection conn(game);
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &game;
    host.conn = &conn;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
    Lua lua(api);
    lua.run(kLines + std::string("_G.lines = lines"));
    CHECK(lua.run("return hs.ChatNewWindow()") == "2");
    CHECK(lua.run("return hs.ChatNewWindow()") == "3");
    lua.run("hs.ChatSetFilter(2, 22, true)"); // Other Messages
    // A stock server's tick of another's DoT, before the player has moved Others' damage over time: with Other.
    view.add(ui::ChatChannel::System, "a rat has taken 3 damage from Poison Bolt.", 0, 325, {}, false, 78);
    CHECK(lua.run("return lines(2):find('3 damage', 1, true) ~= nil") == "true");
    CHECK(lua.run("return lines(1):find('3 damage', 1, true) == nil") == "true");
    // Moved to a window of its own, it goes there.
    lua.run("hs.ChatSetFilter(3, 78, true)");
    view.add(ui::ChatChannel::System, "a rat has taken 4 damage from Poison Bolt.", 0, 325, {}, false, 78);
    CHECK(lua.run("return lines(3):find('4 damage', 1, true) ~= nil") == "true");
    CHECK(lua.run("return lines(2):find('4 damage', 1, true) == nil") == "true");
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: failed entry after camp cannot overwrite the previous character's history") {
    test::ScratchDir scratch("chat_history_camp");
    auto options = test::quick_options();
    options.servers_dir = scratch.path() / "servers";
    options.profile_id = "test";
    auto config = test::MockConfig::standard();
    auto other = config.characters.front();
    other.name = "Tester";
    config.characters.push_back(other);
    const auto files = character_files(options.profile_id, config.server_name, "Gennro", options.servers_dir);
    fs::create_directories(files.dir);
    const auto read_history = [&] {
        core::file_writer().flush();
        std::ifstream input(files.chat_history(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    };

    struct Context {
        ImGuiContext* value = ImGui::CreateContext();
        ~Context() { ImGui::DestroyContext(value); }
    } context;
    auto rig = std::make_unique<test::Rig>(config, options);
    REQUIRE(rig->to_zone());
    ui::ChatView view;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &rig->game;
    host.conn = &rig->conn;
    host.chat = &view;
    app::UiApi api(host);
    api.load_layout({}, files.ui_ini(), {});
    view.add(ui::ChatChannel::Say, "first-character-marker");
    SUBCASE("the view holds lines at camp") {}
    SUBCASE("the view was cleared before camp") {
        app::save_chat_history(false);
        view.lines.clear();
    }
    rig->conn.set_fast_camp(true);
    rig->conn.say("/camp");
    REQUIRE(rig->until_state(net::ConnectionState::Disconnected));
    REQUIRE(rig->conn.camped_out().has_value());
    REQUIRE(*rig->conn.camped_out() == 0);

    // ClientApp::camp_finished reuses the same host and view for the next connection.
    host.conn = nullptr;
    host.game = nullptr;
    host.in_game = false;
    rig.reset();
    app::save_chat_history(true);
    view.lines.clear();
    ++view.revision;
    const auto before = read_history();
    REQUIRE(before.find("first-character-marker") != std::string::npos);
    config.motd = "second-login-motd";
    config.zone_unavailable = true;
    rig = std::make_unique<test::Rig>(config, options);
    host.game = &rig->game;
    host.conn = &rig->conn;
    REQUIRE(rig->to_character_select());
    rig->conn.enter_world(other.name);
    REQUIRE(rig->until_state(net::ConnectionState::CharacterSelect));
    REQUIRE(rig->conn.error().find("not available") != std::string::npos);
    REQUIRE(rig->server.zone_entries == 0);
    while (auto line = rig->conn.poll_chat()) view.add(ui::ChatChannel::System, line->text);
    REQUIRE(!view.lines.empty());
    REQUIRE(view.lines.front().text == config.motd);

    // Back to login before the second character loads a layout.
    app::save_chat_history(true);
    CHECK(read_history() == before);
}

TEST_CASE("Chat windows: lowering the history limit trims routed rows and can empty the log during a save") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        test::ScratchDir scratch("chat_shrinking_history");
        GameDir game(scratch.path());
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout({}, scratch.path() / "UI_Test_Server.ini", {});
        Lua lua(api);
        view.add(ui::ChatChannel::Say, "old");
        view.add(ui::ChatChannel::Say, "new");
        CHECK(lua.run("version, rows = hs.ChatText(1); return #rows") == "2");
        view.max_lines = 1;
        CHECK(lua.run(R"(
local _, rows, reset, count = hs.ChatText(1, version, false, false, true)
return reset and count == 1 and #rows == 1 and rows[1]:find("new") ~= nil
)") == "true");
        view.add(ui::ChatChannel::Say, "pending");
        REQUIRE(view.lines.pending());
        view.max_lines = 0;
        app::save_chat_history(true);
        CHECK(view.lines.empty());
        CHECK_FALSE(view.lines.pending());
        CHECK(lua.run("return #select(2, hs.ChatText(1))") == "0");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: in the world the chat history appends the new lines; a camp writes it whole") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_history_append_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    auto read_history = [&] {
        core::file_writer().flush();
        for (const auto& e : fs::recursive_directory_iterator(dir))
            if (e.path().filename() == "chat_history.txt") {
                std::ifstream in(e.path(), std::ios::binary);
                return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
        return std::string();
    };
    auto count = [](const std::string& text, std::string_view what) {
        std::size_t n = 0;
        for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
        return n;
    };
    auto session = [&](const std::function<void(ui::ChatView&)>& play) {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        play(view);
        app::save_chat_history(true);
    };
    session([&](ui::ChatView& view) {
        view.add(ui::ChatChannel::Say, "first");
        app::save_chat_history(false); // no file yet: written whole
        view.add(ui::ChatChannel::Say, "second");
        app::save_chat_history(false); // appended
        app::save_chat_history(false); // nothing new: nothing written
        const std::string text = read_history();
        CHECK(text.starts_with("# Hailstone chat history 2\n"));
        CHECK(count(text, "\tfirst\n") == 1);
        CHECK(count(text, "\tsecond\n") == 1);
    });
    // The next session: the old lines are not appended again, only the new ones.
    session([&](ui::ChatView& view) {
        view.add(ui::ChatChannel::Say, "third");
        app::save_chat_history(false);
        const std::string text = read_history();
        CHECK(count(text, "\tfirst\n") == 1);
        CHECK(count(text, "\tthird\n") == 1);
        CHECK(count(text, "chat from before") == 0);
    });
    const std::string text = read_history();
    CHECK(count(text, "# Hailstone chat history 2") == 1);
    CHECK(count(text, "\tfirst\n") == 1);
    CHECK(count(text, "\tsecond\n") == 1);
    CHECK(count(text, "\tthird\n") == 1);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: the chat history keeps times and client-message groups, and reads old formats") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_history_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    // One session: its lines in a fresh chat view, `check` run once the layout (and the history) is loaded.
    auto session = [&](const std::function<void(Lua&, ui::ChatView&)>& check) {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        check(lua, view);
        app::save_chat_history(true);
        core::file_writer().flush(); // (the file thread writes it)
    };
    const char* stamped = "local _, l = hs.ChatText(1, nil, false, true) local n = 0 "
                          "for _, s in ipairs(l) do if s:gsub('<[^>]*>', ''):match('^%[%d%d:%d%d:%d%d%] ') then n = n + 1 end end "
                          "return n .. '/' .. #l";
    session([&](Lua& lua, ui::ChatView& view) {
        view.add(ui::ChatChannel::Say, "hello");
        view.add(ui::ChatChannel::OOC, "ooc");
        CHECK(lua.run(stamped) == "2/2");
    });
    // The next session: both lines back with their times; the session mark has none.
    session([&](Lua& lua, ui::ChatView&) { CHECK(lua.run(stamped) == "2/3"); });
    // A version 1 file (no time column): its line comes back without a stamp.
    fs::path file;
    for (const auto& e : fs::recursive_directory_iterator(dir))
        if (e.path().filename() == "chat_history.txt") file = e.path();
    REQUIRE_FALSE(file.empty());
    std::ofstream(file) << "# Hailstone chat history 1\n" << "1\t0\t0\t\told line\n";
    session([&](Lua& lua, ui::ChatView&) {
        CHECK(lua.run(stamped) == "0/2");
        CHECK(lua.run("local _, l = hs.ChatText(1) return (l[1]:gsub('<[^>]*>', ''))") == "old line");
    });
    std::ofstream(file) << "# Hailstone chat history 2\n" << "1\t0\t0\t600\t\ttimed line\n";
    session([&](Lua& lua, ui::ChatView& view) {
        CHECK(lua.run(stamped) == "1/2");
        view.add_chat_group("Raid <Plan> & Ready", {"[Lua]\tpath\\file", "[Plugin] line 1\nline 2"});
        view.toggle_chat_group(view.lines.back());
    });
    {
        std::ifstream saved(file);
        std::string line;
        REQUIRE(std::getline(saved, line));
        CHECK(line == "# Hailstone chat history 2");
        REQUIRE(std::getline(saved, line));
        CHECK(line == "1\t0\t0\t600\t\ttimed line");
        REQUIRE(std::getline(saved, line));
        CHECK(line == "# Hailstone chat group\t2\tRaid <Plan> & Ready");
        REQUIRE(std::getline(saved, line));
        CHECK(line.ends_with("\t\t[Lua]\\tpath\\\\file"));
        REQUIRE(std::getline(saved, line));
        CHECK(line.ends_with("\t\t[Plugin] line 1\\nline 2"));
    }
    session([&](Lua& lua, ui::ChatView& view) {
        REQUIRE(view.lines.size() == 3);
        CHECK(view.lines[1].text == "Raid <Plan> & Ready");
        CHECK(view.lines[1].group_messages == std::vector<std::string>{"[Lua]\tpath\\file", "[Plugin] line 1\nline 2"});
        CHECK_FALSE(view.lines[1].group_expanded);
        CHECK(lua.run("local _, l = hs.ChatText(1, nil, false, false, true, true) "
                      "return l[2]:find('+ Raid &lt;Plan&gt; &amp; Ready [2]', 1, true) ~= nil") == "true");
    });
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Item display: a click on the icon links the item into the active chat window's input "
          "(CItemDisplayWnd::WndNotification, IconButton)") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("item_icon_link_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    std::ofstream(dir / "game" / "eqstr_us.txt") << "EQST0002\n6623 Main Chat\n6624 Chat\n15009 Always Chat Here\n"
                                                  << "15010 Chat here off\n15011 Chat here on\n";
    GameDir game(dir / "game");
    {
        net::GameConnection conn(game);
        ui::ChatView view;
        std::vector<net::Item> displays(1);
        std::vector<std::uint64_t> ids{1};
        net::Item& item = displays[0];
        item.id = 1001;
        item.name = "Cloth Cap";
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        host.item_displays = &displays;
        host.item_display_ids = &ids;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        const std::string link = game::make_item_link(item, conn.server_ext().wide_item_links(conn));
        auto take = [&](int slot) {
            return lua.run(std::format("local t, r = hs.ChatTakeFocus({}); return tostring(t) .. '|' .. tostring(r)",
                                       slot));
        };
        const char* click = "return hs.ClickChild('ItemDisplayWindow', 'IconButton', 'left')";

        // By default the main window is the Always Chat Here one (Hailstone's default lock): it gets the link,
        // added after what is typed there, whichever window was used last.
        CHECK(lua.run("return hs.ChatNewWindow()") == "2");
        lua.run("hs.ChatActivate(2)");
        CHECK(lua.run(click) == "true");
        CHECK(take(2) == "nil|nil");
        CHECK(take(1) == link + "|false");
        CHECK(take(1) == "nil|nil"); // once

        // Without a lock: the window used last.
        lua.run("hs.ChatSetAlwaysHere(1, false)");
        lua.run("hs.ChatActivate(2)");
        lua.run(click);
        CHECK(take(1) == "nil|nil");
        CHECK(take(2) == link + "|false");
        lua.run("hs.ChatActivate(1)");
        lua.run(click);
        CHECK(take(2) == "nil|nil");
        CHECK(take(1) == link + "|false");

        // Always Chat Here ticked on the second window (its menu row): it gets the link.
        lua.run("hs.ChatMenu(2)");
        REQUIRE(host.menus.size() == 1);
        auto here = std::find_if(host.menus[0].rows.begin(), host.menus[0].rows.end(),
                                 [](const app::UiHost::MenuRow& r) { return r.text == "Always Chat Here"; });
        REQUIRE(here != host.menus[0].rows.end());
        here->act();
        lua.run("hs.ChatActivate(1)");
        lua.run(click);
        CHECK(take(1) == "nil|nil");
        CHECK(take(2) == link + "|false");

        // An item, or an augment in it, with a BenefitFlag: no link (ItemBase_GetUnknown0x100Max(1) != 0).
        item.benefit_flag = 1;
        CHECK(lua.run(click) == "true");
        CHECK(take(2) == "nil|nil");
        item.benefit_flag = 0;
        net::BagItem aug;
        aug.index = 0;
        aug.item.id = 2002;
        aug.item.benefit_flag = 3;
        item.contents.push_back(aug);
        lua.run(click);
        CHECK(take(2) == "nil|nil");
        item.contents.clear();

        // A right click is not the icon's.
        CHECK(lua.run("return hs.ClickChild('ItemDisplayWindow', 'IconButton', 'right')") == "false");
        CHECK(take(2) == "nil|nil");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat windows: a kept list is refilled in place, with no garbage while nothing changes") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("chat_windows_into_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        Lua lua(api);
        CHECK(lua.run("return hs.ChatNewWindow()") == "2");
        CHECK(lua.run("into={}; local w=hs.ChatWindows(into); first, tabs=w[1], w[1].tabs; "
                      "return tostring(rawequal(w, into)) .. #w .. w[2].title") == "true2Chat 1");
        CHECK(lua.run("collectgarbage('stop') local b=collectgarbage('count') local w=hs.ChatWindows(into) "
                      "local a=collectgarbage('count') collectgarbage('restart') "
                      "return rawequal(w, into) and rawequal(w[1], first) and rawequal(w[1].tabs, tabs) and a==b") == "true");
        // A window gone: the list is trimmed.
        lua.run("hs.ChatCloseWindow(2)");
        CHECK(lua.run("local w=hs.ChatWindows(into); return #w .. tostring(w[2]) .. w[1].title") == "1nilMain Chat");
        // Without it, a new list with the same windows, as before.
        CHECK(lua.run("local w=hs.ChatWindows(); return tostring(not rawequal(w, into)) .. #w") == "true1");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat tab API: moving a tab preserves its identity, routing and preferences") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("chat_tab_api");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    write_strings(dir / "game");
    GameDir game(dir / "game");
    const auto layout = dir / "UI_Test_Server.ini";
    {
        net::GameConnection conn(game);
        ui::ChatView view;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        host.chat = &view;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", layout, {});
        Lua lua(api);
        lua.run(kLines + std::string("_G.lines = lines"));
        REQUIRE(lua.run(R"(
            chat, into = hs.UI.chat, {}
            assert(hs.UI.Supports('chat', 'SplitTab'))
            assert(chat.NewTab(1, 'Social') == 2)
            chat.SetFilter(1, 0, true)
            assert(chat.SetWindowTitle(1, 'Messages'))
            chat.SetTitle(1, 'Conversation', 2)
            assert(chat.SetTabFlash(1, 2, false))
            assert(chat.SetTabFlashColor(1, 2, 0x2457CA))
            assert(chat.SetTabScrollbar(1, 2, false))
            chat.SelectTab(1, 1)
            tabSlot = chat.Windows(into)[1].tabs[2].slot
            assert(not chat.SetTabFlashColor(1, 2, -1))
            assert(not chat.SetTabFlashColor(1, 2, 0x1000000))
            assert(not chat.ReorderTab(1, 2, math.maxinteger))
            assert(chat.SplitTab(1, math.mininteger) == nil)
            return true
        )") == "true");

        view.add(ui::ChatChannel::Say, "before split");
        REQUIRE(lua.run(R"(
            local w = chat.Windows(into)[1]
            local t = w.tabs[2]
            assert(t.unread and not t.flash and not t.highlighted and not t.scrollbar)
            assert(t.flashColor == 0x2457CA and t.title == 'Conversation')
            detached = assert(chat.SplitTab(1, 2))
            assert(detached ~= 1 and #chat.Windows(into) == 2)
            assert(chat.Windows(into)[2].tabs[1].slot == tabSlot)
            assert(lines(detached):find('before split', 1, true))
            assert(chat.SplitTab(detached, 1) == nil)
            return true
        )") == "true");

        view.add(ui::ChatChannel::Say, "after split");
        REQUIRE(lua.run(R"(
            assert(lines(detached):find('after split', 1, true))
            assert(chat.JoinTab(detached, 1, 1))
            assert(#chat.Windows(into) == 1)
            assert(chat.ReorderTab(1, 2, -1))
            local w = chat.Windows(into)[1]
            assert(w.main and w.windowTitle == 'Messages' and w.tab == 1)
            assert(w.title == 'Conversation' and w.tabs[1].slot == tabSlot)
            assert(w.tabs[1].flashColor == 0x2457CA and not w.tabs[1].flash and not w.tabs[1].scrollbar)
            assert(chat.SetTabFlashColor(1, 1, nil))
            assert(chat.Windows(into)[1].tabs[1].flashColor == nil)
            assert(chat.SetTabFlashColor(1, 1, 0))
            local extra = assert(chat.NewWindow('Extra'))
            assert(chat.CombineTabs(1) == 1)
            assert(chat.CombineTabs(extra) == 0 and #chat.Windows(into)[1].tabs == 3)
            chat.Clear(1, 1)
            chat.SelectTab(1, 1)
            assert(lines(1) == '')
            return true
        )") == "true");

        api.save_layout();
        api.load_layout(dir / "defaults.ini", layout, {});
        CHECK(lua.run(R"(
            local w = chat.Windows()[1]
            local t = w.tabs[1]
            return #chat.Windows() == 1 and #w.tabs == 3 and w.windowTitle == 'Messages'
                and w.tab == 1 and t.title == 'Conversation' and t.flashColor == 0
                and not t.flash and not t.scrollbar and t.slot == tabSlot
        )") == "true");
        CHECK(lua.run(R"(
            chat.CloseWindow(1)
            assert(#chat.Windows()[1].tabs == 3)
            chat.CloseTab(1, 1)
            local w = chat.Windows()[1]
            return w.main and #w.tabs == 2 and w.tabs[1].title == 'Main Chat'
        )") == "true");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Chat visibility: a search edits the original Options row and undo respects subsequent changes") {
    test::ScratchDir scratch("chat_visibility");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    std::ofstream(dir / "game" / "eqstr_us.txt") << "EQST0002\n6302 Bard Songs\n6306 Guild\n"
        << "1347 Show\n1350 Mine\n1349 Group\n6135 Hide\n6136 Show\n";
    GameDir game(dir / "game");
    net::GameConnection conn(game);
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &game;
    host.conn = &conn;
    app::UiApi api(host);
    api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
    Lua lua(api);
    const auto script = fs::path(__FILE__).parent_path().parent_path() / "ui/modern/lib/chat_visibility.lua";
    REQUIRE(luaL_dofile(lua.L, path_utf8(script).c_str()) == LUA_OK);
    lua_setglobal(lua.L, "visibility");
    REQUIRE(lua.run(R"lua(
        -- Supply only the drawing and input. Names, option order, selection and changes use the stock window.
        local search, pick, undo, count, preview = "", nil, nil, 0, nil
        ui = setmetatable({
            WindowFlags = { NoBackground = 0 },
            StateRevision = function() return 1 end,
            InputTextWithHint = function(_, _, previous) return search, search ~= previous end,
            BeginChild = function() return true end,
            GetCursorScreenPos = function() return 0, 76 end,
            GetContentRegionAvail = function() return 720 end,
            BeginCombo = function(_, label)
                count, preview = count + 1, label
                return pick ~= nil
            end,
            Selectable = function(label) return label == pick end,
        }, {__index = function() return function() end end})
        local function draw(query, choice)
            count, search, pick = 0, query, choice
            visibility(0, 0, 720, 2200, 1, function(_, action) undo = action end)
            return count
        end
        assert(draw("") == 33)
        assert(draw("unmatched") == 0)
        assert(draw("  bArD ", "Group") == 1 and undo)
        assert(draw("Bard") == 1 and preview == "Group")
        local w = hs.UI.windows
        assert(w.List("OptionsWindow", "FilterList")[11][2] == "Group")
        w.ListClick("OptionsWindow", "FilterList", 1) -- Options selected Guild in the meantime.
        assert(undo() and draw("Bard") == 1 and preview == "Show")
        draw("Bard", "Hide")
        w.ListClick("OptionsWindow", "FilterList", 10)
        w.ComboSelect("OptionsWindow", "FilterComboBox", 1) -- A newer edit in Options wins.
        return not undo()
    )lua") == "true");
    CHECK(conn.chat_filters().settings[9] == 1);
}
