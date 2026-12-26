// The versioned contract is a view of the existing guarded UI closures, not a second set of bindings.
#include <doctest/doctest.h>

#include <set>
#include <string>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/lua_ui_caps.h"
#include "app/lua_ui_api.h"
#include "mock_server/harness.h"
#include "net/spell_packets.h"
#include "plugin/policy.h"
#include "ui/dev_screens.h"
#include "ui/lua/lua_host.h"

using namespace hailstone;

namespace {

struct ContractUi {
    ImGuiContext* context = ImGui::CreateContext();
    app::UiHost host;
    app::UiApi api{host};
    lua_State* L = luaL_newstate();

    ContractUi() {
        ImGui::GetIO().IniFilename = nullptr;
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
    }
    ~ContractUi() {
        lua_close(L);
        ImGui::DestroyContext(context);
    }
    std::string run(const char* code) {
        const int top = lua_gettop(L);
        std::string result;
        if (luaL_loadstring(L, code) != LUA_OK || lua_pcall(L, 0, 1, 0) != LUA_OK)
            result = std::string("error: ") + lua_tostring(L, -1);
        else if (lua_isboolean(L, -1)) result = lua_toboolean(L, -1) ? "true" : "false";
        else if (lua_isnil(L, -1)) result = "nil";
        else if (lua_isstring(L, -1)) result = lua_tostring(L, -1);
        else result = luaL_typename(L, -1);
        lua_settop(L, top);
        return result;
    }
};

} // namespace

