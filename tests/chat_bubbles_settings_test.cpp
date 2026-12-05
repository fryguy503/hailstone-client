#include <doctest/doctest.h>

#include <fstream>
#include <limits>
#include <memory>
#include <string_view>

#include <lua.hpp>

#include "app/chat_bubbles_settings.h"
#include "app/lua_ui.h"
#include "scratch_dir.h"
#include "ui/layout_profile.h"
#include "ui/ui_ini.h"

using namespace hailstone;

TEST_CASE("Chat bubbles settings are opt-in per character and retain validated edits") {
    test::ScratchDir scratch("st_bubbles");
    const auto defaults = scratch.path() / "defaults.ini";
    const auto first = scratch.path() / "First.ini";
    const auto second = scratch.path() / "Second.ini";
    const auto legacy = scratch.path() / "Legacy.ini";
    std::ofstream(defaults) << "[ChatBubbles]\nenabled=1\nsize=22\nnpcs=1\n";
    std::ofstream(second) << "[ChatBubbles]\npreset=color\nduration=99\nfade=nan\nchannelOOC=bad\n";
    std::ofstream(legacy) << "[ChatBubbles]\nenabled=1\n";

    using Options = app::ChatBubbleOptions;
    app::ChatBubbleSettings settings;
    ui::UiIni ini;
    ini.load(defaults, first);
    settings.load(ini);
    CHECK(settings.options() == Options{});
    CHECK_FALSE(settings.options().enabled);
    CHECK_FALSE(settings.options().npcs);
    CHECK(settings.options().limit == 4);
    CHECK(settings.options().lines == 4);
    CHECK_FALSE(ini.dirty());
    const auto original = settings.revision();
    CHECK_FALSE(settings.set("limit", 11));
    CHECK_FALSE(settings.set("enabled", 1));
    CHECK_FALSE(settings.set("fade", std::numeric_limits<float>::infinity()));
    CHECK_FALSE(settings.set("overlap", std::string_view("rotate")));
    CHECK(settings.set("enabled", false));
    CHECK(settings.revision() == original);
    CHECK_FALSE(ini.dirty());

    REQUIRE(settings.set("enabled", true));
    REQUIRE(settings.set("npcs", true));
    REQUIRE(settings.set("channelGroup", true));
    REQUIRE(settings.set("preset", std::string_view("contrast")));
    CHECK(settings.options().size == 17);
    CHECK_FALSE(settings.options().tail);
    CHECK(settings.options().border == 0xffdf82);
    CHECK(settings.options().channel_group);
    REQUIRE(settings.set("width", 290));
    REQUIRE(settings.set("fade", 0.7f));
    REQUIRE(settings.set("duration", 8));
    CHECK(settings.options().preset == Options::Preset::Custom);
    const auto saved_first = settings.options();
    REQUIRE(ini.save_now());

    ini.load(defaults, second);
    settings.load(ini);
    CHECK_FALSE(settings.options().enabled);
    CHECK_FALSE(settings.options().npcs);
    CHECK_FALSE(settings.options().channel_group);
    CHECK_FALSE(settings.options().channel_ooc);
    CHECK(settings.options().duration == 5);
    CHECK(settings.options().fade == doctest::Approx(0.4));
    CHECK(settings.options().size == 15);
    CHECK(settings.options().width == 254);
    CHECK(settings.options().color_mode == Options::ColorMode::Channel);
    REQUIRE(settings.set("size", 16));
    REQUIRE(ini.save_now());
    const auto saved_second = settings.options();
    ini.load(defaults, second);
    settings.load(ini);
    CHECK(settings.options() == saved_second); // the inherited color preset's fields survived becoming Custom

    ini.load(defaults, legacy);
    settings.load(ini);
    CHECK(settings.options().enabled);
    CHECK(settings.options().channel_say);
    CHECK(settings.options().own);
    CHECK(settings.options().players);
    CHECK_FALSE(settings.options().npcs);
    CHECK_FALSE(settings.options().pets);

    ini.load(defaults, first);
    settings.load(ini);
    CHECK(settings.options() == saved_first);
    CHECK(settings.options().npcs);
    constexpr auto section = app::ChatBubbleSettings::kIniSection;
    CHECK_FALSE(ui::capture_layout_windows(ini.file()).get(section, "duration").has_value());
    IniFile saved_layout;
    saved_layout.set_int(section, "duration", 2);
    CHECK(ui::replace_layout_windows(ini.file(), saved_layout).get_int(section, "duration", 5) == 8);
    settings.detach();
    CHECK(settings.options() == Options{});
    CHECK_FALSE(settings.set("enabled", true));
}

TEST_CASE("Chat bubbles Lua settings reuse a record and only edit the loaded character") {
    test::ScratchDir scratch("lua_bubbles");
    app::UiHost host;
    app::UiApi api(host);
    const auto first = scratch.path() / "First.ini";
    const auto second = scratch.path() / "Second.ini";
    api.load_layout({}, first, {});

    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
    REQUIRE(lua);
    luaL_openlibs(lua.get());
    lua_newtable(lua.get());
    api.register_functions(lua.get());
    lua_setglobal(lua.get(), "hs");
    const auto run = [&](const char* script) {
        if (luaL_dostring(lua.get(), script) == LUA_OK) return;
        const char* message = lua_tostring(lua.get(), -1);
        FAIL((message ? message : "Lua settings check failed"));
    };
    run("assert(not hs.UI.chat.SetBubbleSetting('enabled', true))");
    host.in_game = host.ui_ready = true;
    run(R"lua(
        assert(hs.UI.Supports('chat', 'BubbleSettings'))
        assert(hs.UI.Supports('chat', 'SetBubbleSetting'))
        kept = {}
        rev, model = hs.UI.chat.BubbleSettings(nil, kept)
        assert(model == kept and model.enabled == false and model.channelSay == true and model.npcs == false)
        assert(select('#', hs.UI.chat.BubbleSettings(rev, kept)) == 1)
        assert(not hs.UI.chat.SetBubbleSetting('enabled', 'yes'))
        assert(not hs.UI.chat.SetBubbleSetting('width', 999))
        assert(not hs.UI.chat.SetBubbleSetting('fade', math.huge))
        assert(hs.UI.chat.SetBubbleSetting('enabled', true))
        assert(hs.UI.chat.SetBubbleSetting('npcs', true))
        assert(hs.UI.chat.SetBubbleSetting('fade', 0.8))
        assert(hs.UI.chat.SetBubbleSetting('longMode', 'clip'))
        local newRev, model = hs.UI.chat.BubbleSettings(rev, kept)
        assert(newRev ~= rev and model == kept and model.enabled and model.npcs and model.longMode == 'clip')
        assert(math.abs(model.fade - 0.8) < 1e-6)
        rev = newRev
    )lua");
    REQUIRE(api.save_layout());
    api.load_layout({}, second, {});
    run(R"lua(
        local newRev, model = hs.UI.chat.BubbleSettings(rev, kept)
        assert(newRev ~= rev and model == kept and not model.enabled and not model.npcs and model.longMode == 'expand')
    )lua");
    api.load_layout({}, first, {});
    CHECK(host.chat_bubble_settings.options().enabled);
    CHECK(host.chat_bubble_settings.options().npcs);
    CHECK(host.chat_bubble_settings.options().fade == doctest::Approx(0.8));
    CHECK(host.chat_bubble_settings.options().long_mode == app::ChatBubbleOptions::LongMode::Clip);
}
