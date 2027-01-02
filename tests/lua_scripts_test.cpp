// The UI scripts (ui/**/*.lua): every one compiles under the bundled Lua, every generated layout runs and returns a
// table, and no two window scripts of one UI (ui/<name>, ui/ui_packs.h) register the same window name (ui.window's
// name is the script's identity; only one UI runs at a time, so the UIs may share names).
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include <lua.hpp>

#include "lua_ui_api_mock.h"

namespace fs = std::filesystem;

namespace {

fs::path ui_dir() {
    // The scripts are in the source tree next to tests/ (this file is compiled from there).
    return fs::path(__FILE__).parent_path().parent_path() / "ui";
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

} // namespace

TEST_CASE("UI Options: interface status distinguishes selected and loaded and retains loading diagnostics") {
    for (const auto* pack : {"modern", "gamepad"}) {
        INFO(pack);
        lua_State* L = luaL_newstate();
        REQUIRE(L);
        luaL_openlibs(L);
        const auto path = ui_dir() / pack / "lib/interface_status.lua";
        REQUIRE(luaL_dofile(L, path.string().c_str()) == LUA_OK);
        lua_setglobal(L, "statusRows");
        const int rc = luaL_dostring(L, R"lua(
local status = {
  selected={id='addon.example.alternate',name='Alternate',source='addon',addon='example',
    available=false,reason='Interface runtime unavailable'},
  loaded={id='modern',name='Modern',source='builtin'},state='fallback',bases={'modern'},
  scriptCount=12,loadedScriptCount=11,errorCount=1,windowCount=35,
  diagnostics={'window.lua: missing helper',
    'A long diagnostic must keep all of its words when the controller view splits it into readable rows.'}
}
local rows = statusRows(status)
local values = {}
for _,row in ipairs(rows) do values[row[1]]=row[2];assert(row[3]==nil, 'status rows cannot change settings') end
assert(values['Selected UI']=='Alternate' and values['Loaded UI']=='Modern')
assert(values['Load state']=='Using fallback' and values['Unavailable']=='Interface runtime unavailable')
assert(values.Scripts=='11 / 12 loaded; 1 errors' and values['Lua windows']=='35')
assert(values['Details 1']=='window.lua: missing helper')
local all={}
for _,row in ipairs(statusRows(status,42)) do
  assert(#row[2]<=42,'controller rows must fit')
  all[#all+1]=row[2]
end
local combined=table.concat(all,' '):gsub('%s+',' ')
assert(combined:find(status.diagnostics[2],1,true),'controller diagnostics retain the full message')
status.selected,status.loaded,status.state={id='gamepad',name='Gamepad'},{id='gamepad',name='Gamepad'},'ready'
status.diagnostics={};status.scriptCount,status.windowCount=nil,nil
values={}
for _,row in ipairs(statusRows(status)) do values[row[1]]=row[2] end
assert(values['Loaded UI']=='Gamepad' and values['Load state']=='Ready')
assert(values['Details 1']==nil and values.Scripts==nil and values['Lua windows']==nil)
-- a character wider than the row, stray continuation bytes and a row of no width still end (whole characters)
status.diagnostics={'\u{e9}\u{e9}\u{e9}','\u{e9}'..('\128'):rep(50)..' ok'}
for _,width in ipairs({1,0,-3}) do
  local n,text=0,{}
  for _,row in ipairs(statusRows(status,width)) do
    n=n+1;assert(n<200,'the rows never end');assert(row[2]~='','an empty row');text[#text+1]=row[2]
  end
  assert(table.concat(text):find('\u{e9}\u{e9}\u{e9}',1,true),'a character was split')
end
)lua");
        CHECK_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        lua_close(L);
    }
}

TEST_CASE("UI mock facade: discovery is explicit and aliases observe fixture overrides") {
    lua_State* L = luaL_newstate();
    REQUIRE(L);
    luaL_openlibs(L);
    REQUIRE(hailstone::test::register_mock_ui_api(L) == LUA_OK);
    const int rc = luaL_dostring(L, R"lua(
local noop=function() end
hs=setmetatable({InGame=function() return 4 end,CursorSlot=33,
 gamepad=setmetatable({connected=function() return true end},{__index=function() return noop end})},
 {__index=function() return noop end})
local API=TEST_UI_API_ATTACH(hs)
assert(API.version.major==1 and API.version.minor==39)
assert(API.Supports('session') and API.Supports('session','InGame'))
assert(not API.Supports('session','UiReady') and not API.Supports('invented'))
assert(API.Supports('inventory','CursorSlot') and API.inventory.CursorSlot==33)
assert(API.Supports('gamepad','Connected') and not API.Supports('gamepad','Axis'))
assert(API.session.InGame()==4)
hs.InGame=function() return 9 end
assert(API.session.InGame()==9)
assert(API.windows.Invented==nil)
local info=API.Describe('windows','Show')
assert(info.binding=='ShowWindow' and info.kind=='function' and info.requiredCaps==2)
)lua");
    const std::string error = rc == LUA_OK ? "" : lua_tostring(L, -1);
    lua_close(L);
    CHECK_MESSAGE(rc == LUA_OK, error);
}

TEST_CASE("UI scripts: every script compiles, window names are unique") {
    fs::path dir = ui_dir();
    if (!fs::exists(dir)) return; // an installed test binary run away from the sources
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    int scripts = 0;
    std::map<std::string, std::string> names; // "<ui>/<ui.window name>" -> script
    const std::regex window(R"re(ui\.window\(\s*"([^"]+)")re");
    for (const auto& e : fs::recursive_directory_iterator(dir)) {
        if (!e.is_regular_file() || e.path().extension() != ".lua") continue;
        const std::string file = e.path().string();
        INFO(file);
        int rc = luaL_loadfile(L, file.c_str());
        CHECK_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        if (rc != LUA_OK) {
            lua_pop(L, 1);
            continue;
        }
        ++scripts;
        lua_pop(L, 1);
        if (e.path().parent_path().filename() == "lib") continue; // libraries (their comments show ui.window examples)
        std::string text = slurp(e.path());
        for (std::sregex_iterator it(text.begin(), text.end(), window), end; it != end; ++it) {
            const std::string pack = fs::relative(e.path(), dir).begin()->string();
            auto [at, fresh] = names.emplace(pack + "/" + (*it)[1].str(), file);
            CHECK_MESSAGE(fresh, "window name \"" << (*it)[1].str() << "\" is used by " << at->second << " too");
        }
    }
    lua_close(L);
    CHECK(scripts > 150);
}

TEST_CASE("Gamepad UI: Pet layouts preserve the slot editor, command states and dismissal guard") {
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
    auto* L = lua.get();
    REQUIRE(L);
    luaL_openlibs(L);
    const auto vitals = slurp(ui_dir() / "gamepad/lib/vitals.lua");
    REQUIRE(luaL_loadbuffer(L, vitals.data(), vitals.size(), "lib/vitals.lua") == LUA_OK);
    lua_setglobal(L, "loadVitals");
    const auto pet = slurp(ui_dir() / "gamepad/lib/pet.lua");
    REQUIRE(luaL_loadbuffer(L, pet.data(), pet.size(), "lib/pet.lua") == LUA_OK);
    lua_setglobal(L, "loadPet");
    const int rc = luaL_dostring(L, R"lua(
local settings, petId = {}, 104
local seen, pressed, focus, clicked, sent, assigned, buffs, width
local function noop() end
local function yes() return true end
local function pos() return 0, 0 end
ui = {GetSetting=function(k,default) return settings[k] or default end, SetSetting=function(k,v) settings[k]=v end,
  GetWindowPos=pos, SetCursorPos=noop, GetCursorScreenPos=pos, SameLine=noop, CalcTextSize=pos}
GPSTATE = {petOpen=true, openBuffs=function(page,from) buffs=page..'/'..from end}
hs = {UI = {
  character={Gauge=function(i) return .8, i==16 and 'Frostfang' or 'Giant', 800 end,
    GaugeValues=function() return nil,nil,80 end},
  windows={Text=function(_,id) return id=='Pet8_Button' and 'leave' or id=='Pet9_Button' and 'hold' or 'guard' end,
    ChildShown=yes, ChildGauge=function() return .9, 'Companion' end,
    ChildState=function(_,id) return id~='PetCommand_hold', id=='PetCommand_follow', petId end,
    ClickChild=function(_,id,button) sent=id..'/'..button end},
  cursor={HoldingButton=function() return false end, PickUp=function(_,id) assigned=id return id=='PetCommand_attack' end},
  buffs={Slot=noop}
}}
local vitals = loadVitals()
local libs = {
  ['lib/vitals.lua']=vitals, ['lib/pad.lua']={},
  ['lib/assign.lua']={settled=yes,start=function(_,pickup) return pickup() end},
  ['lib/window.lua']={shown=yes,begin=function(_,opts) width=opts.w return true end,area=function() return 0,0,width,800 end,
    pressed=function(key) return pressed==key end,finish=function() return pressed=='b' end,
    confirm=function(s)
      if not s.confirm then return false end
      if pressed=='yes' then s.confirm[2]() s.confirm=nil end
      return true
    end,
    back=function(close,s) if close and s.confirm then s.confirm=nil return false end return close end},
  ['lib/theme.lua']={C={},px=function(n) return n end,fit=function(text) return text end,
    rect=noop,bar=noop,font=noop,unfont=noop,heading=noop,textIn=noop,draw=noop,
    button=function(id,label,w,h,opts)
      seen[id]={label=label,on=opts.primary,off=opts.disabled}
      return clicked==id and not opts.disabled, focus==id, 0,0,w,h
    end}
}
dofile=function(file) return assert(libs[file], file) end
local P = loadPet()
local function frame(button,key)
  pressed,focus,clicked,seen,sent = key,button,not key and button,{},nil
  P.window()
  return sent
end
local function cycle(label)
  local rows={}
  vitals.addOptions(rows)
  for _,r in ipairs(rows) do
    if r[1]=='Pet layout' then assert(r[2]==label) r[3](1) return end
  end
  error('Missing pet layout option')
end
assert(frame('##Pet0_Button')=='Pet0_Button/left' and seen['##Pet13_Button'])
cycle('Stock')
assert(frame('##PetCommand_attack')=='PetCommand_attack/left')
assert(seen['##PetCommand_back'].label=='Back off' and seen['##PetCommand_follow'].on and not seen['##Pet2HPGauge'])
assert(frame('##PetCommand_hold')==nil and seen['##PetCommand_hold'].off)
local fullWidth=width
frame('##PetCommand_attack','x')
assert(assigned=='PetCommand_attack')
frame('##PetCommand_follow','x')
assert(frame('##Pet1_Button','y')=='Pet1_Button/rightdown')
frame(nil,'b')
frame(nil,'y')
assert(frame('##Pet9_Button')==nil and seen['##Pet9_Button'].off)
assert(frame('##Pet8_Button')==nil)
frame(nil,'b')
frame(nil,'b')
cycle('Commands')
assert(frame('##PetCommand_back')=='PetCommand_back/left' and width<fullWidth and not seen['##PetCommand_sit'])
frame('##PetCommand_more')
assert(frame('##PetCommand_leave')==nil and seen['##PetCommand_sit'])
petId=105
assert(frame(nil,'yes')==nil, 'a replacement pet must not be dismissed')
frame('##PetCommand_leave')
assert(frame(nil,'yes')=='PetCommand_leave/left')
cycle('Compact')
assert(frame('##Pet2HPGauge')=='Pet2HPGauge/left' and seen['##Pet3HPGauge'])
frame(nil,'rb')
assert(buffs=='pet/pet' and not GPSTATE.petOpen)
cycle('Pack view')
assert(vitals.petLayout()=='Stock')
settings['pet.layout']='unknown'
assert(vitals.petLayout()=='Stock')
)lua");
    CHECK_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
}

TEST_CASE("Gamepad UI: the pad helper uses versioned members and explicit optional support") {
    lua_State* L = luaL_newstate();
    REQUIRE(L);
    luaL_openlibs(L);
    REQUIRE(hailstone::test::register_mock_ui_api(L) == LUA_OK);
    REQUIRE(luaL_dostring(L, R"lua(
frame=1
ui={GetFrameCount=function() return frame end,MemoFrame=function() return frame end,GetSetting=function() end,SetSetting=function() end}
hs={gamepad={connected=function() return true end,type=function() return 'xbox' end,
 mode=function() return 'menu' end,pressed=function(name) return name=='a' end,
 set_mode=function(mode) changedMode=mode;return mode end}}
TEST_UI_API_ATTACH(hs)
)lua") == LUA_OK);
    const auto path = ui_dir() / "gamepad/lib/pad.lua";
    REQUIRE(luaL_dofile(L, path.string().c_str()) == LUA_OK);
    lua_setglobal(L, "pad");
    const int rc = luaL_dostring(L, R"lua(
assert(pad.real() and pad.connected() and pad.menuPressed('a') and not pad.menuPressed('b'))
assert(pad.set_mode('cursor')=='cursor' and changedMode=='cursor')
assert(pad.axis('lx')==0, 'an absent optional member uses the existing stand-in')
hs.gamepad=nil;frame=2
assert(not pad.real() and not pad.connected() and not pad.menuPressed('a'))
assert(pad.kind()=='generic' and pad.binding('a')=='interact')
)lua");
    const std::string error = rc == LUA_OK ? "" : lua_tostring(L, -1);
    lua_close(L);
    CHECK_MESSAGE(rc == LUA_OK, error);
}

// Each UI's colour palettes (ui/<name>/lib/palettes.lua: `list`, `default`, `checks`): every palette resolves through
// its `base`, has every colour the default has, and keeps each check's WCAG 2.1 contrast ratio. A translucent
// background is laid over the check's `under` colour (if any) and that over black and over white, and the worse of the
// two counts (the world shows through); a translucent foreground is laid over the background.
namespace {

using Rgba = std::array<double, 4>;
using Palette = std::map<std::string, Rgba>;

Rgba read_color(lua_State* L, int idx) {
    Rgba c{0, 0, 0, 1};
    for (int i = 0; i < 4; ++i) {
        lua_rawgeti(L, idx, i + 1);
        if (lua_isnumber(L, -1)) c[static_cast<std::size_t>(i)] = lua_tonumber(L, -1);
        lua_pop(L, 1);
    }
    return c;
}

std::string field_string(lua_State* L, int idx, const char* key) {
    lua_getfield(L, idx, key);
    std::string s = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
    lua_pop(L, 1);
    return s;
}

double channel(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }
double luminance(const Rgba& c) { return 0.2126 * channel(c[0]) + 0.7152 * channel(c[1]) + 0.0722 * channel(c[2]); }
Rgba over(const Rgba& top, const Rgba& under) {
    double a = top[3];
    return {top[0] * a + under[0] * (1 - a), top[1] * a + under[1] * (1 - a), top[2] * a + under[2] * (1 - a), 1};
}
double contrast(const Rgba& a, const Rgba& b) {
    double x = luminance(a), y = luminance(b);
    if (x < y) std::swap(x, y);
    return (x + 0.05) / (y + 0.05);
}

} // namespace

TEST_CASE("UI palettes: every palette is complete and keeps its UI's contrast checks") {
    fs::path dir = ui_dir();
    if (!fs::exists(dir)) return;
    int packs = 0;
    for (const auto& pack : fs::directory_iterator(dir)) {
        fs::path file = pack.path() / "lib" / "palettes.lua";
        if (!fs::exists(file)) continue;
        INFO(file.string());
        ++packs;
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        int rc = luaL_dofile(L, file.string().c_str());
        REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(lua_istable(L, -1));
        const int P = lua_gettop(L);
        // the palettes, in order, each with its base and own colours
        struct Raw { std::string id, base; Palette colors; };
        std::vector<Raw> raws;
        lua_getfield(L, P, "list");
        REQUIRE(lua_istable(L, -1));
        for (lua_Integer i = 1;; ++i) {
            lua_rawgeti(L, -1, i);
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                break;
            }
            int t = lua_gettop(L);
            Raw r{field_string(L, t, "id"), field_string(L, t, "base"), {}};
            CHECK(!r.id.empty());
            CHECK(!field_string(L, t, "name").empty());
            lua_getfield(L, t, "colors");
            if (lua_istable(L, -1)) {
                lua_pushnil(L);
                while (lua_next(L, -2)) {
                    if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) r.colors[lua_tostring(L, -2)] = read_color(L, lua_gettop(L));
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 2);
            raws.push_back(std::move(r));
        }
        lua_pop(L, 1);
        REQUIRE(raws.size() >= 2);
        std::map<std::string, const Raw*> by_id;
        for (const Raw& r : raws) by_id[r.id] = &r;
        std::function<Palette(const Raw&, int)> resolve = [&](const Raw& r, int depth) {
            Palette out;
            if (!r.base.empty() && depth < 8) {
                auto it = by_id.find(r.base);
                CHECK_MESSAGE(it != by_id.end(), r.id << ": no base " << r.base);
                if (it != by_id.end()) out = resolve(*it->second, depth + 1);
            }
            for (const auto& [k, v] : r.colors) out[k] = v;
            return out;
        };
        const std::string def = field_string(L, P, "default");
        REQUIRE(by_id.count(def) == 1);
        const Palette base = resolve(*by_id[def], 0);
        // the checks
        struct Check { std::string fg, bg, under; double ratio; };
        std::vector<Check> checks;
        lua_getfield(L, P, "checks");
        REQUIRE(lua_istable(L, -1));
        for (lua_Integer i = 1;; ++i) {
            lua_rawgeti(L, -1, i);
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                break;
            }
            Check c;
            lua_rawgeti(L, -1, 1); c.fg = lua_tostring(L, -1) ? lua_tostring(L, -1) : ""; lua_pop(L, 1);
            lua_rawgeti(L, -1, 2); c.bg = lua_tostring(L, -1) ? lua_tostring(L, -1) : ""; lua_pop(L, 1);
            lua_rawgeti(L, -1, 3); c.ratio = lua_tonumber(L, -1); lua_pop(L, 1);
            lua_rawgeti(L, -1, 4); c.under = lua_isstring(L, -1) ? lua_tostring(L, -1) : ""; lua_pop(L, 1);
            lua_pop(L, 1);
            checks.push_back(c);
        }
        lua_pop(L, 1);
        CHECK(!checks.empty());
        // The colour-vision modes' colours (`colourVision`, game/accessibility.h), laid over every palette as
        // lib/theme.lua does (only tokens the palette has); each palette must keep its checks under each of them.
        std::vector<std::pair<std::string, Palette>> overlays{{"", {}}};
        lua_getfield(L, P, "colourVision");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2)) {
                if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) {
                    Palette o;
                    lua_pushnil(L);
                    while (lua_next(L, -2)) {
                        if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) {
                            CHECK_MESSAGE(base.count(lua_tostring(L, -2)) == 1, "colourVision names no token " << lua_tostring(L, -2));
                            o[lua_tostring(L, -2)] = read_color(L, lua_gettop(L));
                        }
                        lua_pop(L, 1);
                    }
                    overlays.emplace_back(lua_tostring(L, -2), std::move(o));
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        for (const Raw& r : raws)
        for (const auto& variant : overlays) {
            Palette p = resolve(r, 0);
            for (const auto& [k, v] : variant.second)
                if (p.count(k)) p[k] = v;
            const std::string mode = variant.first.empty() ? "off" : variant.first;
            INFO("colour vision: " << mode);
            for (const auto& [k, v] : base) CHECK_MESSAGE(p.count(k) == 1, r.id << " has no colour " << k);
            for (const Check& c : checks) {
                if (!p.count(c.fg) || !p.count(c.bg) || (!c.under.empty() && !p.count(c.under))) {
                    CHECK_MESSAGE(false, r.id << ": check " << c.fg << " on " << c.bg << " names a missing colour");
                    continue;
                }
                double worst = 1e9;
                for (const Rgba& world : {Rgba{0, 0, 0, 1}, Rgba{1, 1, 1, 1}}) {
                    Rgba under = c.under.empty() ? world : over(p.at(c.under), world);
                    Rgba bg = over(p.at(c.bg), under);
                    worst = std::min(worst, contrast(over(p.at(c.fg), bg), bg));
                }
                CHECK_MESSAGE(worst >= c.ratio, r.id << ": " << c.fg << " on " << c.bg << " is " << worst << ":1, needs "
                                                     << c.ratio << ":1");
            }
        }
        lua_close(L);
    }
    CHECK(packs >= 1);
}

// Exercise the modern UI's default layout across the full size and scale matrix, including screens where the
// hotbar alone is wider than the viewport. Frame sizes come from player.lua, hotbuttons.lua, lib/bufftray.lua, etc.
TEST_CASE("UI layout: the modern UI's default places fit every screen") {
    fs::path file = ui_dir() / "modern" / "lib" / "layout.lua";
    if (!fs::exists(file)) return;
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    int rc = luaL_dofile(L, file.string().c_str());
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    REQUIRE(lua_istable(L, -1));
    lua_setglobal(L, "layout");
    const char* check = R"lua(
local L = layout
local function tray(n, icon, cols) -- lib/bufftray.lua's size for n icons, cols to a row
  local c, rows = math.max(1, math.min(cols, n)), math.max(1, math.ceil(n / cols))
  return c * (icon + 4) - 4 + 12, rows * (icon + 12 + 4) - 4 + 10
end
local SCENES = {
  caster = {
    HotButtonWnd = { 614, 58 }, CastSpellWnd = { 416, 56 }, PlayerWindow = { 300, 116 }, CompassWindow = { 300, 30 },
    Minimap = { 200, 248 }, EQMainWnd = { 44, 44 }, Chat1 = "fit", BuffWindow = { "tray", 1, 34 },
  },
  melee = {
    HotButtonWnd = { 614, 58 }, PlayerWindow = { 300, 104 }, TargetWindow = { 300, 84 }, CompassWindow = { 300, 30 },
    Minimap = { 200, 248 }, EQMainWnd = { 44, 44 }, Chat1 = "fit", BuffWindow = { "tray", 6, 34 },
    GroupWindow = { 210, 200 },
  },
  busy = {
    HotButtonWnd = { 614, 58 }, HotButtonWnd2 = { 614, 58 }, CastSpellWnd = { 596, 56 },
    PlayerWindow = { 300, 162 }, TargetWindow = { 300, 172 }, PetInfoWindow = { 240, 150 }, CompassWindow = { 300, 30 },
    Minimap = { 200, 248 }, EQMainWnd = { 44, 44 }, Chat1 = "fit", BuffWindow = { "tray", 30, 34 },
    ShortDurationBuffWindow = { "tray", 8, 26 }, GroupWindow = { 210, 358 }, ExtendedTargetWnd = { 210, 199 },
    AuraWindow = { 190, 80 }, PotionBeltWnd = { 228, 52 }, BreathWindow = { 240, 38 },
  },
}
local function frames(scene, s, room)
  local f = {}
  for k, v in pairs(scene) do
    if v == "fit" then
      f[k] = { w = 470 * s, h = 250 * s, fit = true }
    elseif v[1] == "tray" then
      local w, h = tray(v[2], v[3], math.min(14, math.max(1, math.floor((room / s - 12 + 4) / (v[3] + 4)))))
      f[k] = { w = w * s, h = h * s }
    else
      f[k] = { w = v[1] * s, h = v[2] * s }
    end
  end
  return f
end
local SIZES = { { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 800 }, { 1366, 768 }, { 1440, 900 },
  { 1600, 900 }, { 1920, 1080 }, { 1920, 1200 }, { 2560, 1080 }, { 2560, 1440 }, { 3440, 1440 }, { 3840, 1600 },
  { 3840, 2160 }, { 5120, 1440 }, { 5120, 2880 }, { 1080, 1920 } }
local fails, solves, clear = {}, 0, 0
local function check(name, scene, W, H, s, rounded)
  local where = string.format("%s %dx%d at %.2f", name, W, H, s)
  local function input(room)
    local f = frames(scene, s, room)
    if rounded then -- hud.Window hands the layout whole pixels
      for _, r in pairs(f) do r.w, r.h = math.floor(r.w + 0.5), math.floor(r.h + 0.5) end
    end
    return f
  end
  -- The trays wrap to the room the layout gives them (lib/bufftray.lua), so solve twice.
  local f = input(L.Solve(W, H, s, input(1e9)).trayRoom)
  local r = L.Solve(W, H, s, f)
  local covered, area, oversized = 0, 0, false
  for k, v in pairs(f) do
    local a = r[k]
    if not a then
      fails[#fails + 1] = where .. ": " .. k .. " has no place"
      return
    end
    if a.x < 0 or a.y < 0 or a.x > math.max(0, W - a.w) or a.y > math.max(0, H - a.h) then
      fails[#fails + 1] = where .. ": " .. k .. " is off the screen"
    end
    if a.w < (v.fit and 240 * s or v.w) or a.h < (v.fit and 120 * s or v.h) then
      fails[#fails + 1] = where .. ": " .. k .. " shrank below its size"
    end
    if a.w > W or a.h > H then oversized = true end
    area = area + a.w * a.h
    for other in pairs(f) do
      if k < other and r[other] then covered = covered + L.Overlap(a, r[other]) end
    end
  end

  -- Keep the previous guarantees and check cramped landscape and portrait regressions explicitly.
  -- Outside those sizes, cap pairwise overlap at 2.5% of the screen when all the frames could fit
  -- by area. An oversize frame or more than one screen of windows cannot fit at this scale.
  local mustFit = (name ~= "busy" and W >= 1000 * s and H >= 600 * s) or (W >= 1280 * s and H >= 720 * s)
    or (W == 1280 and H == 800 and s == 1.25) or (W == 1600 and H == 900 and s == 1.5)
    or (W == 1080 and H == 1920 and s == 1.75) or (W == 1024 * s and H == 576 * s)
  -- Count every pair even when windows cannot fit. The number of pairs grows quadratically with
  -- the number of screenfuls of HUD, so allow for that excess only when the area exceeds the screen.
  local fill = area / (W * H)
  local limit = (oversized and 0.05 or 0.025) + math.max(0, fill * fill - 1)
  if covered == 0 then
    if not rounded then clear = clear + 1 end
  elseif mustFit or covered > limit * W * H then
    fails[#fails + 1] = where .. ": " .. covered .. " pixels of overlap"
  end
  local x, y = L.Place(r, "Chat2", 300 * s, 200 * s, s)
  if not x or y + 200 * s > r.Chat1.y + r.Chat1.h + 0.5 then
    fails[#fails + 1] = where .. ": Chat2 is not placed"
  end
  if L.Place(r, "SomePluginFrame", 100, 100, s) ~= nil then
    fails[#fails + 1] = "a frame it does not know was placed"
  end
end
for name, scene in pairs(SCENES) do
  for _, size in ipairs(SIZES) do
    for _, s in ipairs({ 1, 1.25, 1.5, 1.75, 2, 2.5, 3 }) do
      check(name, scene, size[1], size[2], s)
      solves = solves + 1
    end
  end
end
check("busy", SCENES.busy, 1280, 800, 1.25, true)
check("busy", SCENES.busy, 1600, 900, 1.5, true)
check("busy", SCENES.busy, 1080, 1920, 1.75, true)
check("busy", SCENES.busy, 1280, 720, 1.25, true)
check("busy", SCENES.busy, 2560, 1440, 2.5, true)
if clear < 265 then fails[#fails + 1] = clear .. " layouts have no overlap, expected at least 265" end
return fails, solves
)lua";
    rc = luaL_loadstring(L, check);
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    rc = lua_pcall(L, 0, 2, 0);
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    CHECK(lua_tointeger(L, -1) == 357);
    REQUIRE(lua_istable(L, -2));
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, -2));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, -2, i);
        CHECK_MESSAGE(false, std::string(lua_tostring(L, -1)));
        lua_pop(L, 1);
    }
    CHECK(n == 0);
    lua_close(L);
}

// A rolled-up chat (its tab strip only) keeps just its strip's height in the default layout, so the room the open
// chat would take is the screen's again.
TEST_CASE("UI layout: a rolled-up chat keeps only its tab strip's room") {
    fs::path file = ui_dir() / "modern" / "lib" / "layout.lua";
    if (!fs::exists(file)) return;
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    int rc = luaL_dofile(L, file.string().c_str());
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    lua_setglobal(L, "layout");
    const char* code = R"lua(
local L = layout
local function solve(rolled)
  local frames = {
    Chat1 = { w = 470, h = 26, fit = true, rolled = rolled },
    HotButtonWnd = { w = 614, h = 58 }, PlayerWindow = { w = 300, h = 116 },
    CompassWindow = { w = 300, h = 30 }, EQMainWnd = { w = 44, h = 44 },
  }
  local r = L.Solve(1280, 800, 1, frames)
  return r.Chat1.w, r.Chat1.h, r.Chat1.y
end
local rw, rh, ry = solve(true)
local ow, oh, oy = solve(false)
return rw, rh, ry, ow, oh, oy
)lua";
    rc = luaL_loadstring(L, code);
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    rc = lua_pcall(L, 0, 6, 0);
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    const double oy = lua_tonumber(L, -1), oh = lua_tonumber(L, -2), ow = lua_tonumber(L, -3);
    const double ry = lua_tonumber(L, -4), rh = lua_tonumber(L, -5), rw = lua_tonumber(L, -6);
    CHECK(rw == doctest::Approx(ow));          // still the width the layout gives the chat
    CHECK(rh == doctest::Approx(26));          // (the strip)
    CHECK(oh > rh);
    CHECK(ry > oy);                            // it sits lower, and the room above it is free
    lua_close(L);
}

TEST_CASE("Hotbar Manager geometry: preserves inherited columns and lays out each requested row") {
    const fs::path file = ui_dir() / "modern" / "lib" / "hotbar_layout.lua";
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), &lua_close);
    REQUIRE(lua);
    luaL_openlibs(lua.get());
    REQUIRE(luaL_dostring(lua.get(), "hs = { UI = {} }") == LUA_OK);
    REQUIRE(luaL_dofile(lua.get(), file.string().c_str()) == LUA_OK);
    lua_setglobal(lua.get(), "L");
    const int rc = luaL_dostring(lua.get(), R"lua(
local inherited = L.geometry({ scale = 100, gap = 4, rows = 3, legacyColumns = 5, spinner = true }, 12, 1)
assert(inherited.cols == 5 and inherited.rows == 3 and inherited.pager > 0)
local x, y = L.cell(inherited, 11)
assert(x == inherited.left and y == inherited.top + 2 * (inherited.size + inherited.gap))

local sized = L.geometry({ scale = 175, gap = 4, rows = 6, spinner = false }, 10, 1, 240, 400)
assert(sized.cols == 2 and sized.rows == 6 and sized.height <= 400)
x, y = L.cell(sized, 10)
assert(x == sized.left and y == sized.top + 5 * (sized.size + sized.gap))
x, y = L.cell(sized, 1, true, true)
assert(x == sized.left and y == sized.top)

x, y = L.origin(9, 800, 600, 300, 50, 2)
assert(x == 484 and y == 534)
local bar = { enabled = true, showIn = 'Pet present', targetRule = 'Has target' }
assert(not L.shown(bar, { pet = true, target = false }))
assert(L.shown(bar, { pet = true, target = true }))
bar.enabled = false
assert(not L.shown(bar, { pet = true, target = true }))
)lua");
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(lua.get(), -1)));
}

