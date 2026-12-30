// The shipped UIs over Dear ImGui, part 4 (part 1, tests/ui_pack_windows_test.cpp, says what they cover).
#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>

#include "app/lua_ui_menu.h"
#include "core/frame_sections.h"
#include "game/accessibility.h"
#include "game/chat_speech.h"
#include "platform/window.h"
#include "ui/text_floor.h"
#include "ui_pack_session.h"

TEST_CASE("UI packs: F11 shows a compact, configurable Network Bar at the character's HUD scale") {
    namespace sections = core::frame_sections;
    const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui";
    constexpr std::string_view screen = "NetworkBarWindow";
    const auto command = static_cast<int>(game::KeyCommand::NETSTAT);
    REQUIRE(app::toggle_command_window(command));
    REQUIRE(std::string_view(app::toggle_command_window(command)) == screen);

    struct ScaleGuard {
        float original = ui::ui_scale();
        float floor = ui::text_floor_px();
        ~ScaleGuard() {
            ui::set_ui_scale(original);
            ui::set_text_floor_px(floor);
        }
    } scale_guard;
    ui::set_ui_scale(1.0f);
    ui::set_text_floor_px(0.0f);

    for (const std::string pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch("ui_pack_network_bar");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(source / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(),
                                                                            ImGui::DestroyContext);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Config config;
        app::ActionsUi actions(config, dir / "hailstone.ini");
        REQUIRE(actions.keymap().binding(command, 0) == game::KeyCombo{0x57}); // F11 scan code
        Session session(dir, pack);
        session.host.actions = &actions;
        session.display_size = ImVec2(1920.0f, 1080.0f);
        const auto character = dir / "character-ui.txt";
        session.lua.set_character_settings(character);
        session.lua.set_entry_scripts({"networkbar.lua"});
        auto* lua = session.lua.state();
        auto run = [lua](const char* script) {
            const auto rc = luaL_dostring(lua, script);
            INFO(std::string_view(script));
            INFO(std::string_view(rc == LUA_OK ? "" : lua_tostring(lua, -1)));
            REQUIRE(rc == LUA_OK);
        };
        run(R"lua(
            fixtureTime, queries = 0, 0
            ping, loss, jitter, fps, frameMs, epoch, sample = 42, 0.8, 4, 118, 8.5, 1, 1
            hs.GetNetworkStats = function()
                queries = queries + 1
                return ping, loss, jitter, fps, frameMs, epoch, sample
            end
            idleMs, limitMs = 0, 180000
            hs.GetNetworkSilenceMs = function()
                queries = queries + 1
                return idleMs, limitMs
            end
            ui.GetTime = function() return fixtureTime end
        )lua");

        const auto dispatch_f11 = [&] {
            platform::InputState input;
            input.key_events = {{0x57, true, false}, {0x57, true, true}, {0x57, false, false}};
            int toggles = 0;
            for (const auto& event : actions.process_keys(input, true)) {
                if (!event.down || event.command != command) continue;
                const auto* target = app::toggle_command_window(event.command);
                REQUIRE(target);
                REQUIRE(session.api.replaces(target));
                session.api.toggle(target);
                ++toggles;
            }
            CHECK(toggles == 1);
        };

        const auto bar = [] {
            auto* ctx = ImGui::GetCurrentContext();
            const auto found = std::find_if(ctx->Windows.begin(), ctx->Windows.end(), [](const auto* window) {
                return window->Active && std::string_view(window->Name).ends_with(".NetworkBarWindow");
            });
            return found == ctx->Windows.end() ? nullptr : *found;
        };
        const auto measure = [&](const char* label, int frames, const char* update) {
            constexpr std::string_view name = "Lua window NetworkBarWindow";
            double total_ms = 0.0;
            std::size_t total_bytes = 0;
            int measured_frames = 0;
            // The fixture changes time/data outside the measured draw, holding them steady for the idle run.
            for (int i = 0; i < frames; ++i) {
                if (update) run(update);
                sections::take();
                sections::take_bytes();
                session.frames(1);
                for (const auto& [key, ms] : sections::take()) {
                    if (name == key) {
                        total_ms += ms;
                        ++measured_frames;
                    }
                }
                for (const auto& [key, bytes] : sections::take_bytes()) {
                    if (name == key) total_bytes += bytes;
                }
            }
            CHECK(measured_frames == frames);
            MESSAGE(pack << " Network Bar " << std::string(label) << ": " << static_cast<double>(total_bytes) / frames
                         << " B/frame, " << total_ms / frames << " ms/frame");
            return total_bytes;
        };

        session.frames(4);
        REQUIRE(session.api.replaces(screen));
        CHECK(app::menu_command_offered(command, [&](std::string_view key) { return session.api.replaces(key); }));
        CHECK_FALSE(session.api.shown(screen));
        CHECK(bar() == nullptr);
        CHECK(measure("hidden", 30, nullptr) == 0);
        run("assert(queries == 0, 'hidden bar sampled telemetry')");

        dispatch_f11();
        session.frames(4);
        REQUIRE(session.api.shown(screen));
        REQUIRE(bar());
        run("assert(queries > 0, 'visible bar missed telemetry')");
        const auto compact = bar()->Size;
        CHECK(compact.x <= 180.0f);
        CHECK(compact.y <= 26.0f);
        constexpr const char* next_sample = "fixtureTime = fixtureTime + 1; ping = 40 + sample % 9; sample = sample + 1";
        measure("compact steady", 60, nullptr);
        measure("compact changing", 60, next_sample);
        REQUIRE(session.lua.set_setting("hud.networkBar.style", "history"));
        measure("history changing", 60, next_sample);
        measure("history steady", 60, nullptr);
        run("idleMs = 60000; fixtureTime = fixtureTime + 1");
        session.frames(3);
        measure("warning steady", 60, nullptr);
        measure("warning changing", 60, "fixtureTime = fixtureTime + 1; idleMs = idleMs + 1000");
        run("idleMs = 0; fixtureTime = fixtureTime + 1");
        REQUIRE(session.lua.set_setting("hud.networkBar.style", ""));

        REQUIRE(session.lua.set_setting("hud.scale.NetworkBarWindow", "1.5"));
        session.frames(3);
        REQUIRE(bar());
        CHECK(bar()->Size.x > compact.x);
        CHECK(bar()->Size.y > compact.y);
        const auto scaled_height = bar()->Size.y;
        REQUIRE(session.lua.set_setting("hud.scale", "1.2"));
        session.frames(3);
        REQUIRE(bar());
        CHECK(bar()->Size.y > scaled_height);

        lua_pushcfunction(lua, [](lua_State* L) {
            const auto x = static_cast<float>(luaL_checknumber(L, 1));
            const auto y = static_cast<float>(luaL_checknumber(L, 2));
            const char* text = luaL_checkstring(L, 3);
            const auto requested = static_cast<float>(luaL_optnumber(L, 4, ImGui::GetFontSize()));
            const float floor = ui::text_floor_px();
            const auto size = ImGui::GetFont()->CalcTextSizeA(ui::floor_text_px(requested, floor), 10000.0f, 0.0f, text);
            const auto* window = ImGui::GetCurrentWindowRead();
            lua_pushboolean(L, requested >= floor && x >= window->Pos.x && y >= window->Pos.y &&
                               x + size.x <= window->Pos.x + window->Size.x &&
                               y + size.y <= window->Pos.y + window->Size.y);
            return 1;
        });
        lua_setglobal(lua, "networkTextFits");

        run(R"lua(
            local drawText, drawLine = ui.DrawText, ui.DrawLine
            function clearNetworkDraws()
                networkText, traceLines = {}, 0
            end
            clearNetworkDraws()
            ui.DrawText = function(x, y, r, g, b, a, text, ...)
                networkText[text] = true
                networkAlpha = ui.GetStyleAlpha()
                if text:find('No reply', 1, true) then warningGreen = g end
                if checkNetworkTextFit then
                    assert(networkTextFits(x, y, text, ...), 'Large text must fit the bar: ' .. text)
                end
                return drawText(x, y, r, g, b, a, text, ...)
            end
            ui.DrawLine = function(x0, y0, x1, y1, ...)
                if x0 ~= x1 then traceLines = traceLines + 1 end
                return drawLine(x0, y0, x1, y1, ...)
            end
            function networkDrawContains(text)
                for drawn in pairs(networkText) do
                    if drawn:find(text, 1, true) then return true end
                end
                return false
            end
            fixtureTime, ping, sample = fixtureTime + 1, 42, sample + 1
        )lua");
        session.frames(1);
        run(R"lua(
            assert(networkDrawContains('42') and networkDrawContains('118'), 'Compact must show ping and FPS')
            assert(not networkDrawContains('0.8%'), 'Compact packet loss is opt-in')
        )lua");

        REQUIRE(session.lua.set_setting("hud.networkBar.style", "signal"));
        run("clearNetworkDraws()");
        session.frames(1);
        run(R"lua(
            assert(networkDrawContains('42') and networkDrawContains('0.8%'), 'Signal must show ping and loss')
            assert(not networkDrawContains('118'), 'Signal FPS is opt-in')
        )lua");

        REQUIRE(session.lua.set_setting("hud.networkBar.metrics", "31")); // All five readings.
        run("clearNetworkDraws()");
        session.frames(1);
        run(R"lua(
            assert(networkDrawContains('42') and networkDrawContains('0.8%') and networkDrawContains('118'),
                   'The enabled ping, loss and FPS readings must appear')
            assert(networkDrawContains('4 ms') and networkDrawContains('8.5'), 'Jitter and frame time must appear')
        )lua");
        REQUIRE(bar());
        const auto before_floor = bar()->Size;
        ui::set_text_floor_px(28.0f);
        run("clearNetworkDraws(); checkNetworkTextFit = true");
        session.frames(2);
        REQUIRE(bar());
        CHECK(bar()->Size.x > before_floor.x);
        CHECK(bar()->Size.y > before_floor.y);
        run("assert(networkDrawContains('0.8%') and networkDrawContains('8.5')); checkNetworkTextFit = false");
        // No new RTT or counter samples while the zone is silent. The receive clock alone must wake the warning.
        const auto silence = [&](int ms) {
            lua_pushinteger(lua, ms);
            lua_setglobal(lua, "idleMs");
            run("clearNetworkDraws(); fixtureTime = fixtureTime + 0.5");
            session.frames(1);
        };
        silence(9999);
        run("assert(networkDrawContains('42 ms') and networkDrawContains('0.8%'))");
        silence(10000);
        run(R"lua(
            assert(networkDrawContains('No reply 10s') and networkDrawContains('118 FPS') and networkDrawContains('8.5'))
            assert(not networkDrawContains('42 ms') and not networkDrawContains('loss') and not networkDrawContains('jit'))
            initialGreen = warningGreen
        )lua");
        silence(30000);
        run(R"lua(
            assert(networkDrawContains('No reply 30s') and not networkDrawContains('timeout'))
            assert(warningGreen < initialGreen, 'The warning must change from gold to red')
        )lua");
        run("checkNetworkTextFit = true");
        silence(60000);
        run("assert(networkDrawContains('timeout in 120s')); checkNetworkTextFit = false");
        REQUIRE(session.lua.set_setting("hud.networkBar.metrics", "2")); // Loss only.
        silence(179999);
        run("assert(networkDrawContains('timeout in 1s') and not networkDrawContains('loss'))");
        run("limitMs = 0");
        silence(180000);
        run("assert(networkDrawContains('No reply 180s') and not networkDrawContains('timeout'))");
        silence(0);
        run("assert(networkDrawContains('0.8%') and not networkDrawContains('No reply'))");
        ui::set_text_floor_px(0.0f);

        REQUIRE(session.lua.set_setting("hud.networkBar.style", "history"));
        REQUIRE(session.lua.set_setting("hud.networkBar.metrics", ""));
        run("clearNetworkDraws(); fixtureTime, sample = fixtureTime + 1, sample + 1");
        session.frames(1);
        run(R"lua(
            assert(networkDrawContains('42') and networkDrawContains('118'), 'History must show ping and FPS')
            assert(traceLines >= 2 and traceLines <= 60, 'History needs two bounded 30-second traces')
        )lua");
        silence(12000);
        run("assert(networkDrawContains('No reply 12s') and networkDrawContains('118 FPS'))");
        run("clearNetworkDraws(); fixtureTime, epoch, sample, ping, fps, idleMs = fixtureTime + 1, 2, nil, nil, nil, nil");
        session.frames(1);
        run(R"lua(
            assert(not networkDrawContains('No reply'), 'A new session must clear the warning')
            assert(networkDrawContains('—') and not networkDrawContains('42'), 'Missing data cannot reuse the old ping')
            assert(traceLines == 0, 'History cannot retain the old session')
            assert(ui.FlushSettings())
        )lua");
        if (pack == "modern") {
            REQUIRE(session.lua.set_setting("hud.idleFade.fade", "1"));
            REQUIRE(session.lua.set_setting("hud.idleFade.fadeDelay", "0"));
            REQUIRE(session.lua.set_setting("hud.idleFade.fadeDuration", "0"));
            REQUIRE(session.lua.set_setting("hud.idleFade.fadeOpacity", "25"));
            run("ping, fps, sample = 45, 90, 1");
            silence(0);
            run("assert(networkAlpha == .25 and networkDrawContains('45 ms'))");
            run("ping, fps, sample = 240, 30, 2");
            silence(0);
            run("assert(networkAlpha == .25 and networkDrawContains('240 ms'), 'Metric churn woke the bar')");
            silence(10000);
            run("assert(networkAlpha == 1 and networkDrawContains('No reply 10s'))");
            silence(11000);
            run("assert(networkAlpha == .25 and networkDrawContains('No reply 11s'), 'Countdown woke the bar')");
            silence(0);
            run("assert(networkAlpha == 1 and networkDrawContains('240 ms'), 'Recovery did not wake the bar')");

            // Exercise the menu shared with the minimap, including the old hover-only option.
            run(R"lua(
                local c = dofile('lib/idle_fade.lua').frame('NetworkBarWindow')
                local begin, finish, item, hovered = ui.BeginMenu, ui.EndMenu, ui.MenuItem, ui.IsItemHovered
                local slider, check, width, separator = ui.SliderInt, ui.Checkbox, ui.SetNextItemWidth, ui.Separator
                ui.BeginMenu = function(title) return title == 'Idle fading' end
                ui.EndMenu = function() end
                ui.IsItemHovered = function() return false end
                ui.SetNextItemWidth, ui.Separator = ui.EndMenu, ui.EndMenu
                local function choose(mode)
                    ui.MenuItem = function(label) return label == mode end
                    c:read():menu()
                end
                choose('Window Fades')
                assert(c:read().legacy)
                choose('Use global')
                assert(not c:read().legacy and c.fadeMode == 'Use global')
                choose('Custom')
                ui.SliderInt = function(label) return label == 'Idle opacity (%)' and 50 or 0, true end
                ui.Checkbox = function(label, v) return false, label == 'Show on change' end
                choose(nil)
                assert(c:read().fadeMode == 'Custom' and c.fadeHover and not c.fadeChange)
                ui.BeginMenu, ui.EndMenu, ui.MenuItem, ui.IsItemHovered = begin, finish, item, hovered
                ui.SliderInt, ui.Checkbox, ui.SetNextItemWidth, ui.Separator = slider, check, width, separator
            )lua");
            silence(10000);
            run("assert(networkAlpha == .5, 'Custom settings ignored')");
            REQUIRE(session.lua.set_setting("hud.idleFade.NetworkBarWindow", "Off"));
            silence(11000);
            run("assert(networkAlpha == 1 and ui.FlushSettings())");
        }
        session.lua.set_character_settings(dir / "other-character-ui.txt");
        CHECK(session.lua.setting("hud.networkBar.style").empty());
        CHECK(session.lua.setting("hud.scale.NetworkBarWindow").empty());
        CHECK(session.lua.setting("hud.idleFade.NetworkBarWindow").empty());
        session.lua.set_character_settings(character);
        CHECK(session.lua.setting("hud.networkBar.style") == "history");
        CHECK(session.lua.setting("hud.scale.NetworkBarWindow") == "1.5");
        if (pack == "modern") CHECK(session.lua.setting("hud.idleFade.NetworkBarWindow") == "Off");

        const auto layout_file = session.api.layout_file();
        REQUIRE(session.api.save_layout());
        session.api.load_layout(dir / "defaults.ini", dir / "UI_Other_Character.ini", {});
        CHECK_FALSE(session.api.shown(screen));
        session.api.load_layout(dir / "defaults.ini", layout_file, {});
        CHECK(session.api.shown(screen));

        dispatch_f11();
        session.frames(2);
        CHECK_FALSE(session.api.shown(screen));
        CHECK(bar() == nullptr);
        CHECK(session.lua.load_status().errors.empty());
    }
}