// Frozen UI 1.27 numbers. An ImGui update can move an enum without changing its C++ name.
TEST_CASE("UI contract: shared widget flags and key values remain compatible") {
    ContractUi ui;
    ui::lua::register_ui_api(ui.L);
    CHECK(ui.run(R"lua(
        local expected = {
            ButtonFlags = {EnableNav=8, MouseButtonLeft=1, MouseButtonRight=2, None=0},
            Col = {Border=5, BorderShadow=6, Button=22, ButtonActive=24, ButtonHovered=23, CheckMark=18,
                ChildBg=3, DragDropTarget=54, FrameBg=7, FrameBgActive=9, FrameBgHovered=8, Header=25,
                HeaderActive=27, HeaderHovered=26, MenuBarBg=13, ModalWindowDimBg=60, NavCursor=57,
                PlotHistogram=44, PlotHistogramHovered=45, PopupBg=4, ResizeGrip=31, ResizeGripActive=33,
                ResizeGripHovered=32, ScrollbarBg=14, ScrollbarGrab=15, ScrollbarGrabActive=17,
                ScrollbarGrabHovered=16, Separator=28, SeparatorActive=30, SeparatorHovered=29, SliderGrab=20,
                SliderGrabActive=21, Tab=36, TabDimmed=39, TabDimmedSelected=40, TabHovered=35, TabSelected=37,
                TabSelectedOverline=38, TableBorderLight=48, TableBorderStrong=47, TableHeaderBg=46,
                TableRowBg=49, TableRowBgAlt=50, Text=0, TextDisabled=1, TextSelectedBg=52, TitleBg=10,
                TitleBgActive=11, TitleBgCollapsed=12, WindowBg=2},
            ColorEditFlags = {AlphaNoBg=8192, AlphaOpaque=4096, AlphaPreviewHalf=16384, DisplayHSV=2097152,
                DisplayHex=4194304, DisplayRGB=1048576, Float=16777216, InputRGB=268435456, NoAlpha=2,
                NoBorder=1024, NoDragDrop=512, NoInputs=32, NoLabel=128, NoOptions=8, NoPicker=4,
                NoSidePreview=256, NoSmallPreview=16, NoTooltip=64, None=0, PickerHueBar=33554432,
                PickerHueWheel=67108864, Uint8=8388608},
            ComboFlags = {HeightLarge=8, NoArrowButton=32, None=0},
            Cond = {Always=1, Appearing=8, FirstUseEver=4, Once=2},
            HoveredFlags = {AllowWhenBlockedByActiveItem=128, AllowWhenDisabled=1024, ChildWindows=1,
                DelayShort=32768, None=0, Stationary=8192},
            InputTextFlags = {AutoSelectAll=4096, CharsDecimal=1, EnterReturnsTrue=64, None=0, Password=1024,
                ReadOnly=512},
            Key = {A=546, B=547, C=548, D=549, DownArrow=516, E=550, Enter=525, Escape=526, F=551, G=552, H=553,
                I=554, J=555, K=556, L=557, LeftArrow=513, M=558, N=559, O=560, P=561, Q=562, R=563,
                RightArrow=514, S=564, Space=524, T=565, U=566, UpArrow=515, V=567, W=568, X=569, Y=570, Z=571,
                ["0"]=536, ["1"]=537, ["2"]=538, ["3"]=539, ["4"]=540, ["5"]=541, ["6"]=542, ["7"]=543,
                ["8"]=544, ["9"]=545},
            Mouse = {Left=0, Middle=2, Right=1},
            SelectableFlags = {AllowDoubleClick=4, None=0, SpanAllColumns=2},
            SortDirection = {Ascending=1, Descending=2, None=0},
            StyleVar = {Alpha=0, CellPadding=17, ChildBorderSize=8, ChildRounding=7, DisabledAlpha=1,
                FrameBorderSize=13, FramePadding=11, FrameRounding=12, GrabMinSize=21, GrabRounding=22,
                ItemInnerSpacing=15, ItemSpacing=14, PopupBorderSize=10, PopupRounding=9, ScrollbarRounding=19,
                ScrollbarSize=18, SeparatorTextBorderSize=41, TabBarBorderSize=29, TabRounding=25,
                WindowBorderSize=4, WindowMinSize=5, WindowPadding=2, WindowRounding=3, WindowTitleAlign=6},
            TabBarFlags = {FittingPolicyScroll=512, NoTooltip=32, None=0},
            TabItemFlags = {NoTooltip=16, None=0, SetSelected=2, UnsavedDocument=1},
            TableColumnFlags = {DefaultSort=4, NoSort=512, None=0, PreferSortDescending=32768, WidthFixed=16,
                WidthStretch=8},
            TableFlags = {Borders=1920, BordersH=384, BordersInner=640, BordersInnerH=128, BordersInnerV=512,
                BordersOuter=1280, BordersV=1536, Hideable=4, NoHostExtendX=65536, NoHostExtendY=131072,
                NoSavedSettings=16, None=0, PadOuterX=2097152, Reorderable=2, Resizable=1, RowBg=64,
                ScrollX=16777216, ScrollY=33554432, SizingFixedFit=8192, SizingFixedSame=16384,
                SizingStretchProp=24576, SizingStretchSame=32768, SortMulti=67108864, SortTristate=134217728,
                Sortable=8},
            TreeNodeFlags = {AllowOverlap=4, Bullet=512, CollapsingHeader=26, DefaultOpen=32, FramePadding=1024,
                Framed=2, Leaf=256, NoAutoOpenOnLog=16, NoTreePushOnOpen=8, None=0, OpenOnArrow=128,
                OpenOnDoubleClick=64, Selected=1, SpanAvailWidth=2048, SpanFullWidth=4096},
            WindowFlags = {AlwaysAutoResize=64, AlwaysHorizontalScrollbar=32768, AlwaysVerticalScrollbar=16384,
                HorizontalScrollbar=2048, MenuBar=1024, NoBackground=128, NoBringToFrontOnFocus=8192,
                NoCollapse=32, NoDecoration=43, NoFocusOnAppearing=4096, NoInputs=197120, NoMouseInputs=512,
                NoMove=4, NoNav=196608, NoNavFocus=131072, NoNavInputs=65536, NoResize=2, NoSavedSettings=256,
                NoScrollWithMouse=16, NoScrollbar=8, NoTitleBar=1, None=0, UnsavedDocument=262144},
        }
        for group, fields in pairs(expected) do
            for name, value in pairs(fields) do
                assert(ui[group][name] == value, group .. '.' .. name)
            end
        end
        return true
    )lua") == "true");
}

TEST_CASE("UI contract: every registered function and constant is the original guarded value") {
    ContractUi ui;
    std::set<std::string_view> binding;
    std::set<std::pair<std::string_view, std::string_view>> canonical;
    for (const auto& entry : app::ui_api_entries()) {
        CAPTURE(entry.binding);
        CHECK(binding.insert(entry.binding).second);
        CHECK(canonical.emplace(entry.module, entry.member).second);
        if (entry.kind == app::UiApiKind::Function) {
            CHECK(app::ui_call_caps(entry.binding) == entry.required_caps);
            CHECK(app::ui_call_caps(std::string("UI.") + std::string(entry.module) + "." +
                                    std::string(entry.member)) == entry.required_caps);
        }
    }
    CHECK(ui.run(R"(
        local api, n, last = hs.UI, 0, ''
        for _, mod in ipairs(api.Describe().modules) do
          assert(mod.name > last) last = mod.name
          local previous = ''
          for _, method in ipairs(mod.methods) do
            assert(method.name > previous) previous = method.name
            local original = hs
            for part in method.binding:gmatch('[^.]+') do original = original[part] end
            assert(rawequal(original, api[mod.name][method.name]), method.binding)
            assert(api.Supports(mod.name, method.name))
            assert(type(original) == (method.kind == 'function' and 'function' or 'number'))
            n = n + 1
          end
        end
        return n
    )") == std::to_string(app::ui_api_entries().size()));
    CHECK(lua_gettop(ui.L) == 0);
    CHECK(ui.run("return hs.UI.windows.Show == hs.ShowWindow and hs.UI.tasks.Open == hs.OpenTask") == "true");
    CHECK(ui.run("return hs.UI.inventory.FirstBagSlot == hs.FirstBagSlot") == "true");
}

TEST_CASE("UI interfaces: installed records and actual loading status are independent read-only snapshots") {
    ContractUi ui;
    hailstone::ui::UiPack modern;
    modern.id = "modern"; modern.name = "Modern";
    hailstone::ui::UiPack unavailable;
    unavailable.id = "addon.pack.future"; unavailable.name = "Future"; unavailable.description = "Installed interface";
    unavailable.source = "addon"; unavailable.addon = "pack"; unavailable.runtime = "future-runtime";
    unavailable.available = false; unavailable.unavailable_reason = "Unsupported interface runtime: future-runtime";
    unavailable.base_ids = {"modern"};
    hailstone::ui::InterfaceStatus status;
    status.selected = unavailable; status.loaded = modern; status.state = "fallback";
    status.diagnostics = {unavailable.unavailable_reason}; status.script_count = status.loaded_script_count = 2;
    status.window_count = 3;
    ui.host.interface_list = [&] { return std::vector<hailstone::ui::UiPack>{modern, unavailable}; };
    ui.host.interface_status = [&] { return status; };
    plugin::CallerScope no_caps(0, "plugin:interface-status-test");
    CHECK(ui.run(R"lua(
        local api = hs.UI.interfaces
        local all, s = api.List(), api.Status()
        assert(#all == 2 and all[2].id == 'addon.pack.future' and not all[2].available)
        assert(all[2].source == 'addon' and all[2].addon == 'pack' and all[2].runtime == 'future-runtime')
        assert(all[2].description == 'Installed interface' and all[2].bases[1] == 'modern')
        assert(s.selected.id == all[2].id and s.loaded.id == 'modern' and s.state == 'fallback')
        assert(s.scriptCount == 2 and s.loadedScriptCount == 2 and s.windowCount == 3 and s.errorCount == 0)
        assert(#s.diagnostics == 1)
        all[2].available=true; s.selected.id='changed'; s.diagnostics[1]='changed'
        return not api.List()[2].available and api.Status().selected.id == 'addon.pack.future'
            and api.Status().diagnostics[1] == 'Unsupported interface runtime: future-runtime'
    )lua") == "true");
    status.state = "ready"; status.selected = modern; status.diagnostics.clear();
    CHECK(ui.run("return hs.UI.interfaces.Status().state") == "ready");
    CHECK(app::ui_call_caps("InterfaceList") == 0);
    CHECK(app::ui_call_caps("InterfaceStatus") == 0);
}

TEST_CASE("UI contract: discovery reports client structure independently of game and permission state") {
    ContractUi ui;
    CHECK(ui.run("return hs.UI.version.major .. '.' .. hs.UI.version.minor") == "1.33");
    CHECK(ui.run("return hs.UI.session.InGame()") == "false");
    CHECK(ui.run("return hs.UI.Supports('session', 'InGame') and hs.UI.Supports('chat')") == "true");
    CHECK(ui.run("return hs.UI.Supports('missing') or hs.UI.Supports('chat', 'Missing')") == "false");
    CHECK(ui.run("return hs.UI.Supports('chat\\0extra', 'Windows')") == "false");
    CHECK(ui.run("return hs.UI.Describe('missing')") == "nil");
    CHECK(ui.run("return hs.UI.Describe('chat', 'missing')") == "nil");
    CHECK(ui.run("return hs.UI.Describe('chat', 'Windows').binding") == "ChatWindows");
    CHECK(ui.run("return string.format('%06x/%06x', hs.UI.chat.LinkColors())") == "ff00ff/ff7f00");
    CHECK(ui.run("return hs.UI.Supports('interfaces', 'LoadBase')") == "true");
    CHECK(ui.run("return hs.UI.Supports('interfaces', 'LoadData')") == "true");
    CHECK(ui.run("return hs.UI.interfaces.LoadBase('lib/theme.lua')").find("requires the client UI state") != std::string::npos);
    CHECK(ui.run("return hs.UI.interfaces.LoadData('lib/plan.lua')").find("requires the client UI state") != std::string::npos);
    CHECK(ui.run("return hs.UI.Describe('windows', 'ClickChild').requiredCaps") ==
          std::to_string(plugin::kCapActions));
    CHECK(ui.run("return hs.UI.Describe('inventory', 'CursorSlot').kind") == "constant");
    CHECK(ui.run("local d = hs.UI.Describe() d.modules[1].name='changed' d.version.major=999 "
                 "return hs.UI.Describe().version.major == 1 and hs.UI.Describe().modules[1].name ~= 'changed'") == "true");
    CHECK(ui.run("return hs.UI.Supports()").starts_with("error:"));
}

TEST_CASE("UI contract: the network HUD returns seven scalar slots with independent availability") {
    ContractUi ui;
    CHECK(ui.run("return hs.UI.Supports('network', 'Stats') and hs.UI.network.Stats == hs.GetNetworkStats") == "true");
    CHECK(ui.run("return hs.UI.Supports('network', 'SilenceMs') and hs.UI.network.SilenceMs == hs.GetNetworkSilenceMs "
                 "and hs.UI.network.SilenceMs() == nil") == "true");
    CHECK(ui.run(R"lua(
        local stats = table.pack(hs.UI.network.Stats())
        return stats.n == 7 and next(stats) == 'n'
    )lua") == "true");
    ui.host.real_fps = 120.0f;
    ui.host.real_frame_ms = 9.5f;
    CHECK(ui.run(R"lua(
        local ping, loss, jitter, fps, frame, epoch, sample = hs.UI.network.Stats()
        return ping == nil and loss == nil and jitter == nil and fps == 120 and frame == 9.5
            and epoch == nil and sample == nil
    )lua") == "true");
}

TEST_CASE("UI contract: network silence follows the active zone's receive clock and timeout") {
    using namespace std::chrono_literals;
    test::ManualClock clock;
    auto options = test::quick_options();
    options.session.clock = clock.source();
    options.session.idle_timeout = 25s;
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    ContractUi ui;
    ui.host.conn = &rig.conn;
    ui.host.in_game = ui.host.ui_ready = true;
    const auto silence = [&] { return ui.run("return string.format('%d/%d', hs.UI.network.SilenceMs())"); };
    clock.hold();
    clock.advance(10ms);
    rig.server.zone.send_keepalive();
    REQUIRE(rig.until([&] { return silence() == "0/25000"; }));
    REQUIRE(rig.conn.simulate_zone_silence(20s));
    clock.advance(19s);
    CHECK(silence() == "19000/25000");
    clock.advance(1s);
    rig.server.zone.send_keepalive();
    REQUIRE(rig.until([&] { return silence() == "0/25000"; }));
    REQUIRE(rig.conn.simulate_zone_silence(30s));
    clock.advance(25s);
    REQUIRE(rig.until_state(net::ConnectionState::Disconnected));
    REQUIRE(rig.conn.link_death());
    CHECK(rig.conn.link_death()->in_game);
    CHECK(ui.run("return hs.UI.network.SilenceMs()") == "nil");
}

TEST_CASE("UI contract: unlisted, missing and mistyped registered fields fail validation") {
    for (const char* change : {"hs.NewUnlistedCall = function() end", "hs.ClickChild = nil",
                               "hs.FirstWornSlot = false", "hs.gamepad.unlisted = function() end"}) {
        CAPTURE(change);
        ContractUi ui;
        REQUIRE_FALSE(ui.run(change).starts_with("error:"));
        lua_pushcfunction(ui.L, [](lua_State* L) -> int {
            lua_getglobal(L, "hs");
            lua_pushnil(L);
            lua_setfield(L, -2, "UI");
            app::register_ui_api(L);
            return 0;
        });
        REQUIRE(lua_pcall(ui.L, 0, 0, 0) != LUA_OK);
        CHECK(std::string(lua_tostring(ui.L, -1)).find("UI contract:") != std::string::npos);
        lua_pop(ui.L, 1);
    }
}

TEST_CASE("UI contract: namespaced mutations retain same-frame list invalidation") {
    ContractUi ui;
    ui::ServerSelectView view;
    ui::ServerEntry first;
    first.name = "Alpha";
    view.servers.push_back(first);
    ui.host.server_select = &view;
    ui.api.begin_frame();
    CHECK(ui.run("return (hs.UI.windows.ListInfo('serverselect', 'ServerList'))") == "1");
    ui::ServerEntry second;
    second.name = "Beta";
    view.servers.push_back(second);
    CHECK(ui.run("return (hs.ListInfo('serverselect', 'ServerList'))") == "1");
    CHECK(ui.run("return hs.UI.windows.ListClick('serverselect', 'ServerList', 0, 'left')") == "true");
    CHECK(ui.run("return (hs.ListInfo('serverselect', 'ServerList'))") == "2");
    CHECK(ui.run("return hs.UI.windows.ListRow('serverselect', 'ServerList', 1)[1]") == "Beta");
}

TEST_CASE("UI contract: list ranges reuse their output and a stale observation cannot click a replacement") {
    ContractUi ui;
    ui::ServerSelectView view;
    ui::ServerEntry first, second;
    first.name = "Alpha";
    second.name = "Beta";
    view.servers = {first, second};
    ui.host.server_select = &view;
    ui.api.begin_frame();
    CHECK(ui.run(R"(
        W, name, child = hs.UI.windows, 'serverselect', 'ServerList'
        out = {}
        rev, rows, total = W.ListRange(name, child, 0, 2, nil, out)
        assert(out == rows and #out == 2 and total == 2 and rows[2][1] == 'Beta')
        old = rows[1]
        assert(old.index == 0 and old[1] == 'Alpha' and not old.disabled)
        local same, empty = W.ListRange(name, child, 0, 2, rev, out)
        assert(same == rev and empty == nil and #out == 2)
        assert(not pcall(W.ListRange, name, child, 0, 257))
        local huge, proxy = {}, setmetatable({}, {})
        for i=1,257 do huge[i]=i end
        for _, other in ipairs({huge, proxy}) do
            local _, page = W.ListRange(name, child, 0, 1, nil, other)
            assert(page ~= other and #page == 1)
        end
        assert(#huge == 257 and #proxy == 0)
        assert(W.ListRange(name, 'Missing', 0, 1) == nil)
        return select('#', W.ListInfo(name, child)) == 5
    )") == "true");
    std::swap(view.servers[0], view.servers[1]);
    CHECK(ui.run("return W.ListActivate(name, child, 0, old.token)") == "false");
    CHECK(ui.run(R"(
        local nextRev, page = W.ListRange(name, child, 0, 1, rev, out)
        assert(page == out and nextRev ~= rev and #page == 1 and page[1][1] == 'Beta')
        local fresh = page[1]
        local _, beyond = W.ListRange(name, child, 5, 1, nil, out)
        assert(#beyond == 0)
        return W.ListActivate(name, child, 0, fresh.token)
    )") == "true");
}

TEST_CASE("UI contract: a stale aura row cannot remove a same-name replacement") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    ContractUi ui;
    ui.host.conn = &rig.conn;
    ui.host.in_game = ui.host.ui_ready = true;
    rig.conn.receive_zone_packet_for_test(net::encode(net::AuraUpdate{net::kAuraAdd, 1, 1234, 77, "Circle of Power"}));
    ui.api.begin_frame();
    REQUIRE(ui.run(R"(
        W, name, child = hs.UI.windows, 'AuraWindow', 'AuraList'
        rev, rows = W.ListRange(name, child, 0, 1)
        return rows[1][1] == 'Circle of Power'
    )") == "true");
    rig.conn.receive_zone_packet_for_test(net::encode(net::AuraUpdate{net::kAuraRemove, 0, 1234, 0, {}}));
    rig.conn.receive_zone_packet_for_test(net::encode(net::AuraUpdate{net::kAuraAdd, 1, 1235, 77, "Circle of Power"}));
    CHECK(ui.run("return W.ListActivate(name, child, 0, rows[1].token, 'right')") == "false");
    CHECK(ui.run(R"(
        local current, page = W.ListRange(name, child, 0, 1, rev)
        return current ~= rev and page[1][1] == rows[1][1] and page[1].token ~= rows[1].token
    )") == "true");
}

TEST_CASE("UI contract: replaced windows survive cached presentation frames") {
    ContractUi ui;
    ui.api.begin_frame();
    CHECK(ui.run("return hs.UI.windows.PeekShown('InventoryWindow')") == "false");
    CHECK_FALSE(ui.api.replaces("InventoryWindow"));
    ui.run("return hs.WindowShown('InventoryWindow')");
    REQUIRE(ui.api.replaces("InventoryWindow"));
    for (int i = 0; i < 12; ++i) ui.api.begin_frame(false);
    CHECK(ui.api.replaces("InventoryWindow"));
    ui.api.begin_frame();
    ui.api.begin_frame();
    CHECK(ui.api.replaces("InventoryWindow"));
    ui.api.begin_frame();
    CHECK_FALSE(ui.api.replaces("InventoryWindow"));
}

TEST_CASE("UI contract: repeated registration republishes guarded aliases and retained readers share the cache") {
    ContractUi ui;
    ui::ServerSelectView view;
    ui::ServerEntry entry;
    entry.name = "Alpha";
    view.servers.push_back(entry);
    ui.host.server_select = &view;
    ui.api.begin_frame();
    CHECK(ui.run("oldUI=hs.UI oldRead=hs.UI.windows.ListInfo "
                 "return (oldRead('serverselect','ServerList'))") == "1");
    entry.name = "Beta";
    view.servers.push_back(entry);
    lua_getglobal(ui.L, "hs");
    ui.api.register_functions(ui.L);
    lua_pop(ui.L, 1);
    CHECK(ui.run("return oldUI ~= hs.UI and hs.UI.windows.ClickChild == hs.ClickChild and "
                 "hs.UI.gamepad.SetMode == hs.gamepad.set_mode") == "true");
    CHECK(ui.run("return (oldRead('serverselect','ServerList'))") == "1");
    CHECK(ui.run("return hs.UI.windows.ListClick('serverselect','ServerList',0,'left')") == "true");
    CHECK(ui.run("return (oldRead('serverselect','ServerList'))") == "2");
    CHECK(ui.run("return oldUI.Supports('chat','Windows') and hs.UI.Supports('chat','Windows')") == "true");
}