TEST_CASE("Hotbar Manager action draft: previews and reverses overlapping swaps across pages and bars") {
    const fs::path file = ui_dir() / "modern" / "lib" / "hotbar_manager_actions.lua";
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), &lua_close);
    REQUIRE(lua);
    luaL_openlibs(lua.get());
    REQUIRE(luaL_dostring(lua.get(), R"lua(
local function key(bar, page, slot) return bar .. ':' .. page .. ':' .. slot end
local source, otherPage, otherBar = '1:4:2', '1:6:3', '3:2:1'
slots = { [source] = 'Heal', [otherPage] = 'Root', [otherBar] = '' }
hs = { UI = { hotbars = {} } }
hs.UI.hotbars.ActionSpec = function(...) return slots[key(...)] end
hs.UI.hotbars.SwapActions = function(swaps, validateOnly)
  for _, move in ipairs(swaps) do
    local from, to = key(table.unpack(move.from)), key(table.unpack(move.to))
    if slots[from] ~= move.fromSpec or slots[to] ~= move.toSpec then return false, 'changed slot' end
  end
  if not validateOnly then
    for _, move in ipairs(swaps) do
      local from, to = key(table.unpack(move.from)), key(table.unpack(move.to))
      slots[from], slots[to] = slots[to], slots[from]
    end
  end
  return true
end
    )lua") == LUA_OK);
    REQUIRE(luaL_dofile(lua.get(), file.string().c_str()) == LUA_OK);
    lua_setglobal(lua.get(), "A");
    const int rc = luaL_dostring(lua.get(), R"lua(
A.drag(1, 4, 2)
A.drop(1, 6, 3)
A.drag(1, 6, 3)
A.drop(3, 2, 1)
assert(A.dirty() and A.validate())
assert(slots['1:4:2'] == 'Heal' and slots['1:6:3'] == 'Root' and slots['3:2:1'] == '')
local bar, page, slot = A.source(3, 2, 1)
assert(bar == 1 and page == 4 and slot == 2)
slots['3:2:1'] = 'Changed'
assert(not A.apply())
assert(slots['1:4:2'] == 'Heal' and slots['1:6:3'] == 'Root')
slots['3:2:1'] = ''
assert(A.apply())
assert(slots['1:4:2'] == 'Root' and slots['1:6:3'] == '' and slots['3:2:1'] == 'Heal')
assert(A.rollback())
assert(slots['1:4:2'] == 'Heal' and slots['1:6:3'] == 'Root' and slots['3:2:1'] == '')
assert(A.dirty())
A.revert()
assert(not A.dirty() and not A.source(3, 2, 1))
)lua");
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(lua.get(), -1)));
}