TEST_CASE("UI packs: hotbar cooldown labels switch from minutes to hours, rounding up") {
    const auto ui_source = fs::path(__FILE__).parent_path().parent_path() / "ui";
    constexpr std::pair<int, std::string_view> cases[] = {
        {999, ""}, {1000, "1"}, {59'000, "59"}, {60'001, "2m"},
        {7'199'999, "120m"}, {7'200'000, "120m"}, {7'200'001, "3h"}, {8'999'999, "3h"}, {10'800'000, "3h"},
        {10'800'001, "4h"}, {1341 * 60'000, "23h"}, {1394 * 60'000, "24h"},
    };
    for (const auto& [pack, entry, screen, window_name] : {
             std::tuple{"modern", "hotbuttons.lua", "HotButtonWnd", "Hotbuttons###modern.HotButtonWnd"},
             std::tuple{"gamepad", "hotbars.lua", "HotButtonWnd2", "Hot Bar 2"},
             std::tuple{"gamepad", "crossbar.lua", "HotButtonWnd", "Cross Hotbar"}}) {
        CAPTURE(std::string_view(entry));
        test::ScratchDir scratch("ui_pack_hotbar_cooldown_labels");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(ui_source / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Config gamepad_config;
        app::Gamepad gamepad(gamepad_config, {});
        Session s(dir, pack);
        s.host.gamepad = &gamepad;
        s.lua.set_entry_scripts({entry});
        REQUIRE(s.lua.set_setting("hud.pos.HotButtonWnd", "160,230"));
        s.api.show(screen, true);
        auto* lua = s.lua.state();
        lua_pushstring(lua, screen);
        lua_setglobal(lua, "cooldownScreen");
        const auto setup = luaL_dostring(lua, R"lua(
            cooldownLeft, cooldownLabel = 0, ''
            local info, setting, draw = hs.HotButtonInfo, hs.HotBarSetting, ui.DrawText
            hs.HotButtonInfo = function(window, id, ...)
                local value = info(window, id, ...)
                if window == cooldownScreen and id == 'HB_Button1' then
                    value.kind, value.label, value.cooldown, value.left = 'item', '', 0.5, cooldownLeft
                end
                return value
            end
            hs.HotBarSetting = function(bar, name)
                if name == 'ShowSpinner' then return false end
                return setting(bar, name)
            end
            ui.DrawText = function(x, y, r, g, b, a, text, ...)
                if text:match('^%d') then cooldownLabel = text end
                return draw(x, y, r, g, b, a, text, ...)
            end
        )lua");
        INFO((setup == LUA_OK ? "" : lua_tostring(lua, -1)));
        REQUIRE(setup == LUA_OK);
        s.frames(3);
        const auto* window = ImGui::FindWindowByName(window_name);
        REQUIRE(window);
        REQUIRE(window->Active);
        for (const auto& [remaining, label] : cases) {
            CAPTURE(remaining);
            lua_pushinteger(lua, remaining);
            lua_setglobal(lua, "cooldownLeft");
            lua_pushliteral(lua, "");
            lua_setglobal(lua, "cooldownLabel");
            s.frames(1);
            lua_getglobal(lua, "cooldownLabel");
            REQUIRE(lua_isstring(lua, -1));
            CHECK(std::string_view(lua_tostring(lua, -1)) == label);
            lua_pop(lua, 1);
        }
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}

TEST_CASE("UI packs (modern): live hotbar resize settles with a stationary pointer and preserves layout ownership") {
    const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    test::ScratchDir scratch("ui_pack_hotbar_live_resize");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(source, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    game::HotButtonStore store;
    Session s(dir, "modern");
    s.host.hot_buttons = &store;
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_entry_scripts({"hotbuttons.lua"});
    REQUIRE(s.lua.set_setting("hud.pos.HotButtonWnd", "160,230"));
    REQUIRE(s.lua.set_setting("hud.perRow.HotButtonWnd", "12"));
    s.api.show("HotButtonWnd", true);
    s.frames(3);
    auto bar = [] {
        const auto* w = ImGui::FindWindowByName("Hotbuttons###modern.HotButtonWnd");
        REQUIRE(w);
        REQUIRE(w->Active);
        return w;
    };
    auto press = [&](ImVec2 point) {
        io.AddMousePosEvent(point.x, point.y);
        s.frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        s.frames(1);
    };
    auto release = [&] {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        s.frames(3);
    };

    const auto* w = bar();
    const ImVec2 legacy_pos = w->Pos;
    const ImVec2 start{w->Pos.x + w->Size.x - 3.0f, w->Pos.y + w->Size.y - 3.0f};
    press(start);
    // The width of six legacy columns and a height nearest three rows used to fight after every reflow.
    io.AddMousePosEvent(start.x - 288.0f, start.y + 104.0f);
    for (int frame = 0; frame < 10; ++frame) {
        s.frames(1);
        CHECK(s.lua.setting("hud.perRow.HotButtonWnd") == "6");
        CHECK(s.lua.setting("hud.hotbar.1.rows").empty());
        CHECK(bar()->Pos.x == legacy_pos.x);
        CHECK(bar()->Pos.y == legacy_pos.y);
    }
    release();
    CHECK(s.lua.setting("hud.pos.HotButtonWnd") == "160,230");
    CHECK(s.lua.setting("hud.perRow.HotButtonWnd") == "6");

    REQUIRE(s.lua.set_setting("hud.hotbar.1.count", "10"));
    REQUIRE(s.lua.set_setting("hud.hotbar.1.rows", "2"));
    REQUIRE(s.lua.set_setting("hud.hotbar.1.anchor", "1"));
    REQUIRE(s.lua.set_setting("hud.hotbar.1.x", "222"));
    REQUIRE(s.lua.set_setting("hud.hotbar.1.y", "200"));
    s.frames(2);
    w = bar();
    const ImVec2 authored_pos = w->Pos;
    const ImVec2 bottom{w->Pos.x + w->Size.x / 2.0f, w->Pos.y + w->Size.y - 3.0f};
    press(bottom);
    // Ten slots can have exactly six authored rows. Dividing through an intermediate column count loses this shape.
    io.AddMousePosEvent(bottom.x, bottom.y + 220.0f);
    s.frames(6);
    CHECK(s.lua.setting("hud.hotbar.1.rows") == "6");
    CHECK(s.lua.setting("hud.perRow.HotButtonWnd") == "6");
    release();
    CHECK(s.lua.setting("hud.hotbar.1.rows") == "6");
    CHECK(s.lua.setting("hud.hotbar.1.anchor") == "1");
    CHECK(s.lua.setting("hud.hotbar.1.x") == "222");
    CHECK(s.lua.setting("hud.hotbar.1.y") == "200");
    CHECK(bar()->Pos.x == authored_pos.x);
    CHECK(bar()->Pos.y == authored_pos.y);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (modern): Hotbar Manager paging controls preview and save every rule") {
    const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    test::ScratchDir scratch("ui_pack_hotbar_paging_controls");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(source, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Config config;
    app::ActionsUi actions(config, dir / "hailstone.ini");
    Session s(dir, "modern");
    auto& store = actions.hot_buttons();
    s.host.actions = &actions;
    s.host.hot_buttons = &store;
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_entry_scripts({"hotbar_manager.lua"});
    s.api.show("HotButtonWnd", true);
    s.api.show("HotbarManagerWindow", true);
    store.at(0, 6, 0).type = game::HotButtonType::MenuButton;
    store.at(0, 6, 0).label = "Page seven action";

    auto* lua = s.lua.state();
    auto check_lua = [lua](const char* script) {
        if (luaL_dostring(lua, script) != LUA_OK) { FAIL(lua_tostring(lua, -1)); }
    };
    check_lua(R"lua(
        pagingRects = {}
        local function record(label)
            local x, y, right, bottom = ui.GetItemRect()
            pagingRects[label] = { (x + right) / 2, (y + bottom) / 2 }
        end
        for _, widget in ipairs({ 'Button', 'Selectable', 'InvisibleButton', 'BeginCombo' }) do
            local draw = ui[widget]
            ui[widget] = function(label, ...)
                local hit = draw(label, ...)
                if widget ~= 'BeginCombo' or not hit then record(label) end
                return hit
            end
        end
    )lua");
    s.frames(3);
    auto click = [&](const std::string& label) {
        CAPTURE(label);
        lua_getglobal(lua, "pagingRects");
        lua_getfield(lua, -1, label.c_str());
        REQUIRE(lua_istable(lua, -1));
        lua_rawgeti(lua, -1, 1);
        lua_rawgeti(lua, -2, 2);
        const auto x = static_cast<float>(lua_tonumber(lua, -2));
        const auto y = static_cast<float>(lua_tonumber(lua, -1));
        lua_pop(lua, 4);
        io.AddMousePosEvent(x, y);
        s.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        s.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        s.frames(2);
    };
    auto choose_page = [&](const std::string& key, int page, bool optional) {
        click("##" + key);
        click(std::to_string(page) + "##" + key + std::to_string(page + (optional ? 1 : 0)));
    };

    click("Paging");
    choose_page("defaultPage", 4, false);
    choose_page("shiftPage", 2, true);
    choose_page("ctrlPage", 3, true);
    choose_page("altPage", 4, true);
    choose_page("combatPage", 5, true);
    choose_page("petPage", 6, true);
    choose_page("previewPage", 7, false);
    check_lua(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.dirty() and S.previewPage(1, {}) == 7)
        assert(hs.UI.hotbars.Paging(1).effectivePage == 1)
        assert(hs.UI.hotbars.PageInfo(1, 7, 1).label == 'Page seven action')
    )lua");
    click("##hb_page_next");
    check_lua("assert(dofile('lib/hotbar_manager_state.lua').previewPage(1, {}) == 8)");
    click("##hb_page_prev");
    click("Pet");
    click("Combat");
    check_lua(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.simulation.combat and S.simulation.pet)
        assert(S.previewPage(1, S.simulation) == 5)
    )lua");
    io.AddKeyEvent(ImGuiMod_Shift, true);
    s.frames(2);
    check_lua(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.previewPage(1, S.simulation) == 2)
    )lua");
    io.AddKeyEvent(ImGuiMod_Shift, false);
    s.frames(2);
    click("Apply changes");
    check_lua(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        local paging = hs.UI.hotbars.Paging(1)
        assert(not S.dirty() and next(S.simulation) == nil and next(S.previewPages) == nil)
        assert(paging.defaultPage == 4 and paging.effectivePage == 4)
        assert(paging.shiftPage == 2 and paging.ctrlPage == 3 and paging.altPage == 4)
        assert(paging.combatPage == 5 and paging.petPage == 6)
    )lua");
    store.reset_pages();
    s.api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
    CHECK(store.base_page(0) == 3);
    const std::array<int, 5> expected{1, 2, 3, 4, 5};
    CHECK(store.paging_rules(0).overrides == expected);
    CHECK(store.at(0, 6, 0).label == "Page seven action");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (modern): Hotbar Manager separates stock cursor drops from staged HUD swaps") {
    const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    test::ScratchDir scratch("ui_pack_hotbar_drag_controls");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(source, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Config config;
    app::ActionsUi actions(config, dir / "hailstone.ini");
    const auto hotbuttons = dir / "hotbuttons.ini";
    actions.enter_zone(hotbuttons);
    auto& store = actions.hot_buttons();
    store.at(0, 0, 0).type = game::HotButtonType::MenuButton;
    store.at(0, 0, 0).label = "Source";
    store.at(1, 0, 1).type = game::HotButtonType::MenuButton;
    store.at(1, 0, 1).label = "Destination";
    const int first_slot = static_cast<int>(game::KeyCommand::HOT1_1);
    const auto original_key = actions.keymap().binding(first_slot, 0);
    Session s(dir, "modern");
    s.host.actions = &actions;
    s.host.hot_buttons = &store;
    s.host.set_hot_button = [&](int bar, int slot, const game::HotButton& button) {
        actions.set_hot_button(bar, slot, button);
    };
    int activations = 0;
    s.host.press_hot_button = [&](int, int, bool) { ++activations; };
    s.lua.set_character_settings(dir / "character-modern.txt");
    s.lua.set_entry_scripts({"actions.lua", "hotbar_manager.lua", "hotbuttons.lua"});
    s.lua.set_setting("hud.pos.ActionsWindow", "32,200");
    s.lua.set_setting("hud.pos.HotButtonWnd", "32,710");
    s.lua.set_setting("hud.pos.HotButtonWnd2", "680,710");
    s.api.show("ActionsWindow", true);
    s.api.show("HotButtonWnd", true);
    s.api.show("HotButtonWnd2", true);
    s.api.show("HotbarManagerWindow", true);
    auto* lua = s.lua.state();
    auto check_lua = [lua](const char* script) {
        const auto status = luaL_dostring(lua, script);
        REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(lua, -1)));
    };
    check_lua(R"lua(
        actionRects = {}
        local function record(key)
            local x, y, right, bottom = ui.GetItemRect()
            actionRects[key] = { (x + right) / 2, (y + bottom) / 2 }
        end
        local checkbox = ui.Checkbox
        ui.Checkbox = function(label, ...)
            local value, changed = checkbox(label, ...)
            if label == 'Lock all buttons' then record(label) end
            return value, changed
        end
        local button = ui.Button
        ui.Button = function(label, ...)
            local pressed = button(label, ...)
            if label == 'Revert' or label == 'Apply changes' then record(label) end
            return pressed
        end
        local invisible, pushId = ui.InvisibleButton, ui.PushID
        local pushedId
        ui.PushID = function(id, ...)
            pushedId = id
            return pushId(id, ...)
        end
        ui.InvisibleButton = function(label, ...)
            local pressed = invisible(label, ...)
            if label:sub(1, 11) == '##HB_Button' then
                local x = ui.GetWindowPos()
                record(label .. (x < 500 and '-first' or '-second'))
            elseif label == '##tile' and pushedId == 'AMP_SitButton' then
                record(pushedId)
            end
            return pressed
        end
    )lua");
    s.frames(3);
    auto point = [&](const char* label) {
        CAPTURE(label);
        lua_getglobal(lua, "actionRects");
        lua_getfield(lua, -1, label);
        REQUIRE(lua_istable(lua, -1));
        lua_rawgeti(lua, -1, 1);
        lua_rawgeti(lua, -2, 2);
        const ImVec2 result(static_cast<float>(lua_tonumber(lua, -2)), static_cast<float>(lua_tonumber(lua, -1)));
        lua_pop(lua, 4);
        return result;
    };
    auto click = [&](const char* label) {
        const auto hit = point(label);
        io.AddMousePosEvent(hit.x, hit.y);
        s.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        s.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        s.frames(2);
    };
    auto drag = [&](const char* source_label, const char* destination_label) {
        const auto start = point(source_label);
        const auto finish = point(destination_label);
        io.AddMousePosEvent(start.x, start.y);
        s.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        s.frames(1);
        for (int i = 1; i <= 10; ++i) {
            const float portion = static_cast<float>(i) / 10.0f;
            io.AddMousePosEvent(start.x + (finish.x - start.x) * portion, start.y + (finish.y - start.y) * portion);
            s.frames(1);
        }
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        s.frames(2);
    };
    click("Lock all buttons");
    check_lua(R"lua(
        local S = dofile('lib/hotbar_manager_state.lua')
        assert(S.mode == 'manager' and S.settings().buttonsLocked)
    )lua");
    drag("AMP_SitButton", "##HB_Button3-first");
    REQUIRE(s.host.cursor_button);
    CHECK(s.host.cursor_button->type == game::HotButtonType::MenuButton);
    CHECK(s.host.cursor_button->slot == static_cast<int>(game::MenuButton::Sit));
    CHECK(store.at(0, 0, 2).empty());
    check_lua("hs.UI.cursor.ClearButton()");
    drag("##HB_Button1-first", "##HB_Button2-second");
    check_lua("assert(not dofile('lib/hotbar_manager_actions.lua').dirty())");
    click("Revert");

    // A held mouse drag from a separate gameplay window deposits directly into the live store.
    drag("AMP_SitButton", "##HB_Button3-first");
    CHECK_FALSE(s.host.cursor_button);
    CHECK(store.at(0, 0, 2).type == game::HotButtonType::MenuButton);
    CHECK(store.at(0, 0, 2).slot == static_cast<int>(game::MenuButton::Sit));
    check_lua("assert(not dofile('lib/hotbar_manager_actions.lua').dirty())");

    // Test clicking with an already attached cursor action, including stock replacement of a filled entry.
    check_lua("assert(hs.UI.cursor.PickUp('ActionsWindow', 'AMP_WhoButton'))");
    click("##HB_Button3-first");
    CHECK(store.at(0, 0, 2).type == game::HotButtonType::MenuButton);
    CHECK(store.at(0, 0, 2).slot == static_cast<int>(game::MenuButton::Who));
    REQUIRE(s.host.cursor_button);
    CHECK(s.host.cursor_button->slot == static_cast<int>(game::MenuButton::Sit));
    check_lua("hs.UI.cursor.ClearButton()");

    drag("##HB_Button1-first", "##HB_Button2-second");
    check_lua(R"lua(
        local A = dofile('lib/hotbar_manager_actions.lua')
        local bar, page, slot = A.source(2, 1, 2)
        assert(A.dirty() and bar == 1 and page == 1 and slot == 1)
    )lua");
    CHECK(store.at(0, 0, 0).label == "Source");
    CHECK(store.at(1, 0, 1).label == "Destination");
    CHECK(activations == 0);

    // Unwind an independent pair while the main swap stays pending. These slots can accept stock drops again.
    drag("##HB_Button3-first", "##HB_Button4-first");
    drag("##HB_Button4-first", "##HB_Button3-first");
    check_lua(R"lua(
        local A = dofile('lib/hotbar_manager_actions.lua')
        assert(A.dirty() and A.source(1, 1, 3) == nil and A.source(1, 1, 4) == nil)
    )lua");
    drag("AMP_SitButton", "##HB_Button2-second");
    REQUIRE(s.host.cursor_button);
    CHECK(store.at(1, 0, 1).label == "Destination");
    click("##HB_Button4-first");
    CHECK_FALSE(s.host.cursor_button);
    CHECK(store.at(0, 0, 3).slot == static_cast<int>(game::MenuButton::Sit));
    drag("##HB_Button4-first", "##HB_Button3-first");
    check_lua("assert(dofile('lib/hotbar_manager_actions.lua').validate())");
    click("Revert");
    check_lua("assert(not dofile('lib/hotbar_manager_actions.lua').dirty())");
    CHECK(store.at(0, 0, 3).slot == static_cast<int>(game::MenuButton::Sit));
    drag("##HB_Button1-first", "##HB_Button2-second");
    click("Apply changes");
    check_lua("assert(not dofile('lib/hotbar_manager_actions.lua').dirty())");
    CHECK(store.at(0, 0, 0).label == "Destination");
    CHECK(store.at(1, 0, 1).label == "Source");
    CHECK(actions.keymap().binding(first_slot, 0) == original_key);
    IniFile saved;
    REQUIRE(saved.load(hotbuttons));
    game::HotButtonStore reopened;
    reopened.load(saved);
    CHECK(reopened.at(1, 0, 1).label == "Source");
    CHECK(reopened.at(0, 0, 2).type == game::HotButtonType::MenuButton);
    CHECK(reopened.at(0, 0, 2).slot == static_cast<int>(game::MenuButton::Who));
    CHECK(reopened.at(0, 0, 3).type == game::HotButtonType::MenuButton);
    CHECK(reopened.at(0, 0, 3).slot == static_cast<int>(game::MenuButton::Sit));
    CHECK(activations == 0);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

// The modern windows whose per-frame reading was cut down (the reads kept to what changed, the tables made once)
// draw without script errors when shown.
TEST_CASE("UI packs (modern): the inventory, loot, trade, raid, guild, merchant, map and their kin draw") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_data_windows_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    // a small atlas for the map's World view
    fs::create_directories(dir / "game" / "Atlas" / "Default");
    std::ofstream(dir / "game" / "Atlas" / "Default" / "Default.xml")
        << "<Label Text = \"Antonica\" X = 5 Y = 6/><Link ClickAction = 1 FileToOpen = \"Q.xml\" ToolTip = \"Q\">"
           "<Rect X = 0 Y = 0 CX = 50 CY = 50/></Link><Link ClickAction = 2 FileToOpen = \"qeynos2\" ToolTip = \"North Qeynos\">"
           "<Rect X = 60 Y = 0 CX = 50 CY = 50/></Link>";
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        lua_State* L = s.lua.state();
        s.frames(2);
        for (const char* screen : {"InventoryWindow", "LootWnd", "TradeWnd", "RaidWindow", "GuildManagementWnd",
                                   "MerchantWnd", "MapViewWnd", "AuraWindow", "PotionBeltWnd", "Pack1",
                                   "MarketplaceWnd", "PointMerchantWnd", "MMTW_MerchantWnd", "MMGW_ManageWnd",
                                   "MIW_InfoWnd", "SpellDisplayWindow"}) {
            INFO(screen);
            REQUIRE(luaL_dostring(L, (std::string("hs.ShowWindow('") + screen + "', true)").c_str()) == LUA_OK);
            s.frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            REQUIRE(luaL_dostring(L, (std::string("hs.ShowWindow('") + screen + "', false)").c_str()) == LUA_OK);
        }
        // the map's World view (the atlas and the zone finder, lib/atlas.lua) over the small atlas above, then a search
        // and a route followed (the banner over the Zone view)
        // (a window's stored title changes only in some cases, so the World view is told by the zone finder's list)
        auto finder_drawn = [] {
            for (ImGuiWindow* win : GImGui->Windows)
                if (std::string_view(win->Name).find("##zonelist") != std::string_view::npos && win->Active) return true;
            return false;
        };
        REQUIRE(luaL_dostring(L, "ui.SetSetting('map.view', 'world') hs.ShowWindow('MapViewWnd', true)") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK(finder_drawn());
        REQUIRE(luaL_dostring(L, "hs.ShowWindow('MapViewWnd', false)") == LUA_OK);
        s.frames(1);
        REQUIRE(luaL_dostring(L, "ui.SetSetting('atlas.route', 'qeytoqrg') ui.SetSetting('map.view', 'zone')"
                                 " hs.ShowWindow('MapViewWnd', true)") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK_FALSE(finder_drawn()); // the Zone view
        REQUIRE(luaL_dostring(L, "hs.ShowWindow('MapViewWnd', false) ui.SetSetting('atlas.route', '') ui.SetSetting('map.view', '')") == LUA_OK);
        s.frames(1);
        // the dialogs a test setting draws though the game has not opened them (their opts.shown, set each frame)
        REQUIRE(luaL_dostring(L, "ui.SetSetting('test.draw.MarketplaceWnd', '1') ui.SetSetting('test.draw.ZonePathWnd', '1')"
                                 " ui.SetSetting('test.draw.PointMerchantWnd', '1')") == LUA_OK);
        s.frames(2);
        CHECK(ImGui::FindWindowByName("Zone Path###modern.ZonePathWnd") != nullptr);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, "ui.SetSetting('test.draw.MarketplaceWnd', '') ui.SetSetting('test.draw.ZonePathWnd', '')"
                                 " ui.SetSetting('test.draw.PointMerchantWnd', '')") == LUA_OK);
        s.frames(2);
        ImGuiWindow* zp = ImGui::FindWindowByName("Zone Path###modern.ZonePathWnd");
        CHECK((zp == nullptr || !zp->WasActive));
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs: both guild banner pages draw the catalog and appearance editor") {
    const auto ui_source = fs::path(__FILE__).parent_path().parent_path() / "ui";
    for (const std::string pack : {"modern", "gamepad"}) {
        INFO(pack);
        hailstone::test::ScratchDir scratch("ui_pack_guild_banners");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(ui_source / pack, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            s.frames(2);
            lua_State* L = s.lua.state();
            REQUIRE(luaL_dostring(L, R"lua(
                local g = 'GuildManagementWnd'
                local shown, text, info, row = hs.ChildShown, hs.WindowText, hs.ListInfo, hs.ListRow
                fixture = { editing = false, lists = 0, layers = 0 }
                hs.ChildShown = function(win, child, ...)
                    if win == g and child == 'SaveBannerSettings' then return fixture.editing end
                    return shown(win, child, ...)
                end
                hs.WindowText = function(win, child, ...)
                    if win == g then
                        if child == 'GuildName' then return 'Fixture guild' end
                        if child == 'BannerDescription' then return 'Fixture description' end
                        if child == 'BannerBackgroundPattern' or child == 'BannerEmblemPattern' then
                            fixture.layers = fixture.layers + 1
                            return '1'
                        end
                    end
                    return text(win, child, ...)
                end
                hs.ListInfo = function(win, child, ...)
                    if win == g and child == 'BannerKitList' then
                        fixture.lists = fixture.lists + 1
                        return 1, 2, 0, {'', 'Banner'}, {0, 400}, false
                    end
                    return info(win, child, ...)
                end
                hs.ListRow = function(win, child, ...)
                    if win == g and child == 'BannerKitList' then return {'', 'Fixture kit'}, 1, 1, 1 end
                    return row(win, child, ...)
                end
                hs.SetTabPage(g, 'Subwindows', 4)
                hs.ShowWindow(g, true)
            )lua") == LUA_OK);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            REQUIRE(luaL_dostring(L, "assert(fixture.lists > 0); fixture.editing = true") == LUA_OK);
            s.frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            CHECK(luaL_dostring(L, "assert(fixture.layers > 0)") == LUA_OK);
        }
        ImGui::DestroyContext(ctx);
    }
}

// The raid window's members move between groups for the raid leader: a member dragged onto another group's card
// in an unlocked raid locks it first (the game moves members only in a locked raid, CRaidWnd::UpdateButtons) and is
// moved once the lock comes back; in a locked raid at once; a full group is refused. Each is the stock window's row
// click and group button, so what goes out is CRaid_SendMoveGroup's OP_RaidInvite {6, leader, member, group}.
TEST_CASE("UI packs (modern): the raid leader drags a member onto another group") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_raid_move_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        hailstone::test::Rig rig;
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        s.host.conn = &conn;
        const std::string me = conn.character_name();
        auto raid = [&](std::uint32_t action, const std::string& player, std::uint32_t group = 0) {
            net::RaidUpdate u;
            u.general.action = action;
            u.general.player_name = player;
            u.general.leader_name = me;
            u.general.parameter = group;
            u.class_ = 1;
            u.level = 50;
            conn.receive_zone_packet_for_test(net::encode_raid_update(u));
        };
        raid(net::kRaidCreate, me);
        raid(net::kRaidAddMember, me, 0);
        raid(net::kRaidAddMember, "Alpha", 0);
        raid(net::kRaidAddMember, "Bravo", 1);
        for (int i = 1; i <= 6; ++i) raid(net::kRaidAddMember, "Full" + std::to_string(i), 3); // group 4 is full
        REQUIRE(conn.raid().members.size() == 9);
        REQUIRE(conn.raid().leader == me);
        // OP_RaidInvite's raid commands so far: {action, the member (leader_name), parameter}
        auto commands = [&] {
            std::vector<std::tuple<std::uint32_t, std::string, std::uint32_t>> v;
            for (const auto& p : rig.server.zone_log) {
                if (p.opcode != net::to_wire(net::Op::RaidInvite)) continue;
                ByteReader r(p.data);
                std::uint32_t action = r.le<std::uint32_t>();
                r.fixed_string(64);
                r.skip(4);
                std::string member = r.fixed_string(64);
                v.emplace_back(action, member, r.le<std::uint32_t>());
            }
            return v;
        };
        auto count = [&](std::uint32_t action, const std::string& member, std::uint32_t parameter) {
            int n = 0;
            for (const auto& [a, m, p] : commands()) n += a == action && m == member && p == parameter;
            return n;
        };

        lua_State* L = s.lua.state();
        auto run = [&](const char* code) {
            INFO(code);
            REQUIRE(luaL_dostring(L, code) == LUA_OK);
        };
        // every text drawn, with where (T.Text ends in ui.DrawText(x, y, r, g, b, a, text))
        run(R"lua(
            drawn = {}
            local DrawText = ui.DrawText
            ui.DrawText = function(...)
              local x, y, text = select(1, ...), select(2, ...), select(7, ...)
              if type(text) == "string" then drawn[text] = { x, y } end
              return DrawText(...)
            end
            ui.SetSetting('hud.size.RaidWindow', '1200,640')
            ui.SetSetting('test.pos.RaidWindow', '20,20')
            hs.ShowWindow('RaidWindow', true)
        )lua");
        s.frames(4);
        REQUIRE(ImGui::FindWindowByName("UI errors") == nullptr);
        auto at = [&](const char* text) -> ImVec2 {
            lua_getglobal(L, "drawn");
            lua_getfield(L, -1, text);
            ImVec2 p(-1, -1);
            if (lua_istable(L, -1)) {
                lua_rawgeti(L, -1, 1);
                lua_rawgeti(L, -2, 2);
                p = ImVec2(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
                lua_pop(L, 2);
            }
            lua_settop(L, 0);
            return p;
        };
        ImGuiIO& io = ImGui::GetIO();
        auto drag = [&](ImVec2 from, ImVec2 to) {
            io.AddMousePosEvent(from.x, from.y);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            for (int i = 1; i <= 10; ++i) {
                io.AddMousePosEvent(from.x + (to.x - from.x) * static_cast<float>(i) / 10,
                                    from.y + (to.y - from.y) * static_cast<float>(i) / 10);
                s.frames(1);
            }
            io.AddMouseButtonEvent(0, false);
            s.frames(1);
            io.AddMousePosEvent(-1000, -1000);
            s.frames(2);
        };
        auto name = [&](const char* text) {
            ImVec2 p = at(text);
            REQUIRE(p.x >= 0);
            return ImVec2(p.x + 4, p.y + 4);
        };
        // (a point inside group g's card: under its header)
        auto card = [&](const char* header) {
            ImVec2 p = at(header);
            REQUIRE(p.x >= 0);
            return ImVec2(p.x + 20, p.y + 40);
        };

        // /raidwin (/raidwindow's prefix) asks the app for the raid window, which toggles it as the raid key does
        conn.send_command("/raidwin");
        CHECK(conn.take_window_toggle() == std::optional<std::string>("raid"));

        // unlocked: the drop locks the raid; nothing moves until the lock comes back
        CHECK(at("The game moves players only while the raid is locked. Dragging a player locks it for you.").x >= 0);
        drag(name("Alpha"), card("Group 3"));
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(rig.until([&] { return count(net::kRaidCmdLock, me, 0) == 1; }));
        CHECK(count(net::kRaidMoveGroup, "Alpha", 2) == 0);
        raid(net::kRaidLock, me);
        s.frames(2);
        REQUIRE(rig.until([&] { return count(net::kRaidMoveGroup, "Alpha", 2) == 1; }));
        CHECK(conn.raid().target == "Alpha");
        // EQEmu's answer (Raid::SendRaidMoveAll): the member removed and added again in its new group
        raid(net::kRaidRemoveMember, "Alpha");
        raid(net::kRaidAddMember, "Alpha", 2);
        s.frames(3);

        // locked: a drop moves at once, out of the groups too (parameter -1)
        drag(name("Bravo"), card("Group 5"));
        REQUIRE(rig.until([&] { return count(net::kRaidMoveGroup, "Bravo", 4) == 1; }));
        drag(name("Alpha"), card("Not in a group"));
        REQUIRE(rig.until([&] { return count(net::kRaidMoveGroup, "Alpha", 0xffffffffu) == 1; }));
        // a full group takes no one
        drag(name("Bravo"), card("Group 4"));
        rig.run_for(std::chrono::milliseconds(100));
        CHECK(count(net::kRaidMoveGroup, "Bravo", 3) == 0);
        CHECK(count(net::kRaidCmdLock, me, 0) == 1); // (locked once only)
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs: raid member context menus and leadership hotkeys are reachable through drawn controls") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        const bool modern = std::string_view(pack) == "modern";
        fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        hailstone::test::ScratchDir scratch("ui_pack_raid_leadership_test");
        fs::path dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(src, dir / pack, fs::copy_options::recursive);
        std::ofstream(dir / "UI_Test_Server.ini") << "[Tips]\nShowTips=0\nShowTOTD=0\n";
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            Config gamepad_config;
            app::Gamepad gamepad(gamepad_config, {});
            s.host.gamepad = &gamepad;
            auto hot_buttons = std::make_unique<game::HotButtonStore>();
            s.host.hot_buttons = hot_buttons.get();
            s.host.set_hot_button = [&](int bar, int button, const game::HotButton& value) {
                hot_buttons->current(bar, button) = value;
            };
            hailstone::test::Rig rig;
            REQUIRE(rig.to_zone());
            auto& conn = rig.conn;
            s.host.conn = &conn;
            const std::string me = conn.character_name();
            net::RaidUpdate raid;
            raid.general.action = net::kRaidAddMember;
            raid.general.leader_name = me;
            raid.class_ = 1;
            raid.level = 60;
            for (int i = 0; i < 18; ++i) {
                raid.general.player_name = i ? "Member" + std::to_string(i) : me;
                raid.general.parameter = static_cast<std::uint32_t>(i / 6);
                conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
            }
            conn.set_raid_target("Member1");
            lua_State* L = s.lua.state();
            auto run = [&](const std::string& code) {
                INFO(code);
                REQUIRE(luaL_dostring(L, code.c_str()) == LUA_OK);
            };
            // Record the real controls' rectangles; clicks below are mouse input, never direct ClickChild calls.
            run(R"lua(
                controls, memberPoints = {}, {}
                local button, invisible, menuItem, drawText = ui.Button, ui.InvisibleButton, ui.MenuItem, ui.DrawText
                local function record(id)
                  controls[id] = { ui.GetItemRect() }
                end
                ui.Button = function(id, ...)
                  local clicked = button(id, ...)
                  record(id)
                  return clicked
                end
                ui.InvisibleButton = function(id, ...)
                  local clicked = invisible(id, ...)
                  record(id)
                  return clicked
                end
                ui.MenuItem = function(label, ...)
                  local clicked = menuItem(label, ...)
                  controls['menu.' .. label] = { ui.GetItemRect() }
                  return clicked
                end
                ui.DrawText = function(...)
                  local x, y, text = select(1, ...), select(2, ...), select(7, ...)
                  if text == 'Member2' then memberPoints[text] = {x + 3, y + 3} end
                  if text == 'Main Assist' or text == 'Mark NPC' then
                    controls['menu.' .. text] = { ui.GetItemRect() }
                  end
                  return drawText(...)
                end
                ui.SetSetting('hud.size.RaidWindow', '1000,700')
                ui.SetSetting('test.pos.RaidWindow', '20,20')
                hs.ShowWindow('RaidWindow', true)
            )lua");
            s.frames(4);
            // The gamepad pack's initial help tip covers the action column; dismiss unrelated onboarding first.
            run("hs.ShowWindow('TipWindow', false)");
            s.frames(2);
            auto rectangle = [&](const std::string& id) {
                lua_getglobal(L, "controls");
                lua_getfield(L, -1, id.c_str());
                REQUIRE(lua_istable(L, -1));
                ImVec4 r;
                float* fields[] = {&r.x, &r.y, &r.z, &r.w};
                for (int i = 0; i < 4; ++i) {
                    lua_rawgeti(L, -1, i + 1);
                    *fields[i] = static_cast<float>(lua_tonumber(L, -1));
                    lua_pop(L, 1);
                }
                lua_settop(L, 0);
                return r;
            };
            auto mouse_click = [&](ImVec2 at, int button) {
                auto& io = ImGui::GetIO();
                io.AddMousePosEvent(at.x, at.y);
                s.frames(1);
                io.AddMouseButtonEvent(button, true);
                s.frames(1);
                io.AddMouseButtonEvent(button, false);
                s.frames(2);
                CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            };
            auto click = [&](const std::string& id) {
                const ImVec4 r = rectangle(id);
                mouse_click(ImVec2((r.x + r.z) / 2, (r.y + r.w) / 2), ImGuiMouseButton_Left);
            };
            auto member_menu = [&] {
                lua_getglobal(L, "memberPoints");
                lua_getfield(L, -1, "Member2");
                REQUIRE(lua_istable(L, -1));
                lua_rawgeti(L, -1, 1);
                const float x = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
                lua_rawgeti(L, -1, 2);
                const float y = static_cast<float>(lua_tonumber(L, -1));
                lua_settop(L, 0);
                mouse_click(ImVec2(x, y), ImGuiMouseButton_Right);
                REQUIRE(s.host.menus.size() == 1);
                REQUIRE_FALSE(s.host.menus[0].rows.empty());
                CHECK(s.host.menus[0].rows.front().text == "Member2");
            };
            const std::array<const char*, 3> control_ids = modern ? std::array<const char*, 3>{
                     "Invite Expedition##RAID_InviteExpedButton", "Invite Task##RAID_InviteTaskButton",
                     "Member actions##RAID_MemberActionsButton"}
                                        : std::array<const char*, 3>{"##top6", "##top7", "##memberactions"};
            for (const char* id : control_ids)
                CHECK(rectangle(id).z > 0);
            run(modern ? "assert(controls['Main Assist##RAID_MainAssistButton'] == nil)"
                       : "assert(controls['##assist'] == nil)");
            auto delegates = [&] {
                std::vector<net::DelegateAbility> result;
                for (const auto& p : rig.server.zone_log)
                    if (p.opcode == net::to_wire(net::Op::RaidDelegateAbility))
                        if (auto d = net::decode_delegate_ability(p)) result.push_back(*d);
                return result;
            };
            // A different member was selected first: opening the menu must use the row under the right click.
            member_menu();
            const auto disabled_assist = std::find_if(s.host.menus[0].rows.begin(), s.host.menus[0].rows.end(),
                                                     [](const auto& row) { return row.text == "Main Assist"; });
            REQUIRE(disabled_assist != s.host.menus[0].rows.end());
            CHECK_FALSE(disabled_assist->enabled);
            CHECK(delegates().empty());
            s.host.menus.clear();
            s.frames(2);
            raid = {};
            raid.general.action = net::kRaidSetLeader;
            raid.general.player_name = raid.general.leader_name = me;
            raid.leadership[16] = 3;
            raid.leadership[0x13] = raid.leadership[0x14] = raid.leadership[0x1c] = 1;
            conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
            s.frames(2);
            CHECK(conn.leadership_ability_active(0x13, 1));
            CHECK(conn.raid().leader == me);
            conn.set_raid_target("Member1");
            member_menu();
            REQUIRE(std::any_of(s.host.menus[0].rows.begin(), s.host.menus[0].rows.end(), [](const auto& row) {
                return row.text == "Main Assist" && row.enabled;
            }));
            click("menu.Main Assist");
            REQUIRE(rig.until([&] { return delegates().size() == 1; }));
            CHECK(delegates()[0].ability == 3);
            CHECK(delegates()[0].name == "Member2");
            member_menu();
            click("menu.Mark NPC");
            REQUIRE(rig.until([&] { return delegates().size() == 2; }));
            CHECK(delegates()[1].ability == 4);
            CHECK(delegates()[1].name == "Member2");
            click(modern ? "Member actions##RAID_MemberActionsButton" : "##memberactions");
            REQUIRE(s.host.menus.size() == 1);
            CHECK(s.host.menus[0].rows.front().text == "Member2");
            s.host.menus.clear();
            s.frames(2);

            // Disabling context menus restores direct member controls in each shipped pack.
            conn.set_client_option_for_session(game::ClientOption::ContextMenus, 0);
            run("controls = {}");
            s.frames(3);
            run(modern ? "assert(controls['Member actions##RAID_MemberActionsButton'] == nil)"
                       : "assert(controls['##memberactions'] == nil)");
            click(modern ? "Main Assist##RAID_MainAssistButton" : "##assist");
            REQUIRE(rig.until([&] { return delegates().size() == 3; }));
            CHECK(delegates()[2].ability == 3);
            CHECK(delegates()[2].name == "Member2");
            click(modern ? "Mark NPC##RAID_MarkNPCButton" : "##marker");
            REQUIRE(rig.until([&] { return delegates().size() == 4; }));
            CHECK(delegates()[3].ability == 4);
            CHECK(delegates()[3].name == "Member2");
            raid = {};
            raid.general.action = net::kRaidSetLootType;
            raid.general.parameter = 3;
            conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
            if (!modern) {
                const ImVec4 r = rectangle("##assist");
                auto& io = ImGui::GetIO();
                io.AddMousePosEvent((r.x + r.z) / 2, (r.y + r.w) / 2);
                s.frames(1);
                io.AddMouseWheelEvent(0, -8);
                s.frames(3);
            }
            click(modern ? "Add Looter##RAID_AddLooterButton" : "##addlooter");
            const auto add_looter = net::encode(net::RaidGeneral{net::kRaidCmdAddLooter, me, "Member2"});
            REQUIRE(rig.until([&] {
                return std::any_of(rig.server.zone_log.begin(), rig.server.zone_log.end(), [&](const auto& packet) {
                    return packet.opcode == add_looter.opcode && packet.data == add_looter.data;
                });
            }));
            conn.set_client_option_for_session(game::ClientOption::ContextMenus, 1);

            run("hs.ShowWindow('RaidWindow', false) hs.ShowWindow('LeadershipWindow', true)"
                " hs.ListInfo('LeadershipWindow', 'LEList2') hs.ListClick('LeadershipWindow', 'LEList2', 0, 'left')");
            s.frames(20); // let the gamepad window's focus-settling interval finish before pressing its actions
            {
                // Purchase is offered with any point, below the RoF2 cost too: the server's costs decide.
                net::LeadershipExp points;
                points.raid_points = 1;
                conn.receive_zone_packet_for_test(net::encode(points));
                run("assert(hs.ChildState('LeadershipWindow', 'LEW_PurchaseButton') == true)");
                points.raid_points = 0;
                conn.receive_zone_packet_for_test(net::encode(points));
                run("assert(hs.ChildState('LeadershipWindow', 'LEW_PurchaseButton') == false)");
            }
            for (int n = 1; n <= 3; ++n) {
                CAPTURE(n);
                const std::string id = modern ? "Create Hotkey " + std::to_string(n) + "##LEW_HotkeyButton" + std::to_string(n)
                                             : "##LeadershipWindowLEW_HotkeyButton" + std::to_string(n);
                run("assert(hs.ChildState('LeadershipWindow', 'LEW_HotkeyButton" + std::to_string(n) + "'))");
                click(id);
                REQUIRE(s.host.cursor_button);
                CHECK(s.host.cursor_button->type == game::HotButtonType::Leadership);
                CHECK(s.host.cursor_button->slot == 16 * 8 + n);
                if (modern) {
                    s.host.cursor_button.reset();
                } else {
                    run("assert(GPSTATE.assign and GPSTATE.assign.from == 'Leadership')");
                    s.frames(20);
                    click("##slot"); // the final cross-hotbar slot drawn by the assignment picker
                    CHECK_FALSE(s.host.cursor_button);
                    run("assert(not GPSTATE.assign)");
                    CHECK(hot_buttons->current(0, 7).type == game::HotButtonType::Leadership);
                    CHECK(hot_buttons->current(0, 7).slot == 16 * 8 + n);
                    s.frames(20);
                }
            }
            // A passive selection disables all three creation controls instead of making inert hot buttons.
            run("hs.ListInfo('LeadershipWindow', 'LEList2') hs.ListClick('LeadershipWindow', 'LEList2', 1, 'left')");
            s.frames(2);
            click(modern ? "Create Hotkey 1##LEW_HotkeyButton1" : "##LeadershipWindowLEW_HotkeyButton1");
            CHECK_FALSE(s.host.cursor_button);
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: leadership names follow received ranks, purchases and training eligibility") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        const bool modern = std::string_view(pack) == "modern";
        test::ScratchDir scratch("ui_pack_leadership_colors");
        const fs::path dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack,
                 fs::copy_options::recursive);
        std::ofstream(dir / "UI_Test_Server.ini") << "[Tips]\nShowTips=0\nShowTOTD=0\n";
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, pack);
            Config config;
            app::Gamepad gamepad(config, {});
            platform::GamepadState pad;
            pad.connected = true;
            gamepad.set_state(&pad);
            gamepad.set_mode(app::PadMode::Menu);
            s.host.gamepad = &gamepad;
            test::Rig rig;
            REQUIRE(rig.to_zone());
            auto& conn = rig.conn;
            s.host.conn = &conn;
            const std::string me = conn.character_name();
            auto owned = [&](std::uint32_t ability, std::uint32_t rank) {
                ByteWriter w;
                w.le(ability);
                w.le(rank);
                w.le<std::uint32_t>(0);
                conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::UpdateLeadershipAA), w.take()));
            };
            for (const std::uint32_t ability : {0u, 1u, 16u, 17u}) owned(ability, 1);
            owned(0, 3);
            auto group = [&](int count, const std::string& leader) {
                net::GroupUpdateB u;
                u.leader = leader;
                for (int i = 0; i < count; ++i) {
                    net::GroupUpdateMember member;
                    member.slot = static_cast<std::uint32_t>(i);
                    member.name = i ? "Friend" + std::to_string(i) : me;
                    u.members.push_back(member);
                }
                conn.receive_zone_packet_for_test(net::encode(u));
            };
            net::GroupLeadershipUpdate active_group;
            active_group.ranks[0] = active_group.ranks[1] = active_group.ranks[8] = 1;
            group(2, "Friend1");
            conn.receive_zone_packet_for_test(net::encode(active_group));
            auto* L = s.lua.state();
            auto run = [&](const std::string& code) {
                const int rc = luaL_dostring(L, code.c_str());
                INFO(code);
                INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
                REQUIRE(rc == LUA_OK);
                lua_settop(L, 0);
            };
            run(R"lua(
                leadershipDrawn = {}
                local draw = ui.DrawText
                ui.DrawText = function(x, y, r, g, b, a, text, ...)
                    if type(text) == 'string' then leadershipDrawn[text] = {r, g, b} end
                    return draw(x, y, r, g, b, a, text, ...)
                end
                function checkLeadershipColor(list, name, r, g, b, rendered)
                    local count = hs.ListInfo('LeadershipWindow', list)
                    local found
                    for i = 0, count - 1 do
                        local row, cr, cg, cb = hs.ListRow('LeadershipWindow', list, i)
                        if row[1] == name then found = {cr, cg, cb} break end
                    end
                    assert(found, 'Missing leadership row: ' .. name)
                    local function check(c)
                        assert(math.abs(c[1] - r) < 0.001 and math.abs(c[2] - g) < 0.001
                            and math.abs(c[3] - b) < 0.001, 'Unexpected leadership color: ' .. name)
                    end
                    check(found)
                    if rendered then
                        assert(leadershipDrawn[name], 'Leadership name was not drawn: ' .. name)
                        check(leadershipDrawn[name])
                    end
                end
                ui.SetSetting('hud.size.LeadershipWindow', '1000,700')
                ui.SetSetting('test.pos.LeadershipWindow', '20,20')
                hs.ShowWindow('LeadershipWindow', true)
            )lua");
            auto render = [&] {
                run("leadershipDrawn = {}");
                s.frames(3);
                REQUIRE(ImGui::FindWindowByName("UI errors") == nullptr);
            };
            auto gold = [&](const char* list, const char* name) {
                run(std::string("checkLeadershipColor('") + list + "', '" + name +
                    "', 214 / 255, 178 / 255, 40 / 255, true)");
            };
            auto green = [&](const char* list, const char* name) {
                run(std::string("checkLeadershipColor('") + list + "', '" + name + "', 0, 1, 0, true)");
            };
            render();
            CHECK_FALSE(conn.leadership_ability_active(1, 1));
            green("LEList1", "NPC Health");
            green("LEList1", "Mark NPC"); // leader rank 1 suffices even when the personal purchase is rank 3
            group(3, "Friend1");
            render();
            CHECK(conn.leadership_ability_active(1, 1));
            CHECK_FALSE(conn.leadership_ability_active(0, 1));
            green("LEList1", "NPC Health");
            green("LEList1", "Mark NPC"); // the window's color does not check the current member's role
            const auto profile = *conn.profile();
            auto without_god = profile;
            without_god.expansions &= ~0x40u;
            conn.set_profile_for_test(without_god);
            render();
            CHECK_FALSE(conn.leadership_ability_active(1, 1));
            green("LEList1", "NPC Health");
            conn.set_profile_for_test(profile);
            // The current leader's ranks take precedence even without a personal purchase.
            run("checkLeadershipColor('LEList1', 'Spell Awareness', 0, 1, 0, false)");
            conn.receive_zone_packet_for_test(net::encode(net::GroupLeadershipUpdate{}));
            render();
            gold("LEList1", "NPC Health");
            gold("LEList1", "Mark NPC");
            run("checkLeadershipColor('LEList1', 'Spell Awareness', 192 / 255, 192 / 255, 192 / 255, false)");
            owned(1, 0);
            render();
            run("checkLeadershipColor('LEList1', 'NPC Health', 192 / 255, 192 / 255, 192 / 255, true)");
            net::LeadershipExp points;
            points.group_points = 10;
            conn.receive_zone_packet_for_test(net::encode(points));
            render();
            run("checkLeadershipColor('LEList1', 'NPC Health', 1, 1, 1, true)");
            run("checkLeadershipColor('LEList1', 'Delegate Mark NPC', 1, 1, 1, true)");
            owned(0, 0);
            conn.receive_zone_packet_for_test(net::encode(points));
            render();
            run("checkLeadershipColor('LEList1', 'Delegate Mark NPC', 192 / 255, 192 / 255, 192 / 255, true)");
            owned(0, 0xffffffffu);
            conn.receive_zone_packet_for_test(net::encode(points));
            render();
            run("checkLeadershipColor('LEList1', 'Mark NPC', 192 / 255, 192 / 255, 192 / 255, true)");
            run("checkLeadershipColor('LEList1', 'Delegate Mark NPC', 192 / 255, 192 / 255, 192 / 255, true)");
            owned(1, 1);
            render();
            gold("LEList1", "NPC Health");
            conn.receive_zone_packet_for_test(net::encode(active_group));
            group(2, "Friend1");
            render();
            CHECK_FALSE(conn.leadership_ability_active(1, 1));
            green("LEList1", "NPC Health");
            conn.receive_zone_packet_for_test(net::encode_group_generic(net::Op::GroupDisbandYou, {me, me}));
            render();
            gold("LEList1", "NPC Health");

            net::RaidUpdate raid;
            raid.general.action = net::kRaidAddMember;
            raid.general.leader_name = "Raider1";
            for (int i = 0; i < 17; ++i) {
                raid.general.player_name = i ? "Raider" + std::to_string(i) : me;
                conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
            }
            raid = {};
            raid.general.action = net::kRaidSetLeader;
            raid.general.leader_name = "Raider1";
            raid.leadership[16] = raid.leadership[17] = 1;
            conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
            if (modern) {
                std::optional<ImVec2> at;
                ImGuiContext& g = *ImGui::GetCurrentContext();
                for (int i = 0; i < g.TabBars.GetMapSize() && !at; ++i)
                    if (ImGuiTabBar* bar = g.TabBars.TryGetMapData(i))
                        for (ImGuiTabItem& tab : bar->Tabs)
                            if (std::string_view(ImGui::TabBarGetTabName(bar, &tab)) == "Raid abilities")
                                at = ImVec2(bar->BarRect.Min.x + tab.Offset + tab.Width / 2,
                                            (bar->BarRect.Min.y + bar->BarRect.Max.y) / 2);
                REQUIRE(at);
                auto& io = ImGui::GetIO();
                io.AddMousePosEvent(at->x, at->y);
                s.frames(1);
                io.AddMouseButtonEvent(0, true);
                s.frames(1);
                io.AddMouseButtonEvent(0, false);
            } else {
                run("ui.SetWindowFocus('Leadership')");
                pad.pressed[static_cast<std::size_t>(platform::PadButton::RB)] = true;
                s.frames(1);
                pad.pressed.fill(false);
            }
            render();
            CHECK_FALSE(conn.leadership_ability_active(17, 1));
            green("LEList2", "NPC Health");
            green("LEList2", "Mark NPC");
            raid = {};
            raid.general.action = net::kRaidAddMember;
            raid.general.player_name = "Raider17";
            conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
            render();
            CHECK(conn.leadership_ability_active(17, 1));
            CHECK_FALSE(conn.leadership_ability_active(16, 1));
            green("LEList2", "NPC Health");
            green("LEList2", "Mark NPC");
            raid.general.action = net::kRaidRemoveMember;
            conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
            render();
            CHECK_FALSE(conn.leadership_ability_active(17, 1));
            green("LEList2", "NPC Health");
            raid.general.action = net::kRaidDisband;
            conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
            render();
            gold("LEList2", "NPC Health");
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs (modern): the Options window offers textures and upscalers under Advanced rendering") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_textures_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        std::set<std::string> asked;
        const std::map<std::string_view, int> high{
            {"shadows", 2}, {"msaa", 2}, {"ao", 1}, {"distance_blur", 1}, {"view_distance", 6}};
        const std::map<std::string_view, int> low{
            {"shadows", 0}, {"msaa", 0}, {"ao", 0}, {"distance_blur", 0}, {"view_distance", 2}};
        auto settings = high;
        s.host.find_option = [&](std::string_view o) -> std::optional<int> {
            asked.insert(std::string(o));
            if (auto value = settings.find(o); value != settings.end()) return value->second;
            if (o == "texture_pack") return 2;
            if (o == "texture_studio") return 1;
            if (o == "upscaler") return 4; // the first upscaler add-on (render/temporal.h kFirstProviderChoice)
            // The client's (app/graphics_apply.h): with the safe settings after lost devices, another sample count
            // waits for a restart rather than Apply.
            if (o == "apply_graphics") return settings.at("msaa") != high.at("msaa") ? 2 : 0;
            return std::nullopt;
        };
        s.host.set_option = [&](std::string_view name, int value) {
            if (auto existing = settings.find(name); existing != settings.end()) existing->second = value;
        };
        std::set<std::string> listed;
        s.host.option_choices = [&listed](std::string_view o) {
            listed.insert(std::string(o));
            if (o == "upscaler_providers") return std::vector<std::string>{"Intel XeSS"};
            return o == "texture_pack" ? std::vector<std::string>{"Off", "default", "hd"} : std::vector<std::string>{};
        };
        lua_State* L = s.lua.state();
        REQUIRE(s.lua.set_setting("options.section", "Graphics")); // a saved page from the old Modern window
        REQUIRE(luaL_dostring(L, R"lua(
            points = {}
            local header, button, text = ui.CollapsingHeader, ui.Button, ui.TextDisabled
            local function record(label)
                local x0, y0, x1, y1 = ui.GetItemRect()
                points[label] = { (x0 + x1) / 2, (y0 + y1) / 2 }
            end
            ui.CollapsingHeader = function(label, ...)
                local expanded = header(label, ...)
                if label == "Advanced rendering" then record(label) end
                return expanded
            end
            ui.Button = function(label, ...)
                local clicked = button(label, ...)
                if label == "Low" or label == "Undo Preset" then record(label) end
                return clicked
            end
            ui.TextDisabled = function(label, ...)
                if label == "Restart to apply graphics changes" then restart = true end
                if label == "Changes save automatically" then restart = false end
                return text(label, ...)
            end
            hs.ShowWindow("OptionsWindow", true)
        )lua") == LUA_OK);
        s.frames(3);
        CHECK_FALSE(listed.contains("texture_pack"));
        auto click = [&](const char* label) {
            lua_getglobal(L, "points");
            lua_getfield(L, -1, label);
            REQUIRE_MESSAGE(lua_istable(L, -1), label);
            lua_rawgeti(L, -1, 1);
            lua_rawgeti(L, -2, 2);
            ImGuiIO& io = ImGui::GetIO();
            io.AddMousePosEvent(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
            lua_pop(L, 4);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            io.AddMouseButtonEvent(0, false);
            s.frames(3);
        };
        click("Low");
        CHECK(settings == low);
        REQUIRE(luaL_dostring(L, "assert(restart)") == LUA_OK);
        click("Undo Preset");
        CHECK(settings == high);
        REQUIRE(luaL_dostring(L, "assert(not restart)") == LUA_OK);
        click("Advanced rendering");
        CHECK(asked.contains("texture_pack"));
        CHECK(asked.contains("texture_studio")); // the Texture Studio button is offered
        // The Upscaler choices go on with the upscaler add-ons installed, one of them chosen.
        CHECK(asked.contains("upscaler"));
        CHECK(listed.contains("upscaler_providers"));
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): the Options window's Upscaler lists Fast where Vulkan can run it") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_fast_upscale_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        std::map<std::string, int, std::less<>> options{{"upscaler", 0}, {"fast_upscale", 1}, {"render_scale", 100},
                                                         {"sharpness", 10}};
        s.host.find_option = [&](std::string_view o) -> std::optional<int> {
            auto it = options.find(o);
            return it == options.end() ? std::nullopt : std::optional<int>(it->second);
        };
        s.host.set_option = [&](std::string_view o, int v) {
            if (auto it = options.find(o); it != options.end()) it->second = v;
        };
        s.host.option_choices = [](std::string_view o) {
            return o == "upscaler_providers" ? std::vector<std::string>{"XeSS"} : std::vector<std::string>{};
        };
        lua_State* L = s.lua.state();
        REQUIRE(s.lua.set_setting("options.section", "Graphics"));
        REQUIRE(luaL_dostring(L, R"lua(
            previews, selectables, labels, notes, texts, pick, fakeOpen = {}, {}, {}, {}, {}, nil, false
            local beginCombo, endCombo, selectable, wrapped, disabled = ui.BeginCombo, ui.EndCombo, ui.Selectable,
                ui.TextWrapped, ui.TextDisabled
            local upscalerOpen = false
            ui.BeginCombo = function(id, preview, ...)
                if id == "##upscaler" then
                    previews[#previews + 1] = preview
                    if fakeOpen then upscalerOpen = true return true end
                    return beginCombo(id, preview, ...)
                end
                return beginCombo(id, preview, ...)
            end
            ui.EndCombo = function(...)
                if upscalerOpen then upscalerOpen = false return end
                return endCombo(...)
            end
            ui.Selectable = function(label, ...)
                if upscalerOpen then
                    selectables[#selectables + 1] = label
                    if pick and label == pick then pick = nil return true end
                    return false
                end
                return selectable(label, ...)
            end
            ui.TextWrapped = function(label, ...) labels[#labels + 1] = label return wrapped(label, ...) end
            ui.TextDisabled = function(label, ...) notes[#notes + 1] = label return disabled(label, ...) end
            ui.Text = function(label) texts[#texts + 1] = label end
            ui.BeginTooltip = function() return true end
            ui.EndTooltip = function() end
            ui.PushTextWrapPos = function() end
            ui.PopTextWrapPos = function() end
            ui.IsItemHovered = function() return true end
            local header = ui.CollapsingHeader
            ui.CollapsingHeader = function(label, ...)
                if label == "Advanced rendering" then header(label, ...) return true end
                return header(label, ...)
            end
            hs.ShowWindow("OptionsWindow", true)
        )lua") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, "assert(previews[#previews] == 'Off', tostring(previews[#previews]))") == LUA_OK);
        // The tooltip has a paragraph for each choice, Fast between Off and AMD FSR 1.
        REQUIRE(luaL_dostring(L, R"lua(
            local fast, base = false, false
            for _, t in ipairs(texts) do
                if t:find("\n\nFast: Fastest but least pretty upscale. For very low end computers.\n\nAMD FSR 1: ", 1, true) then fast = true end
                if t:find("Off: Draws the 3D world at full size with no upscaling", 1, true) then base = true end
            end
            assert(fast and base)
        )lua") == LUA_OK);
        // Fast is second, between Off and AMD FSR 1; the add-on keeps its value 4.
        REQUIRE(luaL_dostring(L, "selectables, fakeOpen = {}, true") == LUA_OK);
        s.frames(1);
        REQUIRE(luaL_dostring(L, R"lua(
            assert(table.concat(selectables, "|") ==
                "Off##1|Fast##2|AMD FSR 1##3|Temporal (TAA)##4|AMD FSR 3.1##5|XeSS##6", table.concat(selectables, "|"))
        )lua") == LUA_OK);
        REQUIRE(luaL_dostring(L, "pick = 'Fast##2'") == LUA_OK);
        s.frames(1);
        CHECK(options["upscaler"] == -1);
        REQUIRE(luaL_dostring(L, "fakeOpen = false") == LUA_OK);
        s.frames(2);
        REQUIRE(luaL_dostring(L, "assert(previews[#previews] == 'Fast', tostring(previews[#previews]))") == LUA_OK);
        // Fast at 100%: no sharpening row; below 100%: one.
        REQUIRE(luaL_dostring(L, "labels = {}") == LUA_OK);
        s.frames(1);
        REQUIRE(luaL_dostring(L, R"lua(
            for _, l in ipairs(labels) do assert(l ~= "Upscale Sharpening") end
        )lua") == LUA_OK);
        options["render_scale"] = 50;
        REQUIRE(luaL_dostring(L, "labels = {}") == LUA_OK);
        s.frames(2);
        REQUIRE(luaL_dostring(L, R"lua(
            local yes = false
            for _, l in ipairs(labels) do if l == "Upscale Sharpening" then yes = true end end
            assert(yes)
        )lua") == LUA_OK);
        // Currently running: -1 names Fast; an unknown value is an add-on.
        options["upscaler"] = 1;
        options["active_upscaler"] = -1;
        REQUIRE(luaL_dostring(L, "notes = {}") == LUA_OK);
        s.frames(2);
        REQUIRE(luaL_dostring(L, R"lua(
            local yes = false
            for _, n in ipairs(notes) do if n == "Currently running Fast" then yes = true end end
            assert(yes)
        )lua") == LUA_OK);
        options["active_upscaler"] = 99;
        REQUIRE(luaL_dostring(L, "notes = {}") == LUA_OK);
        s.frames(2);
        REQUIRE(luaL_dostring(L, R"lua(
            local yes = false
            for _, n in ipairs(notes) do if n == "Currently running an add-on" then yes = true end end
            assert(yes)
        )lua") == LUA_OK);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): the Options window's Upscaler leaves Fast out where it cannot run") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_no_fast_upscale_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        std::map<std::string, int, std::less<>> options{{"upscaler", 0}, {"render_scale", 100}};
        s.host.find_option = [&](std::string_view o) -> std::optional<int> {
            auto it = options.find(o);
            return it == options.end() ? std::nullopt : std::optional<int>(it->second);
        };
        s.host.set_option = [&](std::string_view o, int v) {
            if (auto it = options.find(o); it != options.end()) it->second = v;
        };
        s.host.option_choices = [](std::string_view o) {
            return o == "upscaler_providers" ? std::vector<std::string>{"XeSS"} : std::vector<std::string>{};
        };
        lua_State* L = s.lua.state();
        REQUIRE(s.lua.set_setting("options.section", "Graphics"));
        REQUIRE(luaL_dostring(L, R"lua(
            previews, selectables, texts, pick, fakeOpen = {}, {}, {}, nil, false
            local beginCombo, endCombo, selectable = ui.BeginCombo, ui.EndCombo, ui.Selectable
            local upscalerOpen = false
            ui.BeginCombo = function(id, preview, ...)
                if id == "##upscaler" then
                    previews[#previews + 1] = preview
                    if fakeOpen then upscalerOpen = true return true end
                    return beginCombo(id, preview, ...)
                end
                return beginCombo(id, preview, ...)
            end
            ui.EndCombo = function(...)
                if upscalerOpen then upscalerOpen = false return end
                return endCombo(...)
            end
            ui.Selectable = function(label, ...)
                if upscalerOpen then
                    selectables[#selectables + 1] = label
                    if pick and label == pick then pick = nil return true end
                    return false
                end
                return selectable(label, ...)
            end
            ui.Text = function(label) texts[#texts + 1] = label end
            ui.BeginTooltip = function() return true end
            ui.EndTooltip = function() end
            ui.PushTextWrapPos = function() end
            ui.PopTextWrapPos = function() end
            ui.IsItemHovered = function() return true end
            local header = ui.CollapsingHeader
            ui.CollapsingHeader = function(label, ...)
                if label == "Advanced rendering" then header(label, ...) return true end
                return header(label, ...)
            end
            hs.ShowWindow("OptionsWindow", true)
        )lua") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, "selectables, fakeOpen = {}, true") == LUA_OK);
        s.frames(1);
        REQUIRE(luaL_dostring(L, R"lua(
            assert(table.concat(selectables, "|") ==
                "Off##1|AMD FSR 1##2|Temporal (TAA)##3|AMD FSR 3.1##4|XeSS##5", table.concat(selectables, "|"))
            for _, t in ipairs(texts) do
                assert(not t:find("Fast: Fastest", 1, true))
            end
        )lua") == LUA_OK);
        REQUIRE(luaL_dostring(L, "pick = 'AMD FSR 1##2'") == LUA_OK);
        s.frames(1);
        CHECK(options["upscaler"] == 1);
        REQUIRE(luaL_dostring(L, "fakeOpen = false") == LUA_OK);
        s.frames(2);
        REQUIRE(luaL_dostring(L, "assert(previews[#previews] == 'AMD FSR 1', tostring(previews[#previews]))") == LUA_OK);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): the Options window's Animation Pack picks one pack, under Advanced rendering") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_animation_pack_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        int pack = -1; // several packs in hailstone.ini
        std::vector<int> set;
        s.host.find_option = [&](std::string_view o) -> std::optional<int> {
            if (o == "animation_pack") return pack;
            return std::nullopt;
        };
        s.host.set_option = [&](std::string_view o, int v) {
            if (o != "animation_pack") return;
            set.push_back(v);
            pack = v;
        };
        s.host.option_choices = [](std::string_view o) {
            return o == "animation_pack" ? std::vector<std::string>{"Off", "animation_test", "mine"}
                                         : std::vector<std::string>{};
        };
        lua_State* L = s.lua.state();
        REQUIRE(s.lua.set_setting("options.section", "Graphics"));
        // Advanced rendering open; the combo's preview recorded, and once asked, opened with "mine" clicked.
        REQUIRE(luaL_dostring(L, R"lua(
            previews, pick = {}, nil
            local header, begin, finish, selectable = ui.CollapsingHeader, ui.BeginCombo, ui.EndCombo, ui.Selectable
            local faked = false
            ui.CollapsingHeader = function(label, ...)
                if label == "Advanced rendering" then header(label, ...) return true end
                return header(label, ...)
            end
            ui.BeginCombo = function(id, preview, ...)
                if id == "##animation_pack" then
                    previews[#previews + 1] = preview
                    if pick then faked = true return true end
                end
                return begin(id, preview, ...)
            end
            ui.EndCombo = function(...)
                if faked then faked = false return end
                return finish(...)
            end
            ui.Selectable = function(label, ...)
                local hit = selectable(label, ...)
                if pick and label == pick then pick = nil return true end
                return hit
            end
            hs.ShowWindow("OptionsWindow", true)
        )lua") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, "assert(previews[#previews] == 'Set in hailstone.ini', tostring(previews[#previews]))") ==
                LUA_OK);
        CHECK(set.empty());
        REQUIRE(luaL_dostring(L, "pick = 'mine'") == LUA_OK);
        s.frames(3);
        REQUIRE(set.size() == 1);
        CHECK(set.front() == 2);
        REQUIRE(luaL_dostring(L, "assert(previews[#previews] == 'mine', tostring(previews[#previews]))") == LUA_OK);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): the Options window picks the character select scene") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_select_scene_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        int pack = -1; // a scene that is not there
        std::vector<int> set;
        s.host.find_option = [&](std::string_view o) -> std::optional<int> {
            if (o == "select_scene") return pack;
            return std::nullopt;
        };
        s.host.set_option = [&](std::string_view o, int v) {
            if (o != "select_scene") return;
            set.push_back(v);
            pack = v;
        };
        s.host.option_choices = [](std::string_view o) {
            return o == "select_scene" ? std::vector<std::string>{"Off", "animation_test", "mine"}
                                         : std::vector<std::string>{};
        };
        lua_State* L = s.lua.state();
        REQUIRE(s.lua.set_setting("options.section", "Graphics"));
        // Advanced rendering open; the combo's preview recorded, and once asked, opened with "mine" clicked.
        REQUIRE(luaL_dostring(L, R"lua(
            previews, pick = {}, nil
            local header, begin, finish, selectable = ui.CollapsingHeader, ui.BeginCombo, ui.EndCombo, ui.Selectable
            local faked = false
            ui.CollapsingHeader = function(label, ...)
                if label == "Advanced rendering" then header(label, ...) return true end
                return header(label, ...)
            end
            ui.BeginCombo = function(id, preview, ...)
                if id == "##select_scene" then
                    previews[#previews + 1] = preview
                    if pick then faked = true return true end
                end
                return begin(id, preview, ...)
            end
            ui.EndCombo = function(...)
                if faked then faked = false return end
                return finish(...)
            end
            ui.Selectable = function(label, ...)
                local hit = selectable(label, ...)
                if pick and label == pick then pick = nil return true end
                return hit
            end
            hs.ShowWindow("OptionsWindow", true)
        )lua") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, "assert(previews[#previews] == 'Missing: Hailstone', tostring(previews[#previews]))") ==
                LUA_OK);
        CHECK(set.empty());
        REQUIRE(luaL_dostring(L, "pick = 'mine'") == LUA_OK);
        s.frames(3);
        REQUIRE(set.size() == 1);
        CHECK(set.front() == 2);
        REQUIRE(luaL_dostring(L, "assert(previews[#previews] == 'mine', tostring(previews[#previews]))") == LUA_OK);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): the Options window's Particles rows have a Solo, Group and Raid choice each") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_particle_sets_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        // In a raid: spell density High solo, the group set's "Same as solo" (0), the raid set's Low (choice 1 + 1).
        std::map<std::string, int, std::less<>> options = {{"particle_set", 2},
                                                           {"spell_particle_density", 3},
                                                           {"group.spell_particle_density", 0},
                                                           {"raid.spell_particle_density", 2},
                                                           {"spell_crowd_limit", 1}};
        std::vector<std::pair<std::string, int>> set;
        s.host.find_option = [&](std::string_view o) -> std::optional<int> {
            auto it = options.find(o);
            if (it == options.end()) return std::nullopt;
            return it->second;
        };
        s.host.set_option = [&](std::string_view o, int v) {
            set.emplace_back(std::string(o), v);
            if (auto it = options.find(o); it != options.end()) it->second = v;
        };
        lua_State* L = s.lua.state();
        REQUIRE(s.lua.set_setting("options.section", "Graphics"));
        // Advanced rendering open; each combo's preview and the in-use set's label recorded; once asked, the raid
        // combo opened with "Same as solo" clicked.
        REQUIRE(luaL_dostring(L, R"lua(
            previews, coloured, pick = {}, {}, nil
            texts, checkbox_seen, fire = {}, false, false
            local header, begin, finish, selectable, colored = ui.CollapsingHeader, ui.BeginCombo, ui.EndCombo,
                ui.Selectable, ui.TextColored
            local wrapped, checkbox = ui.TextWrapped, ui.Checkbox
            local faked = false
            ui.CollapsingHeader = function(label, ...)
                if label == "Advanced rendering" then header(label, ...) return true end
                return header(label, ...)
            end
            ui.BeginCombo = function(id, preview, ...)
                previews[id] = preview
                if pick and id == "##raid.spell_particle_density" then faked = true return true end
                return begin(id, preview, ...)
            end
            ui.EndCombo = function(...)
                if faked then faked = false return end
                return finish(...)
            end
            ui.Selectable = function(label, ...)
                local hit = selectable(label, ...)
                if faked and label == pick then pick = nil return true end
                return hit
            end
            ui.TextColored = function(r, g, b, a, text, ...)
                coloured[text] = true
                return colored(r, g, b, a, text, ...)
            end
            ui.TextWrapped = function(label, ...)
                texts[label] = true
                return wrapped(label, ...)
            end
            ui.Checkbox = function(label, ...)
                if label == "##spell_crowd_limit" then
                    checkbox_seen = true
                    if fire then
                        fire = false
                        return false, true
                    end
                end
                return checkbox(label, ...)
            end
            hs.ShowWindow("OptionsWindow", true)
        )lua") == LUA_OK);
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, R"lua(
            assert(previews["##spell_particle_density"] == "High", tostring(previews["##spell_particle_density"]))
            assert(previews["##group.spell_particle_density"] == "Same as solo")
            assert(previews["##raid.spell_particle_density"] == "Low")
            assert(coloured["Raid (now)"])
            assert(texts["Thin Crowded Spell Effects"])
            assert(checkbox_seen)
        )lua") == LUA_OK);
        CHECK(set.empty());
        REQUIRE(luaL_dostring(L, "pick = 'Same as solo##1'") == LUA_OK);
        s.frames(3);
        REQUIRE(set.size() == 1);
        CHECK(set.front().first == "raid.spell_particle_density");
        CHECK(set.front().second == 0);
        CHECK(options["spell_particle_density"] == 3);
        set.clear();
        REQUIRE(luaL_dostring(L, "fire = true") == LUA_OK);
        s.frames(3);
        REQUIRE(set.size() == 1);
        CHECK(set.front().first == "spell_crowd_limit");
        CHECK(set.front().second == 0);
        CHECK(options["spell_crowd_limit"] == 0);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs: Options Colors opens the class picker and resets the palette") {
    for (const std::string pack : {"modern", "gamepad"}) {
        INFO(pack);
        test::ScratchDir scratch("ui_pack_class_colors");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack,
                 fs::copy_options::recursive);
        ImGuiContext* prior_context = ImGui::GetCurrentContext();
        auto destroy_context = [prior_context](ImGuiContext* context) {
            ImGui::DestroyContext(context);
            ImGui::SetCurrentContext(prior_context);
        };
        std::unique_ptr<ImGuiContext, decltype(destroy_context)> ctx(ImGui::CreateContext(), destroy_context);
        ImGui::SetCurrentContext(ctx.get());
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Session s(dir, pack);
        REQUIRE(s.lua.set_setting("options.section", "Colors"));
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, R"lua(
            points = {}
            local button, drawText, input = ui.Button, ui.DrawText, ui.InputTextWithHint
            local function wanted(label)
                return label == "Warrior" or label == "Reset Class Colors"
            end
            ui.InputTextWithHint = function(label, ...)
                local text, changed = input(label, ...)
                if label == "##optionssearch" and classSearch then return classSearch, true end
                return text, changed
            end
            ui.Button = function(label, ...)
                local clicked = button(label, ...)
                if wanted(label) then
                    local x0, y0, x1, y1 = ui.GetItemRect()
                    points[label] = { (x0 + x1) / 2, (y0 + y1) / 2 }
                end
                return clicked
            end
            ui.DrawText = function(x, y, r, g, b, a, label, ...)
                if wanted(label) then
                    local w, h = ui.CalcTextSize(label)
                    points[label] = { x + w / 2, y + h / 2 }
                end
                return drawText(x, y, r, g, b, a, label, ...)
            end
        )lua") == LUA_OK);
        if (pack == "modern") REQUIRE(luaL_dostring(L, "classSearch = 'warrior'") == LUA_OK);
        s.api.show("OptionsWindow", true);
        s.frames(4);

        auto click = [&](const char* label) {
            lua_getglobal(L, "points");
            lua_getfield(L, -1, label);
            REQUIRE_MESSAGE(lua_istable(L, -1), label);
            lua_rawgeti(L, -1, 1);
            lua_rawgeti(L, -2, 2);
            io.AddMousePosEvent(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
            lua_pop(L, 4);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            io.AddMouseButtonEvent(0, false);
            s.frames(3);
        };
        click("Warrior");
        REQUIRE(s.api.shown("ColorPickerWnd"));
        REQUIRE(s.host.color_pick);
        CHECK(s.host.color_pick->rgb == 0xdba774u);
        REQUIRE(s.api.click_child("ColorPickerWnd", "CPW_TC14Button"));
        REQUIRE(s.api.click_child("ColorPickerWnd", "CPW_Accept_Button"));
        CHECK(s.host.class_colors.color(1) == 0u);
        if (pack == "modern") {
            REQUIRE(luaL_dostring(L, "points = {}; classSearch = 'reset class colors'") == LUA_OK);
            s.frames(3);
        } else {
            s.frames(3);
            io.AddMouseWheelEvent(0, -20);
            s.frames(3);
        }
        click("Reset Class Colors");
        CHECK(s.host.class_colors.color(1) == 0xdba774u);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}

TEST_CASE("UI packs (modern): Interface edits group indicators and search finds settings across views") {
    test::ScratchDir scratch("ui_pack_group_indicator_options");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    std::map<std::string_view, int> settings{
        {"group_indicators", 0}, {"group_indicator_all", 0}, {"group_indicator_placement", 0},
        {"group_indicator_shape", 0}, {"group_indicator_size", 100}, {"group_indicator_inset", 10},
        {"group_indicator_background", 1}, {"group_indicator_name", 1}, {"group_indicator_compact", 0},
        {"group_indicator_rear", 1}, {"group_indicator_health", 0}, {"group_indicator_distance", 0},
        {"group_indicator_elevation", 1}, {"group_indicator_numbers", 1}, {"group_indicator_height", 4},
        {"group_indicator_opacity", 80}, {"group_indicator_fade", 0}, {"group_indicator_fade_span", 100},
        {"group_indicator_fade_min", 25}, {"group_indicator_color_level", 0x112233},
        {"group_indicator_color_text", 0x224466}, {"target_ring_color_0", 0x808080}};
    Session s(dir, "modern");
    s.host.find_option = [&](std::string_view name) -> std::optional<int> {
        if (auto it = settings.find(name); it != settings.end()) return it->second;
        return std::nullopt;
    };
    s.host.set_option = [&](std::string_view name, int value) {
        if (auto it = settings.find(name); it != settings.end()) it->second = value;
    };
    auto* L = s.lua.state();
    REQUIRE(s.lua.set_setting("options.section", "Interface"));
    // Record real mouse targets. Sliders are clicked at their upper limit.
    REQUIRE(luaL_dostring(L, R"lua(
        points = {}
        local input = ui.InputTextWithHint
        ui.InputTextWithHint = function(label, ...)
            local v, changed = input(label, ...)
            if label == "##optionssearch" then
                interfaceHeadings, interfaceTables, labels = 0, 0, {}
                if query then return query, true end
            end
            return v, changed
        end
        local heading, beginTable, wrapped = ui.SeparatorText, ui.BeginTable, ui.TextWrapped
        ui.SeparatorText = function(label, ...)
            if label == "Interface" then interfaceHeadings = interfaceHeadings + 1 end
            return heading(label, ...)
        end
        ui.BeginTable = function(id, ...)
            if id == "##Interface" then interfaceTables = interfaceTables + 1 end
            return beginTable(id, ...)
        end
        ui.TextWrapped = function(label, ...)
            if labels then labels[label] = true end
            return wrapped(label, ...)
        end
        for _, key in ipairs({"Button", "Checkbox", "SliderInt", "BeginCombo", "Selectable"}) do
            local draw = ui[key]
            ui[key] = function(label, ...)
                local a, b = draw(label, ...)
                if label:find("##group_indicator", 1, true) or label == "Labels" or label == "Colors"
                    or label == "Left only##4" or label == "Triangle##3" then
                    local x0, y0, x1, y1 = ui.GetItemRect()
                    points[label] = { key == "SliderInt" and x1 - 3 or (x0 + x1) / 2, (y0 + y1) / 2 }
                end
                return a, b
            end
        end
        hs.ShowWindow("OptionsWindow", true)
    )lua") == LUA_OK);
    s.display_size = {1600, 1500};
    s.frames(3);
    ImGui::SetWindowPos("Options##hailstone", {410, 40});
    ImGui::SetWindowSize("Options##hailstone", {780, 1350});
    s.frames(3);
    // Layout and interaction settings share one heading and one ImGui table.
    REQUIRE(luaL_dostring(L, R"lua(
        assert(interfaceHeadings == 1 and interfaceTables == 1)
        assert(labels["Settings Profiles"] and labels["Menu Size"] and labels["Inventory Slot Size"])
    )lua") == LUA_OK);
    auto click = [&](const char* label) {
        INFO(label);
        lua_getglobal(L, "points");
        lua_getfield(L, -1, label);
        REQUIRE(lua_istable(L, -1));
        lua_rawgeti(L, -1, 1);
        lua_rawgeti(L, -2, 2);
        io.AddMousePosEvent(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
        lua_pop(L, 4);
        s.frames(1);
        io.AddMouseButtonEvent(0, true);
        s.frames(1);
        io.AddMouseButtonEvent(0, false);
        s.frames(3);
    };
    REQUIRE(luaL_dostring(L, "assert(points['##group_indicator_view'] == nil)") == LUA_OK);
    CHECK(settings.at("group_indicators") == 0);
    click("##group_indicators");
    REQUIRE(settings.at("group_indicators") == 1);
    click("##group_indicator_all");
    click("##group_indicator_placement");
    click("Left only##4");
    click("##group_indicator_shape");
    click("Triangle##3");
    click("##group_indicator_size");
    click("##group_indicator_inset");
    CHECK(settings.at("group_indicator_all") == 1);
    CHECK(settings.at("group_indicator_placement") == 3);
    CHECK(settings.at("group_indicator_shape") == 2);
    CHECK(settings.at("group_indicator_size") == 180);
    CHECK(settings.at("group_indicator_inset") == 80);
    click("##group_indicator_view");
    click("Labels");
    click("##group_indicator_numbers");
    click("##group_indicator_compact");
    click("##group_indicator_height");
    CHECK(settings.at("group_indicator_numbers") == 0);
    CHECK(settings.at("group_indicator_compact") == 1);
    CHECK(settings.at("group_indicator_height") == 30);
    click("##group_indicator_view");
    click("Colors");
    click("##group_indicator_color_text");
    REQUIRE(s.api.shown("ColorPickerWnd"));
    REQUIRE(s.host.color_pick);
    CHECK(s.host.color_pick->rgb == 0x224466u);
    s.api.show("ColorPickerWnd", false);
    s.frames(3);
    click("Default Colors##group_indicators");
    CHECK(settings.at("group_indicator_color_text") == -1);
    CHECK(settings.at("group_indicator_color_level") == -1);
    CHECK(settings.at("target_ring_color_0") == 0x808080);

    REQUIRE(luaL_dostring(L, "points = {}; query = 'offscreen group indicators'") == LUA_OK);
    s.frames(3);
    click("##group_indicators");
    CHECK(settings.at("group_indicators") == 0);
    REQUIRE(luaL_dostring(L, "points = {}; query = 'group indicator fade'") == LUA_OK);
    s.frames(3);
    click("##group_indicator_fade_span");
    click("##group_indicator_fade_min");
    CHECK(settings.at("group_indicator_fade_span") == 1000);
    CHECK(settings.at("group_indicator_fade_min") == 100);
    CHECK(settings.at("group_indicators") == 0);
    REQUIRE(luaL_dostring(L, "query = 'interface'") == LUA_OK);
    s.frames(3);
    REQUIRE(luaL_dostring(L, R"lua(
        assert(interfaceHeadings == 1 and interfaceTables == 1)
        assert(labels["Settings Profiles"] and labels["Menu Size"])
    )lua") == LUA_OK);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (modern): global idle fading follows auto attack and a held slider keeps both fade modes visible") {
    test::ScratchDir scratch("idle_fade_controls");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern", fs::copy_options::recursive);
    std::ofstream(dir / "modern" / "fade_slider.lua") << R"lua(
        local hud, Fade = dofile("lib/hud.lua"), dofile("lib/idle_fade.lua")
        local opts = { size = function() return 200, 80 end, place = function() return 100, 100 end,
                       locked = function() return true end }
        local function slider(x, y)
            ui.SetCursorScreenPos(x + 10, y + 10)
            ui.SetNextItemWidth(170)
            ui.SliderInt("##volume", 50, 0, 100)
            held, alpha = ui.IsItemActive(), ui.GetStyleAlpha()
        end
        ui.window("Test slider", function()
            opts.idleFade = Fade.resolve()
            hud.Window(nil, "Mixer", opts, slider)
        end)
    )lua";
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.AddMousePosEvent(1, 1);
    Session s(dir, "modern");
    s.lua.set_character_settings(dir / "character.txt");
    s.lua.set_entry_scripts({"fade_slider.lua"});
    s.host.layout_setting = [&](std::string_view key) { return s.lua.setting(key); };
    auto run = [&](const char* code) { return s.lua.run_for_test("", code); };
    s.frames(3);
    REQUIRE(run("return alpha == 1") == "true");
    CHECK_FALSE(s.host.global_idle_fade().boolean("idle_fade"));
    REQUIRE(s.lua.set_setting("hud.idleFade.fade", "1"));
    REQUIRE(s.lua.set_setting("hud.idleFade.fadeCombat", "1"));
    REQUIRE(s.lua.set_setting("hud.idleFade.fadeDelay", "100"));
    REQUIRE(s.lua.set_setting("hud.idleFade.fadeDuration", "0"));
    REQUIRE(s.lua.set_setting("hud.idleFade.fadeOpacity", "0"));
    const auto& native = s.host.global_idle_fade();
    CHECK(native.boolean("idle_fade"));
    CHECK(native.boolean("fade_combat"));
    CHECK(native.boolean("fade_hover"));
    CHECK(native.boolean("fade_change"));
    CHECK(native.number("fade_delay") == 100);
    CHECK(native.number("fade_duration") == 0);
    CHECK(native.number("fade_opacity") == 0);
    s.frames(20);
    CHECK(run("return alpha < .002") == "true");
    s.conn.set_auto_attack(true);
    s.frames(20);
    CHECK(run("local c = hs.UI.hotbars.Context() return c.autoAttack and not c.combat and alpha == 1") == "true");
    s.conn.set_auto_attack(false);
    s.frames(20);
    CHECK(run("return alpha < .002") == "true");
    s.conn.set_auto_fire(true);
    s.frames(20);
    CHECK(run("local c = hs.UI.hotbars.Context() return c.autoFire and not c.autoAttack and not c.combat and alpha == 1") == "true");
    s.conn.set_auto_fire(false);
    s.frames(3);
    CHECK(run("return not hs.UI.hotbars.Context().autoFire and alpha == 1") == "true");
    s.frames(10);
    CHECK(run("return alpha < .002") == "true");

    for (const bool legacy : {false, true}) {
        if (legacy) {
            REQUIRE(run("hs.SetUiIni('Main', 'GlobalFadeDelay', '100') "
                        "hs.SetUiIni('Main', 'GlobalFadeToAlpha', '128') return ui.SetSetting('hud.fades.Mixer', '1')") == "true");
            s.frames(45);
            CHECK(run("return math.abs(alpha - .5) < .01") == "true");
        }
        io.AddMousePosEvent(145, 118);
        s.frames(45);
        io.AddMouseButtonEvent(0, true);
        s.frames(50);
        CHECK(run("return held and alpha == 1") == "true");
        io.AddMouseButtonEvent(0, false);
        s.frames(2);
        io.AddMousePosEvent(1, 1);
        s.frames(50);
        CHECK(run(legacy ? "return math.abs(alpha - .5) < .01" : "return alpha < .002") == "true");
    }
    REQUIRE(s.lua.set_setting("hud.idleFade.fadeDelay", ""));
    CHECK(s.host.global_idle_fade().number("fade_delay") == 3000);
    CHECK(s.lua.load_status().errors.empty());
}

TEST_CASE("UI packs: Options changes the Find trail style, Tab targeting and respects addon contributions to name plates") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(std::string(pack));
        test::ScratchDir scratch("ui_pack_display_options");
        const fs::path dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack,
                 fs::copy_options::recursive);
        ImGuiContext* prior_context = ImGui::GetCurrentContext();
        auto destroy_context = [prior_context](ImGuiContext* context) {
            ImGui::DestroyContext(context);
            ImGui::SetCurrentContext(prior_context);
        };
        std::unique_ptr<ImGuiContext, decltype(destroy_context)> ctx(ImGui::CreateContext(), destroy_context);
        ImGui::SetCurrentContext(ctx.get());
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            plugin::UiBridge bridge;
            Session s(dir, pack);
            s.host.plugin_ui = &bridge;
            s.host.plugin_caps = [](std::string_view owner) {
                return owner == "plugin:captions" || owner == "plugin:visibility"
                    ? plugin::kCapUi | plugin::kCapExtend : 0u;
            };
            std::vector<std::pair<std::string, std::string>> actions;
            s.host.submit_chat = [&](const std::string& line) { actions.emplace_back(plugin::caller_name(), line); };
            std::map<std::string_view, int> settings{
                {"find_trail_style", 0}, {"show_invis_undead", 0}, {"ray_light", 0},
                {"tab_target_through_walls", 0}, {"tab_target_offscreen", 0}};
            const bool modern = std::string_view(pack) == "modern";
            bool read_moved_name_setting = false;
            if (modern) {
                settings.emplace("pc_names", 1);
                settings.emplace("pet_owner_names", 0);
            }
            std::map<std::string_view, std::vector<int>> changes;
            s.host.find_option = [&](std::string_view name) -> std::optional<int> {
                if (modern && (name == "show_invis_undead" || name == "pc_names" || name == "pet_owner_names"))
                    read_moved_name_setting = true;
                if (auto it = settings.find(name); it != settings.end()) return it->second;
                return std::nullopt;
            };
            s.host.set_option = [&](std::string_view name, int value) {
                if (auto it = settings.find(name); it != settings.end()) {
                    changes[it->first].push_back(value);
                    it->second = value;
                }
            };
            lua_State* L = s.lua.state();
            // Record real control coordinates without changing their activation or rendering.
            REQUIRE(luaL_dostring(L, R"lua(
                widgets = {}
                -- Keep the fixture's settings and the two notices in the Gamepad list's visible rows.
                local supports = hs.UI.Supports
                hs.UI.Supports = function(module, member)
                    return (module ~= "interfaces" or member ~= "Status") and supports(module, member)
                end
                local combo, selectable, checkbox, text = ui.BeginCombo, ui.Selectable, ui.Checkbox, ui.DrawText
                local button, wrapped, slider = ui.Button, ui.TextWrapped, ui.SliderInt
                local separator = ui.SeparatorText
                ui.SeparatorText = function(label, ...)
                    if label == "Name Plates" then widgets["Name Plates section"] = true end
                    return separator(label, ...)
                end
                local input = ui.InputTextWithHint
                ui.InputTextWithHint = function(label, ...)
                    local value, changed = input(label, ...)
                    if label == "##optionssearch" and optionSearch then return optionSearch, true end
                    return value, changed
                end
                local buttons = { ["Open caption settings"] = "action", ["Open visibility settings"] = "visibility action" }
                local notices = { ["captions: Captions are active."] = "section notice",
                    ["captions: Captions own the brackets."] = "captions reason",
                    ["visibility: Visibility owns the brackets."] = "visibility reason" }
                local function record(name)
                    local x0, y0, x1, y1 = ui.GetItemRect()
                    widgets[name] = { (x0 + x1) / 2, (y0 + y1) / 2 }
                end
                ui.Button = function(label, ...)
                    local clicked = button(label, ...)
                    if buttons[label] then record(buttons[label]) end
                    return clicked
                end
                ui.SliderInt = function(label, value, low, high, fmt)
                    local newValue, changed = slider(label, value, low, high, fmt)
                    if label == "##hud.idleFade.fadeOpacity" then opacityText = fmt end
                    if label == "##hud.idleFade.fadeDelay" then delayText = fmt end
                    if label == "##hud.idleFade.fadeDuration" then durationText = fmt end
                    if label == "##camera_fade_minimum" then
                        assert(low == 5 and high == 80)
                        local _, y0, x1, y1 = ui.GetItemRect()
                        widgets["Minimum opacity"] = { x1 - 3, (y0 + y1) / 2 }
                    end
                    if label == "##ui_refresh_fps" then
                        local x0, y0, x1, y1 = ui.GetItemRect()
                        widgets["refresh minimum"] = { x0 + 3, (y0 + y1) / 2 }
                        widgets["refresh uncapped"] = { x1 - 3, (y0 + y1) / 2 }
                        refreshText = fmt
                    end
                    return newValue, changed
                end
                ui.TextWrapped = function(label, ...)
                    wrapped(label, ...)
                    if notices[label] then record(notices[label]) end
                end
                ui.BeginCombo = function(label, ...)
                    local open = combo(label, ...)
                    if label == "##find_trail_style" then record("combo") end
                    if label == "##streamer_resolution" then record("Stream resolution") end
                    return open
                end
                ui.Selectable = function(label, ...)
                    local clicked = selectable(label, ...)
                    local name = label:match("^Rainbow trail##") and "rainbow"
                        or label:match("^Gold line %(default%)##") and "navigation"
                        or label == "1080p##2" and "1080p"
                        or label == "Native##3" and "Native"
                        or label:match("^Interface##options%-page$") and "Interface"
                    if name then record(name) end
                    return clicked
                end
                ui.Checkbox = function(label, ...)
                    local value, changed = checkbox(label, ...)
                    if label == "##show_invis_undead" then record("Bracket Invis vs. Undead")
                    elseif label == "##hud.idleFade.fade" then record("Idle fading")
                    elseif label == "##hud.idleFade.fadeCombat" then record("Fade combat")
                    elseif label == "##camera_fade_enabled" then record("Camera obstruction fading")
                    elseif label == "##camera_fade_allies" then record("Fade group and raid members")
                    elseif label == "##streamer_mode" then record("Stream window")
                    elseif label == "##streamer_vitals" then record("Stream vitals")
                    elseif label == "##tab_target_through_walls" then record("Target through walls and doors")
                    elseif label == "##ray_light" then record("Ray lighting")
                    elseif label == "##tab_target_offscreen" then record("Target off-screen") end
                    return value, changed
                end
                tags = {}
                ui.DrawText = function(...)
                    local label = select(7, ...)
                    if label == "Hailstone" then -- the Gamepad tag after an extension's label
                        local _, y = ...
                        local _, h = ui.CalcTextSize(label)
                        tags[#tags + 1] = y + h / 2
                    end
                    local key = notices[label] or buttons[label]
                    if label == "Ray-traced indirect lighting (Apply)" then key = "Ray lighting" end
                    if label == "Streamer mode (Vulkan only)" then key = "Stream window" end
                    if label == "Show vitals on stream" then key = "Stream vitals" end
                    if key or label == "Display" or label == "Interface" or label == "Find trail" or label == "Bracket Invis vs. Undead"
                        or label == "Camera" or label == "Camera obstruction fading"
                        or label == "Fade group and raid members" or label == "Minimum opacity"
                        or label == "UI Refresh Rate"
                        or label == "Target through walls and doors" or label == "Target off-screen" then
                        local x, y = ...
                        local w, h = ui.CalcTextSize(label)
                        widgets[key or label] = { x + w / 2, y + h / 2 }
                    end
                    return text(...)
                end
                hs.ShowWindow("OptionsWindow", true)
            )lua") == LUA_OK);
            s.frames(3);
            auto point = [&](const char* name) {
                lua_getglobal(L, "widgets");
                lua_getfield(L, -1, name);
                REQUIRE_MESSAGE(lua_istable(L, -1), std::string(name));
                lua_rawgeti(L, -1, 1);
                const float x = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
                lua_rawgeti(L, -1, 2);
                const float y = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 3);
                return ImVec2(x, y);
            };
            auto click = [&](const ImVec2& at) {
                ImGuiIO& io = ImGui::GetIO();
                io.AddMousePosEvent(at.x, at.y);
                s.frames(1);
                io.AddMouseButtonEvent(0, true);
                s.frames(1);
                io.AddMouseButtonEvent(0, false);
                s.frames(3);
            };
            if (std::string_view(pack) == "modern") {
                click(point("Interface"));
                CHECK(changes.empty());
                click(point("combo"));
                click(point("rainbow"));
                REQUIRE(settings.at("find_trail_style") == 1);
                click(point("combo"));
                click(point("navigation"));
            } else {
                click(point("Interface"));
                CHECK(changes.empty());
                click(point("Find trail"));
                REQUIRE(settings.at("find_trail_style") == 1);
                click(point("Find trail"));
            }
            CHECK(settings.at("find_trail_style") == 0);
            CHECK(changes["find_trail_style"] == std::vector<int>{1, 0});
            CHECK_FALSE(changes.contains("show_invis_undead"));
            if (std::string_view(pack) == "modern") {
                CHECK_FALSE(read_moved_name_setting);
                REQUIRE(luaL_dostring(L, R"lua(
                    assert(widgets["Name Plates section"] == nil)
                    assert(widgets["Bracket Invis vs. Undead"] == nil)
                )lua") == LUA_OK);
                click(point("combo"));
                click(point("rainbow"));
                CHECK(settings.at("find_trail_style") == 1);
            } else {
                click(point("Bracket Invis vs. Undead"));
                CHECK(settings.at("show_invis_undead") == 1);
                click(point("Bracket Invis vs. Undead"));
                CHECK(settings.at("show_invis_undead") == 0);
                CHECK(changes["show_invis_undead"] == std::vector<int>{1, 0});

                REQUIRE(bridge.set_contribution({"captions", "status", "OptionsWindow", "section:nameplates",
                                                 "Captions are active.", {}, {}}));
                REQUIRE(bridge.set_contribution({"captions", "brackets", "OptionsWindow", "setting:show_invis_undead",
                                                 "Captions own the brackets.", "Open caption settings", "/captions", true}));
                REQUIRE(bridge.set_contribution({"visibility", "brackets", "OptionsWindow", "setting:show_invis_undead",
                                                 "Visibility owns the brackets.", "Open visibility settings", "/visibility", true}));
                s.frames(3);
                CHECK(point("section notice").y < point("Bracket Invis vs. Undead").y);
                CHECK(point("captions reason").y < point("visibility reason").y);
                click(point("Bracket Invis vs. Undead"));
                CHECK(changes["show_invis_undead"] == std::vector<int>{1, 0});
                click(point("action"));
                CHECK(actions == std::vector<std::pair<std::string, std::string>>{{"plugin:captions", "/captions"}});

                click(point("Find trail"));
                CHECK(settings.at("find_trail_style") == 1);

                // Releasing a click after its notice disappears must not run the action that moved into its row.
                const auto removed_action = point("action");
                auto& io = ImGui::GetIO();
                io.AddMousePosEvent(removed_action.x, removed_action.y);
                s.frames(1);
                io.AddMouseButtonEvent(0, true);
                s.frames(1);
                REQUIRE(bridge.remove_contribution("captions", "brackets"));
                s.frames(3);
                io.AddMouseButtonEvent(0, false);
                s.frames(3);
                REQUIRE(actions.size() == 1);
                click(point("visibility action"));
                REQUIRE(actions.size() == 2);
                CHECK(actions.back() == std::pair<std::string, std::string>{"plugin:visibility", "/visibility"});
                click(point("Bracket Invis vs. Undead"));
                CHECK(changes["show_invis_undead"] == std::vector<int>{1, 0});
                REQUIRE(bridge.remove_contribution("visibility", "brackets"));
                s.frames(3);
                click(point("Bracket Invis vs. Undead"));
                CHECK(changes["show_invis_undead"] == std::vector<int>{1, 0, 1});

                // Gamepad rows have no tooltips: Hailstone's own options carry a tag after their label, the
                // original's do not.
                auto tagged = [&](float y) {
                    bool found = false;
                    lua_getglobal(L, "tags");
                    for (lua_Integer i = 1, n = static_cast<lua_Integer>(lua_rawlen(L, -1)); i <= n && !found; ++i) {
                        lua_rawgeti(L, -1, i);
                        found = std::fabs(static_cast<float>(lua_tonumber(L, -1)) - y) < 4.0f;
                        lua_pop(L, 1);
                    }
                    lua_pop(L, 1);
                    return found;
                };
                REQUIRE(luaL_dostring(L, "tags = {}") == LUA_OK);  // this frame's rows only
                s.frames(1);
                CHECK(tagged(point("Target through walls and doors").y));
                CHECK_FALSE(tagged(point("Bracket Invis vs. Undead").y));
            }
            CHECK_FALSE(changes.contains("tab_target_through_walls"));
            CHECK_FALSE(changes.contains("tab_target_offscreen"));
            if (std::string_view(pack) == "modern") {
                REQUIRE(luaL_dostring(L, "optionSearch = 'tab target'") == LUA_OK);
                s.frames(3);
            }
            click(point("Target through walls and doors"));
            CHECK(settings.at("tab_target_through_walls") == 1);
            CHECK(settings.at("tab_target_offscreen") == 0);
            if (std::string_view(pack) == "gamepad") {
                // The off-screen option is just below the visible rows at this window size.
                ImGui::GetIO().AddMouseWheelEvent(0, -1);
                s.frames(3);
            }
            click(point("Target off-screen"));
            CHECK(settings.at("tab_target_through_walls") == 1);
            CHECK(settings.at("tab_target_offscreen") == 1);
            click(point("Target through walls and doors"));
            CHECK(settings.at("tab_target_through_walls") == 0);
            CHECK(settings.at("tab_target_offscreen") == 1);
            click(point("Target off-screen"));
            CHECK(settings.at("tab_target_offscreen") == 0);
            CHECK(changes["tab_target_through_walls"] == std::vector<int>{1, 0});
            CHECK(changes["tab_target_offscreen"] == std::vector<int>{1, 0});

            settings["ui_refresh_fps"] = 30;
            if (std::string_view(pack) == "modern") {
                REQUIRE(luaL_dostring(L, "optionSearch = 'idle fading'") == LUA_OK);
                s.frames(3);
                CHECK(s.lua.setting("hud.idleFade.fade").empty());
                click(point("Idle fading"));
                CHECK(s.lua.setting("hud.idleFade.fade") == "1");
                CHECK(luaL_dostring(L, "assert(opacityText == '20 %' and delayText == '3000 ms' and durationText == '500 ms')") == LUA_OK);
                REQUIRE(s.lua.set_setting("hud.idleFade.fadeOpacity", "0"));
                REQUIRE(s.lua.set_setting("hud.idleFade.fadeDelay", "4500"));
                REQUIRE(s.lua.set_setting("hud.idleFade.fadeDuration", "250"));
                s.frames(2);
                CHECK(luaL_dostring(L, "assert(opacityText == '0 %' and delayText == '4500 ms' and durationText == '250 ms')") == LUA_OK);
                click(point("Fade combat"));
                CHECK(s.lua.setting("hud.idleFade.fadeCombat") == "1");
                click(point("Idle fading"));
                CHECK(s.lua.setting("hud.idleFade.fade") == "0");
                REQUIRE(luaL_dostring(L, "optionSearch = 'ui refresh rate'") == LUA_OK);
                s.frames(3);
                REQUIRE(luaL_dostring(L, "assert(refreshText == '30 FPS')") == LUA_OK);
                click(point("refresh minimum"));
                CHECK(settings.at("ui_refresh_fps") == 15);
                click(point("refresh uncapped"));
                CHECK(settings.at("ui_refresh_fps") == 0);
                REQUIRE(luaL_dostring(L, "assert(refreshText == 'Uncapped')") == LUA_OK);
            } else {
                ImGui::GetIO().AddMouseWheelEvent(0, 10);
                s.frames(3);
                click(point("UI Refresh Rate"));
                CHECK(settings.at("ui_refresh_fps") == 35);
                settings["ui_refresh_fps"] = 120;
                s.frames(1);
                click(point("UI Refresh Rate"));
                CHECK(settings.at("ui_refresh_fps") == 0);
            }
            if (modern) {
                REQUIRE(luaL_dostring(L, "optionSearch = 'ray-traced'") == LUA_OK);
                s.frames(3);
            } else {
                click(point("Display"));
            }
            click(point("Ray lighting"));
            CHECK(settings.at("ray_light") == 1);
            click(point("Ray lighting"));
            CHECK(changes["ray_light"] == std::vector<int>{1, 0});
            settings["streamer_supported"] = 1;
            settings["streamer_mode"] = 0;
            settings["streamer_vitals"] = 1;
            settings["streamer_fps"] = 1;
            settings["streamer_resolution"] = 0;
            if (modern) REQUIRE(luaL_dostring(L, "optionSearch = 'streamer mode'") == LUA_OK);
            s.frames(3);
            click(point("Stream window"));
            CHECK(settings.at("streamer_mode") == 1);
            click(point("Stream vitals"));
            CHECK(settings.at("streamer_vitals") == 0);
            if (modern) {
                click(point("Stream resolution"));
                click(point("1080p"));
                click(point("Stream resolution"));
                click(point("Native"));
                CHECK(changes["streamer_resolution"] == std::vector<int>{1, 2});
            }
            click(point("Stream window"));
            CHECK(changes["streamer_mode"] == std::vector<int>{1, 0});

            settings["camera_fade_enabled"] = 1;
            settings["camera_fade_allies"] = 0;
            settings["camera_fade_minimum"] = 15;
            if (modern) {
                REQUIRE(luaL_dostring(L, "optionSearch = 'camera obstruction fading'") == LUA_OK);
                s.frames(3);
            } else {
                click(point("Camera"));
            }
            click(point("Fade group and raid members"));
            CHECK(settings.at("camera_fade_allies") == 1);
            click(point("Minimum opacity"));
            CHECK(settings.at("camera_fade_minimum") == (modern ? 80 : 20));
            click(point("Camera obstruction fading"));
            CHECK(settings.at("camera_fade_enabled") == 0);
            CHECK(settings.at("camera_fade_allies") == 1);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
    }
}

// A bag window resized: as many slots to a row as its width holds, its height grown to fit the rows; unsized, rows
// of five. A click lands on the slot drawn under the mouse (hs.BagSlotClick's index).
TEST_CASE("UI packs (modern): a resized bag window lays its slots out to its width") {
    fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    hailstone::test::ScratchDir dir_scratch("ui_pack_bag_reflow_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(src, dir / "modern", fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        lua_State* L = s.lua.state();
        REQUIRE(luaL_dostring(L, R"(
            bagClicked = nil
            hs.BagInfo = function(win) if win == 'Pack1' then return 'Test Bag', 10, false, 'inventory', 23 end end
            hs.BagSlotItem = function() return nil end
            local WindowShown = hs.WindowShown -- (the game opens a bag window only on a bag it has)
            hs.WindowShown = function(win) if win == 'Pack1' then return true end return WindowShown(win) end
            hs.BagSlotClick = function(win, i, button) if button == 'left' then bagClicked = i end end
            ui.SetSetting('test.pos.Pack1', '100,100')
        )") == LUA_OK);
        s.frames(3);
        REQUIRE(luaL_dostring(L, "return ui.GetIO().uiScale or 1") == LUA_OK);
        const float scale = static_cast<float>(lua_tonumber(L, -1));
        lua_settop(L, 0);
        auto window = [] {
            for (ImGuiWindow* win : ImGui::GetCurrentContext()->Windows) {
                if (std::string_view(win->Name).ends_with("###modern.Pack1") && win->WasActive) return win;
            }
            return static_cast<ImGuiWindow*>(nullptr);
        };
        ImGuiIO& io = ImGui::GetIO();
        // the slot clicked at (col, row) of the grid: 44 design pixels and a gap of 5, below the 30 of the toolbar
        auto click = [&](int col, int row) {
            ImGuiWindow* win = window();
            REQUIRE(win);
            const ImVec2 o = win->DC.CursorStartPos;
            const float x = o.x + (static_cast<float>(col) * 49 + 22) * scale;
            const float y = o.y + (30 + static_cast<float>(row) * 49 + 22) * scale;
            REQUIRE(luaL_dostring(L, "bagClicked = nil") == LUA_OK);
            io.AddMousePosEvent(x, y);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            io.AddMouseButtonEvent(0, false);
            s.frames(2);
            io.AddMousePosEvent(-1000, -1000);
            s.frames(1);
            REQUIRE(luaL_dostring(L, "return bagClicked or -1") == LUA_OK);
            const int i = static_cast<int>(lua_tointeger(L, -1));
            lua_settop(L, 0);
            return i;
        };
        auto bottomOfRows = [&](int rows) {
            ImGuiWindow* win = window();
            REQUIRE(win);
            return win->DC.CursorStartPos.y + (30 + static_cast<float>(rows) * 49 - 5) * scale;
        };
        // unsized: two rows of five
        CHECK(click(4, 0) == 4);
        CHECK(click(0, 1) == 5);
        // wide: one row of ten, the window no taller than that needs and still all of it
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.size.Pack1', '560,60')") == LUA_OK);
        s.frames(3);
        CHECK(click(7, 0) == 7);
        CHECK(click(0, 1) == -1);
        ImGuiWindow* win = window();
        REQUIRE(win);
        CHECK(win->Pos.y + win->Size.y >= bottomOfRows(1));
        CHECK(win->Pos.y + win->Size.y < bottomOfRows(2));
        // narrow (below its least width): four to a row, three rows, the window grown to hold them
        REQUIRE(luaL_dostring(L, "ui.SetSetting('hud.size.Pack1', '100,60')") == LUA_OK);
        s.frames(3);
        CHECK(click(3, 0) == 3);
        CHECK(click(1, 2) == 9);
        win = window();
        REQUIRE(win);
        CHECK(win->Pos.y + win->Size.y >= bottomOfRows(3));
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// The buff menu (ui/modern/lib/buffmenu.lua): a right click on a target's or the pet's buff opens that buff's menu,
// and its rows act on the buff that was clicked: Spell Info on the target's, Add to Blocked Pet Spells on the pet's,
// and Remove on a removable pet buff still on the same pet and in the same slot.
// The frame's own menu stays shut (the buff took the click); Alt with a right click still opens it.
TEST_CASE("UI packs (modern): a right click on a target's or the pet's buff opens the buff menu") {
    test::ScratchDir scratch("ui_pack_buff_menu_test");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        auto* L = s.lua.state();
        auto run = [&](const char* code) {
            const int rc = luaL_dostring(L, code);
            INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
            REQUIRE(rc == LUA_OK);
            const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_settop(L, 0);
            return result;
        };
        // A target and a pet with one buff each, and the menu's rows recorded: the pick is the row that acts.
        run(R"lua(
targetShown, petShown = true, true
targetIcon, petIcon = nil, nil
menuLabels, menuPick, menuPicked, shownSpell, blocked, removals = {}, nil, nil, nil, {}, {}
petBeneficial, petEntity, petSlot = true, 104, 19
local buffSlot, label, shown, gauge, menuItem, showSpell, setText, clickChild, windowButton =
  hs.BuffSlot, hs.Label, hs.WindowShown, hs.Gauge, ui.MenuItem, hs.ShowSpell, hs.SetWindowText, hs.ClickChild, hs.WindowButton
hs.BuffSlot = function(win, id, overlays, identity)
  if win == "TargetWindow" and id == "Buff0" then return 11, 60000, "Holy Armor", true end
  if win == "PetInfoWindow" and id == "PetBuff0" then
    local removable = identity and petBeneficial
    if petBeneficial then
      return 11, 60000, "Holy Armor", true, 1, removable and petEntity or nil, removable and petSlot or nil
    end
    return 12, 60000, "Test Slow", false, 0
  end
  return buffSlot(win, id, overlays, identity)
end
hs.Label = function(n) if n == 28 then return "a rat" end return label(n) end
hs.WindowShown = function(win)
  if win == "TargetWindow" then return targetShown end
  if win == "PetInfoWindow" then return petShown end
  return shown(win)
end
hs.Gauge = function(k)
  if k == 6 then return 1, 0, 100 end
  if k == 16 then return 1, "Pet", 100 end
  if k == 27 or k == 41 or k == 149 then return 0, "", -1 end
  return gauge(k)
end
hs.ShowSpell = function(id) shownSpell = id end
hs.SetWindowText = function(win, id, text)
  if win == "BlockedPetBuffWnd" then blocked.edit = id .. "=" .. text end
  return setText(win, id, text)
end
hs.ClickChild = function(win, id, button)
  if win == "BlockedPetBuffWnd" then blocked.add = id .. ":" .. tostring(button); return true end
  return clickChild(win, id, button)
end
hs.WindowButton = function(win, id, message)
  if win == "PetInfoWindow" then removals[#removals + 1] = id .. ":" .. tostring(message); return true end
  return windowButton(win, id, message)
end
ui.MenuItem = function(text, ...)
  menuLabels[#menuLabels + 1] = text
  if text == menuPick then menuPicked = text; return true end
  return menuItem(text, ...)
end
local button = ui.InvisibleButton
ui.InvisibleButton = function(id, ...)
  local hit = button(id, ...)
  if id == "##tbBuff0" then targetIcon = { ui.GetItemRect() } end
  if id == "##PetBuff0" then petIcon = { ui.GetItemRect() } end
  return hit
end
)lua");
        s.frames(3);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(run("return tostring(targetIcon ~= nil and petIcon ~= nil)") == "true");
        auto centre = [&](const char* name) {
            lua_getglobal(L, name);
            float r[4]{};
            for (int i = 0; i < 4; ++i) {
                lua_rawgeti(L, -1, i + 1);
                r[i] = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
            lua_settop(L, 0);
            return ImVec2((r[0] + r[2]) / 2, (r[1] + r[3]) / 2);
        };
        // The mouse moves onto the icon and the button goes down in the same frame: the frame before hovered
        // something else, so an icon that lets a later item lie over it would lose the click to the frame.
        auto press = [&](ImVec2 at) {
            auto& io = ImGui::GetIO();
            io.AddMousePosEvent(at.x, at.y);
            io.AddMouseButtonEvent(1, true);
            s.frames(1);
        };
        auto release = [&] {
            ImGui::GetIO().AddMouseButtonEvent(1, false);
            s.frames(1);
        };
        auto pressLeft = [&](ImVec2 at) {
            auto& io = ImGui::GetIO();
            io.AddMousePosEvent(at.x, at.y);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
        };
        auto hover = [&](ImVec2 at) {
            ImGui::GetIO().AddMousePosEvent(at.x, at.y);
            s.frames(1);
        };
        auto releaseLeft = [&] {
            ImGui::GetIO().AddMouseButtonEvent(0, false);
            s.frames(1);
        };
        auto closeMenu = [&] {
            ImGui::ClosePopupsExceptModals();
            s.frames(1);
            run("menuPick, menuPicked, menuLabels = nil, nil, {}");
        };
        // Alt + left click shows the buff's spell display, not its menu
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Alt, true);
        hover(centre("targetIcon")); // the icon's hit box is under the frame's own: hover it before the click
        pressLeft(centre("targetIcon"));
        CHECK(run("return tostring(shownSpell)") == "11");
        releaseLeft();
        hover(centre("petIcon"));
        pressLeft(centre("petIcon"));
        CHECK(run("return tostring(shownSpell)") == "11");
        releaseLeft();
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Alt, false);
        CHECK(run("return tostring(next(menuLabels) == nil)") == "true");
        // back off the icons, so the first-hover clicks below start as they did
        ImGui::GetIO().AddMousePosEvent(-1000, -1000);
        s.frames(2);
        // the target's buff: Spell Info, and the frame's menu stays shut
        run("menuPick = 'Spell Info'");
        press(centre("targetIcon"));
        CHECK(run("return tostring(shownSpell)") == "11");
        CHECK(run("return table.concat(menuLabels, '|')") == "Spell Info");
        run("menuPick = nil");
        release();
        closeMenu();
        // Alt with a right click still opens the frame's own menu
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Alt, true);
        press(centre("targetIcon"));
        CHECK(run("return menuLabels[1]") == "Lock this frame");
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Alt, false);
        release();
        closeMenu();
        // the pet's buff: Add to Blocked Pet Spells, on the pet's own list
        run("menuPick = 'Add to Blocked Pet Spells'");
        press(centre("petIcon"));
        CHECK(run("return blocked.edit") == "BW_EditSpellToBlockFromPet=11");
        CHECK(run("return blocked.add") == "BW_AddSpellToBlockFromPet:left");
        CHECK(run("return table.concat(menuLabels, '|')") == "Spell Info|Add to Blocked Pet Spells|Remove");
        run("menuPick = nil");
        release();
        closeMenu();
        run("menuPick = 'Remove'");
        press(centre("petIcon"));
        CHECK(run("return table.concat(removals, '|')") == "PetBuff0:3");
        run("menuPick = nil");
        release();
        closeMenu();

        // The same spell under the same display icon is a different effect after either change.
        for (const char* change : {"petEntity = 105", "petSlot = 20"}) {
            press(centre("petIcon"));
            CHECK(run("return menuLabels[#menuLabels]") == "Remove");
            run(change);
            run("menuPick = 'Remove'");
            release();
            CHECK(run("return menuPicked") == "Remove");
            CHECK(run("return table.concat(removals, '|')") == "PetBuff0:3");
            closeMenu();
        }

        run("petBeneficial, menuPick = false, 'Remove'");
        press(centre("petIcon"));
        CHECK(run("return table.concat(menuLabels, '|')") == "Spell Info|Add to Blocked Pet Spells");
        CHECK(run("return table.concat(removals, '|')") == "PetBuff0:3");
        release();
        closeMenu();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): buff tray manager preserves the default layout and old slot settings") {
    test::ScratchDir scratch("ui_pack_buff_tray_slots");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "modern");
        auto* L = s.lua.state();
        lua_pushcfunction(L, [](lua_State* state) {
            const auto* window = ImGui::GetCurrentWindowRead();
            const std::string_view name = window ? window->Name : "";
            if (name.ends_with("###modern.BuffWindow")) lua_pushliteral(state, "BuffWindow");
            else if (name.ends_with("###modern.ShortDurationBuffWindow")) lua_pushliteral(state, "ShortDurationBuffWindow");
            else lua_pushnil(state);
            return 1;
        });
        lua_setglobal(L, "testTrayWindow");
        auto run = [&](const char* code) {
            const int rc = luaL_dostring(L, code);
            INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
            REQUIRE(rc == LUA_OK);
            const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_settop(L, 0);
            return result;
        };
        run(R"lua(
hs.ShowWindow('BuffWindow', true)
hs.ShowWindow('ShortDurationBuffWindow', true)
shownSpell = nil
hs.ShowSpell = function(id) shownSpell = id end
ui.SetSetting('hud.pos.BuffWindow', '600,160')
ui.SetSetting('hud.pos.ShortDurationBuffWindow', '600,480')
ui.SetSetting('hud.perRow.BuffWindow', 3)
local names = {
  BuffWindow = { Buff2 = 'Spirit of Wolf', Buff4 = 'Holy Armor', Buff5 = 'Clarity' },
  ShortDurationBuffWindow = { Buff0 = 'Chorus of the Singing Grove', Buff1 = 'Psalm' },
}
local slot, button, textColored, menuItem = hs.BuffSlot, ui.InvisibleButton, ui.TextColored, ui.MenuItem
local drawText, drawRect = ui.DrawText, ui.DrawRectFilled
hs.BuffSlot = function(win, id, overlays)
  local name = names[win] and names[win][id]
  if name then
    local detrimental = win == 'BuffWindow' and id == 'Buff4'
    local duration = shortDebuff and detrimental and 7000 or id == 'Buff0' and 43000 or 60000
    return 11, duration, name, not detrimental
  end
  return slot(win, id, overlays)
end
buffRects, songRects, menuRows = {}, {}, {}
function clearTrayDraws()
  trayText = { BuffWindow = {}, ShortDurationBuffWindow = {} }
  trayPanel = {}
  trayFills = { BuffWindow = {}, ShortDurationBuffWindow = {} }
end
clearTrayDraws()
ui.InvisibleButton = function(id, ...)
  local pressed = button(id, ...)
  local n = tonumber(id:match('^##Buff(%d+)$'))
  local tray = n and testTrayWindow()
  if tray == 'BuffWindow' then
    buffRects[n] = { ui.GetItemRect() }
    local _, h = ui.GetWindowSize()
    trayHeight = h
  elseif tray == 'ShortDurationBuffWindow' then
    songRects[n] = { ui.GetItemRect() }
  end
  return pressed
end
ui.TextColored = function(r, g, b, a, label)
  if type(label) == 'string' and label:find('^Spirit of Wolf') then tooltip = label end
  return textColored(r, g, b, a, label)
end
ui.MenuItem = function(label, ...)
  menuRows[label] = true
  if label == pick then
    pick = nil
    ui.CloseCurrentPopup()
    return true
  end
  return menuItem(label, ...)
end
ui.DrawText = function(x, y, r, g, b, a, text, ...)
  local tray = testTrayWindow()
  if tray then trayText[tray][text] = { x, y } end
  return drawText(x, y, r, g, b, a, text, ...)
end
ui.DrawRectFilled = function(x0, y0, x1, y1, ...)
  local tray = testTrayWindow()
  if tray then
    local x, y = ui.GetWindowPos()
    local w, h = ui.GetWindowSize()
    if x0 == x and y0 == y and x1 == x + w and y1 == y + h then trayPanel[tray] = true end
    local r, g, b = ...
    local color = string.format('%02x%02x%02x', math.floor(r * 255 + 0.5), math.floor(g * 255 + 0.5), math.floor(b * 255 + 0.5))
    local rows = trayFills[tray][color] or {}
    rows[#rows + 1] = (y0 + y1) / 2
    trayFills[tray][color] = rows
  end
  return drawRect(x0, y0, x1, y1, ...)
end
)lua");
        auto point_at_buff = [&](bool song = false) {
            REQUIRE(luaL_dostring(L, song ? "return songRects[0][1] + 10, songRects[0][2] + 10"
                                          : "return buffRects[2][1] + 10, buffRects[2][2] + 10") == LUA_OK);
            io.AddMousePosEvent(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
            lua_settop(L, 0);
        };
        auto choose = [&](const char* label, bool song = false) {
            run((std::string("pick = '") + label + "'").c_str());
            point_at_buff(song);
            io.AddKeyEvent(ImGuiMod_Alt, true);
            io.AddMouseButtonEvent(1, true);
            s.frames(1);
            CHECK(run("return tostring(pick == nil)") == "true");
            io.AddMouseButtonEvent(1, false);
            io.AddKeyEvent(ImGuiMod_Alt, false);
            ImGui::ClosePopupsExceptModals();
            run("buffRects = {}");
            s.frames(2);
        };
        auto title = [&] {
            run("tooltip = nil");
            point_at_buff();
            s.frames(2);
            return run("return tooltip");
        };
        auto use_legacy = [&](const char* key, const char* value, bool song = false) {
            const char* window = song ? "ShortDurationBuffWindow" : "BuffWindow";
            run((std::string("ui.SetSetting('hud.") + key + "." + window + "', '" + value + "')").c_str());
            s.frames(2);
        };
        s.frames(3);
        REQUIRE(run(R"lua(
local a, b, c = buffRects[2], buffRects[4], buffRects[5]
compactX, compactY, compactHeight, pitch = a[1], a[2], trayHeight, a[1] - b[1]
local d, e = songRects[0], songRects[1]
return tostring(pitch == 38 and a[3] - a[1] == 34 and b[1] - c[1] == pitch and a[2] == b[2] and a[2] == c[2]
  and d[3] - d[1] == 26 and d[1] - e[1] == 30 and d[2] == e[2])
)lua") == "true");
        CHECK(title() == "Spirit of Wolf");
        // Alt + left click on an icon shows its spell display, without opening the buff menu
        run("shownSpell, menuRows = nil, {}");
        point_at_buff();
        io.AddKeyEvent(ImGuiMod_Alt, true);
        io.AddMouseButtonEvent(0, true);
        s.frames(1);
        io.AddMouseButtonEvent(0, false);
        io.AddKeyEvent(ImGuiMod_Alt, false);
        s.frames(2);
        CHECK(run("return tostring(shownSpell)") == "11");
        CHECK(run("return tostring(next(menuRows) == nil)") == "true");
        CHECK(run(R"lua(
local buffs, songs = trayText.BuffWindow, trayText.ShortDurationBuffWindow
return tostring(buffs['1m'] and songs['1m'] and not buffs['Spirit of Wolf'] and not songs['Chorus of the Singing Grove']
  and not buffs['#3'] and not buffs.Buffs and not songs.Songs
  and not trayPanel.BuffWindow and not trayPanel.ShortDurationBuffWindow)
)lua") == "true");

        use_legacy("showSlotNumbers", "1");
        CHECK(run("return ui.GetSetting('hud.showSlotNumbers.BuffWindow')") == "1");
        CHECK(run("return tostring(buffRects[2][1] == compactX and trayHeight == compactHeight)") == "true");
        CHECK(title() == "Spirit of Wolf - Slot 3");
        use_legacy("showSlotNumbers", "0");

        use_legacy("showEmptySlots", "1");
        CHECK(run("return ui.GetSetting('hud.showEmptySlots.BuffWindow')") == "1");
        CHECK(run(R"lua(
local a, b, c = buffRects[2], buffRects[4], buffRects[5]
return tostring(a[1] == compactX - 2 * pitch and a[2] == compactY
  and b[1] == compactX - pitch and b[2] > compactY and c[1] == a[1] and c[2] == b[2]
  and trayHeight - compactHeight == b[2] - compactY
  and buffRects[0] == nil and buffRects[1] == nil and buffRects[3] == nil)
)lua") == "true");
        CHECK(title() == "Spirit of Wolf");
        use_legacy("showEmptySlots", "0");

        // A bare right click keeps the spell actions. Both routes open the consolidated manager.
        run("menuRows = {}; pick = 'Window options'");
        point_at_buff();
        io.AddMouseButtonEvent(1, true);
        s.frames(1);
        io.AddMouseButtonEvent(1, false);
        s.frames(2);
        CHECK(run("return tostring(pick == nil and menuRows['Spell Info'] and menuRows.Remove"
                  " and hs.UI.windows.Shown('BuffSongBarManagerWindow'))") == "true");
        ImGui::ClosePopupsExceptModals();
        run("hs.ShowWindow('BuffSongBarManagerWindow', false)");
        s.frames(2);
        choose("Buff & Song Bar Manager");
        CHECK(run("return tostring(hs.UI.windows.Shown('BuffSongBarManagerWindow'))") == "true");
        run("hs.ShowWindow('BuffSongBarManagerWindow', false)");
        s.frames(2);

        ImGuiWindow* buffs = ImGui::FindWindowByName("Buffs###modern.BuffWindow");
        ImGuiWindow* songs = ImGui::FindWindowByName("Songs###modern.ShortDurationBuffWindow");
        REQUIRE(buffs);
        REQUIRE(songs);
        const ImVec2 defaultSize = buffs->Size;
        const ImVec2 songSize = songs->Size;
        auto drag = [&](ImVec2 start, float dx, float dy) {
            io.AddMousePosEvent(start.x, start.y);
            s.frames(2);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            for (int i = 1; i <= 4; ++i) {
                io.AddMousePosEvent(start.x + dx * static_cast<float>(i) / 4,
                                    start.y + dy * static_cast<float>(i) / 4);
                s.frames(1);
            }
            io.AddMouseButtonEvent(0, false);
            io.AddMousePosEvent(-1000, -1000);
            s.frames(3);
        };
        auto leftEdge = [&] { return ImVec2(buffs->Pos.x + 2, buffs->Pos.y + buffs->Size.y / 2); };
        auto bottomEdge = [&] { return ImVec2(buffs->Pos.x + buffs->Size.x / 2, buffs->Pos.y + buffs->Size.y - 2); };
        drag(leftEdge(), 40, 0);
        CHECK(run("return ui.GetSetting('hud.size.BuffWindow') or ''") == "");
        CHECK(buffs->Size.x == defaultSize.x);
        CHECK(buffs->Size.y == defaultSize.y);

        use_legacy("buffResize", "1");
        CHECK(run("return ui.GetSetting('hud.buffResize.BuffWindow')") == "1");
        const float anchoredRight = buffs->Pos.x + buffs->Size.x;
        drag(leftEdge(), 40, 0);
        const auto manualSize = run("return ui.GetSetting('hud.size.BuffWindow') or ''");
        REQUIRE_FALSE(manualSize.empty());
        CHECK(buffs->Size.x < defaultSize.x);
        CHECK(buffs->Size.y > defaultSize.y);
        CHECK(buffs->Pos.x + buffs->Size.x == doctest::Approx(anchoredRight).epsilon(0.002));
        CHECK(songs->Size.x == songSize.x);
        CHECK(songs->Size.y == songSize.y);
        run("ui.SetSetting('hud.lock.BuffWindow', '1')");
        drag(leftEdge(), -30, 0);
        CHECK(run("return ui.GetSetting('hud.size.BuffWindow')") == manualSize);
        CHECK(buffs->Pos.x + buffs->Size.x == doctest::Approx(anchoredRight).epsilon(0.002));
        run("ui.SetSetting('hud.lock.BuffWindow', '0')");
        use_legacy("buffResize", "0");
        const ImVec2 wrapped = buffs->Size;
        drag(leftEdge(), -30, 0);
        CHECK(run("return ui.GetSetting('hud.size.BuffWindow')") == manualSize);
        CHECK(buffs->Size.x == wrapped.x);
        CHECK(buffs->Size.y == wrapped.y);
        choose("Reset size");
        CHECK(run("return ui.GetSetting('hud.size.BuffWindow') or ''") == "");
        CHECK(buffs->Size.x == defaultSize.x);
        CHECK(buffs->Size.y == defaultSize.y);

        use_legacy("buffLayout", "vertical");
        CHECK(run("return ui.GetSetting('hud.buffLayout.BuffWindow')") == "vertical");
        CHECK(run(R"lua(
local a, b, c = buffRects[2], buffRects[4], buffRects[5]
return tostring(a[1] == b[1] and b[1] == c[1] and a[2] < b[2] and b[2] < c[2]
  and songRects[0][2] == songRects[1][2])
)lua") == "true");
        use_legacy("buffResize", "1");
        drag(bottomEdge(), 0, -43);
        CHECK(run(R"lua(
local a, b, c = buffRects[2], buffRects[4], buffRects[5]
return tostring(a[1] == b[1] and c[1] < a[1] and a[2] < b[2] and c[2] == a[2])
)lua") == "true");

        use_legacy("buffNames", "1");
        use_legacy("buffSlotBadges", "1");
        use_legacy("buffHideTime", "1");
        use_legacy("buffTitleBar", "1");
        CHECK(run("return ui.GetSetting('hud.buffNames.BuffWindow')") == "1");
        CHECK(run("return ui.GetSetting('hud.buffSlotBadges.BuffWindow')") == "1");
        CHECK(run("return ui.GetSetting('hud.buffHideTime.BuffWindow')") == "1");
        CHECK(run("return ui.GetSetting('hud.buffTitleBar.BuffWindow')") == "1");
        run("clearTrayDraws()");
        s.frames(2);
        CHECK(run(R"lua(
local buffs, songs = trayText.BuffWindow, trayText.ShortDurationBuffWindow
return tostring(buffs['Spirit of Wolf'] and buffs['#3'] and buffs.Buffs and not buffs['1m']
  and songs['1m'] and not songs['Chorus of the Singing Grove'] and not songs.Songs and not trayPanel.BuffWindow)
)lua") == "true");
        use_legacy("buffBackground", "1");
        CHECK(run("return ui.GetSetting('hud.buffBackground.BuffWindow')") == "1");
        use_legacy("buffTitleBar", "0");
        run("clearTrayDraws()");
        s.frames(2);
        CHECK(run("return tostring(trayPanel.BuffWindow and not trayText.BuffWindow.Buffs"
                  " and not trayPanel.ShortDurationBuffWindow)") == "true");

        // Songs can opt into a named horizontal ribbon while Buffs stays a vertical list.
        use_legacy("buffNames", "1", true);
        run("clearTrayDraws()");
        s.frames(2);
        CHECK(run(R"lua(
local a, b = songRects[0], songRects[1]
return tostring(a[1] > b[1] and a[2] == b[2] and ui.GetSetting('hud.buffLayout.BuffWindow') == 'vertical')
)lua") == "true");
        CHECK(run(R"lua(
local text = trayText.ShortDurationBuffWindow
local timer, lines = text['43s'], {}
if not timer then return 'false' end
for label, pos in pairs(text) do
  if pos[1] == timer[1] and pos[2] < timer[2] then lines[#lines + 1] = { label, pos[2] } end
end
table.sort(lines, function(a, b) return a[2] < b[2] end)
return tostring(#lines == 2 and lines[1][1] .. ' ' .. lines[2][1] == 'Chorus of the Singing Grove')
)lua") == "true");
        run(R"lua(
assert(modern_buff_config.Write('BuffWindow', modern_buff_config.Preset('BuffWindow', 'Numbered Spell List')))
clearTrayDraws()
)lua");
        s.frames(2);
        CHECK(run(R"lua(
local buffs, songs = trayText.BuffWindow, trayText.ShortDurationBuffWindow
return tostring(buffs['3'] and buffs['5'] and buffs['6'] and not buffs['4'] and not buffs['1m']
  and buffs['Spirit of Wolf'] and buffs['Holy Armor'] and songs['43s'] ~= nil)
)lua") == "true");
        run(R"lua(
local C = modern_buff_config
local buffs, songs = C.Preset('BuffWindow', 'Full-Width Countdown'), C.Preset('ShortDurationBuffWindow', 'Full-Width Countdown')
buffs.highlight, buffs.trackFillSource, buffs.good, buffs.bad = false, 'status', '#295fbd', '#bf2f41'
songs.trackFillSource, songs.trackFill = 'fixed', '#475917'
assert(C.Write('BuffWindow', buffs) and C.Write('ShortDurationBuffWindow', songs))
function fillOnRow(tray, color, rect)
  for _, y in ipairs(trayFills[tray][color] or {}) do if y >= rect[2] and y <= rect[4] then return true end end
  return false
end
clearTrayDraws()
)lua");
        s.frames(2);
        CHECK(run(R"lua(
return tostring(fillOnRow('BuffWindow', '295fbd', buffRects[2])
  and fillOnRow('BuffWindow', 'bf2f41', buffRects[4])
  and fillOnRow('ShortDurationBuffWindow', '475917', songRects[0])
  and not trayFills.ShortDurationBuffWindow['295fbd']
  and not trayFills.ShortDurationBuffWindow['bf2f41'])
)lua") == "true");
        run(R"lua(
shortDebuff = true
local C = modern_buff_config
local buffs = C.Read('BuffWindow')
buffs.trackWarn, buffs.warnColor = true, '#e5b436'
assert(C.Write('BuffWindow', buffs))
clearTrayDraws()
)lua");
        s.frames(2);
        CHECK(run(R"lua(
return tostring(fillOnRow('BuffWindow', '295fbd', buffRects[2])
  and fillOnRow('BuffWindow', 'e5b436', buffRects[4])
  and not trayFills.BuffWindow['bf2f41'])
)lua") == "true");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Find my cursor: Modern restores its own Accessibility tab and shares settings with login") {
    test::ScratchDir scratch("ui_pack_find_cursor");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(),
                                                                      ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    auto options = game::load_accessibility(Config{});
    Session s(dir, "modern");
    int capture = 0, renewals = 0;
    std::string hotkey = "Alt+F7";
    s.host.find_option = [&](std::string_view name) -> std::optional<int> {
        if (name == "cursor_hotkey_capture") return capture;
        return game::accessibility_option(options, name);
    };
    s.host.option_choices = [&](std::string_view name) {
        return name == "cursor_hotkey" ? std::vector<std::string>{hotkey} : std::vector<std::string>{};
    };
    s.host.set_option = [&](std::string_view name, int value) {
        if (name == "cursor_hotkey_capture" && value == 2) ++renewals;
        else if (name == "cursor_hotkey_capture") capture = value;
        else if (name == "cursor_hotkey" && value == 0) hotkey = "Ctrl+Shift+L";
        else game::set_accessibility_option(options, name, value);
    };
    REQUIRE(s.lua.set_setting("options.section", "Cursor"));
    auto* L = s.lua.state();
    REQUIRE(luaL_dostring(L, R"lua(
        local checkbox, slider, button, text = ui.Checkbox, ui.SliderInt, ui.Button, ui.TextWrapped
        seenText = {}
        ui.TextWrapped = function(label, ...)
            seenText[label] = true
            return text(label, ...)
        end
        ui.Button = function(label, ...)
            local clicked = button(label, ...)
            if label == press then press = nil return true end
            if press and label:match("##(.+)$") == press then press = nil return true end
            return clicked
        end
        ui.Checkbox = function(label, ...)
            local value, changed = checkbox(label, ...)
            if toggle and label:match("##(.+)$") == toggle then toggle = nil return not value, true end
            return value, changed
        end
        ui.SliderInt = function(label, ...)
            local value, changed = slider(label, ...)
            if label == "##cursor_size" then
                seenSize = value
                if resize then resize = nil return 225, true end
            end
            return value, changed
        end
        hs.ShowWindow("OptionsWindow", true)
    )lua") == LUA_OK);
    s.frames(3);
    REQUIRE(luaL_dostring(L, "assert(seenText['Find My Cursor'] and not seenText['Con Labels'] and seenSize == nil);"
                             "press = 'General##options-access'") == LUA_OK);
    s.frames(2);
    CHECK(s.lua.setting("options.section") == "Accessibility");
    REQUIRE(luaL_dostring(L, "seenText = {}") == LUA_OK);
    s.frames(1);
    REQUIRE(luaL_dostring(L, "assert(seenText['Con Labels'] and not seenText['Find My Cursor']);"
                             "press = 'Cursor##options-access'") == LUA_OK);
    s.frames(2);
    CHECK(s.lua.setting("options.section") == "Cursor");
    REQUIRE(luaL_dostring(L, "assert(seenText['Find My Cursor']); toggle = 'find_cursor'") == LUA_OK);
    s.frames(2);
    REQUIRE(game::accessibility_option(options, "find_cursor") == 1);
    REQUIRE(luaL_dostring(L, "assert(seenSize == 150); resize = true; toggle = 'cursor_outline'") == LUA_OK);
    s.frames(2);
    CHECK(game::accessibility_option(options, "cursor_size") == 225);
    CHECK(game::accessibility_option(options, "cursor_outline") == 0);
    REQUIRE(luaL_dostring(L, "assert(seenText['Alt+F7']); press = 'cursor_hotkey_capture'") == LUA_OK);
    s.frames(2);
    REQUIRE(capture == 1);
    CHECK(renewals > 0);
    capture = 2;
    s.frames(2);
    REQUIRE(luaL_dostring(L, "assert(seenText['Key unavailable. Try another or press Esc.']);"
                             "press = 'cursor_hotkey_capture'") == LUA_OK);
    s.frames(2);
    CHECK(capture == 0);
    CHECK(hotkey == "Alt+F7");

    s.api.show("OptionsWindow", false);
    s.host.in_game = s.host.ui_ready = false;
    REQUIRE(luaL_dostring(L, "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame;"
                           "ui.SetSetting('test.login', 'settings'); seenSize = nil; toggle = 'cursor_outline';"
                           "seenText = {}") == LUA_OK);
    ui::LoginView login;
    login.game_folders = {{"/games/rof2", false, true}};
    s.host.login = &login;
    s.frames(3);
    CHECK(game::accessibility_option(options, "cursor_outline") == 1);
    REQUIRE(luaL_dostring(L, "assert(seenText['Alt+F7']); press = 'cursor_hotkey_capture'") == LUA_OK);
    renewals = 0;
    s.frames(2);
    REQUIRE(capture == 1);
    CHECK(renewals > 0);
    capture = 0;
    hotkey = "Shift+F8";
    s.frames(2);
    REQUIRE(luaL_dostring(L, "assert(seenText['Shift+F8']); press = 'cursor_hotkey_reset'") == LUA_OK);
    s.frames(2);
    CHECK(hotkey == "Ctrl+Shift+L");
    REQUIRE(luaL_dostring(L, "assert(seenSize == 225); toggle = 'find_cursor'") == LUA_OK);
    s.frames(2);
    CHECK(game::accessibility_option(options, "find_cursor") == 0);
    CHECK(game::accessibility_option(options, "cursor_size") == 225);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (modern): Accessibility opens Color Vision without enabling it") {
    test::ScratchDir scratch("ui_pack_colour_vision");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(),
                                                                      ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    using Mode = game::ColourVision;
    auto options = game::load_accessibility(Config{});
    int writes = 0;
    Session s(dir, "modern");
    s.host.find_option = [&](std::string_view name) { return game::accessibility_option(options, name); };
    s.host.set_option = [&](std::string_view name, int value) {
        if (game::set_accessibility_option(options, name, value)) ++writes;
    };
    REQUIRE(s.lua.set_setting("options.section", "ColourVision"));
    auto* L = s.lua.state();
    auto run = [&](const char* code) {
        const auto rc = luaL_dostring(L, code);
        INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
    };
    // Draw the shipped controls, supplying one activation at a time independent of the panel's scroll position.
    run(R"lua(
        local button, checkbox, selectable = ui.Button, ui.Checkbox, ui.Selectable
        local function activate(label)
            if press and label:gsub("##.*$", "") == press then press = nil return true end
        end
        ui.Selectable = function(label, selected, ...)
            if label == "Accessibility##options-page" then onAccessibility = selected end
            return selectable(label, selected, ...)
        end
        ui.Button = function(label, ...)
            local clicked = button(label, ...)
            return activate(label) or clicked
        end
        ui.Checkbox = function(label, value, ...)
            if label:find("Enable Color Vision", 1, true) then enabled = value end
            if label == "##con_labels" then sawGeneral = true end
            local current, changed = checkbox(label, value, ...)
            if activate(label) then return not value, true end
            return current, changed
        end
        hs.ShowWindow("OptionsWindow", true)
    )lua");
    auto press = [&](const char* label) {
        CAPTURE(label);
        lua_pushstring(L, label);
        lua_setglobal(L, "press");
        s.frames(2);
        run("assert(press == nil)");
    };
    s.frames(3);
    run("assert(onAccessibility and enabled == false and not sawGeneral)");
    press("General");
    CHECK(s.lua.setting("options.section") == "Accessibility");
    run("assert(sawGeneral); enabled = nil");
    press("Color Vision");
    CHECK(s.lua.setting("options.section") == "ColourVision");
    // Comparing the sample and choosing a preset while off must not change any setting.
    press("Original");
    press("Grayscale");
    press("Tritanopia");
    run("assert(enabled == false)");
    CHECK(writes == 0);
    CHECK(options.colour_vision == Mode::Off);

    press("Enable Color Vision");
    run("assert(enabled)");
    CHECK(options.colour_vision == Mode::Tritanopia);
    for (const auto& [label, mode] : {std::pair{"Protanopia", Mode::Protanopia},
                                      std::pair{"Tritanopia", Mode::Tritanopia},
                                      std::pair{"High contrast", Mode::HighContrast},
                                      std::pair{"Deuteranopia", Mode::Deuteranopia}}) {
        press(label);
        CHECK(options.colour_vision == mode);
    }
    press("Chat colors");
    CHECK_FALSE(options.vision_chat);
    CHECK(options.vision_ring);
    press("Target ring colors");
    CHECK_FALSE(options.vision_ring);
    press("Ring and bar patterns");
    CHECK_FALSE(options.vision_patterns);
    CHECK(options.vision_symbols);
    press("Channel and status symbols");
    CHECK_FALSE(options.vision_symbols);
    CHECK(options.colour_vision == Mode::Deuteranopia);
    press("Enable Color Vision");
    CHECK(options.colour_vision == Mode::Off);
    run("assert(enabled == false)");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (modern): Accessibility edits speech rules and tests a voice without enabling chat") {
    test::ScratchDir scratch("ui_pack_chat_speech");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(),
                                                                      ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    game::ChatSpeech rules;
    std::vector<std::string> voices;
    int tests = 0, stops = 0;
    Session s(dir, "modern");
    s.host.find_option = [&](std::string_view key) -> std::optional<int> {
        if (key == "speech_voice") return rules.voice_index(voices);
        return rules.option(key);
    };
    s.host.option_choices = [&](std::string_view key) {
        return key == "speech_voice" ? voices : rules.choices(key);
    };
    s.host.set_option = [&](std::string_view key, int value) {
        if (key == "speech_test" && value) ++tests;
        else if (key == "speech_stop" && value) ++stops;
        else rules.set(key, value);
    };
    s.host.speech_text = [&](std::string_view key) { return rules.text(key); };
    s.host.set_speech_text = [&](std::string_view key, std::string_view value) { rules.set_text(key, value); };
    REQUIRE(s.lua.set_setting("options.section", "ChatSpeech"));
    s.lua.set_entry_scripts({"options.lua"});
    auto* L = s.lua.state();
    auto run = [&](const char* script) {
        const auto rc = luaL_dostring(L, script);
        INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
    };
    s.api.show("OptionsWindow", true);
    // Keep the filter editor on screen, and activate one shipped control per frame.
    run(R"lua(
        local size, select, text = ui.SetNextWindowSize, ui.Selectable, ui.TextWrapped
        local button, checkbox, combo, input = ui.Button, ui.Checkbox, ui.BeginCombo, ui.InputTextWithHint
        ui.SetNextWindowSize = function(w, h, cond) size(w, 740, cond) end
        ui.Selectable = function(label, selected, ...)
            if label == "Accessibility##options-page" then onAccessibility = selected end
            return select(label, selected, ...)
        end
        ui.TextWrapped = function(label, ...)
            if label == "No local voice available" then unavailable = true end
            return text(label, ...)
        end
        ui.BeginCombo = function(label, value, ...)
            if label == "##speech_voice" then voice = value end
            if label == "##speech_preset" then preset = value end
            return combo(label, value, ...)
        end
        ui.Button = function(label, ...)
            local hit = button(label, ...)
            if label == "Chat text-to-speech##options-access" then sawSpeechTab = true end
            if label == buttonPress then buttonPress = nil return true end
            return hit
        end
        ui.Checkbox = function(label, value, ...)
            local current, changed = checkbox(label, value, ...)
            if label == "##speech_enabled" and enable then enable = nil return not value, true end
            return current, changed
        end
        ui.InputTextWithHint = function(label, ...)
            local current, changed = input(label, ...)
            if label == "##speech_tell_names" and names then names = nil return "Lyra, Bram", true end
            return current, changed
        end
    )lua");
    s.frames(3);
    run("assert(onAccessibility and unavailable and preset == 'Raid focus')");
    CHECK_FALSE(rules.enabled);
    voices.emplace_back("Local fixture");
    run("buttonPress = 'Test voice'");
    s.frames(2);
    CHECK(tests == 1);
    run("assert(voice == 'Local fixture'); buttonPress = 'Stop##speech'");
    s.frames(2);
    CHECK(stops == 1);
    CHECK_FALSE(rules.enabled);
    run("hs.UI.settings.SetOption('speech_tell', 4); names = true");
    s.frames(2);
    run("assert(preset == 'Custom' and not names)");
    CHECK(rules.text("speech_tell_names") == "Lyra, Bram");
    CHECK_FALSE(rules.enabled);
    run("enable = true");
    s.frames(2);
    CHECK(rules.enabled);
    run("buttonPress = 'General##options-access'");
    s.frames(2);
    CHECK(s.lua.setting("options.section") == "Accessibility");
    run("buttonPress = 'Chat text-to-speech##options-access'");
    s.frames(2);
    CHECK(s.lua.setting("options.section") == "ChatSpeech");
    s.host.trusted_ui = false;
    run(R"lua(
        local settings = hs.UI.settings
        settings.SetOption("speech_enabled", 0)
        settings.SetOption("speech_test", 1)
        settings.SetSpeechText("speech_tell_names", "Someone else")
        assert(settings.SpeechText("speech_tell_names") == nil)
    )lua");
    CHECK(tests == 1);
    CHECK(rules.enabled);
    CHECK(rules.text("speech_tell_names") == "Lyra, Bram");
    s.host.trusted_ui = true;
    s.host.find_option = {}; // No speech service in a headless box.
    run("assert(sawSpeechTab); sawSpeechTab = false");
    s.frames(2);
    run("assert(not sawSpeechTab)");
    CHECK(s.lua.setting("options.section") == "Accessibility");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs: chat speech Options costs on the closed HUD and in the editor") {
    const bool benchmark = std::getenv("HAILSTONE_CHAT_SPEECH_BENCH") != nullptr;
    namespace sections = core::frame_sections;
    for (const std::string pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch("ui_pack_speech_costs");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack,
                 fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(),
                                                                               ImGui::DestroyContext);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        game::ChatSpeech rules;
        int voice_reads = 0, index_reads = 0;
        std::vector<std::string> voices;
        const auto load = [&](Session& page) {
            page.host.find_option = [&](std::string_view key) -> std::optional<int> {
                if (key != "speech_voice") return rules.option(key);
                ++index_reads;
                return voices.empty() ? -2 : rules.voice_index(voices);
            };
            page.host.option_choices = [&](std::string_view key) {
                if (key != "speech_voice") return rules.choices(key);
                ++voice_reads;
                return voices;
            };
            page.host.speech_text = [&](std::string_view key) { return rules.text(key); };
            REQUIRE(page.lua.set_setting("options.section", pack == "modern" ? "ChatSpeech" : "Interface"));
            page.lua.set_entry_scripts({"options.lua"});
            page.api.show("OptionsWindow", false);
            page.frames(3);
            REQUIRE(voice_reads == 0);
            REQUIRE(index_reads == 0);
        };
        const auto open = [&](Session& page) {
            page.api.show("OptionsWindow", true);
            if (pack != "gamepad") return;
            // Expand the real settings row once. Restore the uninstrumented controls before warm-up.
            REQUIRE(luaL_dostring(page.lua.state(), R"lua(
                local push, button, target = ui.PushID, ui.InvisibleButton
                ui.PushID = function(id, ...)
                    target = id == "speech-settings"
                    return push(id, ...)
                end
                ui.InvisibleButton = function(id, ...)
                    local hit = button(id, ...)
                    if target and id == "##row" then
                        ui.PushID, ui.InvisibleButton = push, button
                        return true
                    end
                    return hit
                end
            )lua") == LUA_OK);
        };
        {
            Session first(dir, pack);
            load(first);
            open(first);
            first.frames(6);
            REQUIRE(voice_reads == 1); // Start discovery only once, even while it takes several frames.
            for (int i = 0; i < 256; ++i) voices.push_back("Local voice " + std::to_string(i));
            rules.voice = voices.back();
            first.frames(6);
            REQUIRE(voice_reads == 2); // Copy the published list only on the transition to ready.
            first.api.show("OptionsWindow", false);
            first.frames(2);
            first.api.show("OptionsWindow", true);
            first.frames(3);
            REQUIRE(voice_reads == 2);
            REQUIRE(first.lua.load_status().errors.empty());
        }
        // A replacement pack gets a fresh Lua state. Its worker already has all the voices.
        voice_reads = index_reads = 0;
        Session s(dir, pack);
        load(s);
        const auto measure = [&](const std::string& label, bool editing) {
            if (!benchmark) return;
            constexpr int frames = 60;
            constexpr std::string_view name = "Lua window Options";
            s.frames(30);
            sections::take();
            sections::take_bytes();
            voice_reads = index_reads = 0;
            for (int i = 0; i < frames; ++i) {
                if (editing) rules.set("speech_preset", i % 2);
                s.frames(1);
            }
            double ms = 0;
            std::size_t bytes = 0;
            for (const auto& [key, cost] : sections::take()) if (key == name) ms += cost;
            for (const auto& [key, cost] : sections::take_bytes()) if (key == name) bytes += cost;
            REQUIRE(s.lua.load_status().errors.empty());
            REQUIRE(voice_reads == 0);
            REQUIRE(index_reads == (s.api.shown("OptionsWindow") ? frames : 0));
            MESSAGE(pack << " Options " << label << " " << bytes / frames << " B/frame, " << ms * 1000 / frames
                         << " us/frame");
        };
        measure("closed", false);
        open(s);
        s.frames(5);
        REQUIRE(voice_reads == 1);
        REQUIRE(index_reads > 1);
        REQUIRE(s.lua.load_status().errors.empty());
        measure("Raid focus", false);
        measure("changing presets", true);
    }
}

TEST_CASE("UI packs (modern): Options global search edits settings and finds native editor rows") {
    test::ScratchDir scratch("ui_pack_options_search");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    constexpr int command = static_cast<int>(game::KeyCommand::INVENTORY);
    const auto command_string = game::command_label_eqstr(command);
    REQUIRE(command_string != 0);
    std::ofstream(dir / "game" / "eqstr_us.txt") << "EQST0002\n" << command_string
        << " Fixture Inventory Panel\n6300 Fixture Language Filter\n";
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern", dir / "modern",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(),
                                                                      ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Config config;
    app::ActionsUi actions(config, dir / "hailstone.ini");
    Session s(dir, "modern");
    s.host.actions = &actions;
    std::vector<int> volume_writes;
    int shoulder_offset = 25;
    int temporary_item_warning = 1;
    s.host.find_option = [&](std::string_view name) -> std::optional<int> {
        if (name == "shoulder_offset") return shoulder_offset;
        if (name == "temporary_item_warning") return temporary_item_warning;
        return name == "master" && !volume_writes.empty() ? volume_writes.back() : 0;
    };
    s.host.set_option = [&](std::string_view name, int value) {
        if (name == "master") volume_writes.push_back(value);
        if (name == "shoulder_offset") shoulder_offset = value;
        if (name == "temporary_item_warning") temporary_item_warning = value;
    };
    REQUIRE(s.lua.set_setting("options.section", "Graphics"));
    lua_State* L = s.lua.state();
    auto run = [&](const char* code) {
        const auto rc = luaL_dostring(L, code);
        INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
    };
    run(R"lua(
        optSearch, labels, headings, nav, addonReads, routePoints, oldControls = "", {}, {}, {}, 0, {}, {}
        function keyFilter()
            local choices, selected = hs.UI.windows.ComboInfo("OptionsWindow", "OKP_KeyboardFilterCombobox")
            return choices[selected + 1]
        end
        local input, text, wrapped, separator = ui.InputTextWithHint, ui.Text, ui.TextWrapped, ui.SeparatorText
        local slider, selectable = ui.SliderInt, ui.Selectable
        local button, check, combo = ui.Button, ui.Checkbox, ui.BeginCombo
        ui.InputTextWithHint = function(label, ...)
            local value, changed = input(label, ...)
            if label == "##optionssearch" then return optSearch, value ~= optSearch end
            return value, changed
        end
        ui.Text = function(label, ...)
            labels[label] = true
            if label == "Fixture Inventory Panel" or label == "Ping wheel" then keyCells = 0 end
            return text(label, ...)
        end
        ui.TextWrapped = function(label, ...)
            labels[label] = true
            return wrapped(label, ...)
        end
        ui.SeparatorText = function(label)
            headings[label] = true
            return separator(label)
        end
        ui.SliderInt = function(label, ...)
            local value, changed = slider(label, ...)
            if writeVolume and label == "##master" then
                writeVolume = false
                return 53, true
            end
            if writeShoulder and label == "##shoulder_offset" then
                local _, low, high = ...
                assert(low == 0 and high == 40)
                writeShoulder = false
                return 0, true
            end
            return value, changed
        end
        ui.Button = function(label, ...)
            local pressed = button(label, ...)
            if resetShoulder and label == "Default##shoulder_offset" then
                resetShoulder = false
                return true
            end
            if openDiagnostics and label == "Diagnostics (" .. hs.UI.settings.KeyDiagnosticCount() .. ")" then
                openDiagnostics = false
                return true
            end
            if label:find(" → ", 1, true) then
                local x0, y0, x1, y1 = ui.GetItemRect()
                routePoints[(label:gsub("##.*$", ""))] = { (x0 + x1) / 2, (y0 + y1) / 2 }
            end
            return pressed
        end
        ui.Checkbox = function(label, ...)
            if toggleWarning and label == "##temporary_item_warning" then
                toggleWarning = false
                return not check(label, ...), true
            end
            if label == "##show_invis_undead" or label == "##show_buff_timer" or label == "##use_tell_windows"
                or label == "Hide chat lines by text##textfilters" then oldControls[label] = true end
            return check(label, ...)
        end
        ui.BeginCombo = function(label, ...)
            if label == "##AllLuclinPcModelsOff" then assert((...) == "New Models") end
            if label == "##UseLuclinElementals" then assert((...) == "Old Models") end
            if label == "##map_pack" then oldControls[label] = true end
            return combo(label, ...)
        end
        ui.Selectable = function(label, ...)
            local clicked = selectable(label, ...)
            if label:match("##options%-page$") then nav[label] = true end
            if keyCells and label:match("##%d+_[23]$") then
                keyCells = keyCells + 1
                if captureAlternate and keyCells == 2 then
                    captureAlternate = false
                    return true
                end
            end
            return clicked
        end
        hs.PluginOptions = function()
            addonReads = addonReads + 1
            return { { plugin = "Demo Helper", owner = "plugin:demo", section = "Overlay", name = "on", label = "Enabled",
                       min = 0, max = 1, value = 0 } }
        end
        hs.ShowWindow("OptionsWindow", true)
    )lua");
    auto search = [&](const char* query) {
        lua_pushstring(L, query);
        lua_setglobal(L, "optSearch");
        run("labels, headings, keyCells, routePoints, oldControls = {}, {}, nil, {}, {}");
        s.frames(3);
    };
    search("");
    run(R"lua(
        assert(nav["Graphics & Display##options-page"])
        assert(nav["Audio##options-page"])
        assert(nav["Pings##options-page"])
        assert(nav["Addons##options-page"])
        assert(not labels["Master Volume"])
        assert(keyFilter() == "Movement")
        assert(addonReads == 0)
    )lua");
    // Leave the graphics page selected while finding and editing a setting on another page.
    run("writeVolume = true");
    search("master volume");
    run(R"lua(
        assert(labels["Master Volume"])
        assert(not labels["Field of View"])
    )lua");
    CHECK(volume_writes == std::vector<int>{53});
    run("toggleWarning = true");
    search("temporary item warning");
    run(R"lua(assert(headings["Items"] and labels["Temporary Item Warning"]))lua");
    CHECK(temporary_item_warning == 0);
    run("toggleWarning = true");
    s.frames(2);
    CHECK(temporary_item_warning == 1);
    search("find my cursor");
    run(R"lua(assert(headings["Cursor"] and labels["Find My Cursor"] and not labels["Con Labels"]))lua");
    run("writeShoulder = true");
    search("shoulder offset");
    run(R"lua(assert(labels["Shoulder Offset"] and headings["View"]))lua");
    CHECK(shoulder_offset == 0);
    run("resetShoulder = true");
    s.frames(2);
    CHECK(shoulder_offset == 25);
    search("wood elf");
    run(R"lua(assert(labels["Wood Elf Male"] and labels["Wood Elf Female"]))lua");
    search("new models");
    run(R"lua(assert(labels["Player Models"] and labels["Elementals"]))lua");
    search("server chat filtering");
    run(R"lua(assert(labels["Server Chat Filtering"]))lua");
    search("target ring");
    run(R"lua(
        assert(headings["Target Ring"])
        assert(not headings["Name Plates"])
        assert(not headings["Volume"])
    )lua");
    search("demo helper overlay");
    run(R"lua(
        assert(headings["Demo Helper / Overlay"])
        assert(labels["Enabled"])
    )lua");
    search("fov");
    run(R"lua(
        assert(labels["Field of View"])
        assert(not headings["Target Ring"])
    )lua");
    // Inventory is in UI, outside the selected Movement key filter.
    run("captureAlternate = true");
    search("fixture inventory panel");
    run(R"lua(
        assert(labels["Fixture Inventory Panel"])
        assert(keyFilter() == "All")
    )lua");
    CHECK(actions.key_capture() == std::pair{command, 1});
    run("openDiagnostics = true");
    search("keybinding diagnostics");
    CHECK(s.api.shown("KeyDiagnosticsWindow"));
    CHECK_FALSE(s.api.shown("OptionsWindow"));
    CHECK(actions.key_capture().first == -1);
    s.api.show("KeyDiagnosticsWindow", false);
    s.api.show("OptionsWindow", true);
    search("fixture language filter");
    run(R"lua(assert(labels["Fixture Language Filter"]))lua");
    search("zzqqxx");
    run(R"lua(
        assert(not labels["Fixture Language Filter"])
        assert(not headings["Key Bindings"])
        assert(not headings["Demo Helper / Overlay"])
    )lua");
    search("");
    run(R"lua(
        assert(not labels["Master Volume"])
        assert(keyFilter() == "Movement")
    )lua");

    // The dedicated Pings list edits the same binding without disturbing the Controls filter.
    run("captureAlternate = true");
    s.api.set_tab_page("OptionsWindow", "OPTW_OptionsSubwindows", 100);
    s.frames(3);
    CHECK(s.lua.setting("options.section") == "Pings");
    run(R"lua(
        assert(labels["Enable pings"] and labels["Send to"] and labels["Mute ping sounds"])
        assert(labels["Hide quick controls"] and labels["Wheel radius"])
        assert(labels["Ping wheel"] and keyFilter() == "Movement")
        assert(hs.UI.windows.ListInfo("OptionsWindow", "PingAssignmentList") == 7)
    )lua");
    CHECK(actions.key_capture() == std::pair{static_cast<int>(game::KeyCommand::PING_WHEEL), 1});
    actions.cancel_key_capture();
    // /filter asks the stock adapter to open its chat subpage even if Options is already open.
    s.api.set_tab_page("OptionsWindow", "OPTW_OptionsSubwindows", 4);
    s.frames(3);
    CHECK(s.lua.setting("options.section") == "Chat");
    run(R"lua(assert(labels["Fixture Language Filter"]))lua");

    // Settings moved by the manager consolidation appear as links when searched by their former labels.
    for (const auto& route : {
             std::pair{"Show Buff Timer", "Buff & Song Bar Manager → Standard Overlays"},
             std::pair{"Use Tell Windows", "Chat Window Manager → Chat-wide settings"},
             std::pair{"Hide chat lines by text", "Chat Window Manager → Chat-wide settings"},
             std::pair{"Map Pack", "Map → Zone"},
             std::pair{"Bracket Invis vs. Undead", "Nameplate Manager → Standard Names"}}) {
        CAPTURE(route.first);
        search(route.first);
        lua_pushstring(L, route.second);
        lua_setglobal(L, "expectedRoute");
        run("assert(routePoints[expectedRoute]); assert(next(oldControls) == nil)");
    }
    lua_getglobal(L, "routePoints");
    lua_getfield(L, -1, "Nameplate Manager → Standard Names");
    REQUIRE(lua_istable(L, -1));
    lua_rawgeti(L, -1, 1);
    lua_rawgeti(L, -2, 2);
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
    lua_pop(L, 4);
    s.frames(1);
    io.AddMouseButtonEvent(0, true);
    s.frames(1);
    io.AddMouseButtonEvent(0, false);
    s.frames(3);
    CHECK(s.api.shown("NameplateManagerWindow"));
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs: Options Addons restores the Plugins page and presents authored sections by owner") {
    for (const std::string pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        test::ScratchDir scratch("ui_pack_addon_options");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack,
                 fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(),
                                                                          ImGui::DestroyContext);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Session s(dir, pack);
        s.display_size = ImVec2(1600, 1000);
        s.lua.set_entry_scripts({"options.lua"});
        REQUIRE(s.lua.set_setting("options.section", "Plugins"));
        lua_State* L = s.lua.state();
        auto run = [&](const char* code) {
            const auto rc = luaL_dostring(L, code);
            INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
            REQUIRE(rc == LUA_OK);
        };
        run(R"lua(
            options = {
                { plugin = "Example Addon", owner = "plugin:example", section = "Display",
                  name = "on", label = "Native Toggle", min = 0, max = 1, value = 0 },
                { plugin = "Example Addon", owner = "script:example", section = "Display",
                  name = "on", label = "Script Toggle", min = 0, max = 1, value = 0 },
                { plugin = "Example Addon", owner = "plugin:example", section = "",
                  name = "legacy", label = "Legacy Volume", min = 0, max = 100, value = 20 }
            }
            headings, texts, points, calls = {}, {}, {}, {}
            local header, sep, wrapped = ui.CollapsingHeader, ui.SeparatorText, ui.TextWrapped
            local check, draw, disabled = ui.Checkbox, ui.DrawText, ui.TextDisabled
            hs.PluginOptions = function() return options end
            hs.SetPluginOption = function(owner, name, value)
                calls[#calls + 1] = owner .. "/" .. name .. "=" .. value
            end
            ui.CollapsingHeader = function(label, ...)
                headings[label] = (headings[label] or 0) + 1
                return header(label, ...)
            end
            ui.SeparatorText = function(label, ...)
                headings[label] = (headings[label] or 0) + 1
                return sep(label, ...)
            end
            ui.TextWrapped = function(label, ...)
                texts[label] = true
                if label == "Native Toggle" or label == "Script Toggle" then nextToggle = label end
                return wrapped(label, ...)
            end
            ui.TextDisabled = function(label, ...)
                texts[label] = true
                return disabled(label, ...)
            end
            ui.Checkbox = function(label, ...)
                local value, changed = check(label, ...)
                if nextToggle then
                    local x0, y0, x1, y1 = ui.GetItemRect()
                    points[nextToggle] = { (x0 + x1) / 2, (y0 + y1) / 2 }
                    nextToggle = nil
                end
                return value, changed
            end
            ui.DrawText = function(x, y, r, g, b, a, label, ...)
                texts[label] = true
                if label == "Native Toggle" or label == "Script Toggle" or label == "Legacy Volume" then
                    local w, h = ui.CalcTextSize(label)
                    points[label] = { x + w / 2, y + h / 2 }
                end
                return draw(x, y, r, g, b, a, label, ...)
            end
            hs.ShowWindow("OptionsWindow", true)
        )lua");
        s.frames(3);
        run(R"lua(assert(texts["Native Toggle"] and texts["Script Toggle"] and texts["Legacy Volume"]))lua");
        run("headings = {}");
        s.frames(1);
        if (pack == "modern") {
            run(R"lua(
                assert(headings["Example Addon"] == 2)
                assert(headings.Display == 2 and headings.General == 1)
            )lua");
        } else {
            CHECK(s.lua.setting("options.section") == "Addons");
            run(R"lua(
                assert(texts["Addons"] and texts["Example Addon / Display"] and texts["Example Addon / General"])
                assert(points["Native Toggle"][2] < points["Legacy Volume"][2])
                assert(points["Legacy Volume"][2] < points["Script Toggle"][2])
            )lua");
        }

        for (const char* label : {"Native Toggle", "Script Toggle"}) {
            lua_getglobal(L, "points");
            lua_getfield(L, -1, label);
            REQUIRE_MESSAGE(lua_istable(L, -1), label);
            lua_rawgeti(L, -1, 1);
            lua_rawgeti(L, -2, 2);
            io.AddMousePosEvent(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
            lua_pop(L, 4);
            s.frames(1);
            io.AddMouseButtonEvent(0, true);
            s.frames(1);
            io.AddMouseButtonEvent(0, false);
            s.frames(3);
        }
        run(R"lua(
            assert(#calls == 2 and calls[1] == "plugin:example/on=1" and calls[2] == "script:example/on=1")
            options, texts = {}, {}
        )lua");
        s.frames(3);
        if (pack == "modern") run(R"lua(assert(texts["No active add-ons have registered settings."]))lua");
        else run(R"lua(assert(texts["No add-ons have options"]))lua");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}

// The gamepad pack's Looking for Guild window: a test page setting past its four pages (or not a whole number) is
// ignored rather than drawing a page that does not exist (an error every frame).
TEST_CASE("UI packs (gamepad): Looking for Guild ignores a test page it does not have") {
    for (const char* page : {"9", "2.5"}) {
        INFO(page);
        test::ScratchDir scratch("ui_gamepad_lfguild_page_test");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
                 fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            Session s(dir, "gamepad");
            const std::string code =
                std::string("ui.SetSetting('test.lfguild.page', '") + page + "') hs.ShowWindow('LFGuildWnd', true)";
            REQUIRE(luaL_dostring(s.lua.state(), code.c_str()) == LUA_OK);
            s.frames(4);
            CHECK(ImGui::FindWindowByName("Looking for Guild") != nullptr);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("UI packs: Backspace and Delete remove whole chat links and preserve the remaining tags") {
    const std::string first = "\x12" "0" + std::string(55, '1') + "Ring\x12";
    const std::string second = "\x12" "0" + std::string(55, '2') + "Ring\x12";
    const std::string label = "H\xc3\xa9ro's reward";
    const std::string achievement = "\x12" "3Peer^900^1^0^0^4^4^'" + label + "\x12";
    const std::string prefix = "/gsay Ring \xc3\xa9 ";
    for (const auto* pack : {"modern", "gamepad"}) {
        INFO(pack);
        test::ScratchDir scratch("chat_link_edit");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        std::string sent;
        Session s(dir, pack);
        s.lua.set_entry_scripts({"chat.lua"});
        s.host.submit_chat = [&](const std::string& text) { sent = text; };
        s.frames(3);
        auto press = [&](ImGuiKey key) {
            io.AddKeyEvent(key, true);
            s.frames(1);
            io.AddKeyEvent(key, false);
            s.frames(1);
        };

        // The same label as ordinary text and two adjacent items with different tags. Add an achievement
        // while the input is focused, then remove it and only the first of the identical items.
        app::put_chat_input(prefix + first + second);
        s.frames(5);
        app::request_chat_link_all({achievement});
        s.frames(5);
        auto* state = ImGui::GetInputTextState(ctx->ActiveId);
        REQUIRE(state);
        REQUIRE(std::string(state->GetText()) == prefix + "RingRing" + label);
        press(ImGuiKey_Backspace);
        CHECK(std::string(state->GetText()) == prefix + "RingRing");
        const int start = static_cast<int>(prefix.size());
        state->SetSelection(start, start);
        io.AddInputCharactersUTF8("Ring"); // another identical plain word, shifting both links
        s.frames(1);
        press(ImGuiKey_Delete);
        CHECK(std::string(state->GetText()) == prefix + "RingRing");
        CHECK(state->GetCursorPos() == start + 4);
        press(ImGuiKey_Enter);
        CHECK(sent == prefix + "Ring" + second);

        // An ordinary character after the item takes its own keypress. Retyping the deleted name is plain.
        app::put_chat_input(prefix + first + "!");
        s.frames(5);
        press(ImGuiKey_Backspace);
        CHECK(std::string(state->GetText()) == prefix + "Ring");
        press(ImGuiKey_Backspace);
        CHECK(std::string(state->GetText()) == prefix);
        io.AddInputCharactersUTF8("Ring");
        s.frames(1);
        press(ImGuiKey_Enter);
        CHECK(sent == prefix + "Ring");

        // A caret inside a multibyte label still removes the whole link, leaving its neighbors intact.
        app::put_chat_input(prefix + first + achievement + "!");
        s.frames(5);
        state->SetSelection(start + 7, start + 7);
        press(ImGuiKey_Backspace);
        press(ImGuiKey_Enter);
        CHECK(sent == prefix + first + "!");

        // Word Backspace across a space must not leave half a multiword label.
        app::put_chat_input(prefix + achievement + " ");
        s.frames(5);
        io.AddKeyEvent(io.ConfigMacOSXBehaviors ? ImGuiMod_Alt : ImGuiMod_Ctrl, true);
        press(ImGuiKey_Backspace);
        io.AddKeyEvent(io.ConfigMacOSXBehaviors ? ImGuiMod_Alt : ImGuiMod_Ctrl, false);
        s.frames(1);
        CHECK(std::string(state->GetText()) == prefix);

        // Word Delete at the start of a multiword link must preserve the next link's tag.
        app::put_chat_input(prefix + achievement + " and " + second);
        s.frames(5);
        state->SetSelection(start, start);
        io.AddKeyEvent(io.ConfigMacOSXBehaviors ? ImGuiMod_Alt : ImGuiMod_Ctrl, true);
        press(ImGuiKey_Delete);
        io.AddKeyEvent(io.ConfigMacOSXBehaviors ? ImGuiMod_Alt : ImGuiMod_Ctrl, false);
        s.frames(1);
        press(ImGuiKey_Enter);
        CHECK(sent == prefix + " and " + second);

        // Expand both ends of a partial selection, leaving the text and link after it intact.
        app::put_chat_input(prefix + first + " or " + achievement + " and " + second);
        s.frames(5);
        state->SetSelection(start + 1, start + 9);
        press(ImGuiKey_Backspace);
        press(ImGuiKey_Enter);
        CHECK(sent == prefix + " and " + second);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}

// The gamepad pack's chat keyboard stops at the input box's length (2047 bytes): a key pressed on a full line adds
// nothing, so the line the box shows is the line that is sent.
TEST_CASE("UI packs (gamepad): the chat's on-screen keys stop at the input's length") {
    test::ScratchDir scratch("ui_gamepad_chat_cap_test");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
             fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "gamepad");
        auto* L = s.lua.state();
        auto run = [&](const char* code) {
            const int rc = luaL_dostring(L, code);
            INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
            REQUIRE(rc == LUA_OK);
            const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_settop(L, 0);
            return result;
        };
        s.frames(2); // (the pack's state exists)
        // forced[id]: that button reports a click once; chatInput: the text the chat's input box was given
        run(R"lua(
forced, chatInput = {}, nil
local button, input = ui.InvisibleButton, ui.InputText
ui.InvisibleButton = function(id, ...)
  local hit = button(id, ...)
  if forced[id] then forced[id] = nil return true end
  return hit
end
ui.InputText = function(id, text, ...)
  if id == "##chatinput" then chatInput = text end
  return input(id, text, ...)
end
GPSTATE.chatText = string.rep("a", 2046)
)lua");
        s.frames(2);
        CHECK(run("return tostring(#(chatInput or ''))") == "2046");
        run("forced['##space'] = true");
        s.frames(2);
        CHECK(run("return tostring(#chatInput)") == "2047");
        run("forced['##space'] = true");
        s.frames(2);
        CHECK(run("return tostring(#chatInput)") == "2047"); // full: the key adds nothing
        run("forced['##k2_1'] = true"); // (q)
        s.frames(2);
        CHECK(run("return tostring(#chatInput)") == "2047");
        run(R"lua(
local item = "\18" .. "0" .. string.rep("1", 55) .. "Ring\18"
local achievement = "\18" .. "3Peer^900^1^0^0^4^4^'A reward\18"
GPSTATE.chatText = "Ring " .. item .. achievement .. "!"
)lua");
        s.frames(2);
        for (const auto* expected : {"Ring RingA reward", "Ring Ring", "Ring "}) {
            run("forced['##back'] = true");
            s.frames(2);
            CHECK(run("return chatInput") == expected);
        }
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// The gamepad pack's Who window puts a player's name into /invite (and /target, /friends) as one word: control
// characters from the server's reply are dropped (a newline would start another command), and only the first word
// is kept.
TEST_CASE("UI packs (gamepad): Who strips a name to one word before it goes into a command") {
    test::ScratchDir scratch("ui_gamepad_who_name_test");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
             fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "gamepad");
        auto* L = s.lua.state();
        auto run = [&](const char* code) {
            const int rc = luaL_dostring(L, code);
            INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
            REQUIRE(rc == LUA_OK);
            const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_settop(L, 0);
            return result;
        };
        s.frames(2); // (the pack's state exists)
        run(R"lua(
forced, submitted = {}, {}
local button = ui.InvisibleButton
ui.InvisibleButton = function(id, ...)
  local hit = button(id, ...)
  if forced[id] then forced[id] = nil return true end
  return hit
end
hs.WhoResults = function()
  return 1, { { name = "Bad\nName /kill", line = "[50 Warrior] Bad\nName /kill (Human)" } }
end
hs.ChatSubmit = function(slot, line) submitted[#submitted + 1] = line end
GPSTATE.whoOpen = true
)lua");
        s.frames(2);
        run("forced['##row'] = true"); // picks the player
        s.frames(2);
        run("forced['##invite'] = true");
        s.frames(2);
        CHECK(run("return submitted[#submitted] or ''") == "/invite BadName");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

// The gamepad pack's LB is Loot All's own key: it does nothing while the stock window has Loot All disabled.
TEST_CASE("UI packs (gamepad): LB loots everything only while Loot All is enabled") {
    test::ScratchDir scratch("ui_gamepad_loot_all_test");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
             fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "gamepad");
        auto* L = s.lua.state();
        auto run = [&](const char* code) {
            const int rc = luaL_dostring(L, code);
            INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
            REQUIRE(rc == LUA_OK);
            const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_settop(L, 0);
            return result;
        };
        run(R"lua(
padPress, lootShown, lootAllEnabled, lootAlls = nil, false, false, 0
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
local shown, state, slot, click = hs.WindowShown, hs.ChildState, hs.SlotItem, hs.ClickChild
hs.WindowShown = function(win) if win == "LootWnd" then return lootShown end return shown(win) end
hs.ChildState = function(win, id, ...)
  if win == "LootWnd" and id == "LootAllButton" then return lootAllEnabled end
  return state(win, id, ...)
end
hs.SlotItem = function(win, child, ...)
  if win == "LootWnd" then
    if child == "LW_LootSlot0" then return { name = "Rusty Dagger", icon = 0, count = 1 } end
    return nil
  end
  return slot(win, child, ...)
end
hs.ClickChild = function(win, id, button)
  if win == "LootWnd" then
    if id == "LootAllButton" then lootAlls = lootAlls + 1 end
    return true
  end
  return click(win, id, button)
end
)lua");
        s.frames(240); // the pack takes the pad's focus for a window only from 3 seconds after zoning in
        run("lootShown = true");
        s.frames(30);
        auto press_lb = [&] {
            run("padPress = 'lb'");
            s.frames(1);
            run("padPress = nil");
            s.frames(2);
        };
        press_lb();
        CHECK(run("return tostring(lootAlls)") == "0");
        run("lootAllEnabled = true");
        s.frames(2);
        press_lb();
        CHECK(run("return tostring(lootAlls)") == "1");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (gamepad): Last played is the focused world for Favorite and Start") {
    test::ScratchDir scratch("ui_gamepad_last_played");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
    Config config;
    app::Gamepad gamepad(config, {});
    platform::GamepadState pad;
    pad.connected = true;
    gamepad.set_state(&pad);
    gamepad.set_mode(app::PadMode::Menu);
    ui::ServerSelectView worlds;
    worlds.servers = {{"Alpha", "Up", true, false}, {"Zulu", "Up", true, false}};
    worlds.selected = 0;
    Session s(dir, "gamepad", {}, false);
    s.host.gamepad = &gamepad;
    s.host.server_select = &worlds;
    s.host.last_server = "Zulu";
    s.lua.set_entry_scripts({"serverselect.lua"});
    s.frames(30);
    CHECK(worlds.selected == 1);
    pad.pressed[static_cast<std::size_t>(platform::PadButton::Y)] = true;
    s.frames(1);
    CHECK(s.host.server_select_action == static_cast<int>(ui::ServerSelectAction::Favorite));
    CHECK(worlds.favorite_row == 1);
    pad.pressed.fill(false);
    pad.pressed[static_cast<std::size_t>(platform::PadButton::Start)] = true;
    s.frames(1);
    CHECK(s.host.server_select_action == static_cast<int>(ui::ServerSelectAction::Play));
    CHECK(worlds.selected == 1);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

// The gamepad pack's question before a character is deleted starts on Cancel (its rule for every question): an A
// carried over from the Delete press must not answer it.
TEST_CASE("UI packs (gamepad): the delete question starts on Cancel") {
    test::ScratchDir scratch("ui_gamepad_delete_focus_test");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
             fs::copy_options::recursive);
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        Session s(dir, "gamepad", {}, false);
        ui::CharacterSelectView chars;
        chars.server_name = "World One";
        chars.characters = {{"Bob", 12, 1, {1}, "North Qeynos"}, {"Cid", 50, 2, {5, 2}, "Kaladim"}};
        chars.selected = 0;
        s.host.ui_ready = true;
        s.host.game_state = 1;
        s.host.char_select = &chars;
        auto* L = s.lua.state();
        REQUIRE(luaL_dostring(L, R"lua(
forced, focused = {}, {}
local invisible = ui.InvisibleButton
ui.InvisibleButton = function(id, ...)
  local hit = invisible(id, ...)
  focused[id] = ui.IsItemFocused()
  if forced[id] then forced[id] = nil return true end
  return hit
end
)lua") == LUA_OK);
        s.frames(30);
        REQUIRE(luaL_dostring(L, "forced['##delete'] = true") == LUA_OK);
        s.frames(6);
        CHECK(s.lua.run_for_test("", "return tostring(focused['##delno'] == true and focused['##delyes'] == false)") ==
              "true");
        CHECK(ImGui::GetIO().WantCaptureKeyboard);
        auto press_yes = [&] {
            REQUIRE(luaL_dostring(L, "forced['##delyes'] = true") == LUA_OK);
            s.frames(1);
            REQUIRE(luaL_dostring(L, "forced['##delyes'] = nil") == LUA_OK);
        };
        chars.selected = 1;
        press_yes();
        CHECK_FALSE(s.host.char_select_action);
        REQUIRE(luaL_dostring(L, "forced['##delete'] = true") == LUA_OK);
        s.frames(5);
        ++chars.roster;
        press_yes();
        CHECK_FALSE(s.host.char_select_action);
        REQUIRE(luaL_dostring(L, "forced['##delete'] = true") == LUA_OK);
        s.frames(5);
        press_yes();
        REQUIRE(s.host.char_select_action == static_cast<int>(ui::CharacterSelectAction::Delete));
        CHECK(chars.confirmed.matches(chars));
        chars.selected = chars.selected == 0 ? 1 : 0;
        CHECK_FALSE(chars.confirmed.matches(chars));
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        s.host.char_select = nullptr;
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("UI packs (modern): an untrusted pack built on Modern keeps the bar's key text and has no Hotbar Manager") {
    const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    test::ScratchDir scratch("ui_pack_hotbar_untrusted");
    const auto dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(source, dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Config config;
    app::ActionsUi actions(config, dir / "hailstone.ini");
    Session s(dir, "modern");
    s.host.actions = &actions;
    s.host.hot_buttons = &actions.hot_buttons();
    s.frames(1);
    auto* lua = s.lua.state();
    auto check_lua = [lua](const char* script) {
        if (luaL_dostring(lua, script) != LUA_OK) { FAIL(lua_tostring(lua, -1)); }
    };
    // The built-in interface: the bindings' text, even an unbound slot's "".
    check_lua(R"lua(
        local B = dofile('lib/hotbar_manager_bindings.lua')
        assert(B.available())
        assert(type(B.key(1, 1, 1)) == 'string')
    )lua");
    // One Hailstone does not ship: no bindings, so the bar falls back to the window's key text (nil, not "").
    s.host.trusted_ui = false;
    check_lua(R"lua(
        local B = dofile('lib/hotbar_manager_bindings.lua')
        assert(not B.available())
        assert(B.key(1, 1, 1) == nil and B.key(1, 1, 2) == nil)
    )lua");
}
