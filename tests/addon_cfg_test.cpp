// The InGame.cfg lines an add-on asks for (app/addon_cfg.h, docs/addons.md "InGame.cfg lines"): the manifest's
// record, adding a line for everyone, a server or a character without it running twice or a broader file being lost,
// taking it out again, what installed.txt keeps, and the question on both login screens.
#include <doctest/doctest.h>

#include "ui_pack_session.h"

#include "addon_test_util.h"
#include "app/addon_cfg.h"
#include "core/ascii_case.h"
#include "app/addon_install.h"
#include "core/atomic_file.h"

using namespace hailstone::app;
using namespace hailstone::addon_test;

namespace {

const std::string kLine = "/mono e3";

void put(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string text_of(const fs::path& file) { return read_text_file(file).value_or("<none>"); }

InstalledAddon e3() {
    InstalledAddon a;
    a.name = "e3";
    a.source = "owner/e3";
    a.version = "1.0.0";
    a.ingame = {kLine};
    return a;
}

const AddonCfgPlace kAll{};
const AddonCfgPlace kServer{"alpha", {}, {}};
const AddonCfgPlace kBob{"alpha", "World One", "Bob"};

fs::path bob_dir(const fs::path& data) { return data / "servers" / "alpha" / "characters" / "World One" / "Bob"; }

} // namespace

TEST_CASE("addon_cfg: the manifest's ingame records") {
    const std::string script = manifest_for("e3", "script", "1.0.0", "read", "any", "x", "e.zip");
    std::string why;
    const auto m = parse_addon_manifest(script + "ingame   /mono e3 \ningame /echo Hi there\n", &why);
    REQUIRE_MESSAGE(m, why);
    CHECK(m->ingame == std::vector<std::string>{"/mono e3", "/echo Hi there"});
    for (const std::string& bad :
         {std::string("ingame\n"), std::string("ingame mono e3\n"), std::string("ingame /\n"), std::string("ingame //x\n"),
          std::string("ingame ; /mono e3\n"), std::string("ingame /say a\tb\n"), std::string("ingame /say \xC3\xA9\n"),
          "ingame /say " + std::string(200, 'x') + "\n", std::string("ingame /mono e3\ningame /MONO e3\n"),
          std::string("ingame /a\ningame /b\ningame /c\ningame /d\ningame /e\n")}) {
        CAPTURE(bad);
        CHECK_FALSE(parse_addon_manifest(script + bad, &why));
    }
    CHECK_FALSE(parse_addon_manifest(manifest_for("t", "tool", "1.0.0", "none", "linux-x64", "x", "t.zip") + "ingame /a\n",
                                     &why));
    CHECK(why.find("InGame.cfg") != std::string::npos);
}

TEST_CASE("addon_cfg: a file's lines are matched, added and taken out with the rest left alone") {
    CHECK(cfg_has_line("/echo a\r\n  /MONO   e3 \r\n", kLine));
    CHECK_FALSE(cfg_has_line("; /mono e3\n# /mono e3\n/mono e3x\n", kLine));
    CHECK(cfg_with_line("", kLine) == "/mono e3\n");
    CHECK(cfg_with_line("/a\r\n/b", kLine) == "/a\r\n/b\r\n/mono e3\r\n");
    CHECK(cfg_with_line("/a\n", kLine) == "/a\n/mono e3\n");
    CHECK(cfg_without_line("\xEF\xBB\xBF/mono e3\r\n; /mono e3\r\n\r\n/b", kLine) == "\xEF\xBB\xBF; /mono e3\r\n\r\n/b");
    CHECK(cfg_without_line("/mono e3\n/a\n/mono  e3\n", kLine) == "/a\n/mono  e3\n"); // one: the other is the player's
}

TEST_CASE("addon_cfg: a line goes in where the player says, once") {
    test::ScratchDir scratch("addon_cfg_add");
    const fs::path data = scratch.path();
    const fs::path global = data / "cfg" / "InGame.cfg";
    fs::create_directories(bob_dir(data));
    std::string why;

    SUBCASE("everyone's file, made or added to; asking again writes nothing") {
        InstalledAddon a = e3();
        CHECK(addon_cfg_pending(data, a));
        CHECK(addon_cfg_state(data, kAll, a.ingame).file == "cfg/InGame.cfg");
        put(global, "; mine\r\n/echo hi");
        REQUIRE_MESSAGE(add_addon_cfg_lines(data, kAll, a, &why), why);
        CHECK(text_of(global) == "; mine\r\n/echo hi\r\n/mono e3\r\n");
        CHECK(a.ingame_added == std::vector<AddonCfgLine>{{kLine, "cfg/InGame.cfg"}});
        CHECK(a.ingame_asked == a.ingame);
        CHECK_FALSE(addon_cfg_pending(data, a));
        REQUIRE(add_addon_cfg_lines(data, kAll, a, &why));
        CHECK(text_of(global) == "; mine\r\n/echo hi\r\n/mono e3\r\n");
        CHECK(a.ingame_added.size() == 1);
        // It runs for the server and the character through that file: nothing to add there.
        const AddonCfgState bob = addon_cfg_state(data, kBob, a.ingame);
        CHECK(bob.has);
        CHECK(bob.has_in == "cfg/InGame.cfg");
        REQUIRE(add_addon_cfg_lines(data, kBob, a, &why));
        CHECK_FALSE(fs::exists(bob_dir(data) / "cfg"));
        // A fresh install with the line there by hand is not asked about.
        CHECK_FALSE(addon_cfg_pending(data, e3()));
    }
    SUBCASE("a character's new file loads the broader one it runs instead of") {
        put(global, "/echo hi\n");
        InstalledAddon a = e3();
        CHECK(addon_cfg_state(data, kBob, a.ingame).loads == "cfg/InGame.cfg");
        REQUIRE_MESSAGE(add_addon_cfg_lines(data, kBob, a, &why), why);
        const fs::path bob = bob_dir(data) / "cfg" / "InGame.cfg";
        CHECK(text_of(bob) == "/loadcfg cfg/InGame.cfg\n/mono e3\n");
        CHECK(a.ingame_added.front().file == "servers/alpha/characters/World One/Bob/cfg/InGame.cfg");
        // The path is one a /loadcfg of that file takes.
        CHECK(resolve_cfg(addon_cfg_folders(data, kBob), "cfg/InGame.cfg", true));
        // Then for everyone: the character's file loads that one, so its own line goes.
        REQUIRE_MESSAGE(add_addon_cfg_lines(data, kAll, a, &why), why);
        CHECK(text_of(global) == "/echo hi\n/mono e3\n");
        CHECK(text_of(bob) == "/loadcfg cfg/InGame.cfg\n");
        CHECK(a.ingame_added == std::vector<AddonCfgLine>{{kLine, "cfg/InGame.cfg"}});
    }
    SUBCASE("a more specific file that does not load the broader one is named, and keeps its line") {
        put(data / "servers" / "alpha" / "cfg" / "ingame.CFG", "/echo alpha\n");
        InstalledAddon a = e3();
        const std::vector<std::string> not_in = addon_cfg_state(data, kAll, a.ingame).not_in;
        REQUIRE(not_in.size() == 1);
        // (Windows opens it as InGame.cfg, and that is the name it gives)
        CHECK(iequals(not_in.front(), "servers/alpha/cfg/ingame.CFG"));
        REQUIRE_MESSAGE(add_addon_cfg_lines(data, kServer, a, &why), why); // the file as it is spelled
        CHECK(text_of(data / "servers" / "alpha" / "cfg" / "ingame.CFG") == "/echo alpha\n/mono e3\n");
        CHECK(addon_cfg_state(data, kAll, a.ingame).not_in.empty()); // it has the line itself
        REQUIRE(add_addon_cfg_lines(data, kAll, a, &why));
        CHECK(a.ingame_added.size() == 2);
        CHECK(text_of(data / "servers" / "alpha" / "cfg" / "ingame.CFG") == "/echo alpha\n/mono e3\n");
    }
    SUBCASE("files that load each other end; a file too large to run is not made") {
        put(global, "/loadcfg InGame\n/loadcfg cfg/other\n");
        put(data / "cfg" / "other.cfg", "/loadcfg cfg/InGame.cfg\n/mono E3\n");
        CHECK(addon_cfg_state(data, kAll, {kLine}).has_in == "cfg/other.cfg");
        put(global, std::string(kMaxCfgBytes - 4, 'x') + "\n");
        InstalledAddon a = e3();
        CHECK_FALSE(add_addon_cfg_lines(data, kAll, a, &why));
        CHECK(why.find("64 KB") != std::string::npos);
        CHECK(a.ingame_added.empty());
    }
    SUBCASE("the places: everyone, the picked server, its characters") {
        fs::create_directories(data / "servers" / "alpha" / "characters" / "World One" / "anna");
        fs::create_directories(data / "servers" / "alpha" / "characters" / "World One" / ".copy-1");
        fs::create_directories(data / "servers" / "beta" / "characters" / "W" / "Zed");
        const auto places = addon_cfg_places(data, "alpha");
        REQUIRE(places.size() == 4);
        CHECK(places[0].key() == "all");
        CHECK(places[1].key() == "server");
        CHECK(places[2].key() == "character:World One/anna");
        CHECK(places[3].key() == "character:World One/Bob");
        CHECK(addon_cfg_places(data, "").size() == 1);
    }
}

TEST_CASE("addon_cfg: an update asks about other lines only, and the old one goes when the new one is added") {
    test::ScratchDir scratch("addon_cfg_update");
    const fs::path data = scratch.path();
    const fs::path global = data / "cfg" / "InGame.cfg";
    std::string why;
    auto install = [&](const std::string& version, const std::string& line) {
        const std::string zip = zip_of({{"init.lua", "return 1\n"}});
        const auto m = parse_addon_manifest(
            manifest_for("e3", "script", version, "read", "any", zip, "e.zip", "ingame " + line + "\n"), &why);
        REQUIRE_MESSAGE(m, why);
        put(data / "e.zip", zip);
        auto files = unpack_addon(data, *m, data / "e.zip", this_platform(), &why);
        REQUIRE_MESSAGE(files, why);
        InstalledAddon a = e3();
        a.version = version;
        a.ingame = m->ingame;
        a.files = std::move(*files);
        REQUIRE_MESSAGE(apply_addon(data, a, &why), why);
    };
    auto now = [&] { return read_installed_addons(data).at(0); };

    install("1.0.0", kLine);
    InstalledAddon a = now();
    CHECK(a.ingame == std::vector<std::string>{kLine});
    CHECK(addon_cfg_pending(data, a));
    put(global, "/echo hi\n");
    REQUIRE(add_addon_cfg_lines(data, kAll, a, &why));
    REQUIRE(set_addon_cfg(data, "E3", a.ingame_asked, a.ingame_added));

    install("1.1.0", kLine);
    CHECK(now().ingame_added == a.ingame_added);
    CHECK_FALSE(addon_cfg_pending(data, now()));

    install("2.0.0", "/mono e3next");
    a = now();
    CHECK(addon_cfg_pending(data, a));
    CHECK(addon_cfg_replaced(a) == std::vector<std::string>{kLine});
    REQUIRE(add_addon_cfg_lines(data, kAll, a, &why));
    CHECK(text_of(global) == "/echo hi\n/mono e3next\n");
    REQUIRE(set_addon_cfg(data, "e3", a.ingame_asked, a.ingame_added));

    SUBCASE("removed with its line") {
        std::string left;
        REQUIRE_MESSAGE(remove_addon_with_lines(data, "e3", true, &left, &why), why);
        CHECK(left.empty());
        CHECK(text_of(global) == "/echo hi\n");
    }
    SUBCASE("removed without it") {
        REQUIRE_MESSAGE(remove_addon_with_lines(data, "e3", false, nullptr, &why), why);
        CHECK(text_of(global) == "/echo hi\n/mono e3next\n");
    }
    SUBCASE("a file with nothing else in it goes with the line") {
        put(global, "/mono e3next\n");
        CHECK(remove_addon_cfg_lines(data, a).empty());
        CHECK_FALSE(fs::exists(global));
    }
    SUBCASE("a record that names another file touches nothing") {
        put(data / "hailstone.ini", "/mono e3next\n");
        a.ingame_added = {{"/mono e3next", "hailstone.ini"}, {"/mono e3next", "servers/../cfg/InGame.cfg"}};
        CHECK(remove_addon_cfg_lines(data, a).size() == 2);
        CHECK(text_of(data / "hailstone.ini") == "/mono e3next\n");
        CHECK(text_of(global) == "/echo hi\n/mono e3next\n");
    }
}

TEST_CASE("addon_cfg: the question on the login screen, in both interfaces") {
    for (const char* pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        hailstone::test::ScratchDir scratch("addon_cfg_ui");
        const fs::path dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack,
                 fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{ImGui::CreateContext(),
                                                                            ImGui::DestroyContext};
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Session s(dir, pack);
        s.host.in_game = s.host.ui_ready = false;
        auto lua = [&](const std::string& code) {
            REQUIRE_MESSAGE(luaL_dostring(s.lua.state(), code.c_str()) == LUA_OK, lua_tostring(s.lua.state(), -1));
        };
        lua("hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame");
        ui::LoginView login;
        login.servers_dir = dir / "servers";
        login.ui_packs = {{pack, pack, "", pack, false, {}}};
        login.ui = login.default_ui = pack;
        ServerProfile p;
        p.id = "alpha";
        p.name = "Alpha";
        p.host = "127.0.0.1";
        login.profiles = {p};
        ui::select_profile(login, 0);
        login.game_folders = {{"/games/rof2", false, true}};
        ui::AddonCfgAskView q;
        q.serial = 7;
        q.name = "e3";
        q.lines = {kLine + " <tail>"}; // (text a server's message would lose as a tag)
        q.places = {{"all", "Every character", "cfg/InGame.cfg", "Already there: cfg/InGame.cfg runs it.", true},
                    {"server", "Every character on Alpha", "servers/alpha/cfg/InGame.cfg", "", false},
                    {"character:World One/Bob", "Bob (World One)", "servers/alpha/x/InGame.cfg", "", false}};
        login.addons.cfg_ask = q;
        s.host.login = &login;
        // Everything drawn as text, and a press of the button or row the test names.
        lua(R"lua(
          texts, press, ids = "", nil, {}
          for _, name in ipairs({ "TextWrapped", "Text" }) do
            local real = ui[name]
            ui[name] = function(t, ...) texts = texts .. "\n" .. tostring(t) return real(t, ...) end
          end
          local colored, drawText = ui.TextColored, ui.DrawText
          ui.TextColored = function(r, g, b, a, t, ...) texts = texts .. "\n" .. tostring(t) return colored(r, g, b, a, t, ...) end
          ui.DrawText = function(x, y, r, g, b, a, t, ...) texts = texts .. "\n" .. tostring(t) return drawText(x, y, r, g, b, a, t, ...) end
          local button, invisible, selectable = ui.Button, ui.InvisibleButton, ui.Selectable
          local push, pop = ui.PushID, ui.PopID
          ui.PushID = function(id, ...) ids[#ids + 1] = id return push(id, ...) end
          ui.PopID = function(...) ids[#ids] = nil return pop(...) end
          local function hit(id) if press ~= nil and press == id then press = nil return true end return false end
          ui.Button = function(id, ...) local r = button(id, ...) return hit(id) or r end
          ui.InvisibleButton = function(id, ...) local r = invisible(id, ...) return (id == "##row" and hit(ids[#ids])) or r end
          ui.Selectable = function(id, ...) local r = selectable(id, ...) return hit(id) or r end
        )lua");
        s.frames(3);
        auto shows = [&](const std::string& part) {
            lua_getglobal(s.lua.state(), "texts");
            const std::string all = lua_tostring(s.lua.state(), -1);
            lua_pop(s.lua.state(), 1);
            return all.find(part) != std::string::npos;
        };
        CHECK(shows("<tail>"));
        CHECK(shows("Every character on Alpha"));
        CHECK(shows("Bob (World One)"));
        const bool modern = std::string_view(pack) == "modern";
        auto press = [&](const std::string& id) {
            lua("press = '" + id + "'");
            s.frames(2);
        };
        SUBCASE("a place") {
            if (modern) press("##character:World One/Bob");
            press(modern ? "Add it" : "pick:3");
            REQUIRE(s.host.login_action.has_value());
            CHECK(*s.host.login_action == static_cast<int>(ui::LoginAction::AddonCfgAdd));
            CHECK(login.addons.choice == "character:World One/Bob");
        }
        SUBCASE("no") {
            press(modern ? "Don\\'t add it" : "pick:4");
            REQUIRE(s.host.login_action.has_value());
            CHECK(*s.host.login_action == static_cast<int>(ui::LoginAction::AddonCfgNo));
        }
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}