// The modern UI's grid snapping (ui/modern/lib/snap.lua): a dragged window's near or far edge goes to the nearest
// grid line, or flush with the screen's edge when that is nearer, in whole pixels.
TEST_CASE("UI snap: window positions and resize edges land on the grid") {
    fs::path file = ui_dir() / "modern" / "lib" / "snap.lua";
    if (!fs::exists(file)) return;
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    int rc = luaL_dofile(L, file.string().c_str());
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    REQUIRE(lua_istable(L, -1));
    lua_setglobal(L, "snap");
    auto axis = [&](double raw, double size, double screen, double grid) {
        lua_getglobal(L, "snap");
        lua_getfield(L, -1, "Axis");
        lua_pushnumber(L, raw);
        lua_pushnumber(L, size);
        lua_pushnumber(L, screen);
        lua_pushnumber(L, grid);
        REQUIRE(lua_pcall(L, 4, 1, 0) == LUA_OK);
        double v = lua_tonumber(L, -1);
        lua_pop(L, 2);
        return v;
    };
    // the near edge: 103 -> 100, 106 -> 110
    CHECK(axis(103, 50, 1000, 10) == 100);
    CHECK(axis(106, 50, 1000, 10) == 110);
    // the far edge nearer a line: left 102, right 149 -> the right edge on 150
    CHECK(axis(102, 47, 1000, 10) == 103);
    // the screen's right edge (996 is no grid line) when it is nearer than either edge's line, not otherwise
    CHECK(axis(754, 240, 996, 10) == 756);
    CHECK(axis(752, 240, 996, 10) == 750);
    // a fractional grid (10 design pixels at a 125 % UI scale) gives whole pixels; a tie keeps the near edge
    CHECK(axis(37, 40, 1000, 12.5) == 38);
    CHECK(axis(30, 40, 1000, 12.5) == 25);
    // no grid: unchanged
    lua_getglobal(L, "snap");
    lua_getfield(L, -1, "Axis");
    lua_pushnumber(L, 33.5);
    lua_pushnumber(L, 10);
    lua_pushnumber(L, 100);
    lua_pushnil(L);
    REQUIRE(lua_pcall(L, 4, 1, 0) == LUA_OK);
    CHECK(lua_tonumber(L, -1) == 33.5);
    // a resize: the dragged far edge goes to the nearest grid line, or the screen's far edge when that is nearer
    auto extent = [&](double origin, double size, double delta, double minSize, double scale, double screen,
                      double grid) {
        lua_getglobal(L, "snap");
        lua_getfield(L, -1, "Extent");
        lua_pushnumber(L, origin);
        lua_pushnumber(L, size);
        lua_pushnumber(L, delta);
        lua_pushnumber(L, minSize);
        lua_pushnumber(L, scale);
        lua_pushnumber(L, screen);
        if (grid > 0) lua_pushnumber(L, grid);
        else lua_pushnil(L);
        REQUIRE(lua_pcall(L, 7, 1, 0) == LUA_OK);
        const double v = lua_tonumber(L, -1);
        lua_pop(L, 2);
        return v;
    };
    CHECK(extent(103, 50, 4, 20, 1, 1000, 10) == 57);        // off-grid origin; far edge 157 -> 160
    CHECK(extent(103, 50, -45, 20, 1, 1000, 10) == 20);      // minimum size wins over the grid
    // a fractional screen grid (10 design pixels at 125 %): 20 + 5 / 1.25 = 24 puts the far edge at 131, nearer the
    // line at 125 than 137.5, so it pulls back to (125 - 101) / 1.25; 10 pixels on (edge 136) it reaches 137.5
    CHECK(extent(101, 20, 5, 10, 1.25, 1000, 12.5) == doctest::Approx(19.2));
    CHECK(extent(101, 20, 10, 10, 1.25, 1000, 12.5) == doctest::Approx(29.2));
    // the screen's right edge (196 is no grid line): flush with it when nearer than the line, the line on a tie
    CHECK(extent(103, 50, 42, 20, 1, 196, 10) == 93);        // edge 195: 196 is nearer than 200
    CHECK(extent(103, 50, 40, 20, 1, 196, 10) == 87);        // edge 193: 190 and 196 tie, the line wins
    CHECK(extent(10, 40, 9, 20, 1.25, 63.4, 12.5) == doctest::Approx((63.4 - 10) / 1.25)); // edge 69 -> 63.4
    CHECK(extent(103, 50, 3, 20, 1.25, 1000, 0) == doctest::Approx(52.4)); // Shift or snap off: raw resize
    lua_close(L);
}

// The modern UI's libraries (lib/hud.lua, lib/theme.lua, lib/style.lua) run here over a stand-in `ui` and `hs`: no
// ImGui, the frame count, the screen, the settings and the game's windows as each check sets them. ui.Begin answers
// false, so a frame is placed and noted but its body is not drawn. Each chunk returns a list of failures.
namespace {

const char* kModernStubs = R"lua(
local base = ...
local real_dofile = dofile
solves = 0
dofile = function(p)
  local m = assert(loadfile(base .. "/" .. p))()
  if p == "lib/layout.lua" then -- counted, to see when the layout is worked out
    local solve = m.Solve
    m.Solve = function(...) solves = solves + 1 return solve(...) end
  end
  return m
end
local function noop() end
local function numbers() -- ui.Col and the like: a distinct number for each name
  local n = 0
  return setmetatable({}, { __index = function(t, k) n = n + 1 rawset(t, k, n) return n end })
end
settings, frame, gets, colorDepth, varDepth = {}, 1, 0, 0, 0
-- ui.WindowUp and ui.StateRevision as the client gives them: a window is up for the frames after its Begin, the
-- revision moves with each setting written and each ui.Invalidate (and with each frame here: the checks also write
-- `settings` directly).
local begun, current, revision = {}, nil, 0
local sharedValues = {}
io_ = { width = 1600, height = 900, uiScale = 1, fps = 60, mouseDX = 0, mouseDY = 0 }
ui = setmetatable({
  GetSetting = function(k, d) gets = gets + 1 local v = settings[k] if v == nil then return d end return v end,
  SetSetting = function(k, v)
    local s = type(v) == "boolean" and (v and "1" or "0") or tostring(v)
    if settings[k] ~= s then revision = revision + 1 end
    settings[k] = s
  end,
  StateRevision = function() return revision * 1000000 + frame end,
  Invalidate = function() revision = revision + 1 end,
  WindowUp = function(name, frames) local at = begun[name] return at ~= nil and frame - at <= (frames or 1) end,
  GetWindowId = function() return current end,
  GetFrameCount = function() return frame end,
  MemoFrame = function() return frame end,
  -- ui.FrameShared as the client's, without the paint recording: one value per key a frame, for every import.
  FrameShared = function(key, build)
    local hit = sharedValues[key]
    if hit and hit.frame == frame then return hit.value end
    local value = build()
    sharedValues[key] = { frame = frame, value = value }
    return value
  end,
  GetTime = function() return frame / 60 end,
  GetIO = function() return io_ end,
  GetMousePos = function() return 0, 0 end,
  Begin = function(name) begun[name], current = frame, name return false end,
  CalcTextSize = function(t) return 7 * (utf8.len(t) or #t), 13 end,
  PushStyleColors = function(l) local n = #l // 5 colorDepth = colorDepth + n pushedColors = l return n end,
  PushStyleVars = function(l) local n = #l // 3 varDepth = varDepth + n return n end,
  PushStyleColor = function() colorDepth = colorDepth + 1 end,
  PushStyleVar = function() varDepth = varDepth + 1 end,
  PopStyleColor = function(n) colorDepth = colorDepth - (n or 1) end,
  PopStyleVar = function(n) varDepth = varDepth - (n or 1) end,
  WindowFlags = numbers(), Cond = numbers(), StyleVar = numbers(), Col = numbers(), Mouse = numbers(),
  HoveredFlags = numbers(),
}, { __index = function() return noop end })
shownWindows = {}
hs = setmetatable({
  ReplaceWindow = function(w) return shownWindows[w] == true, 100, 100 end,
  WindowShown = function(w) return shownWindows[w] == true end,
}, { __index = function() return noop end })
TEST_UI_API_ATTACH(hs)
)lua";

std::vector<std::string> run_modern(const char* chunk) {
    std::vector<std::string> fails;
    const fs::path base = ui_dir() / "modern";
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    REQUIRE(hailstone::test::register_mock_ui_api(L) == LUA_OK);
    for (const char* code : {kModernStubs, chunk}) {
        int rc = luaL_loadstring(L, code);
        if (rc == LUA_OK) {
            lua_pushstring(L, base.string().c_str());
            rc = lua_pcall(L, 1, 1, 0);
        }
        if (rc != LUA_OK) {
            fails.emplace_back(lua_tostring(L, -1));
            break;
        }
        if (lua_istable(L, -1)) {
            const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer i = 1; i <= n; ++i) {
                lua_rawgeti(L, -1, i);
                fails.emplace_back(lua_tostring(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    lua_close(L);
    return fails;
}

} // namespace

TEST_CASE("UI modern unit frames: a failed draft save restores the previous layout") {
    const char* check = R"lua(
local storage = "hud.unitFrames.v2"
local original = "2:Target;Value Ledger;width=318;"
settings[storage] = original
local addonKey = "addon:72616964/roster"
local addonSaved = { preset = "Twin Rails" }
local native = ui.SetSetting
local rejectBuiltin = false
ui.SetSetting = function(key, value)
  if rejectBuiltin and key == storage then return false end
  native(key, value)
  return true
end
ui.managed_frames = function()
  return {{ key = addonKey, title = "Raid Roster", kind = "raid", resources = { "health" }, follow_presets = true }}
end
ui.managed_frame_settings = function(key)
  assert(key == addonKey)
  return addonSaved
end
ui.managed_frame_set_settings = function(key, value)
  assert(key == addonKey)
  addonSaved = value or {}
  return true
end
local flushes, failFlush = 0, true
local diskBuiltin, diskAddon
ui.FlushSettings = function()
  flushes = flushes + 1
  if failFlush then failFlush = false; return false end
  diskBuiltin, diskAddon = settings[storage], addonSaved
  return true
end

local F = dofile("lib/unit_frames.lua")
F.BeginDraft()
assert(F.Value("Target", "width") == 318, "the original layout is read")
assert(F.StagePreset("Target", "Gilded Frames", true))
local ok, reason = F.ApplyDraft()
assert(not ok and reason:find("to disk", 1, true), "Apply reports disk failure")
assert(flushes == 2 and diskBuiltin == original and diskAddon.preset == "Twin Rails" and diskAddon.width == nil,
  "rollback flushes the previous built-in and add-on settings")
assert(F.Value("Target", "width") == 318 and F.Preset("Target") == "Value Ledger",
  "the restored built-in layout is the original")
assert(F.Preset(addonKey) == "Twin Rails" and F.DraftPreset(addonKey) == "Gilded Frames",
  "the failed Apply leaves the draft in place")

rejectBuiltin = true
ok, reason = F.ApplyDraft()
assert(not ok and reason:find("unit frame settings", 1, true), "Apply reports a rejected built-in setting")
assert(flushes == 2 and addonSaved.preset == "Twin Rails" and addonSaved.width == nil,
  "a rejected built-in setting restores the add-on settings without a disk write")
rejectBuiltin = false
assert(F.ApplyDraft(), "the same draft can be retried")
assert(flushes == 3 and diskBuiltin:find("Gilded Frames", 1, true) and diskAddon.preset == "Gilded Frames")
assert(F.DraftChanges() == 0)
assert(F.Move("Target", 12, 24) and F.Position("Target").y == 24)
assert(flushes == 3, "direct frame movement still defers saving")
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

// The host refuses a resource the pack has no bar for (managed_frame.cpp); the pack skips one all the same, so a
// descriptor that got past it can never make the manager's bar options or preview fail.
TEST_CASE("UI modern unit frames: an add-on frame's unknown resource is skipped") {
    const char* check = R"lua(
local addonKey = "addon:72616964/roster"
ui.managed_frames = function()
  return {{ key = addonKey, title = "Raid Roster", kind = "raid", resources = { "health", "rage" }, follow_presets = true }}
end
ui.managed_frame_settings = function() return {} end
local F = dofile("lib/unit_frames.lua")
F.Frames()
assert(#F.resources[addonKey] == 1 and F.resources[addonKey][1] == "health", "only the known resource is kept")
assert(F.Fields(addonKey, "Bars", "rage") == nil and F.Fields(addonKey, "Bars", "health"))
F.BeginDraft()
local preview = F.DraftPreview(addonKey)
assert(preview and preview.bars.health and preview.bars.rage == nil, "the preview builds without the unknown bar")
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

TEST_CASE("UI modern unit frames: cached captions follow exact values, formatting, and fallbacks") {
    const char* check = R"lua(
local f = dofile("lib/unit_frames.lua")
local settings = { readout = "Exact + percent", fallback = "Percent", hideFull = false }
local c = { bars = { health = settings }, groupDigits = true, abbreviate = false }
local hp = { id = "health", current = 1234567, maximum = 2000000, fraction = .62 }
assert(f.Readout(c, hp) == "1,234,567 / 2,000,000 (62%)")
hp.current, hp.fraction = 765432, .38
assert(f.Readout(c, hp) == "765,432 / 2,000,000 (38%)")
settings.readout = "Missing"
assert(f.Readout(c, hp) == "−1,234,568")
settings.readout = "Current"
hp.current = -1234567890
assert(f.Readout(c, hp) == "-1,234,567,890")
hp.current = 1234567890123
assert(f.Readout(c, hp) == "1,234,567,890,123")
c.groupDigits = false
assert(f.Readout(c, hp) == "1234567890123")
hp.current, c.abbreviate = 1200, true
assert(f.Readout(c, hp) == "1.2k")
hp.maximum = nil
assert(f.Readout(c, hp) == "38%")
settings.fallback = "Dash"
assert(f.Readout(c, hp) == "—")
settings.hideFull, hp.fraction = true, 1
assert(f.Readout(c, hp) == nil)
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

// Show pulsing bard songs (a Hailstone extension) on Cast starts from the former Player menu's setting and follows
// it, until the manager sets it for Cast.
TEST_CASE("UI modern unit frames: the pulsing bard songs toggle starts from the stock setting") {
    const char* check = R"lua(
local F = dofile("lib/unit_frames.lua")
settings["player.showPulsingSongs"] = "1"
assert(F.Preview("Cast").showPulsingSongs == true, "Cast starts from the legacy setting")
frame = frame + 1
settings["player.showPulsingSongs"] = "0"
assert(F.Preview("Cast").showPulsingSongs == false, "Cast follows the legacy setting while unset")
assert(F.Edit("Cast", "showPulsingSongs", false), "an explicit choice is kept")
assert(F.Edit("Cast", "castMode", "Always"))
frame = frame + 1
settings["player.showPulsingSongs"] = "1"
local cast = F.Preview("Cast")
assert(cast.castMode == "Always" and cast.showPulsingSongs == false,
  "a choice made in the manager sticks, even one that matched the legacy setting")
assert(F.IsStock("Cast") and F.Get("Cast") == nil, "visibility edits keep the stock cast appearance")
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

// The former Player menu's Always show cast bar (player.alwaysShowCastBar) has no menu item now: it is Cast's default
// Show cast bar, until a choice is made under Cast.
TEST_CASE("UI modern unit frames: the former Always show cast bar is Cast's default") {
    const char* check = R"lua(
local F = dofile("lib/unit_frames.lua")
local Cast = dofile("lib/player_cast.lua")
local idle = { casting = false, fraction = 0 }
settings["player.alwaysShowCastBar"] = "1"
local cast = F.Preview("Cast")
assert(cast.castMode == "Always" and Cast.Visible(cast, idle), "Cast keeps the empty bar the player chose")
assert(F.IsStock("Cast") and F.Get("Cast") == nil, "without styling the stock cast row")
frame = frame + 1
settings["player.alwaysShowCastBar"] = "0"
cast = F.Preview("Cast")
assert(cast.castMode == "Stock" and not Cast.Visible(cast, idle), "and follows the old setting while unset")
frame = frame + 1
settings["player.alwaysShowCastBar"] = "1"
assert(F.Edit("Cast", "castMode", "Stock"), "a choice made under Cast")
frame = frame + 1
cast = F.Preview("Cast")
assert(cast.castMode == "Stock" and not Cast.Visible(cast, idle), "is kept over the old setting")
assert(settings["player.alwaysShowCastBar"] == "1", "which is never written")
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

TEST_CASE("UI modern unit frames: legacy Player cast choices save under Cast") {
    const char* check = R"lua(
local storage = "hud.unitFrames.v2"
local original = "2:Player;Combat Strip;castMode=Always;showPulsingSongs=true;showXp=false;|Cast;Combat Strip;"
settings[storage] = original
ui.FlushSettings = function() return true end
local F = dofile("lib/unit_frames.lua")
F.BeginDraft()
local cast = F.Get("Cast")
assert(cast.castMode == "Always" and cast.showPulsingSongs == true, "the attached Cast uses both saved Player choices")
assert(F.Value("Player", "castMode") == nil and F.Value("Player", "showPulsingSongs") == nil)
assert(F.Preset("Player") == "Combat Strip" and F.Value("Player", "showXp") == false)
assert(F.DraftChanges() == 0 and settings[storage] == original, "loading a legacy layout does not write it")
assert(F.EditDraft("Target", "width", 320) and F.ApplyDraft())
local player = assert(settings[storage]:match("Player;[^|]+"))
local savedCast = assert(settings[storage]:match("Cast;[^|]+"))
assert(player == "Player;Combat Strip;showXp=false;", "the Player record keeps its unrelated edit")
assert(savedCast:find("castMode=Always;", 1, true) and savedCast:find("showPulsingSongs=true;", 1, true),
  "the next save writes the migrated values under Cast")
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

TEST_CASE("UI modern unit frames: an explicit Cast choice takes precedence over a legacy Player choice") {
    const char* check = R"lua(
local storage = "hud.unitFrames.v2"
local player = "2:Player;Combat Strip;castMode=Always;showPulsingSongs=true;|"
settings[storage] = player .. "Cast;Combat Strip;castMode=Never;showPulsingSongs=false;"
local F = dofile("lib/unit_frames.lua")
local cast = F.Get("Cast")
assert(cast.castMode == "Never" and cast.showPulsingSongs == false, "explicit Cast values win, including false")

frame = frame + 1
settings[storage] = player .. "Cast;Combat Strip;showPulsingSongs=false;"
cast = F.Get("Cast")
assert(cast.castMode == "Always" and cast.showPulsingSongs == false, "migration resolves each field independently")

frame = frame + 1
settings[storage] = player .. "Cast;Combat Strip;dockMode=Detached;castMode=Never;"
cast = F.Get("Cast")
assert(cast.dockMode == "Detached" and cast.castMode == "Never" and cast.showPulsingSongs == false,
  "the old Player choices do not change an already detached Cast")
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

TEST_CASE("UI modern unit frames: older Player cast styling follows its stock Cast") {
    const char* check = R"lua(
settings["hud.unitFrames.v2"] = "2:Player;Combat Strip;castHeight=11;showCastName=false;"
local F = dofile("lib/unit_frames.lua")
local cast = F.Preview("Cast")
assert(cast.bars.cast.height == 11 and cast.showCastName == false, "Cast keeps legacy Player appearance edits")
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

// The stock Target shows a buff's duration under a minute; a customised Target keeps that by default.
TEST_CASE("UI modern unit frames: a customised Target shows effect durations by default") {
    const char* check = R"lua(
local F = dofile("lib/unit_frames.lua")
assert(F.Edit("Target", "width", 320) and F.Get("Target").showAuraTimes == true, "Target shows durations")
assert(F.Edit("Player", "showXp", false) and F.Get("Player").showAuraTimes == false, "Player's default is unchanged")
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

// The manager's draft is in memory only and belongs to one character: after a change of character the manager starts
// a fresh draft from that character's saved frames.
TEST_CASE("UI modern unit frames: another character does not take the draft") {
    const char* check = R"lua(
local who = "Alpha"
hs.InGame = function() return true end
hs.Name = function() return who end
local F = dofile("lib/unit_frames.lua")
F.BeginDraft()
assert(F.EditDraft("Target", "width", 320) and F.DraftChanges() == 1)
frame = frame + 1
assert(F.DraftChanges() == 1 and F.DraftValue("Target", "width") == 320, "the same character keeps the draft")
who = "Beta"
frame = frame + 1
assert(F.DraftChanges() == 0 and F.DraftValue("Target", "width") == 300, "another character starts a fresh draft")
)lua";
    for (const std::string& failure : run_modern(check)) CHECK_MESSAGE(false, failure);
}

// A customised frame's offset is whole design pixels. Dragged with snap off at UI scale 4, one screen pixel a frame is a
// quarter of one: the drag's running total moves it a design pixel every four.
TEST_CASE("UI modern HUD: a slow drag moves a customised frame at a large UI scale") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "hud.lua")) return;
    const char* check = R"lua(
local hud = dofile("lib/hud.lua")
local F = dofile("lib/unit_frames.lua")
local last, active = nil, nil
ui.Begin = function() return true end
ui.GetWindowPos = function() return 0, 0 end
ui.GetScrollY = function() return 0 end
ui.InvisibleButton = function(id) last = id return false end
ui.IsItemActive = function() return active ~= nil and last == active end
ui.IsMouseDown = function() return active ~= nil end
ui.IsMouseDragging = function() return active ~= nil end
assert(F.Edit("Player", "x", 10) and F.Edit("Player", "snap", false))
settings["hud.pos.PlayerWindow"] = "100,100"
shownWindows["PlayerWindow"] = true
io_.uiScale = 4
local opts = { size = function() return 100, 50 end, managed = "Player" }
local function step() frame = frame + 1 hud.Window("PlayerWindow", "Player", opts, function() end) end
step()
active, io_.mouseDX = "##move", 1
for _ = 1, 4 do step() end
active, io_.mouseDX = nil, 0
step()
io_.uiScale = 1
return { F.Value("Player", "x") ~= 11 and ("x is " .. tostring(F.Value("Player", "x"))) or nil }
)lua";
    for (const auto& f : run_modern(check)) FAIL_CHECK(f);
}

// With Snap to grid on, dragging a resizable frame's corner puts its right and bottom edges on the nearest grid line,
// or flush with the screen's edge when that is nearer, with the grid shown (lib/hud.lua over lib/snap.lua). A frame
// that lays itself out from the drag (opts.onResize: the hot bars, whole buttons) gets the mouse's size unsnapped
// and shows no grid, since its own rounding would leave it off the lines.
TEST_CASE("UI modern HUD: a frame's resize snaps to the grid and screen edge, not a self-laid-out one") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "hud.lua")) return;
    const char* check = R"lua(
local hud = dofile("lib/hud.lua")
local fails = {}
local function expect(ok, what) if not ok then fails[#fails + 1] = what end end
local last, active, mx, my, wpx, wpy = nil, nil, 0, 0, 0, 0
ui.Begin = function() return true end
ui.SetNextWindowPos = function(x, y) wpx, wpy = x, y end
ui.GetWindowPos = function() return wpx, wpy end
ui.GetScrollY = function() return 0 end
ui.InvisibleButton = function(id) last = id return false end
ui.IsItemActive = function() return active ~= nil and last == active end
ui.IsMouseDown = function() return active ~= nil end
ui.IsMouseDragging = function() return active ~= nil end
ui.GetMousePos = function() return mx, my end
settings["hud.snap"], settings["hud.snap.size"] = "1", "10"
local got
local framed = { size = function() return 200, 100 end, resizable = { 50, 50 } }
local own = { size = function() return 200, 100 end, resizable = { 50, 50 }, onResize = function(w, h) got = { w, h } end }
local function drag(name, opts, dx, dy) -- the corner grip pressed at (400, 400), then moved by dx, dy
  shownWindows[name] = true
  settings["hud.pos." .. name] = "103,203"
  settings["hud.size." .. name] = nil
  active, mx, my = nil, 400, 400
  frame = frame + 1
  hud.Window(name, name, opts, function() end)
  active = "##resize"
  frame = frame + 1
  hud.Window(name, name, opts, function() end)
  mx, my = 400 + dx, 400 + dy
  frame = frame + 1
  hud.Window(name, name, opts, function() end)
  local shown = modern.gridFrame == frame
  active = nil
  frame = frame + 1
  hud.Window(name, name, opts, function() end)
  return shown
end
-- far edges 103 + 244 = 347 -> 350 and 203 + 100 = 303 -> 300
expect(drag("SnapFrame", framed, 44, 0), "no grid shown while a frame is resized")
expect(settings["hud.size.SnapFrame"] == "247.000,97.000", "frame size " .. tostring(settings["hud.size.SnapFrame"]))
-- the screen's right edge at 1596: an edge dragged to 1594 goes flush with it (2 away), not to the line at 1590
io_.width = 1596
drag("SnapFrame", framed, 1291, 0)
expect(settings["hud.size.SnapFrame"] == "1493.000,97.000", "edge size " .. tostring(settings["hud.size.SnapFrame"]))
io_.width = 1600
-- Shift held: the size as the mouse put it
io_.shift = true
drag("SnapFrame", framed, 44, 0)
expect(settings["hud.size.SnapFrame"] == "244,100", "Shift size " .. tostring(settings["hud.size.SnapFrame"]))
io_.shift = false
-- the hot bar's kind: unsnapped, no grid
expect(not drag("OwnFrame", own, 44, 3), "the grid shown for a frame that lays itself out")
expect(got and got[1] == 244 and got[2] == 103, "onResize got " .. (got and (got[1] .. "," .. got[2]) or "nothing"))
return fails
)lua";
    for (const auto& f : run_modern(check)) FAIL_CHECK(f);
}

// hud.Layout keeps its solve from frame to frame, and works it out again when a frame shows, changes size or goes
// unseen for more than 2 frames (a hidden frame gives its room back then, not before), or the screen or the HUD's
// scale changes. What it gives is what a solve of the frames drawn now gives.
TEST_CASE("UI modern HUD: shared state an older copy of the HUD lib left in the Lua state raises nothing") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "hud.lua")) return;
    // As before ui.WindowUp: frames stamped with the frame they were drawn in, no names; Esc's table without its
    // order, with front times; managed rects stamped too.
    const char* check = R"lua(
modern = { windows = {}, resetAll = false,
  frames = { PlayerWindow = { w = 300, h = 116, frame = 1, fit = false, rolled = false } },
  esc = { seen = { InventoryWindow = 1 }, front = { InventoryWindow = 0.5 }, frame = -1 },
  managedRects = { Player = { x = 0, y = 0, w = 10, h = 10, frame = 1 } },
  fadeGlobals = { frame = -1 } }
local hud = dofile("lib/hud.lua")
shownWindows.PlayerWindow, shownWindows.InventoryWindow = true, true
local opts = { size = function() return 300, 116 end }
local dialog = { size = function() return 400, 300 end }
for _ = 1, 3 do
  frame = frame + 1
  hud.Window("PlayerWindow", "Player", opts, function() end)
  hud.Layout()
end
return {}
)lua";
    for (const std::string& f : run_modern(check)) CHECK_MESSAGE(false, f);
}

TEST_CASE("UI modern HUD: the default layout is kept until what it was worked out from changes") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "hud.lua")) return;
    const char* check = R"lua(
local hud = dofile("lib/hud.lua")
local layout = dofile("lib/layout.lua")
local fails = {}
local function expect(ok, what) if not ok then fails[#fails + 1] = what end end
local SIZES = { PlayerWindow = { 300, 116 }, PetInfoWindow = { 240, 150 }, HotButtonWnd = { 614, 58 } }
local opts = {}
for k, v in pairs(SIZES) do
  shownWindows[k] = true
  opts[k] = { size = function() return v[1], v[2] end }
end
local function step()
  frame = frame + 1
  for _, k in ipairs({ "PlayerWindow", "PetInfoWindow", "HotButtonWnd" }) do
    hud.Window(k, k, opts[k], function() end)
  end
end
local function fresh() -- a solve of the frames drawn in the last 2 frames
  local f = {}
  for k, v in pairs(SIZES) do
    local s = io_.uiScale * hud.Scale()
    if shownWindows[k] then f[k] = { w = math.floor(v[1] * s + 0.5), h = math.floor(v[2] * s + 0.5) } end
  end
  return layout.Solve(io_.width, io_.height, io_.uiScale * hud.Scale(), f)
end
local function same(a, b, what)
  for k, r in pairs(b) do
    if type(r) == "table" then
      local o = a[k]
      expect(o and o.x == r.x and o.y == r.y and o.w == r.w and o.h == r.h, what .. ": " .. k .. " differs")
    end
  end
  for k in pairs(a) do expect(b[k] ~= nil, what .. ": " .. k .. " is placed and should not be") end
end
for _ = 1, 3 do step() end
local n = solves
for _ = 1, 10 do step() end
expect(solves == n, "worked out again with nothing changed (" .. (solves - n) .. " times)")
same(hud.Layout(), fresh(), "steady")
-- the pet frame hides: its room is kept for 2 frames, then given back
shownWindows.PetInfoWindow = false
step()
expect(hud.Layout().PetInfoWindow ~= nil, "a frame hidden 1 frame ago lost its room")
step()
expect(hud.Layout().PetInfoWindow ~= nil, "a frame hidden 2 frames ago lost its room")
n = solves
step()
expect(hud.Layout().PetInfoWindow == nil, "a frame hidden 3 frames ago keeps its room")
expect(solves > n, "not worked out again when a frame went unseen")
same(hud.Layout(), fresh(), "after the pet frame hid")
n = solves
for _ = 1, 5 do step() end
expect(solves == n, "worked out again every frame while a frame stays hidden")
-- it shows again
shownWindows.PetInfoWindow = true
step()
expect(solves > n, "not worked out again when a frame showed")
expect(hud.Layout().PetInfoWindow ~= nil, "a frame shown again has no place")
same(hud.Layout(), fresh(), "after the pet frame showed again")
-- a frame changes size
n = solves
SIZES.PlayerWindow[2] = 162
step()
expect(solves > n, "not worked out again when a frame changed size")
same(hud.Layout(), fresh(), "after the player frame grew")
-- the screen, the UI scale, the HUD scale
for _, change in ipairs({
  function() io_.width = 1920 end, function() io_.height = 1200 end, function() io_.uiScale = 1.5 end,
  function() ui.SetSetting("hud.scale", "1.25") end }) do
  n = solves
  change()
  step()
  expect(solves > n, "not worked out again when the screen or a scale changed")
  same(hud.Layout(), fresh(), "after the screen or a scale changed")
end
-- the style pushed around each frame is popped again
expect(colorDepth == 0 and varDepth == 0, "style pushes left over: " .. colorDepth .. " colours, " .. varDepth .. " vars")
return fails
)lua";
    for (const std::string& f : run_modern(check)) CHECK_MESSAGE(false, f);
}

// T.Fit cuts a text to a width with "...": the longest start that fits (as the one character at a time search it
// replaced found it), never inside a UTF-8 character, at least the first character.
TEST_CASE("UI modern theme: T.Fit cuts to the longest start that fits, between characters") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "theme.lua")) return;
    const char* check = R"lua(
local T = dofile("lib/theme.lua")
local fails = {}
local function expect(ok, what) if not ok then fails[#fails + 1] = what end end
local function width(t) return (ui.CalcTextSize(t)) end
local function old(text, w) -- the search T.Fit had: one byte shorter at a time
  if width(text) <= w then return text end
  local n = #text
  while n > 1 do
    n = n - 1
    if width(text:sub(1, n) .. "...") <= w then break end
  end
  return text:sub(1, n) .. "..."
end
for _, text in ipairs({ "a", "ab", "Fippy Darkpaw", "a_very_long_name_of_a_spawn_00", "Guard Hanns" }) do
  for w = 0, 260 do
    local got, want = T.Fit(text, w), old(text, w)
    expect(got == want, string.format("%q at %d: %q, was %q", text, w, got, want))
  end
end
for _, text in ipairs({ "\xC3\x84rger \xC3\xBCber \xC3\x96l", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x81\xAE",
    "\xF0\x9F\x90\x89 dragon \xF0\x9F\x90\x89", "\xC3\x84" }) do
  local chars = utf8.len(text)
  for w = 0, 200 do
    local got = T.Fit(text, w)
    expect(utf8.len(got) ~= nil, string.format("%q at %d: %q splits a character", text, w, got))
    if width(text) <= w then
      expect(got == text, string.format("%q at %d: cut though it fits", text, w))
    else
      local kept = utf8.len(got) - 3
      expect(got:sub(-3) == "...", string.format("%q at %d: no dots", text, w))
      expect(kept >= 1 and (kept < chars or chars == 1), string.format("%q at %d: kept %d characters", text, w, kept))
      -- the longest that fits: one more character would not (unless only the first fits at all)
      if kept > 1 then expect(width(got) <= w, string.format("%q at %d: %q is too wide", text, w, got)) end
      if kept + 1 < chars then
        local longer = text:sub(1, utf8.offset(text, kept + 2) - 1) .. "..."
        expect(width(longer) > w, string.format("%q at %d: %q is not the longest", text, w, got))
      end
    end
  end
end
return fails
)lua";
    for (const std::string& f : run_modern(check)) CHECK_MESSAGE(false, f);
}

// A left click with Alt held on an item slot shows the item's display instead of picking it up: the slot reports
// the click as "rightheld" (the right button held), and a plain left click is unchanged. The tooltip says so.
TEST_CASE("UI modern items: a left click with Alt inspects the item, a plain one picks it up") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "items.lua")) return;
    const char* check = R"lua(
ui.GetWindowPos = function() return 0, 0 end
ui.GetScrollY = function() return 0 end
local items = dofile("lib/items.lua")
local fails = {}
local function expect(ok, what) if not ok then fails[#fails + 1] = what end end
local clicked, hovered, mouseDown, now = false, true, false, 0
ui.IsItemClicked = function() return clicked end
ui.IsItemHovered = function() return hovered end
ui.IsMouseDown = function() return mouseDown end
ui.IsMouseDragging = function() return false end
ui.GetItemID = function() return 1 end
ui.GetTime = function() return now end
ui.GetIO = function() return io_ end
local got
local function slot(item, opts)
  got = nil
  items.Slot("##slot", 0, 0, 40, 1, item, nil, "Slot", function(button) got = button return false end, opts)
  return got
end
local item = { id = 1001, name = "Rusty Dagger", icon = 0 }
-- Alt + left click: the display, not a pick-up, and no held-button press starts
io_.alt = true
clicked = true
expect(slot(item, items.HELD) == "rightheld", "Alt + left click did not inspect")
clicked = false
mouseDown = true
now = 1
expect(slot(item, items.HELD) == nil, "Alt + left click started a hot-button press")
-- a left click without Alt is the slot's own
io_.alt = false
clicked = true
mouseDown = false
expect(slot(item, items.HELD) == "left", "a plain left click is not the slot's own click")
-- nothing to inspect on an empty slot, and nothing picked up either
io_.alt = true
clicked = true
expect(slot(nil, nil) == nil, "an empty slot reported a click")
-- the footer names both ways
local footer
local textDisabled = ui.TextDisabled
ui.TextDisabled = function(t) if type(t) == "string" and t:find("Alt%+click") then footer = t end end
items.Tooltip(item, "Slot")
ui.TextDisabled = textDisabled
expect(footer == "Alt+click or hold right-click for details", "the tooltip does not name Alt+click")
return fails
)lua";
    for (const std::string& f : run_modern(check)) CHECK_MESSAGE(false, f);
}

// The buff menu's hint names both ways to reach Spell Info, and its Inspect opens the buff's spell display.
TEST_CASE("UI modern buffs: the buff menu's hint and Alt+click inspection") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "buffmenu.lua")) return;
    const char* check = R"lua(
local shown
hs.UI.spells.Show = function(id) shown = id end
local buffmenu = dofile("lib/buffmenu.lua")
local fails = {}
local function expect(ok, what) if not ok then fails[#fails + 1] = what end end
expect(buffmenu.Hint({}) == "Right-click or Alt+click for info", "the plain hint does not name Alt+click")
expect(buffmenu.Hint({ block = "buff" }) == "Right-click or Alt+click for info or block",
  "the buff-block hint does not name Alt+click")
expect(buffmenu.Hint({ block = "pet" }) == "Right-click or Alt+click for info or block pet spells",
  "the pet-block hint does not name Alt+click")
expect(buffmenu.Hint({ remove = true }) == "Right-click or Alt+click for info, block or remove",
  "the remove hint does not name Alt+click")
buffmenu.Inspect({ spell = 123 })
expect(shown == 123, "Inspect did not show the buff's spell")
shown = nil
buffmenu.Inspect({ spell = 0 })
buffmenu.Inspect({})
buffmenu.Inspect(nil)
expect(shown == nil, "Inspect showed a spell for a buff without one")
return fails
)lua";
    for (const std::string& f : run_modern(check)) CHECK_MESSAGE(false, f);
}

// lib/palettes.lua is pure data: every import of lib/theme.lua shares one copy instead of running it again (hundreds
// of copies were half the pack's live Lua heap).
TEST_CASE("UI modern theme: every import shares one copy of the palettes") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "palettes.lua")) return;
    const char* check = R"lua(
local fails = {}
local function expect(ok, what) if not ok then fails[#fails + 1] = what end end
local a = dofile("lib/theme.lua")
local b = dofile("lib/theme.lua")
expect(not rawequal(a, b), "the theme is no longer a copy of its own for each import")
expect(type(a.palettes) == "table" and #a.palettes.list > 0, "the theme has no palettes")
expect(rawequal(a.palettes, b.palettes), "a second import of the theme loaded the palettes again")
expect(rawequal(a.palettes, modern_palettes), "the shared palettes are not the global modern_palettes")
return fails
)lua";
    for (const std::string& f : run_modern(check)) CHECK_MESSAGE(false, f);
}

// style.Push pushes the palette's look from a list worked out once, and again when the palette changes; ui.SetSetting
// is seen at once by T.Setting, which otherwise reads a key once a frame.
TEST_CASE("UI modern style: the pushed look follows a palette change; settings are read once a frame") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "style.lua")) return;
    const char* check = R"lua(
local T = dofile("lib/theme.lua")
local style = dofile("lib/style.lua")
local style2 = dofile("lib/style.lua") -- another script's copy shares the list
local fails = {}
local function expect(ok, what) if not ok then fails[#fails + 1] = what end end
local function colorOf(list, name)
  local idx = ui.Col[name]
  for i = 1, #list, 5 do
    if list[i] == idx then return { list[i + 1], list[i + 2], list[i + 3], list[i + 4] } end
  end
end
local function same(a, b) return a and b and a[1] == b[1] and a[2] == b[2] and a[3] == b[3] and a[4] == b[4] end
style.Push()
local first = pushedColors
expect(same(colorOf(first, "CheckMark"), T.color.accent), "CheckMark is not the accent")
expect(same(colorOf(first, "Text"), T.color.text), "Text is not the text colour")
style.Pop()
style2.Push()
expect(rawequal(pushedColors, first), "the list was worked out again with no palette change")
style2.Pop()
expect(colorDepth == 0 and varDepth == 0, "a pop left pushes over")
for _, p in ipairs(T.palettes.list) do
  if p.id ~= T.Palette() then
    T.SetPalette(p.id)
    break
  end
end
style.Push()
expect(not rawequal(pushedColors, first), "a palette change did not work the list out again")
expect(same(colorOf(pushedColors, "CheckMark"), T.color.accent), "CheckMark is not the new palette's accent")
local nested = pushedColors
style.Push() -- nested pushes pop what each pushed
local depth = colorDepth
style.Pop()
expect(colorDepth == depth // 2, "a nested pop popped the wrong count")
style.Pop()
expect(colorDepth == 0 and varDepth == 0, "nested pops left pushes over")
-- a client without the batch calls: one call each, the same counts
local batchColors, batchVars = #nested // 5, 0
ui.PushStyleColors = false -- (nil would find the stand-in's catch-all)
style.Push()
expect(colorDepth == batchColors, "one at a time pushed " .. colorDepth .. " colours, not " .. batchColors)
style.Pop()
expect(colorDepth == 0 and varDepth == 0, "one at a time: pops left pushes over")
-- settings: one read a frame; a write is seen at once
settings["hud.test"] = "a"
local before = gets
expect(T.Setting("hud.test") == "a", "T.Setting did not read the setting")
expect(T.Setting("hud.test") == "a" and gets == before + 1, "read twice in one frame")
ui.SetSetting("hud.test", "b")
expect(T.Setting("hud.test") == "b", "a write in the frame was not seen")
expect(settings["hud.test"] == "b", "the write did not reach the settings")
expect(T.Setting("hud.none") == nil, "a key with no value is not nil")
before = gets
T.Setting("hud.none")
expect(gets == before, "a key with no value was read again in the frame")
settings["hud.test"] = "c" -- (written around the cache: seen the next frame)
frame = frame + 1
expect(T.Setting("hud.test") == "c", "the next frame did not read the setting again")
return fails
)lua";
    for (const std::string& f : run_modern(check)) CHECK_MESSAGE(false, f);
}

// The tradeskill and training windows' "Name" sort (ui/modern/tradeskill.lua, train.lua): rows of one name keep
// the list's order. P.Rows sorts again every frame and table.sort is not stable, so without the tie-break two such
// rows swapped places from frame to frame. The script runs over stubs (every call returns a stand-in) with the sort
// combo set to "Name", and the comparator it hands P.Rows is checked.
TEST_CASE("UI sorts: the tradeskill and training windows' Name sort breaks ties by the row") {
    for (const char* script : {"tradeskill.lua", "train.lua"}) {
        fs::path file = ui_dir() / "modern" / script;
        if (!fs::exists(file)) return;
        INFO(script);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        const char* stubs = R"lua(
local any
local function self() return any end
local function many() return any, any, any, any, any end
any = setmetatable({}, {
  __index = self, __call = many, __concat = function() return "" end, __len = function() return 0 end,
  __add = self, __sub = self, __mul = self, __div = self, __mod = self, __idiv = self, __pow = self, __unm = self,
  __lt = function() return false end, __le = function() return false end,
})
local function stub(t) return setmetatable(t, { __index = self }) end
windows, sorts = {}, {}
ui = stub({
  window = function(name, fn) windows[name] = fn end,
  BeginCombo = function() return true end,
  Selectable = function(label) return label == "Name" end,
})
hs = stub({
  InGame = function() return true end,
  ListInfo = function() return nil end,
  ListRow = function() return nil end,
})
local libs = {
  ["lib/hud.lua"] = stub({ Dialog = function(_, _, _, body) body(0, 0, 640, 560, 1) end }),
  ["lib/progress.lua"] = stub({ Rows = function(_, _, _, _, opts) sorts[#sorts + 1] = opts.sort or false end }),
}
dofile = function(name) return libs[name] or any end
)lua";
        REQUIRE(luaL_dostring(L, stubs) == LUA_OK);
        REQUIRE(hailstone::test::attach_mock_ui_api(L) == LUA_OK);
        int rc = luaL_dofile(L, file.string().c_str());
        REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        const char* check = R"lua(
local _, fn = next(windows)
fn() -- the first frame picks "Name" in the sort combo
fn()
local sort = sorts[#sorts]
assert(sort, "no sort handed to P.Rows")
local a, b, c = { row = 0, texts = { "Bone Chips" } }, { row = 3, texts = { "bone chips" } },
  { row = 1, texts = { "Acid" } }
return sort(a, b), sort(b, a), sort(c, a), sort(a, c)
)lua";
        rc = luaL_dostring(L, check);
        REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        CHECK(lua_toboolean(L, -4));       // one name: the earlier row first
        CHECK_FALSE(lua_toboolean(L, -3));
        CHECK(lua_toboolean(L, -2));       // by name otherwise, ignoring case
        CHECK_FALSE(lua_toboolean(L, -1));
        lua_close(L);
    }
}

// The ability book (ui/modern/abilitybook.lua) sorted by kind with an ability of a kind it does not know: the window
// still draws (the kind sorts after the known ones) instead of stopping with an error in table.sort. Run over stubs.
TEST_CASE("UI ability book: an ability of an unknown kind sorts last instead of stopping the window") {
    fs::path file = ui_dir() / "modern" / "abilitybook.lua";
    if (!fs::exists(file)) return;
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    const char* stubs = R"lua(
local any
local function self() return any end
local function many() return any, any, any, any, any end
any = setmetatable({}, {
  __index = self, __call = many, __concat = function() return "" end, __len = function() return 0 end,
  __add = self, __sub = self, __mul = self, __div = self, __mod = self, __idiv = self, __pow = self, __unm = self,
  __lt = function() return false end, __le = function() return false end,
})
local function stub(t) return setmetatable(t, { __index = self }) end
local settings = { ["abilitybook.sort"] = "Kind" }
windows = {}
ui = stub({
  window = function(name, fn) windows[name] = fn end,
  GetSetting = function(k) return settings[k] end,
  SetSetting = function() end,
  InputText = function(_, text) return text end,
  BeginCombo = function() return false end,
  BeginPopup = function() return false end,
})
local function ability(key, kind)
  return { key = key, name = key, description = "", kind = kind, timer = -1, reuse = 0, remaining = 0, level = 1,
    endurance = 0, mana = 0, classes = 0, favorite = false, ready = true, autoable = false, maxRank = 1, rank = 1,
    icon = -1, spell = 0 }
end
hs = stub({
  InGame = function() return true end,
  AbilityBook = function()
    return { ability("Kick", "skill"), ability("Newfangled", "something new"), ability("Fury", "aa") }
  end,
  AbilityBookState = function()
    return { classes = { { id = 1, name = "Warrior" } }, autoskill = { on = false, allowed = true, held = false, list = {} } }
  end,
})
local libs = {
  ["lib/hud.lua"] = stub({ Dialog = function(_, _, _, body) body(0, 0, 960, 620, 1) end }),
  ["lib/stml.lua"] = stub({ Lines = function() return {} end }),
}
dofile = function(name) return libs[name] or any end
)lua";
    REQUIRE(luaL_dostring(L, stubs) == LUA_OK);
    REQUIRE(hailstone::test::attach_mock_ui_api(L) == LUA_OK);
    int rc = luaL_dofile(L, file.string().c_str());
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    rc = luaL_dostring(L, "local _, fn = next(windows) fn() fn()");
    CHECK_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    lua_close(L);
}

// The player and group frames (ui/modern/player.lua, group.lua) keep their tables and the class line and health text
// they made between frames; what they draw still follows the game from one frame to the next, the player frame's
// auto attack ring included. Run over stubs: the
// game's values change between two frames and the drawn text and bars are checked.
TEST_CASE("UI HUD frames: the player and group frames follow the game from frame to frame") {
    for (const char* script : {"player.lua", "group.lua"}) {
        fs::path file = ui_dir() / "modern" / script;
        if (!fs::exists(file)) return;
        INFO(script);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        const auto vitals = slurp(ui_dir() / "modern" / "lib" / "vitals.lua");
        REQUIRE(luaL_loadbuffer(L, vitals.data(), vitals.size(), "lib/vitals.lua") == LUA_OK);
        lua_setglobal(L, "load_vitals");
        const auto unit_frames = slurp(ui_dir() / "modern" / "lib" / "unit_frames.lua");
        REQUIRE(luaL_loadbuffer(L, unit_frames.data(), unit_frames.size(), "lib/unit_frames.lua") == LUA_OK);
        lua_setglobal(L, "load_unit_frames");
        const auto cast = slurp(ui_dir() / "modern" / "lib" / "player_cast.lua");
        REQUIRE(luaL_loadbuffer(L, cast.data(), cast.size(), "lib/player_cast.lua") == LUA_OK);
        lua_setglobal(L, "load_player_cast");
        const auto social = slurp(ui_dir() / "modern" / "lib" / "social.lua");
        REQUIRE(luaL_loadbuffer(L, social.data(), social.size(), "lib/social.lua") == LUA_OK);
        lua_setglobal(L, "load_social");
        const char* stubs = R"lua(
local any
local function self() return any end
local function many() return any, any, any, any, any end
any = setmetatable({}, {
  __index = self, __call = many, __concat = function() return "" end, __len = function() return 0 end,
  __add = self, __sub = self, __mul = self, __div = self, __mod = self, __idiv = self, __pow = self, __unm = self,
  __lt = function() return false end, __le = function() return false end,
})
local function stub(t) return setmetatable(t, { __index = self }) end
windows, texts, bars, labels, gauges, colors, children = {}, {}, {}, {}, {}, {}, {}
ui = stub({ window = function(name, fn) windows[name] = fn end, GetTime = function() return 0 end })
hs = stub({
  InGame = function() return true end,
  Label = function(n) return labels[n] end,
  -- (1, 3: a gauge such as { 0, nil, -1 } has a hole, and # of a table with one is any border; Lua 5.5 gives 1)
  Gauge = function(n) local g = gauges[n] if g then return table.unpack(g, 1, 3) end return nil, nil, -1 end,
  GaugeValues = function(n)
    local g = gauges[n]
    if g and g[3] >= 0 then return nil, nil, math.floor(g[1] * 100 + 0.5) end
  end,
  ChildShown = function(_, id) return children[id] == true end,
  ChildState = function() return false end,
  ChildTooltip = function() return "" end,
  ChildColor = function(_, id) local c = colors[id] if c then return table.unpack(c) end end,
  ChildArt = function() return nil end,
  ReplaceWindow = function() return false end,
  Name = function() return "Me" end,
})
local T = stub({
  font = stub({}),
  Text = function(_, _, text, color)
    texts[#texts + 1] = { text = text, color = color }
    return #text, 1
  end,
  TextSize = function(text) return #text, 1 end,
  ClassColor = function(id) if id and id >= 1 and id <= 16 then return { id / 16, 0.5, 0.75, 1 } end end,
  Setting = function() end,
  Fit = function(text) return text end,
  Hit = function() return false end,
  Button = function() return false end,
  Bar = function(key, _, _, _, _, _, fraction, _, opts)
    bars[key] = { fraction = fraction, text = opts and opts.text, right = opts and opts.right }
  end,
  Thousands = function(n)
    local s = tostring(math.floor(tonumber(n) or 0))
    local out = s:reverse():gsub("(%d%d%d)", "%1,"):reverse()
    return (out:gsub("^,", ""):gsub("^%-,", "-"))
  end,
})
T.color = stub({})
local hud = stub({
  T = T,
  DragItem = function() return false end,
  Window = function(_, _, opts, body)
    panelGlow = opts.panelOpts and opts.panelOpts.glow
    opts.size(1)
    body(0, 0, 300, 140, 1)
  end,
})
dofile = function(name)
  if name == "lib/hud.lua" then return hud end
  if name == "lib/theme.lua" then return T end
  if name == "lib/vitals.lua" then return load_vitals() end
  if name == "lib/unit_frames.lua" then return load_unit_frames() end
  if name == "lib/player_cast.lua" then return load_player_cast() end
  if name == "lib/social.lua" then return load_social() end
  if name == "lib/frame_shared.lua" then return function(_, build) return build() end end
  return any
end
function frame()
  texts, bars, panelGlow = {}, {}, nil
  local _, fn = next(windows)
  fn()
  local drawn = {}
  for _, t in ipairs(texts) do drawn[t.text] = t end
  return drawn
end
)lua";
        REQUIRE(luaL_dostring(L, stubs) == LUA_OK);
        REQUIRE(hailstone::test::attach_mock_ui_api(L) == LUA_OK);
        int rc = luaL_dofile(L, file.string().c_str());
        REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        const char* player = R"lua(
labels[2], labels[3], labels[17], labels[18] = "60", "Warrior/Cleric", "1234", "5678"
gauges[1], gauges[2] = { 0.5, "Tester" }, { 0.25, nil, 0 }
local d = frame()
assert(d["Warrior"] and d["Cleric"] and d[" / "], "the multiclass line")
assert(d["Warrior"].color[1] == 1 / 16 and d["Cleric"].color[1] == 2 / 16, "each class has its own color")
assert(bars["player.hp"].text == "1,234 / 5,678", tostring(bars["player.hp"].text))
assert(bars["player.hp"].right == "50%", tostring(bars["player.hp"].right))
assert(bars["player.mana"].fraction == 0.25, "the mana bar")
labels[3], labels[17] = "Wizard", "999"
gauges[1], gauges[2] = { 0.2, "Tester" }, { 0.75, nil, 0 }
d = frame()
assert(d["Wizard"] and not d["Warrior"] and not d["Cleric"], "the class line follows the label")
assert(d["Wizard"].color[1] == 12 / 16, "the new class has its own color")
assert(bars["player.hp"].text == "999 / 5,678", tostring(bars["player.hp"].text))
assert(bars["player.hp"].right == "20%", tostring(bars["player.hp"].right))
assert(bars["player.mana"].fraction == 0.75, "the mana bar follows the gauge")
gauges[2] = { 0, nil, -1 } -- not a caster
labels[17] = ""
frame()
assert(bars["player.mana"] == nil, "no mana bar for a non-caster")
assert(bars["player.hp"].text == nil, "no health text without the label")
assert(panelGlow == nil, "no glow without auto attack")
children["A_AttackIndicatorAnimTop"] = true -- auto attack on
frame()
assert(panelGlow and panelGlow[4] >= 0.55, "a ring while auto attack is on")
children["A_AttackIndicatorAnimTop"] = nil
frame()
assert(panelGlow == nil, "the ring goes when auto attack goes off")
return true
)lua";
        const char* group = R"lua(
gauges[11], gauges[12] = { 0.5, "Alpha", 0 }, { 1, "Beta", 0 }
gauges[31], gauges[32] = { 0.4, nil, 0 }, { 0.9, nil, 0 }
colors["Gauge1"] = { 0, 1, 0 }
local d = frame()
assert(d["Alpha"] and d["Beta"], "both members")
assert(d["Alpha"].color[2] == 1, "the leader's colour")
assert(d["3 / 6"] and d["50%"] and d["100%"], "the count and the members' health")
assert(bars["group.mana1"] and bars["group.mana2"], "both mana bars")
gauges[11], gauges[12] = { 0.3, "Gamma", -2 }, { 0, nil, -1 }
gauges[31] = { 0, nil, -1 }
colors["Gauge1"] = nil
d = frame()
assert(d["Gamma"] and not d["Alpha"] and not d["Beta"], "the members follow the game")
assert(d["Gamma"].color[2] ~= 1, "no stale leader colour")
assert(d["2 / 6"] and d["Away"], "the count and an away member")
assert(not bars["group.mana1"] and not bars["group.mana2"], "no stale mana bars")
assert(bars["group.hp1"].fraction == 0.3, "the health bar follows the gauge")
gauges[11] = { 0, nil, -1 }
d = frame()
assert(d["Not in a group"], "solo")
return true
)lua";
        rc = luaL_dostring(L, std::string(script) == "player.lua" ? player : group);
        CHECK_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        lua_close(L);
    }
}

// The tracker reads tasks and achievements independently of either browser's visibility or selection.
// Keep its interaction checks separate from the shared HUD's placement, lock and resize checks above.
TEST_CASE("UI objectives tracker: tracked quests and achievements with independent browser links") {
    if (!fs::exists(ui_dir() / "modern" / "questtracker.lua")) return;
    auto fails = run_modern(R"lua(
local base = ...
local hud = dofile("lib/hud.lua")
local Q = dofile("lib/task_journal.lua")
local real_dofile = dofile
local texts, buttons, window, opts, pending = {}, {}, nil, nil, nil
local cx, cy, calls, opened, journal = 0, 0, 0, nil, nil
local inGame, openAllowed = true, true
local achievementReads, achievementRevision, openedAchievement = 0, "10", nil
local achievementRow = {
  id = 20, catalog_token = "18446744073709551615", definition_index = 3,
  name = "Explorer", status = "Open", done = 2, total = 4, objective_total = 4,
  objectives = {
    { text = "Explore the ruins", count = "2", goal = "7" },
    { text = "Explore the caves" },
  },
}
local snapshot = {
  { id = 10, type = 2, title = "First quest", duration = 600, left = 128, done = 1, total = 6, objectives = {
    { hidden = true, text = "Hidden secret" },
    { text = "Already done", count = 1, goal = 1, done = true },
    { separator = true },
    { text = "First known", count = 1, goal = 4, zone = "North Ro" },
    { text = "Second known", count = 0, goal = 1, zone = "Befallen" },
    { text = "Third known", count = 2, goal = 3, zone = "Najena" },
    { text = "Fourth known", count = 0, goal = 1, zone = "Upper Guk" },
  } },
  { id = 20, type = 1, title = "Another quest", objectives = { { text = "Other objective", count = 2, goal = 8 } } },
}
hs.InGame = function() return inGame end
hs.Tasks = function() calls = calls + 1 return snapshot end
hs.TasksRevision = function() return frame, 0 end -- a new revision every frame: read once a frame
hs.WindowShown = function() error("the tracker must not inspect TaskWnd") end
hs.ReplaceWindow = hs.WindowShown
hs.OpenTask = function(id) opened = id return openAllowed end
local preview = achievementRow.objectives
local complete = {text = "Cross the bridge", done = true}
local all = {complete, preview[1], preview[2], {text = "Find the tower", done = true}}
hs.AchievementTracked = function(ids, revision, expanded)
  achievementReads = achievementReads + 1
  assert(#ids == 1 and ids[1] == 20, "the tracker requests pinned achievement IDs only")
  if revision == achievementRevision then return achievementRevision end
  achievementRow.objectives = expanded and expanded[20] and all or preview
  return achievementRevision, {achievementRow}
end
hs.AchievementOpen = function(token, index) openedAchievement = {token, index} return true end
hs.ShowWindow = function(name, shown) journal = { name, shown } end
ui.window = function(name, fn) assert(name == "Quest Tracker") window = fn end
ui.GetWindowPos = function() return 0, 0 end
ui.GetWindowSize = function() return 282, 350 end
ui.GetCursorScreenPos = function() return cx, cy end
ui.GetCursorPos = ui.GetCursorScreenPos
ui.SetCursorPos = function(x, y) cx, cy = x, y end
ui.SetCursorScreenPos = ui.SetCursorPos
ui.GetContentRegionAvail = function() return 282, 250 end
ui.IsItemHovered = function() return false end
ui.TextColored = function(_, _, _, _, text) texts[text] = true cy = cy + 16 end
ui.Separator = function() cy = cy + 4 end
hud.T.Text = function(_, _, text) texts[text] = true end
hud.T.Hit = function(id) if pending == id then pending = nil return true end return false end
hud.T.Button = function(id, _, _, _, _, _, label, options)
  buttons[id] = label
  return hud.T.Hit(id) and (not options or options.enabled ~= false)
end
hud.DragItem = function() return false end
hud.Window = function(screen, title, options, body)
  assert(screen == nil and title == "Quest Tracker", "an independent HUD frame")
  opts = options
  assert(options.resizable[1] >= 200 and options.resizable[2] >= 80, "bounded resizing")
  assert(options.rollup and options.onClose, "the HUD owns rolling and closing")
  if options.shown() then
    options.rolled = hud.Rolled(title)
    body(0, 0, 300, options.rolled and options.titleHeight or 350, 1)
  end
end
dofile = function(name) if name == "lib/hud.lua" then return hud end return real_dofile(name) end
assert(loadfile(base .. "/questtracker.lua"))()
local function draw(click)
  texts, buttons, pending, cx, cy = {}, {}, click, 0, 0
  frame = frame + 1
  window()
  return texts
end
draw()
assert(next(texts) == nil and achievementReads == 0, "an empty tracker is not shown or polled by default")
Q.setTrackerVisible(true)
draw()
local emptyHelp = "No tracked objectives. Use Track in the Quest Journal or Achievements to add one."
assert(texts[emptyHelp], "explicitly showing an empty tracker offers help")
Q.setTrackerVisible(false)
Q.setTracked(10, true)
Q.setTracked(20, true)
local before = calls
local drawn = draw()
assert(drawn["First quest"] and drawn["Another quest"], "both tracked quests")
assert(drawn["First known"] and drawn["Second known"] and drawn["Third known"], "the first three incomplete objectives")
assert(not drawn["Fourth known"] and not drawn["Hidden secret"] and not drawn["Already done"], "compact visible unfinished rows only")
assert(drawn["1/4"] and drawn["2/3"] and drawn["North Ro"] and drawn["Befallen"], "counts and zones")
assert(drawn["2m 08s remaining"] and drawn["1/6"], "time and total progress")
assert(calls == before + 1, "the snapshot is read once in a frame")
ui.SetSetting("tasks.section.20", "rewards")
draw("##quest20")
assert(opened == 20, "the quest title selects that quest")
assert(settings["tasks.section.20"] == "objectives" and settings["tasks.category"] == "active",
  "a shared quest title opens its objectives with the other active tasks")
local beforeRefresh = calls
assert(Q.tasks() == snapshot and calls == beforeRefresh + 1, "opening a quest invalidates the same-frame snapshot")
ui.SetSetting("tasks.section.10", "rewards")
draw("##all10")
assert(opened == 10, "all objectives opens the correct quest")
assert(settings["tasks.section.10"] == "objectives" and settings["tasks.category"] == "active",
  "all objectives opens objectives in the active category")
ui.SetSetting("tasks.section.10", "rewards")
openAllowed = false
draw("##all10")
assert(settings["tasks.section.10"] == "rewards", "a failed open preserves section preferences")
openAllowed = true
draw("##managequests")
assert(journal[1] == "TaskWnd" and journal[2] == true, "the journal can be restored from the tracker")
draw("##collapse10")
assert(settings["tasks.tracker.collapsed.10"] == "1" and not texts["First known"], "per-quest collapse")
assert(texts["Other objective"], "collapsing one quest leaves another expanded")
draw()
assert(not texts["First known"], "collapse is remembered")
draw("##collapse10")
assert(texts["First known"] and settings["tasks.tracker.collapsed.10"] == "0", "per-quest expand")
draw("##trackerlock")
assert(settings["hud.lock.Quest Tracker"] == "1", "the shared HUD lock setting")
draw("##trackerlock")
assert(settings["hud.lock.Quest Tracker"] == "0", "unlock")
draw("##trackerroll")
assert(settings["hud.rolled.Quest Tracker"] == "1", "the shared HUD roll-up setting")
draw()
assert(not texts["First quest"] and buttons["##trackerroll"] == "+", "rolled up shows only its header")
draw("##trackerroll")
draw()
assert(texts["First known"], "expanded contents return")
opts.onClose()
draw()
assert(not texts["First quest"] and Q.isTracked(10) and Q.isTracked(20), "hiding never clears watch flags")
Q.setTrackerVisible(true)
draw()
assert(texts["First quest"], "hidden tracker can be shown again")
snapshot[1].objectives[4].done = true
draw()
assert(not texts["First known"] and texts["Fourth known"], "progress changes refresh the compact objective set")
Q.setTracked(10, false)
draw()
assert(not texts["First quest"] and texts["Another quest"], "untracking removes only that quest")
local quests = snapshot
snapshot = {}
draw()
assert(texts[emptyHelp] and achievementReads == 0, "stale quest flags do not create stale tasks or read achievements")
ui.SetSetting("achievements.tracked", "20")
draw()
assert(texts["Objectives (1)"] and texts.Achievements and texts.Explorer and not texts.Quests,
  "tracking an achievement alone opens the Objectives HUD")
assert(texts["Explore the ruins"] and texts["2/7"] and texts["Explore the caves"] and texts["2/4"]
    and texts["Show all (4)"] and not texts["Cross the bridge"],
  "achievement progress contains only the received counts and objectives")
snapshot = quests
draw()
assert(texts["Objectives (2)"] and texts.Quests and texts.Achievements and texts["Another quest"] and texts.Explorer,
  "one HUD groups both kinds of objectives even when they share an ID")
draw("##achievement20")
assert(openedAchievement[1] == achievementRow.catalog_token and openedAchievement[2] == 3 and opened == 10,
  "the title opens that achievement by current catalog token and definition index")
openedAchievement = nil
draw("##allachievement20")
draw()
draw()
assert(not openedAchievement and texts["Cross the bridge"] and texts["Find the tower"]
    and texts["Explore the ruins"] and texts["Show fewer"], "show all expands in place without a server change")
achievementRevision = "11"
all[3].done = true
achievementRow.done = 3
preview = {{ text = "Explore the ruins", count = "4", goal = "7" }}
all[2] = preview[1]
draw()
assert(texts["3/4"] and texts["Explore the caves"] and texts["4/7"], "updates keep the expanded view")
draw("##allachievement20")
draw()
assert(texts["Show all (4)"] and not texts["Cross the bridge"] and not texts["Explore the caves"]
    and texts["4/7"] and not texts["2/7"], "the preview drops newly completed objectives")
draw("##allachievement20")
draw()
assert(texts["Show fewer"])
inGame = false
draw()
inGame = true
draw()
assert(texts["Show all (4)"] and texts["Explore the ruins"] and not texts["Cross the bridge"],
  "the next session starts compact even for the same pins and progress revision")
draw("##manageachievements")
assert(journal[1] == "AchievementsWnd" and journal[2] == true, "the HUD can restore the Achievements window")
draw("##collapseachievement20")
draw()
assert(not texts["Explore the ruins"] and texts["Other objective"], "collapsing an achievement does not collapse a quest")
draw("##collapseachievement20")
achievementRevision = "12"
achievementRow.done, preview = 4, {}
draw()
assert(texts.Explorer and texts["4/4"] and not texts["Explore the ruins"] and texts["Show all (4)"],
  "all objectives satisfied does not retire a pin before the server completes the achievement")
achievementRevision = "13"
achievementRow.status = "Completed"
draw()
assert(not texts.Explorer and texts["Another quest"] and (settings["achievements.tracked"] or "") == "",
  "server-confirmed completion drops the achievement pin without affecting quests")
local prior = calls
local priorAchievement = achievementReads
inGame = false
draw()
assert(calls == prior and achievementReads == priorAchievement and next(texts) == nil, "no tracker outside the game")
return {}
)lua");
    CHECK_MESSAGE(fails.empty(), (fails.empty() ? "" : fails.front()));
}

TEST_CASE("UI task journal: shared snapshots and settings-backed tracking") {
    if (!fs::exists(ui_dir() / "modern" / "lib" / "task_journal.lua")) return;
    auto fails = run_modern(R"lua(
local Q = dofile("lib/task_journal.lua")
local other = dofile("lib/task_journal.lua")
local calls = 0
local snapshot = { { id = 10 }, { id = 20 }, { id = 30 } }
local revision = 1
hs.Tasks = function() calls = calls + 1 return snapshot end
hs.TasksRevision = function() return revision, 0 end
assert(Q.tasks() == other.tasks() and calls == 1, "both windows share one snapshot per frame")
frame = frame + 1
assert(Q.tasks() == other.tasks() and calls == 1, "an unchanged task list is not rebuilt in a new frame")
frame = frame + 1
snapshot = { { id = 10 }, { id = 30 } }
revision = 2
assert(Q.tasks() == snapshot and calls == 2, "a new revision reads current tasks")
Q.invalidate()
assert(Q.tasks() == snapshot and calls == 3, "invalidate reads again at once")
Q.setTracked(20, true)
Q.setTracked(10, true)
local tracked = other.getTracked(Q.tasks())
assert(#tracked == 1 and tracked[1].id == 10, "watch flags cannot keep a removed task visible")
assert(Q.trackerVisible(), "tracking a quest shows the tracker")
other.setTrackerVisible(false)
assert(not Q.trackerVisible() and Q.isTracked(10) and Q.isTracked(20), "visibility is independent of tracking")
Q.setTracked(10, false)
assert(not other.isTracked(10) and Q.isTracked(20), "watch flags are shared through settings")
local done, total = Q.stats({ objectives = {
  { done = true }, { done = false }, { hidden = true, done = true }, { separator = true },
} })
assert(done == 1 and total == 3, "hidden and separator rows do not count as finished objectives")
assert(Q.time(65) == "1m 05s" and Q.time(3600) == "1h 00m", "task time formatting")
assert(Q.inZone({objectives={{currentZone=true,hidden=true},{currentZone=true,done=true}}}) == false,
  "hidden or completed objectives do not make a task current-zone")
assert(Q.inZone({objectives={{currentZone=false},{currentZone=true,done=false}}}),
  "a known incomplete objective can make a task current-zone")
return {}
)lua");
    CHECK_MESSAGE(fails.empty(), (fails.empty() ? "" : fails.front()));
}

TEST_CASE("Gamepad guild and raid actions keep their named recipient across roster updates") {
    const auto root = ui_dir().parent_path();
    lua_State* L = luaL_newstate();
    REQUIRE(L);
    luaL_openlibs(L);
    const auto path = root.generic_string();
    lua_pushlstring(L, path.data(), path.size());
    lua_setglobal(L, "CLIENT_ROOT");
    const int rc = luaL_dofile(L, (root / "tests" / "gamepad_roster_ui_test.lua").string().c_str());
    CHECK_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    lua_close(L);
}

TEST_CASE("UI evolving transfer: confirmation is bound to the approved pair and revision in both packs") {
    const auto root = ui_dir().parent_path();
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    const auto path = root.generic_string();
    lua_pushlstring(L, path.data(), path.size());
    lua_setglobal(L, "CLIENT_ROOT");
    const int rc = luaL_dofile(L, (root / "tests" / "item_exp_transfer_ui_test.lua").string().c_str());
    CHECK_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    lua_close(L);
}

// The modern chat's item links in its input (ui/modern/lib/chatlinks.lua): tags shown as names, and back as tags when
// the line is sent. The same item linked twice once found its second name inside the first tag put back and sent a
// tag in a tag.
TEST_CASE("UI chat links: each name goes back as its own tag, the same item twice included") {
    fs::path file = ui_dir() / "modern" / "lib" / "chatlinks.lua";
    if (!fs::exists(file)) return;
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    int rc = luaL_dofile(L, file.string().c_str());
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    REQUIRE(lua_istable(L, -1));
    lua_setglobal(L, "links");
    const char* check = R"lua(
local function tag(name, digit) return "\18" .. "0" .. string.rep(digit, 76) .. name .. "\18" end
local sword, shield = tag("Rusty Sword", "1"), tag("Shield", "2")
local results = {}
local function run(typed)
  local l = {}
  local shown = links.Collapse(l, typed)
  return shown, links.Expand(l, shown)
end
-- one link, two of the same item, two items, an item whose name is in another's, text after
local cases = {
  "WTS " .. sword .. " cheap",
  sword .. " and " .. sword,
  sword .. " " .. shield .. " " .. sword,
  tag("Shield", "3") .. " or " .. tag("Shield of Ages", "4"),
  tag("Shield of Ages", "4") .. " or " .. tag("Shield", "3"),
  "plain text",
}
for i, typed in ipairs(cases) do
  local shown, sent = run(typed)
  results[#results + 1] = (sent == typed) and "ok" or ("case " .. i .. ": " .. sent:gsub("\18", "^"))
end
-- the names as shown
results[#results + 1] = select(1, run(sword .. " and " .. sword))
-- a name moved before the other in the input: still found
local l = {}
links.Collapse(l, sword .. " " .. shield)
results[#results + 1] = (links.Expand(l, "Shield Rusty Sword") == shield .. " " .. sword) and "ok" or "moved"
-- the name typed as plain text before the link, or inside a longer word: the tag goes where the link is
local ring = tag("Ring", "5")
for i, typed in ipairs({ "Ring for " .. ring, "Bring me " .. ring, "WTS " .. sword .. ", Rusty Sword " .. sword }) do
  local shown, sent = run(typed)
  results[#results + 1] = (sent == typed) and "ok" or ("placed " .. i .. ": " .. sent:gsub("\18", "^"))
end
-- a link put in after text the input held already, then a word typed before it: still the link's own place
l = {}
local shown = "Ring for " .. links.Collapse(l, ring, #"Ring for ")
results[#results + 1] = (links.Expand(l, shown) == "Ring for " .. ring) and "ok" or "offset"
l = {}
shown = "Bring me " .. links.Collapse(l, ring, #"Bring me ")
results[#results + 1] = (links.Expand(l, "Hi, " .. shown) == "Hi, Bring me " .. ring) and "ok" or "edited"
-- the wide and the stock tag in one line, in the order they came
local stock = "\18" .. "0" .. string.rep("a", 55) .. "Old Ring" .. "\18"
l = {}
links.Collapse(l, stock .. " " .. ring)
results[#results + 1] = (l[1].name == "Old Ring" and l[2].name == "Ring" and l[1].at == 1 and l[2].at == 10) and "ok"
  or "order"
return table.concat(results, "|")
)lua";
    REQUIRE(luaL_dostring(L, check) == LUA_OK);
    CHECK(std::string(lua_tostring(L, -1)) == "ok|ok|ok|ok|ok|ok|Rusty Sword and Rusty Sword|ok|ok|ok|ok|ok|ok|ok");
    lua_close(L);
}

// The Options window's search (ui/modern/lib/fuzzy.lua): every word of the query must be in the label or tooltip,
// as typed, as the initials of words that follow each other, as letters in order from a word's first letter (four
// letters or more), or a word one letter off (five letters or more).
TEST_CASE("UI modern fuzzy: the Options search finds loose matches and nothing for a short unrelated query") {
    fs::path file = ui_dir() / "modern" / "lib" / "fuzzy.lua";
    if (!fs::exists(file)) return;
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    int rc = luaL_dofile(L, file.string().c_str());
    REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
    REQUIRE(lua_istable(L, -1));
    lua_setglobal(L, "fuzzy");
    static const char* const check = R"lua(
local m = fuzzy.match
local r = {}
local function add(ok) r[#r + 1] = ok and "ok" or "bad" end
add(m("", "Master Volume"))                      -- an empty or blank query keeps everything
add(m("   ", "Master Volume"))
add(m("volum", "Master Volume"))                 -- as typed, any case
add(m("VOLUME", "Master Volume"))
add(m("vlme", "Master Volume"))                  -- letters in order from the first letter
add(m("volime", "Master Volume"))                -- one letter off
add(m("mastr volum", "Master Volume"))           -- every word, in any order
add(m("echo", "Reverb", "The room's echo on sounds."))   -- the tooltip counts
add(not m("shadows", "Master Volume"))
add(not m("ab", "Master Volume"))                -- a short query is not loose
add(not m("volume shadows", "Master Volume"))    -- one word missing fails the row
add(m("olume", "Master Volume"))                 -- a plain part of a word is found as typed
add(m("fov", "Field of View"))                   -- the initials of words that follow each other
add(m("ao", "Ambient Occlusion"))
add(not m("fv", "Field of View"))                -- (not with a word between them)
add(not m("vlm", "Master Volume"))               -- letters in order need four letters
add(not m("mus", "Mouse Look"))
add(not m("rate", "Race"))                       -- one letter off needs five letters
add(m("ring size", "Size", "How big the ring is.")) -- (the Options window adds the section's title to the tooltip)
return table.concat(r, "|")
)lua";
    REQUIRE(luaL_dostring(L, check) == LUA_OK);
    CHECK(std::string(lua_tostring(L, -1)) == "ok|ok|ok|ok|ok|ok|ok|ok|ok|ok|ok|ok|ok|ok|ok|ok|ok|ok|ok");
    lua_close(L);
}
