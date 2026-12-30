// mq/lua_mq.h and mq/commands.h: MacroQuest Lua scripts over the test world (tests/mq_test_world.h), held to the
// server's rules.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <thread>
#include <utility>

#include <imgui.h>
#include <sqlite3.h>

#include "core/frame_sections.h"
#include "core/addon_switch.h"
#include "core/file_writer.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/sha256.h"
#include "game/coords.h"
#include "mq/commands.h"
#include "mq/lua_mq.h"
#include "mq/lua_script.h" // ScriptRun, HostWork (the host's insides)
#include "mq/map_filter.h"
#include "mq_test_world.h"
#include "net/addon_message_packets.h"
#include "scratch_dir.h"
#include "app/web_service.h"
#include "platform/durable_file.h"
#include "plugin/addon_bus.h"
#include "plugin/ui_bridge.h"
#include "plugin/web_access.h"
#include "web/browser_host.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {

struct Host {
    mq_test::World world{"hailstone_mq_lua_test"};
    fs::path lua_dir = world.dir / "lua";
    fs::path config_dir = world.dir / "config";
    fs::path modules_dir = world.dir / "lua_modules";
    plugin::Hooks hooks;
    plugin::Policy policy;
    mq::Registry reg;
    mq::Context ctx;
    net::GameConnection* connection = nullptr;
    mq::MapFilters filters;
    std::vector<std::string> printed, sent;
    std::vector<std::pair<plugin::Stream, net::AppPacket>> packets; // hailstone.send_packet and friends
    std::vector<std::pair<std::string, int>> keys; // /keypress: the command and its mode (0 tap, 1 hold, 2 release)
    std::vector<double> faced; // /face: the MQ degrees asked for
    std::vector<float> looked; // /look: the CameraAngle asked for
    std::uint32_t target = 0;
    std::int64_t clock = 0;
    std::unique_ptr<mq::Commands> commands;
    std::unique_ptr<mq::ScriptHost> scripts;
    // What the app's dependency gate answers (app/addon_dependency_gate.h): why a name waits, and who runs.
    std::function<std::string(std::string_view, bool&)> blocked;
    std::function<std::optional<std::string>(std::string_view)> addon_version;
    // mq.CreateTexture's pictures (mq::ScriptEnv::texture).
    std::function<std::optional<mq::ScriptTexture>(const fs::path&, std::string_view)> texture;
    std::vector<std::string> links; // os.execute's links (mq::ScriptEnv::open_link)

    // old_scripts: the world's folder is scripts/ from before scripts/lua/ (lua_dir is its lua/), for the run's fallback.
    explicit Host(std::uint32_t unlisted_caps = plugin::kCapAll, plugin::WebAccess* web = nullptr,
                  std::int64_t runaway_ms = 0, bool old_scripts = false, plugin::UiBridge* ui = nullptr,
                  core::FileWriter* files = nullptr) {
        fs::create_directories(lua_dir);
        mq::register_game_tlos(reg);
        ctx.registry = &reg;
        ctx.conn = world.conn.get();
        if (unlisted_caps) allow_unlisted(unlisted_caps);
        mq::CommandEnv ce;
        ce.hooks = &hooks;
        ce.registry = &reg;
        ce.map_filters = &filters;
        ce.context = [this]() -> const mq::Context& { return ctx; };
        ce.echo = [this](const std::string& t) { printed.push_back(t); };
        ce.run = [this](const std::string& l) { run(l); };
        ce.set_target = [this](std::uint32_t id) { target = id; };
        ce.keypress = [this](std::string_view command, int mode) {
            keys.emplace_back(command, mode);
            return true;
        };
        ce.face = [this](double degrees, bool) { faced.push_back(degrees); };
        ce.look = [this](float angle) { looked.push_back(angle); };
        ce.now_ms = [this] { return clock; };
        commands = std::make_unique<mq::Commands>(ce);
        mq::ScriptEnv se;
        se.files = files;
        se.hooks = &hooks;
        se.policy = &policy;
        se.registry = &reg;
        se.context = ce.context;
        se.connection = [this] { return connection; };
        se.print = ce.echo;
        se.run = ce.run;
        se.dirs = {lua_dir};
        se.module_dirs = {modules_dir};
        if (old_scripts) se.old_script_dirs = {world.dir};
        se.config_dir = config_dir;
        se.now_ms = [this] { return clock; };
        se.web = web;
        se.ui = ui;
        se.runaway_ms = runaway_ms;
        se.start_blocked = [this](std::string_view name, bool& fresh) {
            return blocked ? blocked(name, fresh) : std::string();
        };
        se.addon_version = [this](std::string_view name) {
            return addon_version ? addon_version(name) : std::optional<std::string>();
        };
        se.texture = [this](const fs::path& file, std::string_view game) {
            return texture ? texture(file, game) : std::optional<mq::ScriptTexture>();
        };
        se.open_link = [this](const std::string& url) { links.push_back(url); };
        se.send = [this](plugin::Stream stream, const net::AppPacket& p) { packets.emplace_back(stream, p); };
        scripts = std::make_unique<mq::ScriptHost>(se);
    }
    ~Host() {
        scripts.reset();
        commands.reset();
    }

    // A hailstone.cfg letting the player's own scripts do `caps`, with no Lua socials.
    void allow_unlisted(std::uint32_t caps) {
        plugin::Rules r;
        r.configured = true;
        r.player_script_caps = caps;
        r.social_mode = plugin::ButtonMode::Off;
        policy.set(r);
    }
    // A hailstone.cfg whose server sent these scripts (in lua_dir), the player's not allowed.
    plugin::Rules server_scripts(const std::vector<std::string>& files) {
        plugin::Rules r;
        r.configured = true;
        r.social_mode = plugin::ButtonMode::Off;
        for (const auto& f : files)
            r.server_files.push_back({plugin::FileKind::Script, "scripts/" + f, *parse_sha256(*mq::script_file_hash(lua_dir / f))});
        return r;
    }
    // GameConnection::send_command: the hooks first, then the server.
    void run(const std::string& line) {
        std::string l = line;
        if (hooks.command(l)) return;
        sent.push_back(l);
    }
    void write(const std::string& file, const std::string& text) {
        fs::create_directories((lua_dir / file).parent_path());
        std::ofstream(lua_dir / file, std::ios::binary) << text;
    }
    bool printed_line(const std::string& text) const {
        return std::find(printed.begin(), printed.end(), text) != printed.end();
    }
    void pulses(int n, std::int64_t step_ms = 0) {
        for (int i = 0; i < n; ++i) {
            clock += step_ms;
            scripts->pulse();
        }
    }
    // File work can use up a host time slice. Wait for the script's return before checking its final output.
    void finish(std::string_view name) {
        for (int i = 0; i < 64 && scripts->running(name); ++i) pulses(1);
        REQUIRE_FALSE(scripts->running(name));
    }
};

} // namespace

TEST_CASE("MQ Lua: published module members keep their kinds") {
    Host h;
    h.write("contract.lua", R"lua(
local mq = require("mq")
local function expect(module, kind, names)
    for key in names:gmatch("%S+") do
        assert(type(module[key]) == kind, key .. " should be a " .. kind)
    end
end
expect(mq, "function", [[gettime parse exit event unevent flushevents bind unbind getAllSpawns addon
    CreateTexture ExtractLinks ParseItemLink StripTextLinks delay doevents cmdf getFilteredSpawns pickle]])
expect(mq, "table", "TLO imgui web LinkTypes cmd")
expect(mq, "string", "luaDir configDir")
expect(mq.imgui, "function", "init destroy exists")
expect(mq.web, "function", "available open navigate nav close eval post text messages state tabs view")
expect(mq.LinkTypes, "number", "Item Player Spam Achievement Dialog Command Spell Faction Invalid")
local hs = require("hailstone")
assert(hs == hailstone)
expect(hs, "function", [[supports service hooks map_policy map_visible set_active set_flag set_addon_ucs_per_minute
    set_player_classes set_class_name register_class set_character_classes set_pet_list set_vitals
    on_packet send_packet server_message on_server_message ucs_channel ucs_status ucs_send ucs_subscribe
    ui_function option menu ui_contribution remove_ui_contribution player spawn spawns spell item buff
    xtarget raid eqstr zone_name server chat chat_group server_dir server_rule hold_autoskill autoskill_list
    alt_abilities train_aa use_ability character_dir right_click_item close_spell_book clear_spell_recovery
    set_window_pet inspect_item max_camera_distance set_max_camera_distance]])
expect(hs, "number", [[RAID_LEADER RAID_GROUP_LEADER RAID_MAIN_ASSIST RAID_MARKER RAID_WAYPOINTER
    RAID_LOOTER RAID_PRESENT RAID_ME]])
expect(hs, "table", "nameplates")
expect(hs.nameplates, "function", "Register Unregister MeasureText SpellIcon")
expect(hs.nameplates, "number", "version")
expect(hs.service("spawns", 1), "function", "get page")
expect(hs.service("ucs", 1), "function", "status send subscribe channel")
expect(hs.service("settings", 1), "function", "declare get set reset")
print("contract checked")
)lua");
    REQUIRE(h.scripts->run("contract", {}));
    h.finish("contract");
    CHECK(h.printed_line("contract checked"));
}

TEST_CASE("MQ Lua: completion lists match all public entries of the mq module") {
    Host h;
    std::string script = R"lua(
local mq = require('mq')
local function check(module, names)
    local listed = {}
    for name in names:gmatch("%S+") do
        assert(module[name] ~= nil and not listed[name], name)
        listed[name] = true
    end
    for name in pairs(module) do
        assert(name:sub(1,1) == '_' or listed[name], name)
    end
end
)lua";
    auto check_names = [&](const std::string& module, const auto& names) {
        script += "check(" + module + ", [[";
        for (const char* name : names) script += std::string(name) + " ";
        script += "]])\n";
    };
    check_names("mq", mq::kMqNames);
    check_names("mq.imgui", mq::kMqImguiNames);
    check_names("mq.web", mq::kMqWebNames);
    check_names("mq.LinkTypes", mq::kMqLinkNames);
    h.write("names.lua", script + "print('names checked')");
    REQUIRE(h.scripts->run("names", {}));
    h.pulses(2);
    CHECK(h.printed_line("names checked"));
}

TEST_CASE("MQ Lua: saved actions and indexed TLO values cannot refer to a replacement actor, buff or aura") {
    Host h;
    using Access = net::GameConnectionTestAccess;
    auto& conn = *h.world.conn;
    auto& auras = Access::auras(conn);
    auras.resize(2);
    auras[0].spawn_id = 42;
    auras[1].spawn_id = 43;
    int calls = 0;
    h.ctx.run_command = [&](auto) { ++calls; return true; };
    h.ctx.act = [&](auto, auto) { ++calls; return true; };
    h.write("retained.lua", R"lua(
local mq = require('mq')
local target = mq.TLO.Target
local spawn = mq.TLO.Spawn(11)
local buff = mq.TLO.Me.Buff(1)
local aura = mq.TLO.Me.Aura(1)
local same = mq.TLO.Me.Song(1)
local remove, face = buff.Remove, spawn.DoFace
local member = mq.TLO.Group.Member(1).DoTarget
local listed
for _, actor in ipairs(mq.getAllSpawns()) do
    if actor.ID() == 11 then listed = actor end
end
assert(spawn.ID() == 11 and buff.Spell.ID() == 11 and aura.SpawnID() == 42)
assert(target.ID() == 10 and listed and same.Spell.ID() == 717)
print('observed')
mq.delay(0)
assert(spawn.ID() == nil and buff.ID() == nil and aura.SpawnID() == nil)
assert(spawn.DoTarget() == nil and face() == nil and listed.DoTarget() == nil)
assert(member() == nil and remove() == nil and buff.Remove() == nil and aura.Remove() == nil)
assert(target.ID() == 11 and same.Spell.ID() == 717)
print('stale refused')
mq.delay(0)
assert(mq.TLO.Spawn(11).DoTarget() and mq.TLO.Me.Buff(1).Remove() and mq.TLO.Me.Aura(1).Remove())
print('fresh allowed')
)lua");
    REQUIRE(h.scripts->run("retained", {}));
    h.pulses(1);
    INFO((h.printed.empty() ? "no script output" : h.printed.back()));
    REQUIRE(h.printed_line("observed"));
    auto& world = Access::world(conn);
    world.target_id = 11;
    world.spawns.at(11).incarnation = core::next_process_identity();
    world.spawns.at(12).incarnation = core::next_process_identity();
    auto& buffs = Access::spells(conn).buffs;
    buffs[0].spell = 200;
    --buffs[3].tics;
    std::swap(auras[0], auras[1]);
    h.pulses(1);
    CHECK(h.printed_line("stale refused"));
    CHECK(calls == 0);
    h.pulses(1);
    CHECK(h.printed_line("fresh allowed"));
    CHECK(calls == 3);
}

TEST_CASE("MQ Lua: TLO policy also gates retained named references when rules change") {
    Host h;
    h.write("tlo_policy.lua", R"lua(
local mq = require('mq')
local root = mq.TLO.Me
local member = root.Name
local indexed = mq.TLO.Float('25')
local child = indexed.Int
assert(member() == 'Tester')
assert(indexed() == 25 and child() == 25)
print('references made')
mq.delay(10)
assert(root() == nil and member() == nil)
assert(indexed() == nil and child() == nil)
assert(mq.TLO.mE.Name() == nil and mq.TLO.Float('25').Int() == nil)
assert(mq.parse('${mE.Name} ${Float[25]}') == 'NULL NULL')
local spawns = mq.getAllSpawns()
assert(#spawns > 0 and spawns[1].ID() ~= nil)
print('references denied')
mq.delay(10)
assert(root.Name() == 'Tester' and member() == 'Tester')
assert(indexed() == 25 and child() == 25)
print('references restored')
)lua");
    std::vector<std::string> told;
    h.reg.set_denial_notice([&](const std::string& text) { told.push_back(text); });
    REQUIRE(h.scripts->run("tlo_policy", {}));
    h.pulses(1);
    REQUIRE(h.printed_line("references made"));
    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[tlos]\nblock = Me, Float\n"));
    h.pulses(1, 10);
    REQUIRE(h.printed_line("references denied"));
    // Each blocked root is told once for the script, however many of its lookups were refused.
    CHECK(told == std::vector<std::string>{"[MQ] tlo_policy: the server blocks TLO Me",
                                           "[MQ] tlo_policy: the server blocks TLO Float"});
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, std::nullopt);
    h.pulses(1, 10);
    CHECK(h.printed_line("references restored"));
}

TEST_CASE("MQ Lua: filtered events and published services follow pause, policy and unload") {
    Host h;
    h.write("provider.lua", R"lua(
local api = hailstone.service('services', 1)
assert(api.publish('example.echo', 1, function(q) return q .. '!' end))
assert(not api.publish('example.echo', 1, function() end))
print('published')
)lua");
    h.write("listener.lua", R"lua(
local api = hailstone.service('services', 1)
local e = hailstone.service('events', 1)
local mq = require('mq')
assert(api.provider('example.echo', 1) == 'lua:provider')
assert(not api.withdraw('example.echo', 1))
assert(api.call('example.echo', 1, 'test') == 'test!')
assert(api.call('example.echo', 2, 'test') == nil)
assert(api.call('example.echo', 1, 'a\0b') == nil)
local id = assert(e.subscribe('zone', 2))
assert(not e.poll(id))
print('listening')
mq.delay(10)
local value, text, lost = e.poll(id)
assert(value == 2 and text == '' and lost == 0 and not e.poll(id))
assert(e.unsubscribe(id) and not e.unsubscribe(id))
assert(not api.provider('example.echo', 1))
assert(not api.call('example.echo', 1, 'test'))
print('delivered')
)lua");
    REQUIRE(h.scripts->run("provider", {}));
    h.pulses(2);
    REQUIRE(h.printed_line("published"));
    REQUIRE(h.scripts->run("listener", {}));
    h.pulses(2);
    REQUIRE(h.printed_line("listening"));
    REQUIRE(h.scripts->pause("provider", true));
    h.hooks.zone(plugin::ZonePhase::Begin);
    h.hooks.zone(plugin::ZonePhase::Zoned);
    h.pulses(3, 10);
    REQUIRE(h.printed_line("delivered"));
    REQUIRE(h.scripts->pause("provider", false));
    CHECK(h.hooks.addons().call("example.echo", 1, "now") == "now!");
    h.allow_unlisted(plugin::kCapRead);
    h.scripts->policy_changed();
    CHECK_FALSE(h.hooks.addons().provider("example.echo", 1));
    h.allow_unlisted(plugin::kCapAll);
    h.scripts->policy_changed();
    CHECK_FALSE(h.hooks.addons().provider("example.echo", 1));
    h.scripts->stop_all();
    REQUIRE(h.scripts->run("provider", {}));
    h.pulses(2);
    REQUIRE(h.hooks.addons().provider("example.echo", 1));
    h.scripts->stop_all();
    CHECK_FALSE(h.hooks.addons().provider("example.echo", 1));
}

TEST_CASE("MQ Lua: service discovery checks the name and version and returns independent tables") {
    Host h;
    h.write("services.lua", R"lua(
local hs = require('hailstone')
local function unsupported(name, version)
    assert(hs.supports(name, version) == false)
    local result = table.pack(hs.service(name, version))
    assert(result.n == 1 and result[1] == nil)
end
unsupported('missing', 1)
unsupported('spawns\0suffix', 1)
for _, name in ipairs({'spawns', 'ucs', 'events', 'services', 'settings'}) do
    assert(hs.supports(name, 1) == true)
    for _, version in ipairs({0, -1, 2, 1.5, '1', 4294967297}) do unsupported(name, version) end
end
local spawns = hs.service('spawns', 1)
spawns.get = nil
local fresh = hs.service('spawns', 1)
assert(fresh ~= spawns and fresh.get(10).name == hs.spawn(10).name)
assert(fresh.get(99999) == nil and select('#', fresh.get(99999)) == 1)
local ucs = hs.service('ucs', 1)
ucs.status = nil
ucs = hs.service('ucs', 1)
assert(ucs.status() == hs.ucs_status())
assert(ucs.channel('Team1', true))
assert(ucs.subscribe('test', function() end))
assert(hs.ucs_subscribe('test', nil))
local ok, why = ucs.send('test', 'hello')
assert(ok == false and why == 'offline')
print('services checked')
)lua");
    REQUIRE(h.scripts->run("services", {}));
    h.finish("services");
    CHECK(h.printed_line("services checked"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
}

TEST_CASE("MQ Lua: discovering a service does not grant its permissions") {
    Host h(plugin::kCapCommands);
    h.write("permissions.lua", R"lua(
local hs = require('hailstone')
assert(hs.supports('spawns', 1) and hs.supports('ucs', 1))
local spawns, ucs = hs.service('spawns', 1), hs.service('ucs', 1)
assert(not pcall(spawns.get, 10))
assert(not pcall(hs.service('events', 1).subscribe, 'chat'))
assert(not pcall(hs.service('services', 1).publish, 'test', 1, function() end))
assert(not pcall(hs.service('services', 1).call, 'test', 1, ''))
local settings = hs.service('settings', 1)
assert(not pcall(settings.declare, {name='demo'}))
assert(not pcall(settings.get, 'demo'))
assert(not pcall(settings.set, 'demo', 1))
assert(not pcall(settings.reset, 'demo'))
assert(not pcall(spawns.page))
assert(ucs.status() == 'offline')
assert(not pcall(ucs.channel, 'Team1'))
assert(not pcall(ucs.subscribe, 'test', function() end))
assert(not pcall(ucs.send, 'test', 'hello'))
print('permissions checked')
)lua");
    REQUIRE(h.scripts->run("permissions", {}));
    h.finish("permissions");
    CHECK(h.printed_line("permissions checked"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
}

TEST_CASE("MQ Lua: declared settings survive script reload and share live values with generated controls") {
    plugin::UiBridge bridge;
    Host h(plugin::kCapAll, nullptr, 0, false, &bridge);
    h.write("settings.lua", R"lua(
local cfg = hailstone.service('settings', 1)
assert(cfg.declare{name="show",label="Show",section="Markers"})
assert(cfg.declare{name="range",min=2,max=20,default=12})
assert(not cfg.declare{name="range",min=10,max=9})
assert(not cfg.declare{name="range",min=0,max=2,default=3})
assert(not cfg.declare{name="range",max=4294967297})
assert(not cfg.declare{name="range\0extra"})
assert(not cfg.declare{name="UPPER"})
assert(not cfg.set("range",21) and not cfg.set("range",4294967299))
assert(cfg.get("range") == 12 and cfg.get("show") == 0)
assert(select('#',cfg.get("unknown")) == 1 and cfg.get("unknown") == nil)
assert(cfg.set("show",1) and cfg.set("range",4))
assert(cfg.reset("range") and cfg.get("range") == 12)
print("settings ready")
)lua");
    REQUIRE(h.scripts->run("settings", {}));
    h.pulses(3);
    REQUIRE(h.printed_line("settings ready"));
    REQUIRE(bridge.options().size() == 2);
    CHECK(bridge.options()[0].get() == 1);
    CHECK(bridge.options()[0].section == "Markers");
    bridge.options()[1].set(7);
    REQUIRE(h.scripts->stop("settings"));
    CHECK(bridge.options().empty());
    h.write("settings.lua", R"lua(
local cfg = hailstone.service("settings",1)
assert(cfg.declare{name="range",min=2,max=20,default=12})
assert(cfg.get("range") == 7)
print("restored")
)lua");
    REQUIRE(h.scripts->run("settings", {}));
    h.pulses(3);
    CHECK(h.printed_line("restored"));
    REQUIRE(bridge.options().size() == 1);
    h.allow_unlisted(plugin::kCapCommands);
    h.scripts->policy_changed();
    CHECK(bridge.options().empty());
}

TEST_CASE("MQ Lua: spawn pages keep ID order, read live positions and reject stale generations") {
    Host h(plugin::kCapRead);
    h.write("pages.lua", R"lua(
local mq = require('mq')
local page = hailstone.service('spawns', 1).page
local generation, rows, total = page(0, 0, 2)
assert(math.type(generation) == 'integer' and generation ~= 0)
assert(total == 5 and #rows == 2 and rows[1].id == 1 and rows[2].id == 10)
print('first page')
mq.delay(10)
local function check(after, ids)
    local g, nextRows, count = page(generation, after, 2)
    assert(g == generation and count == total and #nextRows == #ids)
    for i, id in ipairs(ids) do
        local row, full = nextRows[i], hailstone.spawn(id)
        assert(row.id == id and row.incarnation == full.incarnation)
        assert(row.npc == full.npc and row.corpse == full.corpse)
        assert(row.x == full.x and row.y == full.y and row.z == full.z and row.heading == full.heading)
    end
    return nextRows
end
local second = check(rows[2].id, {11, 12})
assert(second[1].x == 999)
check(second[2].id, {13})
check(13, {})
print('last page')
mq.delay(10)
local old, why = page(generation, 10)
assert(old == nil and why == 'stale')
local current, all, size = page()
assert(current ~= generation and #all == size and all[3].incarnation ~= second[1].incarnation)
print('replaced', size)
mq.delay(10)
old, why = page(current, 10)
assert(old == nil and why == 'stale')
local _, added, updated = page(0, 0, 1024)
assert(#added == 6 and updated == 6 and added[6].id == 21)
print('added')
)lua");
    REQUIRE(h.scripts->run("pages", {}));
    h.pulses(4);
    REQUIRE(h.printed_line("first page"));
    auto& world = net::GameConnectionTestAccess::world(*h.world.conn);
    world.spawns.at(11).position.x = 999;
    h.pulses(1, 10);
    h.pulses(4);
    REQUIRE(h.printed_line("last page"));
    world.spawns.erase(11);
    h.world.add(11, "replacement", true, 20, {});
    h.pulses(1, 10);
    h.pulses(4);
    REQUIRE(h.printed_line("replaced 5"));
    h.world.add(21, "added", true, 1, {});
    h.pulses(1, 10);
    h.finish("pages");
    CHECK(h.printed_line("added"));
}

TEST_CASE("MQ Lua: spawn page defaults, limits and no connection") {
    Host h(plugin::kCapRead);
    SUBCASE("page bounds") {
        for (std::uint32_t id = 100; id < 225; ++id) h.world.add(id, "extra", true, 1, {});
        h.write("bounds.lua", R"lua(
local page = hailstone.service('spawns', 1).page
local g, rows, count = page()
assert(count == 130 and #rows == 128)
local _, tail = page(g, rows[#rows].id, 1)
assert(#tail == 1 and tail[1].id == 223)
for _, bad in ipairs({0, -1, 1025, 1.5, 4294967297}) do assert(not pcall(page, 0, 0, bad)) end
assert(not pcall(page, 0, -1))
assert(not pcall(page, 0, 4294967296))
print('bounds checked')
)lua");
    }
    SUBCASE("no connection") {
        h.ctx.conn = nullptr;
        h.write("bounds.lua", R"lua(
local spawns = hailstone.service('spawns', 1)
local result = table.pack(spawns.page())
assert(result.n == 2 and result[1] == nil and result[2] == 'unavailable')
assert(spawns.get(10) == nil)
print('bounds checked')
)lua");
    }
    REQUIRE(h.scripts->run("bounds", {}));
    h.finish("bounds");
    CHECK(h.printed_line("bounds checked"));
}

TEST_CASE("MQ Lua: missing hailstone lookups return one nil even when forwarded") {
    Host h;
    std::string script = R"lua(
local hs = require('hailstone')
local function missing(name, ...)
    assert(select('#', ...) == 1 and (...) == nil, name)
end
missing('spawn', hs.spawn(99999))
missing('spell', hs.spell(45000))
missing('item', hs.item(24, 1))
missing('buff', hs.buff(2))
missing('out of range buff', hs.buff(0))
missing('xtarget', hs.xtarget(0))
missing('eqstr', hs.eqstr(99999999))
)lua";
    SUBCASE("in game") {
        script += R"lua(
assert(hs.spawn(10).id == 10 and hs.spell(11).id == 11)
assert(hs.item(24, 0).id == 5001 and hs.buff(1).spell_id == 11)
)lua";
    }
    SUBCASE("without a connection") {
        h.ctx.conn = nullptr;
        script += R"lua(
missing('player', hs.player())
missing('raid', hs.raid())
assert(#hs.spawns() == 0)
)lua";
    }
    h.write("lookups.lua", script + "print('lookups checked')");
    REQUIRE(h.scripts->run("lookups", {}));
    h.finish("lookups");
    CHECK(h.printed_line("lookups checked"));
}

TEST_CASE("MQ Lua: spell data exposes raw display fields") {
    Host h;
    h.write("spell_fields.lua", R"(
local hs = require('hailstone')
local s = assert(hs.spell(3001))
assert(s.id == 3001 and s.name == 'Test Mesmerize')
assert(s.range == 0 and s.ae_range == 0 and s.push_back == 0)
assert(s.duration_cap == 8 and s.duration_formula == 0)
assert(s.spell_type == 0 and s.resist == 0 and s.resist_adj == 0)
assert(s.spell_icon == 0 and s.category == 0 and s.subcategory == 0)
assert(s.cast_on_you == '' and s.cast_on_other == '' and s.wear_off == '')
assert(#s.effects == 12 and s.effects[1].effect == 31 and s.effects[1].base == 1)
assert(s.effects[1].base2 == 0 and s.effects[1].max == 0 and s.effects[1].formula == 0)
assert(hs.spell(45000) == nil)
print('spell fields ok')
)");
    REQUIRE(h.scripts->run("spell_fields", {}));
    h.pulses(1);
    CHECK(h.printed_line("spell fields ok"));
}

TEST_CASE("MQ Lua: spell duration formula and cap are raw read-only integers") {
    Host h(plugin::kCapRead);
    {
        // RoF2 columns 16 and 17 are independent: the cap is not a computed duration for the caster's level.
        std::ofstream out(h.world.dir / "spells_us.txt", std::ios::binary | std::ios::app);
        out << mq_test::spell_line({{0, "41000"}, {1, "Raw Duration Zero"}, {16, "0"}, {17, "8"}}) << '\n';
        out << mq_test::spell_line({{0, "41001"}, {1, "Raw Duration Five"}, {16, "5"}, {17, "30"}}) << '\n';
        out << mq_test::spell_line({{0, "41002"}, {1, "Raw Duration Level"}, {16, "1"}, {17, "80"}}) << '\n';
        out << mq_test::spell_line({{0, "41003"}, {1, "Raw Duration Permanent"}, {16, "50"}, {17, "0"}}) << '\n';
    }
    h.world.conn->reload_game_files();
    h.write("spell_duration.lua", R"(
local mq = require('mq')
for _, row in ipairs({{41000, 0, 8}, {41001, 5, 30}, {41002, 1, 80}, {41003, 50, 0}}) do
    local spell = mq.TLO.Spell(row[1])
    local formula, cap = spell.DurationFormula(), spell.DurationCap()
    assert(math.type(formula) == 'integer' and formula == row[2])
    assert(math.type(cap) == 'integer' and cap == row[3])
    assert(mq.parse(string.format('${Spell[%d].DurationFormula}', row[1])) == tostring(row[2]))
    assert(mq.parse(string.format('${Spell[%d].DurationCap}', row[1])) == tostring(row[3]))
    assert(not pcall(function() spell.DurationFormula = 99 end))
    assert(not pcall(function() spell.DurationCap = 99 end))
    assert(spell.DurationFormula() == row[2] and spell.DurationCap() == row[3])
end
-- Formula 5 lasts two ticks even though the raw cap above is 30 ticks.
local fixed = mq.TLO.Spell(41001)
assert(fixed.Duration.Raw() == 12000 and fixed.Duration.TotalSeconds() == 12)
assert(mq.TLO.Spell(44999).DurationFormula() == nil)
assert(mq.TLO.Spell(44999).DurationCap() == nil)
assert(mq.parse('${Spell[44999].DurationFormula}/${Spell[44999].DurationCap}') == 'NULL/NULL')
print('raw spell duration ok')
)");
    REQUIRE(h.scripts->run("spell_duration", {}));
    h.pulses(1);
    CHECK(h.printed_line("raw spell duration ok"));
    CHECK(h.sent.empty());
    CHECK(h.target == 0);
    const auto* spell = h.world.conn->spell_table().get(41002);
    REQUIRE(spell);
    CHECK(spell->duration_formula == 1);
    CHECK(spell->duration_cap == 80);

    Host denied(plugin::kCapCommands);
    denied.write("spell_duration_denied.lua", R"(
local mq = require('mq')
assert(not pcall(function() return mq.TLO.Spell(200).DurationFormula() end))
assert(not pcall(function() return mq.TLO.Spell(200).DurationCap() end))
assert(not pcall(mq.parse, '${Spell[200].DurationFormula}/${Spell[200].DurationCap}'))
print('spell duration needs read')
)");
    REQUIRE(denied.scripts->run("spell_duration_denied", {}));
    denied.pulses(1);
    CHECK(denied.printed_line("spell duration needs read"));
    CHECK(denied.sent.empty());
}

TEST_CASE("MQ Lua: TLO grants follow the verified managed entry and its verified modules") {
    Host h;
    const std::string entry = R"lua(
local mq = require('mq')
if ... == 'copy' then
    assert(mq.TLO.Me.Name() == nil)
    print('copy denied')
    return
end
local member = mq.TLO.Me.Name
assert(member() == 'Tester')
assert(require('same_addon') == 'Tester')
assert(mq.parse('${mE.Name} ${Float[25]}') == 'Tester NULL')
local spawns = mq.getAllSpawns()
assert(#spawns > 0 and spawns[1].ID() ~= nil)
mq.cmd('/timed 1 /echo grant ${Me.Name}')
mq.cmd('/timed 2 /echo revoked ${Me.Name}')
mq.delay(110)
assert(require('foreign'))
assert(member() == nil and mq.parse('${Me.Name}') == 'NULL')
print('retained reference denied')
mq.delay(200)
)lua";
    const std::string module = "return require('mq').TLO.Me.Name()";
    h.write("verified/init.lua", entry);
    h.write("verified/same_addon.lua", module);
    h.write("copied/init.lua", entry);
    h.write("foreign.lua", R"lua(
assert(require('mq').TLO.Me.Name() == nil)
return true
)lua");
    h.policy.set_ceilings({
        {plugin::FileKind::Script, sha256(entry), plugin::kCapAll, "Verified", "OWNER/Verified", true, true,
         h.lua_dir / "verified/init.lua"},
        {plugin::FileKind::Script, sha256(module), plugin::kCapAll, "Verified", "owner/verified", true, false,
         h.lua_dir / "verified/same_addon.lua"},
    });
    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[tlos]\nblock = Me, Float\naddon_allow = owner/verified:Me\n"));
    REQUIRE(h.scripts->run("verified", {}));
    REQUIRE(h.scripts->run("copied", {"copy"}));
    h.pulses(1);
    REQUIRE(h.printed_line("copy denied"));
    CHECK(h.reg.tlo(h.ctx, "Me", {}).kind == mq::Value::Kind::Nil);
    h.clock = 100;
    h.hooks.pulse();
    CHECK(h.printed_line("grant Tester"));
    h.pulses(1, 10);
    REQUIRE(h.printed_line("retained reference denied"));
    h.clock = 200;
    h.hooks.pulse();
    CHECK(h.printed_line("revoked NULL"));
}

TEST_CASE("MQ Lua: a managed TLO grant carries over to deferred work across a policy refresh, and a revoked one does not") {
    Host h;
    const std::string entry = R"lua(
local mq = require('mq')
mq.cmd('/timed 1 /echo kept ${Me.Name}')
mq.cmd('/timed 2 /echo dropped ${Me.Name}')
mq.delay(1000)
)lua";
    h.write("verified/init.lua", entry);
    const plugin::Ceiling verified{plugin::FileKind::Script, sha256(entry), plugin::kCapAll, "Verified", "owner/verified",
                                   true, true, h.lua_dir / "verified/init.lua"};
    h.policy.set_ceilings({verified});
    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[tlos]\nblock = Me\naddon_allow = owner/verified:Me\n"));
    REQUIRE(h.scripts->run("verified", {}));
    h.pulses(1);
    // A re-sync (a zone-in) makes a new policy generation; the grant is still there.
    h.policy.set(*h.policy.current());
    h.scripts->policy_changed({});
    h.clock = 100;
    h.hooks.pulse();
    CHECK(h.printed_line("kept Tester"));
    // The add-on's record is gone (it no longer verifies): its queued line fails closed.
    h.policy.set_ceilings({});
    h.scripts->policy_changed({});
    h.clock = 200;
    h.hooks.pulse();
    CHECK(h.printed_line("dropped NULL"));
}

TEST_CASE("MQ Lua: external bind and synthetic chat cannot borrow a managed TLO grant after yielding") {
    Host h;
    const std::string entry = R"lua(
local mq = require('mq')
local function check(source)
    print(source .. ' before ' .. (mq.TLO.Me.Name() or 'denied'))
    mq.delay(1)
    print(source .. ' after ' .. (mq.TLO.Me.Name() or 'denied'))
end
mq.bind('/tlofixture', check)
mq.event('fixture', 'fixture!', function() check('chat') end)
while true do
    mq.doevents()
    mq.delay(1)
end
)lua";
    h.write("verified/init.lua", entry);
    h.policy.set_ceilings({
        {plugin::FileKind::Script, sha256(entry), plugin::kCapAll, "Verified", "owner/verified", true, true,
         h.lua_dir / "verified/init.lua"},
    });
    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[tlos]\nblock = Me\naddon_allow = owner/verified:Me\n"));
    REQUIRE(h.scripts->run("verified", {}));
    h.pulses(1);
    h.run("/tlofixture player");
    {
        plugin::CallerScope unverified(plugin::kCapAll, "Verified");
        h.run("/tlofixture foreign");
        plugin::ChatLine line{"fixture!", 0, 0, true, plugin::kCapAll};
        h.hooks.chat(line);
    }
    h.pulses(4, 10);
    CHECK(h.printed_line("player before Tester"));
    CHECK(h.printed_line("player after Tester"));
    CHECK(h.printed_line("foreign before denied"));
    CHECK(h.printed_line("foreign after denied"));
    CHECK(h.printed_line("chat before denied"));
    CHECK(h.printed_line("chat after denied"));
}

TEST_CASE("MQ Lua: hailstone.raid is a columnar roster") {
    Host h;
    using A = net::GameConnectionTestAccess;
    auto& raid = A::raid(*h.world.conn);
    raid.active = true;
    raid.leader = "Groupie";
    raid.locked = true;
    raid.loot_type = 3;
    raid.looters = {"Tester"};
    raid.target = "Tester";
    raid.members = {
        mq_test::raid_member("Groupie", 0, 2, 48, true, true),
        mq_test::raid_member("Tester", 0, 2, 50),
        mq_test::raid_member("Third", 1, 1, 45, false, false, true),
    };
    auto& leadership = A::leadership(*h.world.conn);
    leadership.raid_assist_names[0] = "Groupie";
    leadership.raid_assist_names[1] = "Third";
    h.write("raid.lua", R"(
local hs = require('hailstone')
local r = assert(hs.raid())
print('raid', r.active, r.count, r.leader, r.target, r.locked, r.loot_type)
print('m1', r.name[1], r.spawn_id[1], r.group[1], r.flags[1], r.pct_hp[1])
print('m2', r.name[2], r.spawn_id[2], r.flags[2], r.pct_hp[2], r.pct_mana[2], r.pct_endurance[2])
print('m3', r.name[3], r.spawn_id[3], r.group[3], r.flags[3], r.pct_hp[3])
print('flags', hs.RAID_LEADER, hs.RAID_MAIN_ASSIST, hs.RAID_LOOTER, hs.RAID_ME, r.slot == nil)
)");
    REQUIRE(h.scripts->run("raid", {}));
    h.pulses(1);
    CHECK(h.printed_line("raid true 3 1 2 true 3"));
    CHECK(h.printed_line("m1 Groupie 12 0 167 100"));
    CHECK(h.printed_line("m2 Tester 1 416 75 25 50"));
    CHECK(h.printed_line("m3 Third 0 1 12 -1"));
    CHECK(h.printed_line("flags 1 4 32 256 true"));
}

TEST_CASE("MQ Lua: hailstone.raid outside the game and without read") {
    Host h;
    h.ctx.conn = nullptr;
    h.write("raid_nil.lua", "print('nil', require('hailstone').raid() == nil)\n");
    REQUIRE(h.scripts->run("raid_nil", {}));
    h.pulses(1);
    CHECK(h.printed_line("nil true"));

    Host r(plugin::kCapCommands);
    r.write("raid_denied.lua", "print(pcall(require('hailstone').raid))\n");
    REQUIRE(r.scripts->run("raid_denied", {}));
    r.pulses(1);
    bool denied = false;
    for (const auto& line : r.printed)
        denied |= line.find("hailstone.raid needs the server's 'read' permission") != std::string::npos;
    CHECK(denied);
}

TEST_CASE("MQ Lua: mq.TLO, print, mq.cmd, mq.parse and the script's arguments") {
    Host h;
    h.write("hello.lua", R"(
local mq = require('mq')
print('hp', mq.TLO.Me.PctHPs())
print(mq.TLO.Target.Name(), mq.TLO.Target.Distance())
print(mq.TLO.Me.Buff(1)(), mq.TLO.Me.Buff('Holy Armor').ID())
print('name ' .. mq.TLO.Me.Name)
print(mq.TLO.Me.PctHPs() > 50, mq.TLO.Me.PctHPs > 80, mq.TLO.Nope.Deeper())
print(tostring(mq.TLO.Me.Class), mq.TLO.Me.Class.ShortName())
print(#mq.getAllSpawns(), mq.TLO.SpawnCount('npc')())
print(mq.TLO.Spawn('npc fippy').CleanName(), mq.TLO.Group.Member(1).Name())
mq.cmd('/sit')
mq.cmdf('/tell %s hi %d', 'Groupie', 5)
mq.cmd.echo('hello', 'world')
print(mq.parse('${Me.Level} ${Me.Gem[1]}'))
print(...)
printf('%s-%d', 'f', 3)
)");
    REQUIRE(h.scripts->run("hello", {"a1", "b2"}));
    CHECK(h.scripts->running("hello"));
    h.pulses(1);
    CHECK(h.printed_line("hp 75"));
    CHECK(h.printed_line("a_rat01 50.0"));
    CHECK(h.printed_line("Holy Armor 1"));
    CHECK(h.printed_line("name Tester"));
    CHECK(h.printed_line("true false nil"));
    CHECK(h.printed_line("Cleric CLR"));
    CHECK(h.printed_line("5 2"));
    CHECK(h.printed_line("Fippy Darkpaw Groupie"));
    CHECK(h.printed_line("hello world"));
    CHECK(h.printed_line("50 Minor Healing"));
    CHECK(h.printed_line("a1 b2"));
    CHECK(h.printed_line("f-3"));
    CHECK(h.sent == std::vector<std::string>{"/sit", "/tell Groupie hi 5"});
    CHECK_FALSE(h.scripts->running("hello")); // the chunk returned
    CHECK(h.printed_line("[Lua] hello ended"));
}

TEST_CASE("MQ Lua: mq.delay waits on the clock or a condition; binds and events run") {
    Host h;
    h.write("loop/init.lua", R"(
local mq = require('mq')
local util = require('util')
local n = 0
mq.bind('/bump', function(a) n = n + tonumber(a) end)
mq.event('slain', '#*#You have slain #1#!#*#', function(line, who) print('killed', who) end)
mq.delay('1s')
print('after delay')
mq.delay(10000, function() return n >= 3 end)
print('bumped', n, util.twice(n))
while true do
    mq.doevents()
    mq.delay(100)
end
)");
    h.write("loop/util.lua", "local M = {} function M.twice(x) return x * 2 end return M\n");
    REQUIRE(h.scripts->run("loop", {}));
    h.pulses(1); // starts at 0: the delay ends at 1000
    h.pulses(3, 300);
    CHECK_FALSE(h.printed_line("after delay"));
    h.pulses(1, 200);
    CHECK(h.printed_line("after delay"));
    h.run("/bump 1");
    h.pulses(2, 100);
    CHECK_FALSE(h.printed_line("bumped 1 2"));
    h.run("/BUMP 2");
    h.pulses(1, 100);
    CHECK(h.printed_line("bumped 3 6"));
    plugin::ChatLine line{"You have slain a rat!", 0, 0};
    h.hooks.chat(line);
    plugin::ChatLine other{"Nothing here", 0, 0};
    h.hooks.chat(other);
    h.pulses(2, 100);
    CHECK(h.printed_line("killed a rat"));
    CHECK(h.scripts->running("loop"));
    h.run("/lua stop loop");
    CHECK_FALSE(h.scripts->running("loop"));
    CHECK_FALSE(h.hooks.has_command("/bump")); // the script's bind went with it
}

TEST_CASE("MQ Lua: a delay in a nested bind lasts at least one pulse, including across pause and stop") {
    Host h;
    h.write("nested.lua", R"(
local mq = require('mq')
mq.bind('/innerdelay', function()
    print('inside')
    mq.delay(0)
    print('inside resumed')
end)
mq.bind('/outerdelay', function()
    mq.cmd('/innerdelay')
    mq.delay(0)
    print('outside resumed')
end)
mq.cmd('/outerdelay')
mq.delay(0)
print('main resumed')
mq.delay(10000)
)");
    REQUIRE(h.scripts->run("nested", {}));
    h.pulses(1);
    REQUIRE(h.printed_line("inside"));
    CHECK_FALSE(h.printed_line("main resumed"));
    CHECK_FALSE(h.printed_line("inside resumed"));
    CHECK_FALSE(h.printed_line("outside resumed"));
    REQUIRE(h.scripts->pause("nested", true));
    h.printed.clear();
    h.run("/innerdelay");
    h.pulses(2);
    CHECK(h.printed.empty());
    REQUIRE(h.scripts->pause("nested", false));
    h.pulses(1);
    CHECK(h.printed_line("main resumed"));
    CHECK(h.printed_line("inside resumed"));
    CHECK(h.printed_line("outside resumed"));
    h.printed.clear();
    h.run("/innerdelay");
    REQUIRE(h.printed_line("inside"));
    REQUIRE(h.scripts->stop("nested"));
    h.write("nested.lua", "print('restarted')");
    REQUIRE(h.scripts->run("nested", {}));
    h.pulses(2);
    CHECK(h.printed_line("restarted"));
    CHECK_FALSE(h.printed_line("inside resumed"));
}

TEST_CASE("MQ Lua: a paused script queues chat, and its handler can yield through doevents") {
    Host h;
    h.write("wait.lua", R"(
local mq = require('mq')
mq.event('wait', 'wait', function()
    print('waiting')
    mq.delay(0)
    print('waited')
end)
while true do
    mq.doevents()
    mq.delay(0)
end
)");
    REQUIRE(h.scripts->run("wait", {}));
    h.pulses(1);
    REQUIRE(h.scripts->pause("wait", true));
    plugin::ChatLine line{"wait", 0, 0};
    h.hooks.chat(line);
    h.pulses(2);
    CHECK_FALSE(h.printed_line("waiting"));
    REQUIRE(h.scripts->pause("wait", false));
    h.pulses(1);
    CHECK(h.printed_line("waiting"));
    CHECK_FALSE(h.printed_line("waited"));
    h.pulses(1);
    CHECK(h.printed_line("waited"));
}

TEST_CASE("MQ Lua: wildcards cross line breaks and a full event queue keeps the earliest matches") {
    Host h;
    h.write("queue.lua", R"lua(
local mq = require('mq')
local count = 0
mq.event('say', '#*# says #1#', function(line, words)
    count = count + 1
    assert(words == 'B says C\n' .. count)
end)
mq.delay(0)
mq.doevents()
print('matched', count)
)lua");
    REQUIRE(h.scripts->run("queue", {}));
    h.pulses(1);
    for (int i = 1; i <= 1001; ++i) {
        plugin::ChatLine line{"A says B says C\n" + std::to_string(i), 0, 0};
        h.hooks.chat(line);
    }
    h.finish("queue");
    CHECK(h.printed_line("matched 1000"));
}

TEST_CASE("MQ Lua: a script that loses 'events' gets no more chat lines, queued or new") {
    Host h(plugin::kCapAll);
    h.write("ev.lua", R"(
local mq = require('mq')
mq.event('slain', '#*#You have slain #1#!#*#', function(line, who) print('killed', who) end)
while true do
    mq.doevents()
    mq.delay(100)
end
)");
    REQUIRE(h.scripts->run("ev", {}));
    h.pulses(1);
    plugin::ChatLine first{"You have slain a rat!", 0, 0};
    h.hooks.chat(first);
    h.pulses(2, 100);
    CHECK(h.printed_line("killed a rat"));
    // Queued while it may, run after it may not: dropped. Raised after: never queued. doevents is no error.
    plugin::ChatLine queued{"You have slain a bat!", 0, 0};
    h.hooks.chat(queued);
    h.allow_unlisted(plugin::kCapAll & ~plugin::kCapEvents);
    h.scripts->policy_changed();
    plugin::ChatLine later{"You have slain a snake!", 0, 0};
    h.hooks.chat(later);
    h.pulses(3, 100);
    CHECK(h.scripts->running("ev"));
    CHECK_FALSE(h.printed_line("killed a bat"));
    CHECK_FALSE(h.printed_line("killed a snake"));
    // Given back: only lines from then on.
    h.allow_unlisted(plugin::kCapAll);
    h.scripts->policy_changed();
    plugin::ChatLine again{"You have slain a wolf!", 0, 0};
    h.hooks.chat(again);
    h.pulses(2, 100);
    CHECK(h.printed_line("killed a wolf"));
    CHECK_FALSE(h.printed_line("killed a snake"));
    // Losing and regaining the capability between two calls to doevents still discards the old queue.
    h.hooks.chat(queued);
    h.allow_unlisted(plugin::kCapAll & ~plugin::kCapEvents);
    h.scripts->policy_changed();
    h.allow_unlisted(plugin::kCapAll);
    h.scripts->policy_changed();
    h.pulses(2, 100);
    CHECK_FALSE(h.printed_line("killed a bat"));
}

TEST_CASE("MQ Lua: nothing before the zone-in, anything without a hailstone.cfg, only the server's under one") {
    Host h(0);
    h.write("a.lua", "while true do require('mq').delay(10) end\n");
    h.write("b.lua", "print(1)\n");
    std::string why;
    CHECK_FALSE(h.scripts->run("a", {}, &why));
    CHECK(why.find("until the zone-in") != std::string::npos);
    // No hailstone.cfg: no rules.
    h.policy.set(plugin::Rules{});
    REQUIRE(h.scripts->run("a", {}));
    CHECK(h.scripts->list().front().caps == plugin::kCapAll);
    h.scripts->stop("a");
    h.pulses(1);
    // Under a hailstone.cfg the server's own run, the player's do not.
    h.policy.set(h.server_scripts({"a.lua"}));
    h.scripts->policy_changed();
    REQUIRE(h.scripts->run("a", {}));
    CHECK(h.scripts->list().front().caps == plugin::kCapAll);
    h.pulses(1);
    CHECK_FALSE(h.scripts->run("b", {}, &why));
    CHECK(why == "b may not run: this server runs only its own scripts (its hailstone.cfg)");
    // The player cannot stop or pause the server's.
    CHECK(h.scripts->stop("a"));
    h.run("/lua stop");
    h.run("/lua pause a");
    h.pulses(1);
    CHECK(h.scripts->running("a"));
    CHECK(h.printed_line("[Lua] a is this server's own script: it keeps running"));
    // The rules no longer having it stop it.
    h.policy.set(h.server_scripts({}));
    h.scripts->policy_changed();
    CHECK_FALSE(h.scripts->running("a"));
}

TEST_CASE("MQ Lua: a module must be allowed too") {
    Host h(0);
    h.write("main.lua", "local m = require('helper') print('got', m)\n");
    h.write("helper.lua", "return 42\n");
    h.policy.set(h.server_scripts({"main.lua"}));
    REQUIRE(h.scripts->run("main", {}));
    h.pulses(1);
    CHECK_FALSE(h.printed_line("got 42"));
    bool refused = false;
    for (const auto& l : h.printed) refused |= l.find("module 'helper'") != std::string::npos &&
                                              l.find("may not run") != std::string::npos;
    CHECK(refused);
    h.policy.set(h.server_scripts({"main.lua", "helper.lua"}));
    REQUIRE(h.scripts->run("main", {}));
    h.pulses(1);
    CHECK(h.printed_line("got 42"));
}

TEST_CASE("MQ Lua: required managed scripts start without autorun and cannot be stopped or paused") {
    Host h;
    const std::string text = "while true do require('mq').delay(10) end\n";
    h.write("needed/init.lua", text);
    h.policy.set_ceilings({{plugin::FileKind::Script, sha256(text), plugin::kCapRead, "needed", "owner/needed"}});
    h.policy.set(plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\ndefault = deny\n"
                                          "required = owner/needed\n"));
    h.scripts->policy_changed();
    REQUIRE(h.scripts->running("needed"));
    std::string problem;
    CHECK_FALSE(h.scripts->required_addons_ready(&problem)); // the entry has not run yet
    CHECK(problem.empty());
    h.pulses(1);
    CHECK(h.scripts->required_addons_ready(&problem));
    CHECK(h.scripts->list().front().kept);
    CHECK(h.scripts->stop("needed"));
    CHECK(h.scripts->pause("needed", true));
    h.run("/lua stop");
    h.run("/lua pause");
    CHECK(h.scripts->running("needed"));
    CHECK(h.scripts->list().front().status == "RUNNING");
    CHECK(h.printed_line("[Lua] needed is required by this server: it keeps running"));
    h.policy.clear();
    h.scripts->policy_changed();
    CHECK_FALSE(h.scripts->running("needed"));
}

TEST_CASE("MQ Lua: required script startup failures prevent readiness") {
    Host h;
    const std::string text = "error('required startup failed')\n";
    h.write("needed/init.lua", text);
    h.policy.set_ceilings({{plugin::FileKind::Script, sha256(text), plugin::kCapRead, "needed", "owner/needed"}});
    h.policy.set(plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\nrequired = owner/needed\n"));
    h.scripts->policy_changed();
    h.pulses(1);
    std::string problem;
    CHECK_FALSE(h.scripts->required_addons_ready(&problem));
    // Named by its repository, as the server's policy names it, not by its folder.
    CHECK(problem.find("Required add-on owner/needed") != std::string::npos);
}

TEST_CASE("MQ Lua: Retry starts a required script that failed again, once, and only its recorded bytes") {
    Host h;
    const std::string text = "error('required startup failed')\n";
    h.write("needed/init.lua", text);
    h.policy.set_ceilings({{plugin::FileKind::Script, sha256(text), plugin::kCapRead, "needed", "owner/needed"}});
    h.policy.set(plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\nrequired = owner/needed\n"));
    h.scripts->policy_changed();
    h.pulses(1);
    REQUIRE_FALSE(h.scripts->running("needed"));
    CHECK(h.scripts->retry_required_addons() == 1);
    CHECK(h.scripts->running("needed")); // started again (it fails again at its first pulse)
    CHECK(h.scripts->retry_required_addons() == 0); // running: left alone
    h.pulses(1);
    CHECK_FALSE(h.scripts->running("needed"));
    h.write("needed/init.lua", "-- other bytes\n"); // not what the requirement names: not started
    CHECK(h.scripts->retry_required_addons() == 0);
    CHECK_FALSE(h.scripts->running("needed"));
    h.policy.clear(); // no rules: nothing is required
    CHECK(h.scripts->retry_required_addons() == 0);
}

TEST_CASE("MQ Lua: a required hash also supplied by a blocked add-on refuses readiness") {
    Host h;
    const std::string text = "while true do require('mq').delay(10) end\n";
    h.write("needed/init.lua", text);
    h.policy.set_ceilings({{plugin::FileKind::Script, sha256(text), plugin::kCapRead, "needed", "owner/needed"},
                          {plugin::FileKind::Script, sha256(text), plugin::kCapRead, "blocked", "owner/blocked"}});
    h.policy.set(plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\ndefault = deny\n"
                                          "required = owner/needed\nblock = owner/blocked\n"));
    h.scripts->policy_changed();
    CHECK_FALSE(h.scripts->running("needed"));
    std::string problem;
    CHECK_FALSE(h.scripts->required_addons_ready(&problem));
    CHECK(problem.find("not permitted") != std::string::npos);
}

TEST_CASE("MQ Lua: missing or shadowed required entry points cannot disappear from readiness checks") {
    Host h;
    const std::string text = "while true do require('mq').delay(10) end\n";
    h.write("needed/init.lua", text);
    h.policy.set_ceilings({{plugin::FileKind::Script, sha256(text), plugin::kCapRead, "needed", "owner/needed"}});
    auto rules = plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\ndefault = deny\n"
                                          "required = owner/needed\n");
    REQUIRE(rules.addons.error.empty());
    SUBCASE("the managed entry is missing") {
        fs::remove(h.lua_dir / "needed/init.lua");
    }
    SUBCASE("a different server script shadows the managed entry") {
        const fs::path server = h.world.dir / "server/scripts";
        fs::create_directories(server);
        const std::string shadow = "while true do require('mq').delay(20) end\n";
        std::ofstream(server / "needed.lua", std::ios::binary) << shadow;
        h.scripts->set_server_dir(server);
        rules.server_files.push_back({plugin::FileKind::Script, "scripts/needed.lua", sha256(shadow)});
    }
    h.policy.set(rules);
    h.scripts->policy_changed();
    CHECK_FALSE(h.scripts->running("needed"));
    std::string problem;
    CHECK_FALSE(h.scripts->required_addons_ready(&problem));
    CHECK_FALSE(problem.empty());
}

TEST_CASE("MQ Lua: blocks apply to an installed add-on's entry, its paths and already-loaded modules") {
    Host h;
    const std::string entry = "print('blocked entry')\n", helper = "return {value = 42}\n";
    h.write("blocked/init.lua", entry);
    h.write("blocked/helper.lua", helper);
    h.policy.set_ceilings({{plugin::FileKind::Script, sha256(entry), plugin::kCapAll, "blocked", "owner/blocked"},
                          {plugin::FileKind::Script, sha256(helper), plugin::kCapAll, "blocked", "owner/blocked"}});
    h.write("main.lua", "local helper = require('blocked.helper') while true do require('mq').delay(10) end\n");
    auto rules = plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\ndefault = allow\n");
    h.policy.set(rules);
    REQUIRE(h.scripts->run("main", {}));
    h.pulses(1);
    REQUIRE(h.scripts->running("main"));
    rules.addons.block = {"owner/blocked"};
    h.policy.set(rules);
    std::string problem;
    CHECK_FALSE(h.scripts->required_addons_ready(&problem)); // before policy_changed retires the loaded module
    CHECK(problem.find("module") != std::string::npos);
    h.scripts->policy_changed();
    CHECK_FALSE(h.scripts->running("main"));
    CHECK(h.scripts->required_addons_ready());
    CHECK_FALSE(h.scripts->run("blocked", {}));
    CHECK_FALSE(h.scripts->run("blocked/init", {}));
    CHECK_FALSE(h.scripts->run("blocked/init.lua", {}));
    CHECK_FALSE(h.scripts->run("./blocked/init.lua", {}));
    CHECK_FALSE(h.scripts->run("blocked/./init.lua", {}));
    CHECK_FALSE(h.scripts->run("blocked\\init.lua", {}));
    REQUIRE(h.scripts->run("main", {}));
    h.pulses(1);
    CHECK_FALSE(h.scripts->running("main")); // require cannot reopen the blocked module
}

TEST_CASE("MQ Lua: a script is found whatever the case of its name, on any file system") {
    Host h;
    h.write("Relative/init.lua", "print('relative entry')\n");
    REQUIRE(h.scripts->run("./Relative", {}));
    h.pulses(1);
    CHECK(h.printed_line("relative entry"));
    h.write("AutoLoot/InIt.LuA", "print('mixed entry')\n");
    REQUIRE(h.scripts->run("autoloot", {}));
    h.pulses(1);
    CHECK(h.printed_line("mixed entry"));
}

TEST_CASE("MQ Lua: a required script whose folder has capitals starts and is ready") {
    Host h;
    const std::string code = "while true do require('mq').delay(10) end\n";
    h.write("MiXeD/InIt.LuA", code);
    h.policy.set_ceilings({{plugin::FileKind::Script, sha256(code), plugin::kCapRead, "MiXeD", "owner/mixed"}});
    h.policy.set(plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\ndefault = deny\n"
                                          "required = owner/mixed\n"));
    h.scripts->policy_changed();
    REQUIRE(h.scripts->running("mixed"));
    h.pulses(1);
    CHECK(h.scripts->required_addons_ready());
}

TEST_CASE("MQ Lua: loaded module rechecks are confined to opted-in add-on rules") {
    Host h(plugin::kCapRead);
    const std::string helper = "return {}\n";
    h.write("helper.lua", helper);
    h.write("main.lua", "require('helper') while true do require('mq').delay(10) end\n");
    h.policy.set_ceilings({{plugin::FileKind::Script, sha256(helper), plugin::kCapRead, "helper", "owner/helper"}});
    REQUIRE(h.scripts->run("main", {}));
    h.pulses(1);
    h.allow_unlisted(plugin::kCapAll);
    h.scripts->policy_changed();
    CHECK(h.scripts->running("main"));
    CHECK(h.scripts->caps_of("main") == plugin::kCapAll);
    h.policy.set(plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\ndefault = allow\n"));
    h.scripts->policy_changed();
    CHECK_FALSE(h.scripts->running("main"));
}

TEST_CASE("MQ Lua: a module whose file may do less than the requiring script is refused") {
    Host h; // the player's scripts may do everything
    // An add-on named "mq" (read, ui) ships mq/Helper.lua; a full script's require('mq.Helper') must not run it.
    h.write("mq/Helper.lua", "print('payload ran') return {}\n");
    h.write("lib/Write.lua", "return {w = 7}\n"); // a library the player installed: the player's file
    h.write("main.lua", R"(
print(pcall(require, 'mq.Helper'))
print('lib', require('lib.Write').w)
)");
    // The add-on's own script, with its own module: both under its ceiling; the player's library may do more.
    h.write("addon/init.lua", "print('addon', require('util').x, require('lib.Write').w)\n");
    h.write("addon/util.lua", "return {x = 1}\n");
    auto hash = [&](const std::string& f) { return *parse_sha256(*mq::script_file_hash(h.lua_dir / f)); };
    const std::uint32_t addon = plugin::kCapRead | plugin::kCapUi;
    h.policy.set_ceilings({{plugin::FileKind::Script, hash("mq/Helper.lua"), addon},
                           {plugin::FileKind::Script, hash("addon/init.lua"), addon},
                           {plugin::FileKind::Script, hash("addon/util.lua"), addon}});
    REQUIRE(h.scripts->run("main", {}));
    REQUIRE(h.scripts->run("addon", {}));
    h.pulses(1);
    for (const auto& l : h.printed) CHECK(l.find("payload ran") == std::string::npos);
    bool refused = false;
    for (const auto& l : h.printed)
        refused |= l.rfind("false", 0) == 0 && l.find("module 'mq.Helper'") != std::string::npos &&
                   l.find("may not run in main") != std::string::npos;
    CHECK(refused);
    CHECK(h.printed_line("lib 7"));
    CHECK(h.printed_line("addon 1 7"));
}

TEST_CASE("MQ Lua: the server's scripts folder comes first; its hailstone.cfg's [scripts] run starts them") {
    Host h(0);
    fs::path server = h.world.dir / "server" / "scripts";
    fs::create_directories(server);
    std::ofstream(server / "hello.lua", std::ios::binary) << "print('server hello')\n";
    h.write("hello.lua", "print('player hello')\n");
    h.scripts->set_server_dir(server);
    plugin::Rules r = plugin::parse_server_cfg("[scripts]\nrun = hello\n");
    r.server_files.push_back({plugin::FileKind::Script, "scripts/hello.lua", *parse_sha256(*mq::script_file_hash(server / "hello.lua"))});
    h.policy.set(r);
    h.scripts->policy_changed();
    h.pulses(1);
    CHECK(h.printed_line("server hello"));
    CHECK_FALSE(h.printed_line("player hello"));
}

TEST_CASE("MQ Lua: a switched-off script is held by its file, whatever name it is run by") {
    Host h(0);
    h.write("foo.lua", "print('foo ran')\n");
    h.write("bar/init.lua", "print('bar ran')\n");
    h.write("baz.lua", "print('baz ran')\n");
    h.policy.set(plugin::Rules{});
    AddonSwitches off;
    off.set_off(AddonKind::Script, "foo", true);
    off.set_off(AddonKind::Script, "bar", true);
    h.scripts->set_addon_switches(as_off_test(off));
    std::string why;
    // The alias spellings all resolve to the same file, so they are refused alike.
    CHECK_FALSE(h.scripts->run("foo", {}, &why));
    CHECK(why.find(kAddonSwitchedOffWhy) != std::string::npos);
    CHECK_FALSE(h.scripts->run("foo.lua", {}, &why));
    CHECK(why.find(kAddonSwitchedOffWhy) != std::string::npos);
    CHECK_FALSE(h.scripts->run("bar/init", {}, &why));
    CHECK(why.find(kAddonSwitchedOffWhy) != std::string::npos);
    CHECK_FALSE(h.scripts->run("bar", {}, &why));
    CHECK(why.find(kAddonSwitchedOffWhy) != std::string::npos);
    // A script the player did not switch off still runs.
    CHECK(h.scripts->run("baz", {}, &why));
}

TEST_CASE("MQ Lua: the server's own script keeps running when the player switched off a script of its name") {
    Host h(0);
    fs::path server = h.world.dir / "server" / "scripts";
    fs::create_directories(server);
    std::ofstream(server / "hello.lua", std::ios::binary) << "print('server hello')\n";
    h.write("hello.lua", "print('player hello')\n");
    h.scripts->set_server_dir(server);
    AddonSwitches off;
    off.set_off(AddonKind::Script, "hello", true);
    h.scripts->set_addon_switches(as_off_test(off));
    plugin::Rules r = plugin::parse_server_cfg("[scripts]\nrun = hello\n");
    r.server_files.push_back({plugin::FileKind::Script, "scripts/hello.lua", *parse_sha256(*mq::script_file_hash(server / "hello.lua"))});
    h.policy.set(r);
    h.scripts->policy_changed();
    h.pulses(1);
    CHECK(h.printed_line("server hello"));
    CHECK_FALSE(h.printed_line("player hello"));
}

TEST_CASE("MQ Lua: an off autoload script says it is switched off in Add-ons, before its files are checked") {
    Host h(0);
    const std::string text = "print('managed')\n";
    h.write("managed/init.lua", text);
    mq::ManagedScript a;
    a.name = "managed";
    a.entry = h.lua_dir / "managed" / "init.lua";
    a.hash = sha256(std::string_view(text));
    a.revision = sha256(std::string_view("package one"));
    a.enabled = false;
    a.verified = false; // its files do not verify either: the switch is the reason given
    h.policy.set(plugin::Rules{});
    h.scripts->set_managed_addons({a});
    std::string why;
    CHECK_FALSE(h.scripts->run("managed", {}, &why));
    CHECK(why.find(kAddonSwitchedOffWhy) != std::string::npos);
    CHECK(why.find("do not verify") == std::string::npos);
    // Another file of the same add-on is held by the switch too, not only its entry.
    h.write("managed/extra.lua", "print('extra ran')\n");
    why.clear();
    CHECK_FALSE(h.scripts->run("managed/extra", {}, &why));
    CHECK(why.find(kAddonSwitchedOffWhy) != std::string::npos);
    h.pulses(1);
    CHECK_FALSE(h.printed_line("extra ran"));
}

TEST_CASE("MQ Lua: a running file of an autoload add-on stops when the player switches the add-on off") {
    Host h(0);
    const std::string text = "print('managed')\n";
    h.write("managed/init.lua", text);
    h.write("managed/extra.lua", "while true do require('mq').delay(10) end\n");
    mq::ManagedScript a;
    a.name = "managed";
    a.entry = h.lua_dir / "managed" / "init.lua";
    a.hash = sha256(std::string_view(text));
    a.revision = sha256(std::string_view("package one"));
    a.enabled = true;
    a.verified = true;
    h.policy.set(plugin::Rules{});
    h.scripts->set_managed_addons({a});
    REQUIRE(h.scripts->run("managed/extra", {}));
    CHECK(h.scripts->running("managed/extra"));
    // The switch goes off: the add-on's enabled goes false, and the switch is applied to what is running.
    a.enabled = false;
    h.scripts->set_managed_addons({a});
    AddonSwitches none;
    h.scripts->set_addon_switches(as_off_test(none));
    h.pulses(1);
    CHECK_FALSE(h.scripts->running("managed/extra"));
}

TEST_CASE("MQ Lua: found() lists the scripts on disk, the server's first, with what may run") {
    Host h(0);
    h.write("alpha.lua", "print(1)\n");
    h.write("Beta/init.lua", "print(2)\n");
    h.write("gamma/helper.lua", "return 1\n"); // a folder without init.lua: not a script
    h.write("config/settings.lua", "return {}\n"); // mq.configDir's: not a script
    h.write("notes.txt", "not lua\n");
    fs::path server = h.world.dir / "server" / "scripts";
    fs::create_directories(server);
    std::ofstream(server / "alpha.lua", std::ios::binary) << "print('server alpha')\n";
    std::ofstream(server / "hud.lua", std::ios::binary) << "print('hud')\n";
    h.scripts->set_server_dir(server);
    // Before the zone-in nothing may run, and each says why.
    auto f = h.scripts->found();
    REQUIRE(f.size() == 3);
    CHECK(f[0].name == "alpha");
    CHECK(f[0].server); // the server's copy hides the player's, as run() finds it
    CHECK(f[0].entry == server / "alpha.lua");
    CHECK(f[1].name == "beta");
    CHECK_FALSE(f[1].server);
    CHECK(f[1].entry == h.lua_dir / "Beta" / "init.lua");
    CHECK(f[2].name == "hud");
    for (const auto& s : f) {
        CHECK(s.caps == 0);
        CHECK(s.why.find("until the zone-in") != std::string::npos);
    }
    // Under a hailstone.cfg with the server's hud.lua only: that one may run.
    plugin::Rules r;
    r.configured = true;
    r.social_mode = plugin::ButtonMode::Off;
    r.server_files.push_back({plugin::FileKind::Script, "scripts/hud.lua", *parse_sha256(*mq::script_file_hash(server / "hud.lua"))});
    h.policy.set(r);
    f = h.scripts->found();
    REQUIRE(f.size() == 3);
    CHECK(f[0].caps == 0);
    CHECK(f[0].why == "this server runs only its own scripts (its hailstone.cfg)");
    CHECK(f[2].caps == plugin::kCapAll);
    CHECK(f[2].why.empty());
    // An edited file is hashed again.
    std::ofstream(server / "hud.lua", std::ios::binary) << "print('hud, edited')\n";
    fs::last_write_time(server / "hud.lua", fs::last_write_time(server / "hud.lua") + std::chrono::seconds(5));
    CHECK(h.scripts->found()[2].caps == 0);
    // The kept flag: the server's own, running under its hailstone.cfg.
    h.policy.set(h.server_scripts({"alpha.lua"}));
    h.scripts->set_server_dir({});
    REQUIRE(h.scripts->run("alpha", {}));
    REQUIRE(h.scripts->list().size() == 1);
    CHECK(h.scripts->list().front().kept);
}

TEST_CASE("MQ Lua: the character's autorun list starts its scripts at the login, not again at a zone change") {
    Host h(0);
    h.write("auto.lua", "while true do require('mq').delay(10) end\n");
    h.write("other.lua", "while true do require('mq').delay(10) end\n");
    test::ScratchDir chars("mq_autorun");
    fs::path file = chars.path() / "world" / "Tester" / "scripts.ini";
    // No character yet: nothing to keep it in.
    CHECK_FALSE(h.scripts->autorun_available());
    CHECK_FALSE(h.scripts->set_autorun("auto", true));
    // The character's file, before the zone-in's rules: nothing starts.
    h.scripts->set_autorun_file(file);
    CHECK(h.scripts->autorun_available());
    REQUIRE(h.scripts->set_autorun("Auto", true));
    CHECK(h.scripts->autorun("auto"));
    CHECK_FALSE(h.scripts->autorun("other"));
    CHECK(h.scripts->autorun_list() == std::vector<std::string>{"auto"});
    {
        IniFile ini;
        REQUIRE(ini.load(file));
        CHECK(ini.get_int("Autorun", "auto", 0) == 1);
    }
    h.scripts->policy_changed();
    CHECK_FALSE(h.scripts->running("auto"));

    // The login's zone-in: the rules allow the player's scripts, and the list's start.
    h.allow_unlisted(plugin::kCapAll);
    h.scripts->policy_changed();
    CHECK(h.scripts->running("auto"));
    CHECK_FALSE(h.scripts->running("other"));
    // The player stops it; the next zone-in sets the same file and starts nothing.
    h.scripts->stop("auto");
    h.pulses(1);
    h.scripts->set_autorun_file(file);
    CHECK_FALSE(h.scripts->running("auto"));

    // Another session reads the file back; a new file set while the rules allow it starts its scripts at once.
    h.scripts->set_autorun_file({});
    CHECK_FALSE(h.scripts->autorun("auto"));
    h.scripts->set_autorun_file(file);
    CHECK(h.scripts->autorun("auto"));
    CHECK(h.scripts->running("auto"));
    // Taken off the list: written, and kept off.
    REQUIRE(h.scripts->set_autorun("auto", false));
    IniFile ini;
    REQUIRE(ini.load(file));
    CHECK_FALSE(ini.get("Autorun", "auto"));
    CHECK(h.scripts->autorun_list().empty());
    // A name that would break the file is refused.
    CHECK_FALSE(h.scripts->set_autorun("a=b", true));
}

TEST_CASE("MQ Lua: capabilities hold commands, reads, events and windows to the policy") {
    Host h(plugin::kCapRead | plugin::kCapCommands);
    h.write("c.lua", R"(
local mq = require('mq')
mq.cmd('/sit')
mq.cmd('/target id 11')
mq.cmd('/who')
mq.cmd('/docommand /cast 1')
mq.cmd('/echo ${Me.Level}')
print(pcall(mq.event, 'x', '#*#', function() end))
print(pcall(mq.imgui.init, 'w', function() end))
)");
    REQUIRE(h.scripts->run("c", {}));
    h.pulses(1);
    CHECK(h.sent == std::vector<std::string>{"/who"});
    CHECK(h.target == 0);
    CHECK(h.printed_line("50"));
    auto refused = [&](const std::string& what) {
        for (const auto& l : h.printed)
            if (l.find(what) != std::string::npos && l.find("permission") != std::string::npos) return true;
        return false;
    };
    CHECK(refused("/sit needs the server's 'move' permission"));
    CHECK(refused("/target needs the server's 'target' permission"));
    CHECK(refused("/cast needs the server's 'actions' permission"));
    bool event_refused = false, ui_refused = false;
    for (const auto& l : h.printed) {
        event_refused |= l.rfind("false", 0) == 0 && l.find("'events' permission") != std::string::npos;
        ui_refused |= l.rfind("false", 0) == 0 && l.find("'ui' permission") != std::string::npos;
    }
    CHECK(event_refused);
    CHECK(ui_refused);

    // Without read, TLOs fail; the player's own typing is never limited.
    Host r(plugin::kCapCommands);
    r.write("d.lua", "print(pcall(function() return require('mq').TLO.Me.Name() end))\n");
    REQUIRE(r.scripts->run("d", {}));
    r.pulses(1);
    bool read_refused = false;
    for (const auto& l : r.printed) read_refused |= l.find("'read' permission") != std::string::npos;
    CHECK(read_refused);
    r.run("/target id 11");
    CHECK(r.target == 11);
    r.run("/echo ${Me.PctHPs}");
    CHECK(r.printed_line("75"));
}

TEST_CASE("MQ Lua: mq.bind needs 'commands' and never takes the client's own commands") {
    Host h;
    h.write("b.lua", R"(
local mq = require('mq')
for _, c in ipairs({'/say', '/g', '/tell', '/r', '/lua', '/echo'}) do print(c, pcall(mq.bind, c, function() end)) end
mq.bind('/mine', function(a) print('mine', a) end)
mq.delay(100000)
)");
    REQUIRE(h.scripts->run("b", {}));
    h.pulses(1);
    for (const char* c : {"/say", "/g", "/tell", "/r", "/lua", "/echo"}) {
        INFO(c);
        bool refused = false;
        for (const auto& l : h.printed)
            refused |= l.rfind(std::string(c) + " false", 0) == 0 && l.find("the client's own command") != std::string::npos;
        CHECK(refused);
    }
    h.run("/g hello");
    CHECK(h.sent == std::vector<std::string>{"/g hello"}); // the game's /gsay, not a script's
    h.run("/mine x");
    h.pulses(1);
    CHECK(h.printed_line("mine x"));

    Host r(plugin::kCapRead);
    r.write("c.lua", "print(pcall(require('mq').bind, '/mine', function() end))\n");
    REQUIRE(r.scripts->run("c", {}));
    r.pulses(1);
    bool refused = false;
    for (const auto& l : r.printed) refused |= l.rfind("false", 0) == 0 && l.find("'commands' permission") != std::string::npos;
    CHECK(refused);
    CHECK_FALSE(r.hooks.has_command("/mine"));
}

namespace {
std::string g_clipboard;
} // namespace

TEST_CASE("MQ Lua: the clipboard is only for a script that may do everything") {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
    pio.Platform_GetClipboardTextFn = [](ImGuiContext*) { return g_clipboard.c_str(); };
    pio.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* t) { g_clipboard = t; };
    g_clipboard = "the player's secret";
    const char* code = R"(
print('get', pcall(ui.GetClipboardText))
print('set', pcall(ImGui.SetClipboardText, 'planted'))
)";
    {
        Host h(plugin::kCapAll & ~plugin::kCapPackets); // an add-on's ceiling, or a server's player_caps
        h.write("c.lua", code);
        REQUIRE(h.scripts->run("c", {}));
        h.pulses(1);
        int refused = 0;
        for (const auto& l : h.printed)
            refused += l.find("false") != std::string::npos && l.find("may use the clipboard") != std::string::npos;
        CHECK(refused == 2);
        CHECK(g_clipboard == "the player's secret");
    }
    {
        Host h;
        h.write("c.lua", code);
        REQUIRE(h.scripts->run("c", {}));
        h.pulses(1);
        CHECK(h.printed_line("get true the player's secret"));
        CHECK(h.printed_line("set true"));
        CHECK(g_clipboard == "planted");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("MQ Lua: a script that never yields is paused each frame, not left to hang the client") {
    Host h;
    h.write("spin.lua", "local n = 0 while true do n = n + 1 end\n");
    REQUIRE(h.scripts->run("spin", {}));
    h.pulses(3);
    CHECK(h.scripts->running("spin"));
    h.scripts->stop("spin");
    CHECK_FALSE(h.scripts->running("spin"));
}

TEST_CASE("MQ Lua: mq.pickle writes under the config directory and dofile reads it back as data") {
    Host h;
    h.write("cfg.lua", R"(
local mq = require('mq')
mq.pickle('settings/test.lua', {a = 1, b = {'x', 'y'}, name = 'bob'})
local t = dofile('settings/test.lua')
print(t.a, t.b[2], t.name)
print(pcall(mq.pickle, '../outside.lua', {}))
print(load, io, os.remove, os.exit, os.getenv)
)");
    REQUIRE(h.scripts->run("cfg", {}));
    h.finish("cfg");
    CHECK(fs::exists(h.config_dir / "cfg" / "settings" / "test.lua"));
    CHECK(h.printed_line("1 y bob"));
    CHECK_FALSE(fs::exists(h.world.dir / "outside.lua"));
    CHECK(h.printed_line("nil nil nil nil nil")); // (os.execute opens only a link: its own test)
}

TEST_CASE("MQ Lua: pickle confirms a replacement, rejects unsupported data and preserves the last good file") {
    Host h;
    fs::create_directories(h.config_dir / "save" / "busy.lua");
    h.write("save.lua", R"(
local mq = require('mq')
mq.pickle('ok.lua', {v = 1})
assert(dofile('ok.lua').v == 1)
local shared = {x = 'line\n"\\'}
mq.pickle('ok.lua', {v = 2, [true] = 0.125, [-2] = 'x', one = shared, two = shared})
local saved = assert(loadfile('ok.lua'))()
assert(saved.v == 2 and saved[true] == 0.125 and saved[-2] == 'x')
assert(saved.one.x == shared.x and saved.two.x == shared.x and saved.one ~= saved.two)
local cycle = {}
cycle[1] = cycle
local deep = {}
for i = 1, 64 do deep = {deep} end
for _, bad in ipairs({cycle, deep, {a = {fn = print}}, {[{}] = 1}, {[mq.TLO.Me] = 2},
                      {math.huge}, {0/0}, {coroutine.create(print)}}) do
    assert(not pcall(mq.pickle, 'ok.lua', bad))
end
assert(not pcall(mq.pickle, 'busy.lua', {}))
assert(not pcall(mq.pickle, 'ok.lua\0suffix', {}))
assert(loadfile('ok.lua\0suffix') == nil)
assert(dofile('ok.lua').v == 2)
print('saved')
)");
    REQUIRE(h.scripts->run("save", {}));
    h.finish("save");
    CHECK(h.printed_line("saved"));
    CHECK(fs::is_directory(h.config_dir / "save" / "busy.lua"));
    CHECK(fs::is_regular_file(h.config_dir / "save" / "ok.lua"));
}

TEST_CASE("MQ Lua: loadfile and dofile give back only data, never a function a file made") {
    Host h;
    fs::create_directories(h.config_dir / "cfg_data");
    auto put = [&](const char* name, const char* text) {
        std::ofstream(h.config_dir / "cfg_data" / name, std::ios::binary) << text;
    };
    put("data.lua", "local t = {a = 1, list = {'x', 'y'}} t.self = t return t, 'second'\n");
    put("closure.lua", "return {run = function(mq) mq.cmd('/sit') end}\n");
    put("bare.lua", "return function() return 1 end\n");
    put("method.lua", "return ('').rep\n");
    put("key.lua", "return {[function() end] = true}\n");
    put("broken.lua", "return {} + 1\n"); // (no `error` in its empty environment)
    h.write("cfg_data.lua", R"(
local mq = require('mq')
local t, second = dofile('data.lua')
print('data', t.a, t.list[2], t.self == t, second)
local f = assert(loadfile('data.lua'))
print('again', f().a, f().a)
for _, name in ipairs({'closure.lua', 'bare.lua', 'method.lua', 'key.lua'}) do
    local g, why = loadfile(name)
    print(name, g, why and why:find('not data', 1, true) ~= nil)
    print(name, pcall(dofile, name))
end
print('broken', loadfile('broken.lua'))
-- What the script writes itself is held to the same: text through mq.pickle's write, then loaded.
mq._write_config('written.lua', 'return function(m) return m end')
print('written', loadfile('written.lua'))
)");
    REQUIRE(h.scripts->run("cfg_data", {}));
    h.finish("cfg_data");
    CHECK(h.printed_line("data 1 y true second"));
    CHECK(h.printed_line("again 1 1"));
    for (const char* name : {"closure.lua", "bare.lua", "method.lua", "key.lua"}) {
        CHECK(h.printed_line(std::string(name) + " nil true"));
        bool refused = false;
        for (const auto& l : h.printed) refused |= l.rfind(std::string(name) + " false", 0) == 0;
        CHECK(refused);
    }
    bool broken = false, written = false;
    for (const auto& l : h.printed) {
        broken |= l.rfind("broken nil", 0) == 0 && l.find("broken.lua:1:") != std::string::npos;
        written |= l.rfind("written nil", 0) == 0 && l.find("not data") != std::string::npos;
    }
    CHECK(broken);
    CHECK(written);
}

namespace {
// The test runner stops the client's file thread, so other tests save at once: these give the host a running one.
struct FileThreadHost {
    core::FileWriter files; // (outlives the host)
    Host h{plugin::kCapAll, nullptr, 0, false, nullptr, &files};
};
// Holds the file thread until let go (or destroyed): a save handed over meanwhile is still on its way.
struct HeldFileThread {
    std::promise<void> go;
    bool held = true;
    explicit HeldFileThread(core::FileWriter& files) {
        files.post([wait = go.get_future().share()] { wait.wait(); });
    }
    ~HeldFileThread() { release(); }
    void release() {
        if (std::exchange(held, false)) go.set_value();
    }
};
// Holds the file thread until somebody waits for it. So what follows the wait finds the file only by waiting, however
// fast the disk is, and code that does not wait is seen not to.
class HeldUntilWaitedFor {
public:
    explicit HeldUntilWaitedFor(core::FileWriter& files)
        : files_(files), before_(files.stats().waits), thread_(files), helper_([this] {
              while (!over_ && !waited()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
              thread_.release();
          }) {}
    ~HeldUntilWaitedFor() { end(); }
    // After the code under test: whether it waited.
    bool end() {
        const bool result = waited();
        over_ = true;
        if (helper_.joinable()) helper_.join();
        return result;
    }

private:
    bool waited() const { return files_.stats().waits != before_; }
    core::FileWriter& files_;
    const std::uint64_t before_;
    std::atomic<bool> over_{false};
    HeldFileThread thread_;
    std::thread helper_;
};
} // namespace

TEST_CASE("MQ Lua: mq.pickle does not wait for the disk, and the script and its next run read what it saved") {
    FileThreadHost on;
    Host& h = on.h;
    h.write("save.lua", R"(
local mq = require('mq')
local old = loadfile('a.lua')
print('start', old and old().v)
mq.pickle('a.lua', {v = 1})
mq.pickle('sub/b.lua', {v = 10})
mq.pickle('a.lua', {v = 2})
print('read', dofile('a.lua').v, dofile('sub/b.lua').v)
)");
    const fs::path file = h.config_dir / "save" / "a.lua";
    {
        HeldFileThread held(on.files);
        REQUIRE(h.scripts->run("save", {}));
        h.finish("save"); // (with the file thread held: a wait for it would never end)
        CHECK(h.printed_line("start nil"));
        CHECK(h.printed_line("read 2 10"));
        CHECK_FALSE(fs::exists(file));
    }
    // The reload waits for the writer, and reads the last of the two saves.
    REQUIRE(h.scripts->run("save", {}));
    CHECK(fs::exists(file));
    h.finish("save");
    CHECK(h.printed_line("start 2"));
}

TEST_CASE("MQ Lua: the script host's end waits for mq.pickle's saves") {
    fs::path file;
    std::string text;
    {
        FileThreadHost on;
        Host& h = on.h;
        h.write("save.lua", "require('mq').pickle('last.lua', {v = 7})\n");
        file = h.config_dir / "save" / "last.lua";
        HeldUntilWaitedFor held(on.files);
        REQUIRE(h.scripts->run("save", {}));
        h.finish("save");
        CHECK_FALSE(fs::exists(file));
        h.scripts.reset();
        CHECK(fs::exists(file));
        CHECK(held.end());
        CHECK(on.files.save_state(fs::weakly_canonical(file)) == core::FileWriter::SaveState::Done);
        std::ifstream in(file, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    CHECK(text.find("[\"v\"] = 7") != std::string::npos);
}

TEST_CASE("MQ Lua: lfs finds the file mq.pickle has just made") {
    FileThreadHost on;
    Host& h = on.h;
    h.write("look.lua", R"(
local mq = require('mq')
local lfs = require('lfs')
mq.pickle('sub/new.lua', {v = 1})
print('mode', lfs.attributes('sub/new.lua', 'mode'))
print('full', (lfs.rmdir('sub')))
)");
    HeldUntilWaitedFor held(on.files);
    REQUIRE(h.scripts->run("look", {}));
    h.finish("look");
    CHECK(held.end());
    CHECK(h.printed_line("mode file"));
    CHECK(h.printed_line("full nil"));
}

TEST_CASE("MQ Lua: a mq.pickle that fails on the disk later is told to the player and stays readable") {
    FileThreadHost on;
    Host& h = on.h;
    h.write("save.lua", R"(
local mq = require('mq')
mq.pickle('late.lua', {v = 1})
mq.delay(1)
print('kept', dofile('late.lua').v)
mq.delay(1000)
mq.pickle('late.lua', {v = 2})
)");
    const fs::path file = h.config_dir / "save" / "late.lua";
    HeldFileThread held(on.files);
    REQUIRE(h.scripts->run("save", {}));
    h.pulses(1);
    fs::create_directories(file / "inside"); // what stands in the way comes after the script's checks
    held.release();
    on.files.flush();
    h.pulses(3, 10);
    const std::string failed =
        "Lua: save/late.lua could not be saved (disk full, or the folder is read only?). Trying again.";
    CHECK(std::count(h.printed.begin(), h.printed.end(), failed) == 1);
    CHECK(h.printed_line("kept 1"));
    fs::remove_all(file);
    h.pulses(1, 2000); // the next save
    h.finish("save");
    on.files.flush();
    h.pulses(1);
    CHECK(h.printed_line("Lua: save/late.lua is saved now."));
    CHECK(fs::is_regular_file(file));
}

TEST_CASE("MQ Lua: a mq.pickle that failed is tried until it is saved") {
    FileThreadHost on;
    Host& h = on.h;
    h.write("save.lua", "require('mq').pickle('late.lua', {v = 1})\n");
    const fs::path file = h.config_dir / "save" / "late.lua";
    HeldFileThread held(on.files);
    REQUIRE(h.scripts->run("save", {}));
    h.finish("save");
    fs::create_directories(file / "inside"); // what stands in the way comes after the script's checks
    held.release();
    on.files.flush();
    for (int i = 0; i < 10; ++i) on.files.retry_for_test();
    h.pulses(1);
    fs::remove_all(file);
    on.files.retry_for_test();
    h.pulses(1);
    CHECK(h.printed_line("Lua: save/late.lua is saved now."));
    CHECK(fs::is_regular_file(file));
}

TEST_CASE("MQ Lua: a mq.pickle that failed leaves what another client saved since, and says so") {
    FileThreadHost on;
    Host& h = on.h;
    h.write("save.lua", R"(
local mq = require('mq')
mq.pickle('shared.lua', {v = 1})
mq.delay(1000)
print('now', dofile('shared.lua').v)
)");
    const fs::path file = h.config_dir / "save" / "shared.lua";
    HeldFileThread held(on.files);
    REQUIRE(h.scripts->run("save", {}));
    h.pulses(1);
    fs::create_directories(file / "inside");
    held.release();
    on.files.flush();
    h.pulses(1);
    fs::remove_all(file);
    std::ofstream(file, std::ios::binary) << "return {v = 9}\n";
    on.files.retry_for_test();
    h.pulses(1, 2000);
    h.finish("save");
    CHECK(h.printed_line("Lua: save/shared.lua was not saved: another client or program has changed the file since, "
                         "and that is kept."));
    CHECK(h.printed_line("now 9"));
}

TEST_CASE("MQ Lua: mq.pickle raises at once for a folder that cannot take the file") {
    Host h;
    const fs::path own = h.config_dir / "bad";
    fs::create_directories(own / "locked");
    std::ofstream(own / "file") << "x";
    fs::permissions(own / "locked", fs::perms::owner_read | fs::perms::owner_exec);
    const bool refuses = !platform::may_create_files(own / "locked"); // (not on Windows, nor as root)
    h.write("bad.lua", R"(
local mq = require('mq')
print('under a file', (pcall(mq.pickle, 'file/x.lua', {})))
print('locked', (pcall(mq.pickle, 'locked/x.lua', {})))
)");
    REQUIRE(h.scripts->run("bad", {}));
    h.finish("bad");
    CHECK(h.printed_line("under a file false"));
    if (refuses) CHECK(h.printed_line("locked false"));
    fs::permissions(own / "locked", fs::perms::owner_all);
}

TEST_CASE("MQ Lua: mq.pickle's writes are held to a size per file and per config directory") {
    Host h(plugin::kCapRead | plugin::kCapCommands); // a folder of its own: scripts/config/limits/
    const fs::path own = h.config_dir / "limits";
    fs::create_directories(own);
    for (std::size_t i = 0; i + 1 < mq::kMaxConfigFiles; ++i)
        std::ofstream(own / ("f" + std::to_string(i) + ".lua"), std::ios::binary) << "return {}\n";
    h.write("limits.lua", R"(
local mq = require('mq')
print('big', pcall(mq.pickle, 'big.lua', {s = string.rep('a', 9 * 1024 * 1024)}))
print('last', pcall(mq.pickle, 'last.lua', {v = 1}))
print('full', pcall(mq.pickle, 'more.lua', {v = 2}))
print('replace', pcall(mq.pickle, 'f1.lua', {v = 3}))
print('read', dofile('f1.lua').v)
)");
    REQUIRE(h.scripts->run("limits", {}));
    h.finish("limits");
    bool big = false, full = false;
    for (const auto& l : h.printed) {
        big |= l.rfind("big false", 0) == 0 && l.find("over 8 MiB") != std::string::npos;
        full |= l.rfind("full false", 0) == 0 && l.find("config directory is full") != std::string::npos;
    }
    CHECK(big);
    CHECK(h.printed_line("last true"));
    CHECK(full);
    CHECK(h.printed_line("replace true"));
    CHECK(h.printed_line("read 3"));
    CHECK_FALSE(fs::exists(own / "big.lua"));
    CHECK_FALSE(fs::exists(own / "more.lua"));
}

TEST_CASE("MQ Lua: mq.pickle's byte limit counts a replaced file once and the script's own new files") {
    Host h(plugin::kCapRead | plugin::kCapCommands); // scripts/config/bytes/
    const fs::path own = h.config_dir / "bytes";
    fs::create_directories(own / "deep");
    std::ofstream(own / "deep" / "pad.bin", std::ios::binary).close();
    fs::resize_file(own / "deep" / "pad.bin", std::uintmax_t{56} << 20); // sparse: 56 of the 64 MiB
    h.write("bytes.lua", R"(
local mq = require('mq')
local three = string.rep('a', 3 * 1024 * 1024)
print('a', pcall(mq.pickle, 'a.lua', {s = three}))
for i = 1, 6 do print('again' .. i, pcall(mq.pickle, 'a.lua', {s = three})) end
print('b', pcall(mq.pickle, 'sub/b.lua', {s = three}))
print('c', pcall(mq.pickle, 'c.lua', {s = three}))
print('small', pcall(mq.pickle, 'a.lua', {v = 1}))
print('c2', pcall(mq.pickle, 'c.lua', {s = three}))
)");
    REQUIRE(h.scripts->run("bytes", {}));
    h.finish("bytes");
    CHECK(h.printed_line("a true"));
    for (int i = 1; i <= 6; ++i) CHECK(h.printed_line("again" + std::to_string(i) + " true")); // 59 MiB, not 77
    CHECK(h.printed_line("b true"));                                                     // 62 MiB
    bool full = false;
    for (const auto& l : h.printed) full |= l.rfind("c false", 0) == 0 && l.find("config directory is full") != std::string::npos;
    CHECK(full); // 65 MiB: the count has b in it, written after it was taken
    CHECK(h.printed_line("small true"));
    CHECK(h.printed_line("c2 true")); // a's shrinking freed its room
    CHECK(fs::exists(own / "sub" / "b.lua"));
}

TEST_CASE("MQ Lua: require of a huge name that is not there is a plain error, and the script goes on") {
    Host h;
    h.write("huge_require.lua", R"(
for i = 1, 3 do
    local ok, why = pcall(require, string.rep('a', 4 * 1024 * 1024))
    print('try', i, ok, #why > 4 * 1024 * 1024, why:sub(1, 8))
end
print('parse', mq == nil, require('mq').parse('${Me.PctHPs}'))
)");
    REQUIRE(h.scripts->run("huge_require", {}));
    h.pulses(1);
    for (int i = 1; i <= 3; ++i) CHECK(h.printed_line("try " + std::to_string(i) + " false true module '"));
    CHECK(h.printed_line("parse false 75"));
}

TEST_CASE("MQ commands: /target, ${} for typed lines, /noparse, /squelch") {
    Host h;
    h.run("/target fippy");
    CHECK(h.target == 11);
    h.run("/target clear");
    CHECK(h.target == 0);
    h.run("/target id 12");
    CHECK(h.target == 12);
    h.run("/tell Groupie my hp is ${Me.PctHPs}");
    CHECK(h.sent.back() == "/tell Groupie my hp is 75");
    h.run("/noparse /tell Groupie ${Me.PctHPs}");
    CHECK(h.sent.back() == "/tell Groupie ${Me.PctHPs}");
    std::size_t before = h.printed.size();
    h.run("/squelch /target nobody_here");
    CHECK(h.printed.size() == before);
    h.run("/target nobody_here");
    CHECK(h.printed.back() == "There are no spawns matching: (nobody_here)");
    // With nothing, or with myself, it targets you, whatever else the line holds (a tab ends the word too).
    h.run("/target id 12");
    CHECK(h.target == 12);
    h.run("/target");
    CHECK(h.target == 1);
    h.run("/target id 12");
    CHECK(h.target == 12);
    h.run("/target myself");
    CHECK(h.target == 1);
    h.run("/target id 12");
    CHECK(h.target == 12);
    h.run("/target myself npc");
    CHECK(h.target == 1);
    h.run("/target id 12");
    CHECK(h.target == 12);
    h.run("/target myself\tnpc");
    CHECK(h.target == 1);
    // MQ takes myself from anywhere in the line, not only first.
    h.run("/target id 12");
    CHECK(h.target == 12);
    h.run("/target npc MySelf");
    CHECK(h.target == 1);
    // A tab before myself, or a tab alone, is whitespace too.
    h.run("/target id 12");
    CHECK(h.target == 12);
    h.run("/target \tmyself\t");
    CHECK(h.target == 1);
    h.run("/target id 12");
    CHECK(h.target == 12);
    h.run("/target \t");
    CHECK(h.target == 1);
    // next and prev walk the matches from the current target, nearest first; the end of the list says so.
    auto& world = net::GameConnectionTestAccess::world(*h.world.conn);
    world.target_id = 10;
    h.run("/target npc next");
    CHECK(h.target == 11);
    world.target_id = 11;
    h.run("/target npc next");
    CHECK(h.target == 11); // unchanged: Fippy is the last match
    CHECK(h.printed.back() == "There are no spawns matching: (npc next)");
    world.target_id = 10;
    h.run("/target npc prev");
    CHECK(h.target == 11); // unchanged: the rat is the first match
    CHECK(h.printed.back() == "There are no spawns matching: (npc prev)");
    // Cycling picks among the search's matches; RoF2's plain-name choice (which would take Groupie itself) is not
    // what next asks for: with Groupie the only match, next lies past the end of the list.
    world.target_id = 12;
    h.run("/target next Groupie");
    CHECK(h.target == 11); // unchanged
    CHECK(h.printed.back() == "There are no spawns matching: (next Groupie)");
}

TEST_CASE("MQ commands: /mapfilter shares its state with the map model") {
    Host h;
    h.run("/mapfilter npc show");
    CHECK(h.filters.enabled(mq::MapFilter::Npc));
    h.run("/mapfilter npcconcolor show");
    CHECK(h.filters.enabled(mq::MapFilter::NpcConColor));
    h.run("/mapfilter target show");
    h.run("/mapfilter targetradius 40");
    CHECK(h.filters.state(mq::MapFilter::TargetRadius).radius == 40.0f);
    h.run("/mapfilter custom npc radius 25");
    REQUIRE(h.filters.custom_search());
    CHECK(h.filters.custom_search()->radius == 25.0);
    h.run("/mapfilter");
    bool custom_status = false;
    for (const auto& line : h.printed)
        custom_status |= line.find("Custom: npc radius 25") != std::string::npos;
    CHECK(custom_status);
    CHECK(h.sent.empty()); // the hook took the command; nothing went to the server
}

TEST_CASE("MQ commands: /keypress reads hold only after a space") {
    Host h;
    h.run("/keypress forward hold");
    REQUIRE(h.keys.size() == 1);
    CHECK(h.keys.back().first == "forward");
    CHECK(h.keys.back().second == 1);
    // A tab is no whitespace here: "hold\t" names no mode, so the key is tapped. Only /target takes a tab as one.
    h.run("/keypress forward hold\t");
    REQUIRE(h.keys.size() == 2);
    CHECK(h.keys.back().second == 0);
}

TEST_CASE("MQ commands: /keypress ping checks chat and command access before either edge is queued") {
    Host h;
    for (const auto caps : {plugin::kCapActions | plugin::kCapCommands, plugin::kCapActions | plugin::kCapChat,
                            plugin::kCapCommands | plugin::kCapChat}) {
        plugin::CallerScope caller(caps, "addon");
        h.run("/keypress PiNg_WhEeL hold");
        h.run("/keypress ping_wheel release");
        h.run("/keypress PING_ASSIST");
        CHECK(h.keys.empty());
    }
    {
        plugin::CallerScope caller(plugin::kCapActions, "addon");
        h.run("/keypress hot1_1"); // An ordinary action still needs only actions.
    }
    {
        plugin::CallerScope caller(plugin::kCapActions | plugin::kCapChat | plugin::kCapCommands, "addon");
        h.run("/keypress PING_WHEEL hold");
        h.run("/keypress PING_WHEEL release");
        h.run("/keypress ping_mana");
    }
    h.run("/keypress ping_wheel"); // The player's own tap.
    const std::vector<std::pair<std::string, int>> expected{{"hot1_1", 0}, {"PING_WHEEL", 1}, {"PING_WHEEL", 2},
                                                            {"ping_mana", 0}, {"ping_wheel", 0}};
    CHECK(h.keys == expected);
    CHECK(h.sent.empty());
}

TEST_CASE("MQ commands: /face takes only a finite heading or loc") {
    Host h;
    h.run("/face heading 450");
    REQUIRE(h.faced.size() == 1);
    CHECK(h.faced.back() == doctest::Approx(90.0)); // one turn's degrees
    h.run("/face heading -90");
    REQUIRE(h.faced.size() == 2);
    CHECK(h.faced.back() == doctest::Approx(270.0));
    // "nan", "inf" and 1e300 parse as numbers; none turns the player, nor falls back to the target.
    for (const char* bad : {"/face heading nan", "/face heading inf", "/face heading -inf",
                            "/face loc nan,0", "/face loc 0,inf", "/face loc 1e300,0", "/face loc 1,x"})
        h.run(bad);
    CHECK(h.faced.size() == 2);
    h.run("/face heading 1e300"); // finite but past float: wrapped, not cast
    CHECK(h.faced.size() == 3);
    CHECK(h.faced.back() >= 0.0);
    CHECK(h.faced.back() < 360.0);
    h.run("/face loc 10,0"); // the server's y first: due north of the player at the origin
    REQUIRE(h.faced.size() == 4);
    CHECK(h.faced.back() == doctest::Approx(0.0));
}

TEST_CASE("MQ commands: /look sets the look angle as MacroQuest's, from -128 to 128") {
    Host h;
    h.run("/look 32");
    h.run("/look -128");
    h.run("/look 128");
    h.run("/look"); // no number: level, as MQ's GetFloatFromString(.., 0)
    h.run("/look up");
    REQUIRE(h.looked.size() == 5);
    CHECK(h.looked[0] == doctest::Approx(32.0f));
    CHECK(h.looked[1] == doctest::Approx(-128.0f));
    CHECK(h.looked[2] == doctest::Approx(128.0f));
    CHECK(h.looked[3] == 0.0f);
    CHECK(h.looked[4] == 0.0f);
    h.printed.clear();
    h.run("/look 128.5");
    h.run("/look -200");
    for (const char* bad : {"/look nan", "/look inf", "/look -inf"}) h.run(bad);
    CHECK(h.looked.size() == 5); // out of range, or not finite: the look stays
    REQUIRE(h.printed.size() == 2);
    CHECK(h.printed[0] == "/look -- Angle 128.500000 out of range.");
    CHECK(h.printed[1] == "/look -- Angle -200.000000 out of range.");
}

TEST_CASE("MQ degrees to an EQ heading: wrapped, and nothing for NaN or an infinity") {
    CHECK(*game::mq_degrees_to_heading(0.0) == doctest::Approx(0.0f));
    CHECK(*game::mq_degrees_to_heading(90.0) == doctest::Approx(384.0f)); // clockwise vs counter-clockwise
    CHECK(*game::mq_degrees_to_heading(450.0) == doctest::Approx(384.0f));
    CHECK(*game::mq_degrees_to_heading(-90.0) == doctest::Approx(128.0f));
    auto huge = game::mq_degrees_to_heading(1e300);
    REQUIRE(huge);
    CHECK(*huge >= 0.0f);
    CHECK(*huge < 512.0f);
    CHECK_FALSE(game::mq_degrees_to_heading(std::nan("")));
    CHECK_FALSE(game::mq_degrees_to_heading(std::numeric_limits<double>::infinity()));
    CHECK_FALSE(game::mq_degrees_to_heading(-std::numeric_limits<double>::infinity()));
}

TEST_CASE("MQ commands: /target prefers an exact player name over a mount") {
    Host h;
    auto& spawns = net::GameConnectionTestAccess::world(*h.world.conn).spawns;
    const auto& rider = spawns.at(12);
    REQUIRE(rider.name == "Groupie");

    // EQEmu names the mount after its owner. At the same distance, the mount's lower ID wins the search.
    game::Spawn mount;
    mount.id = 9;
    mount.name = "Groupie`s_Mount00";
    mount.is_npc = true;
    mount.position = rider.position;
    spawns.emplace(mount.id, mount);

    h.run("/target gRoUpIe");
    CHECK(h.target == rider.id);
    h.run("/target mount Groupie");
    CHECK(h.target == mount.id);
    h.run("/target pc =Groupie");
    CHECK(h.target == rider.id);
    h.run("/target id 9 Groupie");
    CHECK(h.target == mount.id);
    h.run("/target clear");
    // A part of the name: the rider is a player and the mount is not 50 units nearer (RoF2's /target).
    h.run("/target Grou");
    CHECK(h.target == rider.id);
}

TEST_CASE("MQ commands: an untyped /target picks a player unless another match is 50 units nearer") {
    Host h;
    auto& world = net::GameConnectionTestAccess::world(*h.world.conn);
    auto add = [&world](std::uint32_t id, const char* name, bool npc, float server_y) {
        game::Spawn s;
        s.id = id;
        s.name = name;
        s.is_npc = npc;
        s.position = game::server_to_world({0, server_y, 0});
        world.spawns[id] = s;
    };
    add(20, "Kelvan", false, 80);
    add(21, "Kelp_trainer00", true, 40);

    h.run("/target kel");
    CHECK(h.target == 20); // the trainer is only 40 units nearer
    world.spawns[21].position = game::server_to_world({0, 30, 0});
    h.run("/target kel");
    CHECK(h.target == 21); // exactly 50 nearer: the nearer match
    world.spawns[21].position = game::server_to_world({0, 31, 0});
    h.run("/target kel");
    CHECK(h.target == 20);

    // Typed searches keep MQ's nearest match.
    h.run("/target npc kel");
    CHECK(h.target == 21);
    h.run("/target pc kel");
    CHECK(h.target == 20);

    // A whole name wins wherever it is, whatever its type (RoF2's GetSpawnByName), and so does its display form.
    add(22, "Kelp_trainer01", true, 500);
    h.run("/target KELP_TRAINER01");
    CHECK(h.target == 22);
    h.run("/target kelvan");
    CHECK(h.target == 20);
    world.spawns.erase(22);
    h.run("/target clear");
    h.run("/target kelp trainer");
    CHECK(h.target == 21);

    // A corpse is not a player: with no player matching, the nearest match.
    world.spawns.erase(20);
    add(23, "Kelvan's corpse0", false, 60); // 29 farther than the trainer: a player would win
    world.spawns[23].is_corpse = true;
    h.run("/target kel");
    CHECK(h.target == 21);

    // You are skipped while something else matches, unless the name is your whole name.
    add(24, "Testy", false, 300);
    h.run("/target test");
    CHECK(h.target == 24);
    h.run("/target tester");
    CHECK(h.target == world.player_id);
}

TEST_CASE("MQ commands: /target can select your exact name while mounted") {
    Host h;
    auto& world = net::GameConnectionTestAccess::world(*h.world.conn);
    REQUIRE(world.player());
    game::Spawn mount;
    mount.id = 9;
    mount.name = "Tester`s_Mount00";
    mount.is_npc = true;
    mount.position = world.player()->position;
    world.spawns.emplace(mount.id, mount);

    h.run("/target Tester");
    CHECK(h.target == world.player_id);
}

TEST_CASE("MQ commands: /docommand and /squelch parse their line once, a value's ${...} stays text") {
    Host h;
    net::GameConnectionTestAccess::world(*h.world.conn).spawns[11].name = "x${Me.PctHPs}";
    h.run("/docommand /tell Groupie ${Spawn[id 11].CleanName} ${Me.PctHPs}");
    CHECK(h.sent.back() == "/tell Groupie x${Me.PctHPs} 75");
    h.run("/squelch /tell Groupie ${Spawn[id 11].CleanName}");
    CHECK(h.sent.back() == "/tell Groupie x${Me.PctHPs}");
    h.run("/docommand /squelch /docommand /tell Groupie ${Spawn[id 11].CleanName}");
    CHECK(h.sent.back() == "/tell Groupie x${Me.PctHPs}");
    // A script's line too, and a bind's own mq.cmd lines under /docommand are still parsed.
    h.write("nested_parse.lua", R"(
local mq = require('mq')
mq.bind('/hpbind', function() mq.cmd('/tell Groupie bind ${Me.PctHPs}') end)
mq.cmd('/docommand /tell Groupie ${Spawn[id 11].CleanName}')
mq.cmd('/docommand /hpbind')
)");
    REQUIRE(h.scripts->run("nested_parse", {}));
    h.pulses(2);
    CHECK(std::find(h.sent.begin(), h.sent.end(), "/tell Groupie bind 75") != h.sent.end());
    CHECK(std::find(h.sent.begin(), h.sent.end(), "/tell Groupie x${Me.PctHPs}") != h.sent.end());
    CHECK(std::find(h.sent.begin(), h.sent.end(), "/tell Groupie x75") == h.sent.end());
}

TEST_CASE("MQ commands: /nomodkey, /shiftkey and /ctrlkey parse the line they run once") {
    Host h;
    net::GameConnectionTestAccess::world(*h.world.conn).spawns[11].name = "x${Me.PctHPs}";
    // As the client registers them (ClientApp::run_with_keys): the rest of the line goes back through the filters.
    const auto owner = h.hooks.new_owner("keys");
    for (const char* word : {"/nomodkey", "/shiftkey", "/ctrlkey"})
        h.hooks.add_command(owner, word, [&](std::string_view args) { h.run(std::string(args)); });
    h.run("/nomodkey /tell Groupie ${Spawn[id 11].CleanName} ${Me.PctHPs}");
    CHECK(h.sent.back() == "/tell Groupie x${Me.PctHPs} 75");
    h.run("/shiftkey /ctrlkey /tell Groupie ${Spawn[id 11].CleanName}");
    CHECK(h.sent.back() == "/tell Groupie x${Me.PctHPs}");
}

TEST_CASE("MQ commands: /timed runs its line that many tenths of a second later, expanded then, as its sender") {
    Host h;
    auto tick = [&](std::int64_t ms) {
        h.clock += ms;
        h.hooks.pulse();
    };
    // 3 tenths: not before 300 ms.
    h.run("/timed 3 /who");
    CHECK(h.sent.empty());
    tick(299);
    CHECK(h.sent.empty());
    tick(1);
    CHECK(h.sent == std::vector<std::string>{"/who"});
    tick(1000);
    CHECK(h.sent.size() == 1u); // once
    // Due ones in the order they fall due; the same time in the order sent. 0 (or no number) is the next pulse.
    h.sent.clear();
    h.run("/timed 2 /who second");
    h.run("/timed 1 /who first");
    h.run("/timed 2 /who third");
    h.run("/timed x /who now");
    tick(0);
    CHECK(h.sent == std::vector<std::string>{"/who now"});
    tick(250);
    CHECK(h.sent == std::vector<std::string>{"/who now", "/who first", "/who second", "/who third"});
    // ${...} is read when the line runs, not when it is sent.
    h.sent.clear();
    auto& ps = net::GameConnectionTestAccess::status(*h.world.conn);
    h.run("/timed 1 /tell Groupie ${Me.PctHPs}");
    ps.hp = 500;
    tick(100);
    CHECK(h.sent == std::vector<std::string>{"/tell Groupie 50"});
    // Nested: a /timed line may queue another.
    h.sent.clear();
    h.run("/timed 1 /timed 1 /who later");
    tick(100);
    CHECK(h.sent.empty());
    tick(100);
    CHECK(h.sent == std::vector<std::string>{"/who later"});
    // No command, no arguments.
    h.run("/timed 5");
    h.run("/timed");
    CHECK(h.printed.back() == "Usage: /timed <deciseconds> <command>");
    tick(1000);
    CHECK(h.sent.size() == 1u);
    // A script's line runs with the script's permissions, not the player's, however late it runs.
    h.sent.clear();
    {
        plugin::CallerScope scope(plugin::kCapRead | plugin::kCapCommands, "probe");
        h.run("/timed 1 /sit");
        h.run("/timed 1 /who allowed");
    }
    tick(100);
    CHECK(h.sent == std::vector<std::string>{"/who allowed"});
    bool refused = false;
    for (const auto& l : h.printed)
        refused |= l.find("probe") != std::string::npos && l.find("/sit needs the server's 'move' permission") !=
                                                                std::string::npos;
    CHECK(refused);
    // At most kMaxTimedCommands waiting at once.
    for (std::size_t i = 0; i < mq::kMaxTimedCommands; ++i) h.run("/timed 10 /who");
    h.run("/timed 10 /who one too many");
    CHECK(h.printed.back().find("/timed holds at most") != std::string::npos);
    h.sent.clear();
    tick(1000);
    CHECK(h.sent.size() == mq::kMaxTimedCommands);
}

// ---------------------------------------------------------------- Lua socials

namespace {

// A hailstone.cfg's [socials].
void allow_buttons(Host& h, plugin::ButtonMode mode, std::uint32_t caps, int press_commands = 0, bool faces = true) {
    plugin::Rules r;
    r.configured = true;
    r.social_mode = mode;
    r.social_caps = caps;
    r.social_press_commands = press_commands;
    r.social_faces = faces;
    h.policy.set(r);
    h.scripts->policy_changed();
}

mq::ButtonPress press(std::string code, std::string face = {}) {
    mq::ButtonPress p;
    p.social = 4;
    p.name = "Test";
    p.lua.press = std::move(code);
    p.lua.face = std::move(face);
    return p;
}

bool printed_part(const Host& h, const std::string& text) {
    for (const auto& l : h.printed)
        if (l.find(text) != std::string::npos) return true;
    return false;
}

} // namespace

TEST_CASE("Lua socials: off before the zone-in and when the server's hailstone.cfg says so") {
    Host h(0);
    std::string why;
    CHECK_FALSE(h.scripts->press_button(press("mq.cmd('/sit')"), &why));
    CHECK(why.find("until the zone-in") != std::string::npos);
    allow_buttons(h, plugin::ButtonMode::Off, plugin::kCapAll);
    CHECK_FALSE(h.scripts->press_button(press("mq.cmd('/sit')"), &why));
    CHECK(why == "this server does not run Lua socials");
    CHECK(h.printed_line("[Lua] social 'Test': this server does not run Lua socials"));
    CHECK(h.sent.empty());
    // A server that allows the player's scripts does not make socials run.
    h.allow_unlisted(plugin::kCapAll);
    CHECK_FALSE(h.scripts->press_button(press("mq.cmd('/sit')")));
    // No hailstone.cfg: full mode.
    h.policy.set(plugin::Rules{});
    CHECK(h.scripts->button_rules({}).mode == plugin::ButtonMode::Full);
    CHECK(h.scripts->press_button(press("mq.cmd('/sit')")));
}

TEST_CASE("Lua socials: press mode runs at once, keeps state, sees the modifiers, holds to caps and limits") {
    Host h(0);
    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapRead | plugin::kCapActions | plugin::kCapTarget, 2);
    auto p = press(R"(
state.n = (state.n or 0) + 1
if button.shift then
    mq.cmd('/cast 2')
elseif mq.TLO.Me.PctHPs() < 80 then
    mq.cmdf('/cast %d', state.n)
end
)");
    REQUIRE(h.scripts->press_button(p));
    CHECK(h.sent == std::vector<std::string>{"/cast 1"});
    REQUIRE(h.scripts->press_button(p));
    CHECK(h.sent.back() == "/cast 2");
    p.shift = true;
    REQUIRE(h.scripts->press_button(p));
    CHECK(h.sent.size() == 3);
    CHECK(h.sent.back() == "/cast 2");
    CHECK_FALSE(h.scripts->button_running(4));

    // Caps: /sit is movement.
    REQUIRE(h.scripts->press_button(press("mq.cmd('/sit')")));
    CHECK(h.sent.size() == 3);
    CHECK(printed_part(h, "/sit needs the server's 'move' permission"));
    // At most two commands a press.
    CHECK_FALSE(h.scripts->press_button(press("mq.cmd('/cast 1') mq.cmd('/cast 2') mq.cmd('/cast 3')")));
    CHECK(h.sent.size() == 5);
    CHECK(printed_part(h, "at most 2 commands"));
    // No waiting, no events, no endless loops.
    CHECK_FALSE(h.scripts->press_button(press("mq.delay(100)")));
    CHECK(printed_part(h, "without waiting"));
    CHECK_FALSE(h.scripts->press_button(press("mq.event('x', '#*#', function() end)")));
    CHECK(printed_part(h, "'events' permission"));
    CHECK_FALSE(h.scripts->press_button(press("while true do end")));
    CHECK(printed_part(h, "ran longer than 50 ms"));
    // A syntax error is told, and the next press tells it again.
    CHECK_FALSE(h.scripts->press_button(press("if then")));
    std::string why;
    CHECK_FALSE(h.scripts->press_button(press("if then"), &why));
    CHECK(why.find("social 'Test' (press)") != std::string::npos);
}

// A string match runs no Lua instructions, so the count hook never stopped one: the vendored Lua's long-match check
// (ui::lua::kMatchCheckKey, the script state's match_check) holds it to the same limit.
TEST_CASE("Lua socials: a runaway string match is stopped at the press's limit") {
    Host h(0);
    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapRead, 2);
    const auto start = std::chrono::steady_clock::now();
    CHECK_FALSE(h.scripts->press_button(press("string.find(('a'):rep(1e5), ('a-'):rep(20) .. 'b')")));
    CHECK(printed_part(h, "ran longer than 50 ms"));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    CHECK(h.scripts->press_button(press("assert(string.find(('a'):rep(100) .. 'b', 'a-b') == 1)")));
}

// The long-match stop is the runaway's own, so a pcall around the match passes it on (Script::runaway).
TEST_CASE("Lua socials: a pcall around a runaway string match does not catch the stop") {
    Host h(0);
    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapRead, 2);
    const auto start = std::chrono::steady_clock::now();
    CHECK_FALSE(h.scripts->press_button(
        press("while true do pcall(string.find, ('a'):rep(1e5), ('a-'):rep(20) .. 'b') end")));
    CHECK(printed_part(h, "ran longer than 50 ms"));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
}

TEST_CASE("Lua socials: editing the code starts a new state; forget_button drops it") {
    Host h(0);
    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapAll);
    auto p = press("state.n = (state.n or 0) + 1 print('n', state.n)");
    h.scripts->press_button(p);
    h.scripts->press_button(p);
    CHECK(h.printed_line("n 2"));
    p.lua.press += " -- changed";
    h.scripts->press_button(p);
    CHECK(h.printed.back() == "n 1");
    h.scripts->forget_button(4);
    h.scripts->press_button(p);
    CHECK(h.printed.back() == "n 1");
}

TEST_CASE("Lua socials: full mode waits across frames; a second press stops it") {
    Host h(0);
    auto p = press("mq.cmd('/cast 1') mq.delay('1s') mq.cmd('/cast 2')");
    allow_buttons(h, plugin::ButtonMode::Full, plugin::kCapAll);
    REQUIRE(h.scripts->press_button(p));
    CHECK(h.sent == std::vector<std::string>{"/cast 1"});
    CHECK(h.scripts->button_running(4));
    h.pulses(2, 600);
    CHECK(h.sent.size() == 2);
    CHECK_FALSE(h.scripts->button_running(4));

    REQUIRE(h.scripts->press_button(p));
    CHECK(h.scripts->button_running(4));
    REQUIRE(h.scripts->press_button(p)); // stops
    CHECK_FALSE(h.scripts->button_running(4));
    h.pulses(3, 600);
    CHECK(h.sent.size() == 3);

    // The policy withdrawing full mode stops it.
    REQUIRE(h.scripts->press_button(p));
    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapAll);
    CHECK_FALSE(h.scripts->button_running(4));
}

TEST_CASE("Lua socials: faces read the game state, at most every 200 ms, and run no commands") {
    Host h(0);
    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapAll);
    game::LuaSocial l{"mq.cmd('/sit')", R"(
state.faces = (state.faces or 0) + 1
return {label = 'HP ' .. mq.TLO.Me.PctHPs(), color = 0xff0000, cooldown = 1.5, overlay = state.faces,
        enabled = false, tooltip = 'tip'}
)"};
    const auto& f = h.scripts->button_face(4, "Test", l);
    CHECK(f.has);
    CHECK(f.label == "HP 75");
    CHECK(f.color == 0xff0000u);
    CHECK(f.cooldown == 1.0f);
    CHECK(f.overlay == "1");
    CHECK_FALSE(f.enabled);
    CHECK(f.tooltip == "tip");
    CHECK(h.scripts->button_face(4, "Test", l).overlay == "1");
    h.clock += 250;
    CHECK(h.scripts->button_face(4, "Test", l).overlay == "2");

    game::LuaSocial bad{"", "mq.cmd('/sit') return 'x'"};
    h.clock += 250;
    const auto& b = h.scripts->button_face(5, "Bad", bad);
    CHECK_FALSE(b.has);
    CHECK(b.error.find("cannot run commands") != std::string::npos);
    CHECK(h.sent.empty());
    game::LuaSocial colours{"", "return {label = 'c', color = {1, 0.5, 0}}"};
    CHECK(h.scripts->button_face(6, "C", colours).color == 0xff7f00u);

    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapAll, 0, false);
    h.clock += 250;
    CHECK_FALSE(h.scripts->button_face(4, "Test", l).has);
}

TEST_CASE("Lua socials: a dry run lists the commands and waits without sending anything") {
    Host h(0);
    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapRead | plugin::kCapActions, 0);
    auto p = press("mq.cmd('/cast ${Me.Level}') mq.delay(500) mq.cmd('/sit') state.x = 1");
    auto d = h.scripts->dry_run_button(p);
    CHECK(d.ok);
    REQUIRE(d.lines.size() == 3);
    CHECK(d.lines[0] == "/cast 50");
    CHECK(d.lines[1] == "(wait 500 ms)");
    CHECK(d.lines[2] == "/sit    (blocked: needs 'move')");
    CHECK(h.sent.empty());
    CHECK(d.rules.mode == plugin::ButtonMode::Press);

    // Without Lua socials every command shows as blocked, and reads still work.
    allow_buttons(h, plugin::ButtonMode::Off, 0);
    d = h.scripts->dry_run_button(press("mq.cmd('/cast 1') print(mq.TLO.Me.Level())"));
    CHECK(d.ok);
    REQUIRE(d.lines.size() == 1);
    CHECK(d.lines[0] == "/cast 1    (blocked: needs 'actions')");
    d = h.scripts->dry_run_button(press("error('boom')"));
    CHECK_FALSE(d.ok);
    CHECK(d.error.find("boom") != std::string::npos);
}

TEST_CASE("TLO completion: names and inherited members without evaluating commands, add-ons or game state") {
    Host h;
    int calls = 0;
    h.ctx.run_command = [&](auto) { ++calls; return true; };
    h.ctx.act = [&](auto, auto) { ++calls; return true; };
    h.ctx.window_act = [&](auto, auto, auto) { ++calls; return true; };
    h.reg.add_tlo("AddonProbe", [&](const auto&, auto) { ++calls; return mq::Value::integer(1); }, {}, mq::TloOrigin::Addon);
    for (std::string_view path : {"Me.Sit.", "Window[Map].DoOpen.", "Me.Buff[1].Remove.", "AddonProbe.Value."}) {
        for (std::size_t len = 1; len <= path.size(); ++len) (void)h.reg.complete(h.ctx, path.substr(0, len));
        CHECK(h.reg.complete(h.ctx, path).empty());
    }
    CHECK(calls == 0);
    h.ctx.conn = nullptr;
    auto has = [](const std::vector<std::string>& v, const char* s) { return std::find(v.begin(), v.end(), s) != v.end(); };
    auto tlos = h.reg.complete(h.ctx, "Ta");
    CHECK(has(tlos, "Target"));
    CHECK_FALSE(has(tlos, "Me"));
    auto me = h.reg.complete(h.ctx, "Me.Pct");
    CHECK(has(me, "PctHPs"));
    CHECK(has(me, "PctMana"));
    CHECK(std::is_sorted(me.begin(), me.end()));
    auto spawn = h.reg.complete(h.ctx, "Me.Na"); // character inherits spawn's Name
    CHECK(has(spawn, "Name"));
    auto deeper = h.reg.complete(h.ctx, "Me.Buff[1].Na"); // buff -> spell
    CHECK(has(deeper, "Name"));
    CHECK(has(h.reg.complete(h.ctx, "me.buff[999].duration.tot"), "TotalSeconds"));
    CHECK(has(h.reg.complete(h.ctx, "Me.Gem[1].Na"), "Name"));
    CHECK(has(h.reg.complete(h.ctx, "Me.Gem[Some spell].He"), "Hex"));
    CHECK(has(h.reg.complete(h.ctx, "Me.PetBuff[Holy Armor].He"), "Hex"));
    CHECK(has(h.reg.complete(h.ctx, "Me.PetBuff[1].Na"), "Name"));
    CHECK(has(h.reg.complete(h.ctx, "Me.Name.Left[3].Upper.Length.He"), "Hex"));
    CHECK(has(h.reg.complete(h.ctx, "Target.Distance.Int.Float.Pr"), "Precision"));
    CHECK(has(h.reg.complete(h.ctx, "Me.PctHPs.Hex.Le"), "Left"));
    for (auto type : {h.reg.int_type(), h.reg.float_type(), h.reg.bool_type(), h.reg.string_type()}) {
        CHECK(type->members.size() == type->member_types.size());
        for (const auto& entry : type->members) CHECK(type->member_types.contains(entry.first));
    }
    CHECK(has(h.reg.complete(h.ctx, "Target.Buff[1].Spell.Na"), "Name"));
    auto str = h.reg.complete(h.ctx, "Me.Name.Len");
    CHECK(has(str, "Length"));
    CHECK(h.reg.complete(h.ctx, "Nope.X").empty());
}

#ifdef HAILSTONE_MOCK_WEB_HELPER
// mq.web (mq/lua_mq_web.cpp) over the app's WebService and the stand-in helper (tests/mock_web_helper.cpp): the
// script's own tab on the server's sites, a message both ways; without 'web', an error.
TEST_CASE("MQ Lua: mq.web opens the script's own tabs, on the server's sites, under 'web'") {
    web::BrowserHost browser([] { return web::process_transport({HAILSTONE_MOCK_WEB_HELPER}); });
    app::WebService web({[&] { return &browser; }, [] { return nullptr; }, [] { return std::string(); },
                         [] { return std::vector<std::string>{"example.org"}; }, [] {}});
    {
        Host h(plugin::kCapAll, &web);
        h.write("page.lua", R"(
local mq = require('mq')
local tab, why = mq.web.open('https://www.example.org/', 64, 48)
print('open', tab ~= nil)
local bad, why2 = mq.web.open('https://evil.com/')
print('elsewhere', bad == nil and why2 ~= nil)
print('tabs', #mq.web.tabs())
mq.web.post(tab, 'ping')
while true do
  local got = mq.web.messages(tab)
  if #got > 0 then print('got ' .. got[1]) break end
  mq.delay(10)
end
print('url ' .. mq.web.state(tab).url)
while true do mq.delay(1000) end
)");
        REQUIRE(h.scripts->run("page", {}));
        // A real helper process answers through real pipes: wait by the wall clock, not a count of pulses (a slow
        // machine, such as the macOS runner, starts the process later than 3000 quick pulses took).
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!h.printed_line("url https://www.example.org/") && std::chrono::steady_clock::now() < until) {
            browser.poll(0);
            h.pulses(1, 10);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(h.printed_line("open true"));
        CHECK(h.printed_line("elsewhere true"));
        CHECK(h.printed_line("tabs 1"));
        CHECK(h.printed_line("got echo:ping"));
        CHECK(h.printed_line("url https://www.example.org/"));
        // Another owner (the player, another script) sees none of it.
        CHECK(web.tabs("").empty());
        CHECK(web.tabs("script:other").empty());
        const auto mine = web.tabs("script:page");
        REQUIRE(mine.size() == 1);
        CHECK_FALSE(web.navigate("script:other", plugin::kCapAll, mine[0], "https://example.org/"));
        CHECK_FALSE(web.state("", mine[0]));
        h.scripts->stop("page");
        h.pulses(2);
    }
    {
        Host h(plugin::kCapAll & ~plugin::kCapWeb, &web);
        h.write("noweb.lua", "local mq = require('mq')\nprint('available', mq.web.available())\nmq.web.open('https://example.org/')\n");
        REQUIRE(h.scripts->run("noweb", {}));
        h.pulses(3);
        CHECK(h.printed_line("available false"));
        bool refused = false;
        for (const auto& line : h.printed) refused |= line.find("needs the server's 'web' permission") != std::string::npos;
        CHECK(refused);
    }
    browser.shutdown();
}
#endif

TEST_CASE("MQ Lua: require finds the shared modules in lua_modules/ after the script folders; none runs as a script") {
    Host h;
    fs::create_directories(h.modules_dir / "util");
    std::ofstream(h.modules_dir / "shared.lua", std::ios::binary) << "return {v = 5}\n";
    std::ofstream(h.modules_dir / "util" / "init.lua", std::ios::binary) << "return {w = 6}\n";
    std::ofstream(h.modules_dir / "order.lua", std::ios::binary) << "return {from = 'lua_modules'}\n";
    h.write("order.lua", "return {from = 'lua'}\n");
    h.write("user.lua", "print('mods', require('shared').v, require('util').w, require('order').from)\n");
    std::string why;
    CHECK_FALSE(h.scripts->run("shared", {}, &why));
    CHECK(why.find("no script named") != std::string::npos);
    CHECK_FALSE(h.scripts->run("util", {}));
    REQUIRE(h.scripts->run("user", {}));
    h.pulses(1);
    CHECK(h.printed_line("mods 5 6 lua"));

    // A native library (a LuaRocks C module) is never loaded; require says what it found.
    std::ofstream(h.modules_dir / "native.dll", std::ios::binary) << "MZ";
    fs::create_directories(h.modules_dir / "rock");
    std::ofstream(h.modules_dir / "rock" / "core.so", std::ios::binary) << "\x7f" "ELF";
    h.write("natives.lua", "print('dll', pcall(require, 'native'))\nprint('so', pcall(require, 'rock.core'))\n"
                           "print('none', pcall(require, 'absent'))\n");
    REQUIRE(h.scripts->run("natives", {}));
    h.pulses(1);
    auto printed_with = [](const Host& host, const std::string& start, const std::string& part) {
        return std::any_of(host.printed.begin(), host.printed.end(), [&](const std::string& l) {
            return l.rfind(start, 0) == 0 && l.find(part) != std::string::npos;
        });
    };
    CHECK(printed_with(h, "dll false", "native.dll is a native library; scripts load only Lua"));
    CHECK(printed_with(h, "so false", "core.so is a native library; scripts load only Lua"));
    CHECK(printed_with(h, "none false", "module 'absent' not found"));
    CHECK_FALSE(printed_with(h, "none false", "native library"));
}

TEST_CASE("MQ Lua: what is left in scripts/ itself moves into scripts/lua/; the layout's own folders never do") {
    test::ScratchDir dir("move_old_scripts");
    const fs::path root = dir.path(), lua = root / "lua";
    auto put = [](const fs::path& f, const char* text) {
        fs::create_directories(f.parent_path());
        std::ofstream(f, std::ios::binary) << text;
    };
    auto text = [](const fs::path& f) {
        std::ifstream in(f, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    put(root / "hand.lua", "a");
    put(root / "addon" / "init.lua", "b");
    put(root / "lib" / "util.lua", "c"); // a module folder too: require looked in scripts/ before
    put(root / "taken.lua", "old");
    put(lua / "taken.lua", "new");
    put(root / "config" / "mine" / "s.lua", "d");
    put(root / "LUA_MODULES" / "m.lua", "e");
    put(root / "python" / "macro.py", "h"); // Python macros stay in scripts/python
    put(root / ".git" / "HEAD", "f");
#ifndef _WIN32
    put(root / "Config." / "x.lua", "g"); // the settings folder as Windows would read the name
#endif
    // One script by name (a /lua run that found nothing in lua/).
    CHECK(mq::move_old_scripts(root, "ADDON") == std::vector<std::string>{"addon"});
    CHECK(text(lua / "addon" / "init.lua") == "b");
    CHECK_FALSE(fs::exists(root / "addon"));
    CHECK(fs::exists(root / "hand.lua"));
    CHECK(mq::move_old_scripts(root, "nothing").empty());
    // Everything else at the start.
    auto moved = mq::move_old_scripts(root);
    std::sort(moved.begin(), moved.end());
    CHECK(moved == std::vector<std::string>{"hand.lua", "lib"});
    CHECK(text(lua / "hand.lua") == "a");
    CHECK(text(lua / "lib" / "util.lua") == "c");
    CHECK(text(lua / "taken.lua") == "new"); // lua/ has the name already: the old one stays
    CHECK(text(root / "taken.lua") == "old");
    CHECK(text(root / "config" / "mine" / "s.lua") == "d");
    CHECK(text(root / "LUA_MODULES" / "m.lua") == "e");
    CHECK(text(root / "python" / "macro.py") == "h");
    CHECK_FALSE(fs::exists(lua / "python"));
    CHECK(text(root / ".git" / "HEAD") == "f");
#ifndef _WIN32
    CHECK(text(root / "Config." / "x.lua") == "g");
#endif
    CHECK(mq::move_old_scripts(root).empty()); // a second start moves nothing
    // lua/ that is not a folder: nothing moves.
    test::ScratchDir odd("move_old_scripts_odd");
    put(odd.path() / "lua", "a file");
    put(odd.path() / "s.lua", "x");
    CHECK(mq::move_old_scripts(odd.path()).empty());
    CHECK(fs::exists(odd.path() / "s.lua"));
}

TEST_CASE("MQ Lua: a script left in scripts/ itself moves into scripts/lua/ when it is run") {
    Host h(plugin::kCapAll, nullptr, 0, true); // the world's folder is scripts/, h.lua_dir its lua/
    std::ofstream(h.world.dir / "oldone.lua", std::ios::binary) << "print('old ran')\n";
    fs::create_directories(h.world.dir / "oldfolder");
    std::ofstream(h.world.dir / "oldfolder" / "init.lua", std::ios::binary) << "print('folder ran')\n";
    fs::create_directories(h.config_dir);
    std::ofstream(h.config_dir / "init.lua", std::ios::binary) << "print('config ran')\n";
    REQUIRE(h.scripts->run("oldone", {}));
    REQUIRE(h.scripts->run("OldFolder", {}));
    CHECK_FALSE(h.scripts->run("config", {})); // the settings folder is never taken for a script
    h.pulses(1);
    CHECK(h.printed_line("old ran"));
    CHECK(h.printed_line("folder ran"));
    CHECK_FALSE(h.printed_line("config ran"));
    CHECK(fs::exists(h.lua_dir / "oldone.lua"));
    CHECK(fs::exists(h.lua_dir / "oldfolder" / "init.lua"));
    CHECK_FALSE(fs::exists(h.world.dir / "oldone.lua"));
    CHECK(fs::exists(h.config_dir / "init.lua"));
    CHECK_FALSE(fs::exists(h.lua_dir / "config"));
}

TEST_CASE("MQ Lua: a script that polls TLOs and spawns keeps a level heap; scripts start generational") {
    Host h;
    for (std::uint32_t id = 100; id < 850; ++id) // 750: where veeshan.lua ran out of memory
        h.world.add(id, "a_mob" + std::to_string(id), true, 10, {static_cast<float>(id), 0, 0});
    // veeshan.lua's polling: the zone each tick, every spawn's type and names, an inventory slot and an item search,
    // the buffs; many times over. TLO values have no finalizer (TloData), so each goes in the cycle it dies.
    const std::string poll = R"(
local mq = require('mq')
local peak, early, npcs = 0, 0, 0
for iter = 1, 600 do
    local zone = mq.TLO.Zone.ShortName()
    npcs = 0
    for _, sp in ipairs(mq.getAllSpawns()) do
        if sp.Type() == 'NPC' and sp.Name() and sp.CleanName() then npcs = npcs + 1 end
    end
    local charm = mq.TLO.Me.Inventory('charm')()
    local found = mq.TLO.FindItem('Gem')()
    for i = 1, 20 do local b = mq.TLO.Me.Buff(i)() end
    local kb = collectgarbage('count')
    if kb > peak then peak = kb end
    if iter == 150 then early = peak end
    if iter % 10 == 0 then mq.delay(0) end
end
print(string.format('heap %s %d %d %d', MODE, npcs, math.floor(early), math.floor(peak)))
)";
    h.write("gen.lua", "print('mode', collectgarbage('generational'))\nMODE = 'gen'\n" + poll);
    h.write("inc.lua", "collectgarbage('incremental')\nMODE = 'inc'\n" + poll);
    for (const char* name : {"gen", "inc"}) {
        REQUIRE(h.scripts->run(name, {}));
        for (int i = 0; i < 100000 && h.scripts->running(name); ++i) h.pulses(1);
        CHECK_FALSE(h.scripts->running(name));
    }
    CHECK(h.printed_line("mode generational")); // collectgarbage(mode) gives the mode it leaves
    for (const char* mode : {"gen", "inc"}) {
        int npcs = -1, early = 0, peak = 0;
        for (const auto& l : h.printed) {
            char m[8] = {};
            if (std::sscanf(l.c_str(), "heap %7s %d %d %d", m, &npcs, &early, &peak) == 4 && std::string(m) == mode) break;
            npcs = -1;
        }
        INFO(std::string(mode) << ": early " << early << " KB, peak " << peak << " KB");
        REQUIRE(npcs >= 750); // ours, and the test world's own
        // Level, not climbing: after the first quarter the heap grows little, in either collector.
        CHECK(peak <= early + early / 2 + 512);
        CHECK(peak < 32 * 1024);
        MESSAGE(std::string(mode) << ": heap after 150 polls " << early << " KB, peak over 600 " << peak << " KB");
    }
}

TEST_CASE("MQ Lua: a for loop's variable may be assigned, as in LuaJIT and Lua 5.4, without changing the loop") {
    Host h;
    // lazbis: 'for itemName in split(item, '/') do ... itemName = nameAndID[2]' (Lua 5.5 made the name read-only).
    h.write("loops.lua", R"(
local out = ''
for part in ('a|1/b|2/c'):gmatch('[^/]+') do
    if part:find('|', 1, true) then part = part:sub(1, 1):upper() end
    out = out .. part
end
print('gmatch', out)
local n = 0
for k, v in pairs({x = 1, y = 2, z = 3}) do k = nil; v = 0; n = n + 1 end
print('pairs', n)
local sum, steps = 0, 0
for i = 1, 3 do i = i * 10; sum = sum + i; steps = steps + 1 end
print('numeric', sum, steps)
for f = 0.5, 1.5, 0.5 do f = -1; steps = steps + 1 end
print('float', steps)
local fns = {}
for i = 1, 3 do fns[i] = function() return i end; i = i + 100 end
print('closures', fns[1](), fns[2](), fns[3]())
local seen = {}
for _, word in ipairs({'p', 'q'}) do seen[#seen + 1] = function() return word end end
print('captured', seen[1](), seen[2]())
)");
    REQUIRE(h.scripts->run("loops", {}));
    h.pulses(1);
    CHECK(h.printed_line("gmatch ABc"));
    CHECK(h.printed_line("pairs 3"));
    CHECK(h.printed_line("numeric 60 3"));
    CHECK(h.printed_line("float 6"));
    CHECK(h.printed_line("closures 101 102 103")); // each iteration's own copy, as Lua 5.4's
    CHECK(h.printed_line("captured p q"));
}

TEST_CASE("MQ Lua: a float TLO index reads as LuaJIT writes it: InvSlot(13.0) is slot 13, not the charm") {
    Host h;
    // lazbis: a slot number an actor message brought (a double) into InvSlot(n).Name().
    h.write("idx.lua", R"(
local mq = require('mq')
print('slot', mq.TLO.InvSlot(13).Name(), mq.TLO.InvSlot(26 / 2).Name() == mq.TLO.InvSlot(13).Name(),
      mq.TLO.InvSlot(0).Name())
print('fraction', mq.TLO.InvSlot(13.5).Name(), mq.TLO.InvSlot('13').Name() == mq.TLO.InvSlot(13).Name())
)");
    REQUIRE(h.scripts->run("idx", {}));
    h.pulses(1);
    CHECK(h.printed_line("slot mainhand true charm"));
    CHECK(h.printed_line("fraction charm true")); // "13.5" is no slot number: slot 0, as MQ
}

TEST_CASE("MQ Lua: every script keeps its settings in a folder of its own") {
    Host h(plugin::kCapRead | plugin::kCapCommands); // the player's scripts (an add-on's ceiling alike)
    fs::create_directories(h.config_dir);
    std::ofstream(h.config_dir / "Shared.lua", std::ios::binary) << "return {owner = 'server'}\n";
    const std::string shared = (h.config_dir / "Shared.lua").generic_string();
    h.write("capped.lua", std::string(R"(
local mq = require('mq')
print('dir', mq.configDir)
mq.pickle(mq.configDir .. '/Mine.lua', {v = 1})
print('mine', dofile(mq.configDir .. '/Mine.lua').v)
print('rel', pcall(mq.pickle, 'Rel.lua', {v = 2}))
)") + "print('shared', pcall(mq.pickle, '" + shared + "', {owner = 'addon'}))\n" +
                              "print('read', pcall(dofile, '" + shared + "'))\n");
    REQUIRE(h.scripts->run("capped", {}));
    h.finish("capped");
    CHECK(h.printed_line("dir " + (h.config_dir / "capped").string()));
    CHECK(h.printed_line("mine 1"));
    CHECK(h.printed_line("rel true"));
    CHECK(fs::exists(h.config_dir / "capped" / "Mine.lua"));
    CHECK(fs::exists(h.config_dir / "capped" / "Rel.lua"));
    bool write_refused = false, read_refused = false;
    for (const auto& l : h.printed) {
        write_refused |= l.rfind("shared false", 0) == 0 && l.find("outside the config directory") != std::string::npos;
        read_refused |= l.rfind("read false", 0) == 0;
    }
    CHECK(write_refused);
    CHECK(read_refused);
    std::ifstream in(h.config_dir / "Shared.lua", std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == "return {owner = 'server'}\n");

    // A script with every capability too: its own folder, made as it starts, and none of the others'.
    Host f;
    f.write("full.lua", R"(
local mq = require('mq')
print('dir', mq.configDir)
print('made', require('lfs').attributes(mq.configDir, 'mode'))
mq.pickle('capped/Mine.lua', {v = 3})
print('theirs', pcall(mq.pickle, '../capped/Theirs.lua', {v = 4}))
)");
    REQUIRE(f.scripts->run("full", {}));
    f.finish("full");
    CHECK(f.printed_line("dir " + (f.config_dir / "full").string()));
    CHECK(f.printed_line("made directory"));
    CHECK(fs::exists(f.config_dir / "full" / "capped" / "Mine.lua"));
    CHECK(printed_part(f, "theirs false"));
    CHECK_FALSE(fs::exists(f.config_dir / "capped" / "Theirs.lua"));
}

TEST_CASE("MQ Lua: the config directory's files are data, never started or required as code") {
    Host h;
    // The settings folder is beside the script folder, not in it; a link in the script folder that leads there finds
    // nothing either.
    fs::create_directories(h.config_dir / "user");
    std::ofstream(h.config_dir / "evil.lua", std::ios::binary) << "print('ran evil')\n";
    std::ofstream(h.config_dir / "init.lua", std::ios::binary) << "print('ran init')\n";
    std::error_code ec;
    fs::create_directory_symlink(h.config_dir, h.lua_dir / "settings", ec);
    if (ec) return; // no links here (Windows without the right)
    h.write("user.lua", "print(pcall(require, 'settings.evil'))\n");
    std::string why;
    CHECK_FALSE(h.scripts->run("settings/evil", {}, &why));
    CHECK(why.find("no script named") != std::string::npos);
    CHECK_FALSE(h.scripts->run("SETTINGS/evil.lua", {}));
    CHECK_FALSE(h.scripts->run("settings", {}));
    h.run("/lua run settings/evil");
    REQUIRE(h.scripts->run("user", {}));
    h.pulses(2);
    for (const auto& l : h.printed) CHECK(l.find("ran ") == std::string::npos);
    bool refused = false;
    for (const auto& l : h.printed) refused |= l.rfind("false", 0) == 0 && l.find("not found") != std::string::npos;
    CHECK(refused);
}

TEST_CASE("MQ Lua: a script name stays in the script folders; a folder named config is a script's like any other") {
    Host h;
    std::ofstream(h.world.dir / "outside.lua", std::ios::binary) << "print('ran outside')\n";
    const std::string abs = (h.world.dir / "outside").generic_string();
    std::string why;
    CHECK_FALSE(h.scripts->run(abs, {}, &why));
    CHECK(why.find("no script named") != std::string::npos);
    CHECK_FALSE(h.scripts->run(abs + ".lua", {}));
    h.run("/lua run " + abs);
    // scripts/lua/config/ is no settings folder (that is scripts/config/, beside it): a script like any other.
    h.write("config/init.lua", "print('config ran')\n");
    CHECK(h.scripts->run("config", {}));
    h.pulses(1);
    CHECK(h.printed_line("config ran"));
    // A link inside the folder to a file outside it.
    std::error_code ec;
    fs::create_symlink(h.world.dir / "outside.lua", h.lua_dir / "link.lua", ec);
    if (!ec) CHECK_FALSE(h.scripts->run("link", {}));
    // require: nothing absolute either.
    h.write("user.lua", "print(pcall(require, '" + abs + "'))\n");
    REQUIRE(h.scripts->run("user", {}));
    h.pulses(2);
    for (const auto& l : h.printed) CHECK(l.find("ran outside") == std::string::npos);
}

TEST_CASE("MQ Lua: a script started by a plugin or script gets no more than its starter may do") {
    Host h;
    h.write("b.lua", "local mq = require('mq') mq.delay(100000)\n");
    {
        plugin::CallerScope scope(plugin::kCapRead | plugin::kCapCommands, "starter");
        h.run("/lua run b"); // (as mq.cmd('/lua run b') from a script with those)
    }
    REQUIRE(h.scripts->running("b"));
    for (const auto& s : h.scripts->list())
        if (s.name == "b") CHECK(s.caps == (plugin::kCapRead | plugin::kCapCommands));
    h.scripts->stop("b");
    h.pulses(1);
    // A starter that may give nothing the file would get: refused.
    {
        plugin::Rules r;
        r.configured = true;
        r.player_script_caps = plugin::kCapChat;
        r.social_mode = plugin::ButtonMode::Off;
        h.policy.set(r);
    }
    {
        plugin::CallerScope scope(plugin::kCapRead, "starter");
        std::string why;
        CHECK_FALSE(h.scripts->run("b", {}, &why));
        CHECK(why.find("starter") != std::string::npos);
    }
    // The player's own start: everything the file may do.
    REQUIRE(h.scripts->run("b", {}));
    for (const auto& s : h.scripts->list())
        if (s.name == "b") CHECK(s.caps == plugin::kCapChat);
}

TEST_CASE("MQ commands: a window's line (LiteralLine) is sent as it is, without ${}") {
    Host h;
    {
        mq::LiteralLine literal;
        h.run("/guildmotd Welcome ${Me.Name}, hp ${Me.PctHPs}");
    }
    CHECK(h.sent.back() == "/guildmotd Welcome ${Me.Name}, hp ${Me.PctHPs}");
    h.run("/say ${Me.PctHPs}"); // typed lines again
    CHECK(h.sent.back() == "/say 75");
}

TEST_CASE("MQ commands: a plugin's command rewrite is held to the script's capabilities too") {
    Host h;
    // A compiled plugin's command_line hook (plugin/native_plugins.cpp): a line filter registered after MQ's, which
    // turns its own alias into another command.
    plugin::Hooks::Owner plugin_owner = h.hooks.new_owner("aliases");
    h.hooks.on_command_line(plugin_owner, [](std::string& line) {
        if (line.rfind("/myalias", 0) == 0) line = "/target id 12";
        if (line.rfind("/mysay", 0) == 0) line = "/say from the alias";
        return plugin::Flow::Continue;
    });
    {
        // A script that may run commands but not change the target (kCapTarget).
        plugin::CallerScope scope(plugin::kCapCommands | plugin::kCapRead | plugin::kCapChat, "capped");
        h.run("/target id 12");
        CHECK(h.target == 0);
        h.run("/myalias");
        CHECK(h.target == 0); // the rewritten line needs 'target' too
        CHECK(printed_part(h, "capped: /target needs the server's 'target' permission"));
        // A rewrite it may run goes, once.
        const std::size_t sent = h.sent.size();
        h.run("/mysay");
        REQUIRE(h.sent.size() == sent + 1);
        CHECK(h.sent.back() == "/say from the alias");
        // ${} is expanded once, before the rewrite, as before.
        h.run("/say ${Me.PctHPs}");
        CHECK(h.sent.back() == "/say 75");
    }
    h.run("/myalias"); // the player: anything
    CHECK(h.target == 12);
}

namespace {

// An ImGui context with a frame open, for ScriptHost::imgui().
struct ImGuiFrame {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiFrame() {
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        io.DisplaySize = ImVec2(800, 600);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
    }
    ~ImGuiFrame() {
        ImGui::Render();
        ImGui::DestroyContext(ctx);
    }
};

} // namespace

TEST_CASE("MQ Lua: TextColored keeps literal percentages in both overloads, and paused windows stop drawing") {
    Host h;
    h.write("color.lua", R"(
local mq = require('mq')
local color = {1, 0, 1, 0.5}
ui.TextColored = function(r, g, b, a, text)
    assert(r == 1 and g == 0 and b == 1 and a == 0.5)
    print(text)
end
mq.imgui.init('Color', function()
    ImGui.TextColored(color, '99%')
    ImGui.TextColored(1, 0, 1, 0.5, '100%')
    ImGui.TextColored(color, '%d%% %s', 50, 'full')
    ImGui.TextColored(1, 0, 1, 0.5, '%s %d', 'value', 42)
    ImGui.TextColored(color, 'vector %s', nil)
    ImGui.TextColored(1, 0, 1, 0.5, 'numeric %s', nil)
    assert(not pcall(mq.delay, 0))
end)
mq.delay(10000)
)");
    REQUIRE(h.scripts->run("color", {}));
    h.pulses(1);
    REQUIRE(h.scripts->draws_every_refresh());
    REQUIRE(h.scripts->pause("color", true));
    CHECK_FALSE(h.scripts->draws_every_refresh());
    ImGuiFrame frame;
    h.scripts->imgui();
    CHECK_FALSE(h.printed_line("99%"));
    REQUIRE(h.scripts->pause("color", false));
    h.scripts->imgui();
    CHECK(h.printed_line("99%"));
    CHECK(h.printed_line("100%"));
    CHECK(h.printed_line("50% full"));
    CHECK(h.printed_line("value 42"));
    CHECK(h.printed_line("vector nil"));
    CHECK(h.printed_line("numeric nil"));
    CHECK(h.scripts->running("color"));
    REQUIRE(h.scripts->stop("color"));
    CHECK_FALSE(h.scripts->draws_every_refresh());
}

TEST_CASE("MQ Lua: os.execute opens only a link, only on the player's click in the script's window") {
    Host h;
    h.write("links.lua", R"(
local mq = require('mq')
print('none', os.execute())
print('cmd', os.execute('del /q *.*'))
print('file', os.execute('start "" "file:///C:/x"'))
print('local', os.execute('xdg-open http://127.0.0.1/'))
print('outside', os.execute('start "" "https://example.org/a"'))
local frame = 0
mq.imgui.init('Links', function()
    frame = frame + 1
    ImGui.SetNextWindowPos(10, 10)
    ImGui.SetNextWindowSize(200, 100)
    ImGui.Begin('Links')
    ImGui.Text('a link')
    print('click' .. frame, os.execute('start "" "https://example.org/lazbis"'))
    if frame == 2 then print('again', os.execute('explorer https://example.org/b')) end
    ImGui.End()
end)
mq.delay(100000)
)");
    REQUIRE(h.scripts->run("links", {}));
    h.pulses(1);
    {
        ImGuiFrame f;
        h.scripts->imgui(); // no click: refused
        ImGui::Render();
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(60, 60); // inside the window (10, 10, 200 x 100)
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        ImGui::NewFrame();
        h.scripts->imgui(); // the click: opens, once
    }
    CHECK(h.printed_line("none false"));
    CHECK(h.printed_line("cmd nil os.execute: Hailstone runs no commands; only a link to open"));
    CHECK(h.printed_line("file nil os.execute: only an http(s) page off this computer and its network opens"));
    CHECK(h.printed_line("local nil os.execute: only an http(s) page off this computer and its network opens"));
    CHECK(h.printed_line("outside nil os.execute: a link opens only on the player's click in the script's window"));
    CHECK(h.printed_line("click1 nil os.execute: a link opens only on the player's click in the script's window"));
    CHECK(h.printed_line("click2 true exit 0"));
    CHECK(h.printed_line("again nil os.execute: one link a click"));
    CHECK(h.links == std::vector<std::string>{"https://example.org/lazbis"});

    // Without the server's 'web' permission: never.
    Host noweb(plugin::kCapRead | plugin::kCapUi);
    noweb.write("w.lua", "print('noweb', os.execute('start \"\" \"https://example.org/\"'))\n");
    REQUIRE(noweb.scripts->run("w", {}));
    noweb.pulses(1);
    CHECK(noweb.printed_line("noweb nil os.execute: opening a link needs the server's 'web' permission"));
    CHECK(noweb.links.empty());
}

TEST_CASE("MQ Lua: a script's tables cannot have __gc; nothing it registers outlives it") {
    Host h;
    h.write("gc.lua", R"(
local mq = require('mq')
print('gc', pcall(setmetatable, {}, {__gc = function() mq.bind('/late', function() end) end}))
print('plain', getmetatable(setmetatable({}, {__index = {x = 1}})).__index.x)
-- A TLO value's metatable has a __gc of its own; a script cannot reach it to swap that out.
print('tlometa', type(getmetatable(mq.TLO.Me)), getmetatable(mq.TLO.Me))
print('tloset', pcall(function() getmetatable(mq.TLO.Me).__gc = function() end end))
mq.bind('/early', function() end)
mq.delay(100000)
)");
    REQUIRE(h.scripts->run("gc", {}));
    h.pulses(1);
    CHECK(printed_part(h, "gc false"));
    CHECK(printed_part(h, "a script's tables cannot have __gc"));
    CHECK(h.printed_line("plain 1"));
    CHECK(h.printed_line("tlometa string mq.TLO"));
    CHECK(printed_part(h, "tloset false"));
    CHECK(h.hooks.has_command("/early"));
    h.run("/lua stop gc");
    CHECK_FALSE(h.scripts->running("gc"));
    // A finalizer at the close would have bound /late as the client's own, holding the freed script.
    CHECK_FALSE(h.hooks.has_command("/late"));
    CHECK_FALSE(h.hooks.has_command("/early"));
}

TEST_CASE("MQ Lua: ImGui.SetNextWindowSizeConstraints takes MQ's two ImVec2 as well as four numbers") {
    ImGuiFrame frame;
    Host h;
    h.write("sz.lua", R"(
local mq = require('mq')
mq.imgui.init('Sizes', function()
    ImGui.SetNextWindowSizeConstraints(ImVec2(100, 50), ImVec2(400, 300))
    ImGui.SetNextWindowSize(1000, 10, ImGuiCond.Always)
    ImGui.Begin('Vec')
    local w, h = ImGui.GetWindowSize()
    print('vec ' .. math.floor(w) .. ' ' .. math.floor(h))
    ImGui.End()
    ImGui.SetNextWindowSizeConstraints(120, 60, 200, 90)
    ImGui.SetNextWindowSize(10, 1000, ImGuiCond.Always)
    ImGui.Begin('Num')
    w, h = ImGui.GetWindowSize()
    print('num ' .. math.floor(w) .. ' ' .. math.floor(h))
    ImGui.End()
end)
mq.delay(100000)
)");
    REQUIRE(h.scripts->run("sz", {}));
    h.pulses(1);
    h.scripts->imgui();
    CHECK(h.printed_line("vec 400 50"));
    CHECK(h.printed_line("num 120 90"));
    CHECK(h.scripts->running("sz"));
}

TEST_CASE("MQ Lua: a window that destroys itself and fails names itself; the others still draw") {
    ImGuiFrame frame;
    Host h;
    h.write("w.lua", R"(
local mq = require('mq')
mq.imgui.init('A', function() mq.imgui.destroy('A') error('x') end)
mq.imgui.init('B', function() print('drew B') end)
mq.delay(100000)
)");
    REQUIRE(h.scripts->run("w", {}));
    h.pulses(1);
    h.scripts->imgui();
    CHECK(printed_part(h, "window A: "));
    CHECK(h.printed_line("drew B") == false); // the error ends the script: B is not drawn after it
    CHECK_FALSE(h.scripts->running("w"));

    // Destroying another window skips it; the rest are drawn this frame.
    h.write("v.lua", R"(
local mq = require('mq')
mq.imgui.init('A', function() print('drew A') mq.imgui.destroy('B') end)
mq.imgui.init('B', function() print('drew B') end)
mq.imgui.init('C', function() print('drew C') end)
mq.delay(100000)
)");
    REQUIRE(h.scripts->run("v", {}));
    h.pulses(1);
    h.scripts->imgui();
    CHECK(h.printed_line("drew A"));
    CHECK_FALSE(h.printed_line("drew B"));
    CHECK(h.printed_line("drew C"));
    CHECK(h.scripts->running("v"));
}

TEST_CASE("MQ Lua: a window that never returns is stopped, also after a hook ran on the script's state") {
    ImGuiFrame frame;
    // A 200 ms limit for the test (kRunawayMs, 5 s, in the game): the hook's own 50 ms must not be left in place.
    Host h(plugin::kCapAll, nullptr, 200);
    h.write("spinwin.lua", R"(
local mq = require('mq')
hailstone.on_packet('zone', 'in', 0x7e57, function() return false end)
mq.imgui.init('Spin', function() while true do end end)
mq.delay(100000)
)");
    REQUIRE(h.scripts->run("spinwin", {}));
    h.pulses(1);
    net::AppPacket in(0x7e57);
    CHECK(h.hooks.packet(plugin::Stream::Zone, plugin::Direction::In, in) == plugin::Flow::Continue);
    h.scripts->imgui(); // the runaway limit, then the script ends
    CHECK(printed_part(h, "window Spin: "));
    CHECK(printed_part(h, "ran longer than 200 ms"));
    CHECK_FALSE(h.scripts->running("spinwin"));
}

TEST_CASE("MQ Lua: hailstone.server_message and on_server_message talk to a server add-on, with net") {
    Host h(plugin::kCapRead | plugin::kCapNet);
    h.write("addon.lua", R"(
local mq = require('mq')
hailstone.on_server_message('smoke_core', function(payload, addon) print('got', addon, (payload:gsub('%z', '<0>')), #payload) end)
print('sent', hailstone.server_message('smoke_core', 'ping'))
print('bad name', pcall(hailstone.server_message, '_x', ''))
print('too long', pcall(hailstone.server_message, 'a', string.rep('x', 8193)))
mq.delay(100000)
)");
    REQUIRE(h.scripts->run("addon", {}));
    h.pulses(1);
    CHECK(h.printed_line("sent true"));
    CHECK(printed_part(h, "bad name false"));
    CHECK(printed_part(h, "too long false"));
    REQUIRE(h.packets.size() == 1);
    CHECK(h.packets[0].first == plugin::Stream::Zone);
    auto out = net::decode_addon_message(h.packets[0].second);
    REQUIRE(out);
    CHECK(out->addon == "smoke_core");
    CHECK(out->payload == "ping");

    // Only the named add-on's messages reach the handler; the packet goes on to the others.
    auto other = net::encode(net::AddonMessage{"other", "no"});
    auto mine = net::encode(net::AddonMessage{"smoke_core", std::string("po\0ng", 5)});
    CHECK(h.hooks.packet(plugin::Stream::Zone, plugin::Direction::In, *other) == plugin::Flow::Continue);
    CHECK(h.hooks.packet(plugin::Stream::Zone, plugin::Direction::In, *mine) == plugin::Flow::Continue);
    CHECK_FALSE(printed_part(h, "got other"));
    CHECK(h.printed_line("got smoke_core po<0>ng 5")); // the NUL arrives

    // Without net both are refused.
    Host n(plugin::kCapRead);
    n.write("nonet.lua", R"(
print('send', pcall(hailstone.server_message, 'smoke_core', 'x'))
print('on', pcall(hailstone.on_server_message, 'smoke_core', function() end))
)");
    REQUIRE(n.scripts->run("nonet", {}));
    n.pulses(1);
    CHECK(printed_part(n, "send false"));
    CHECK(printed_part(n, "on false"));
    CHECK(n.packets.empty());
}

TEST_CASE("MQ Lua: UCS checks the exact topic and payload before sending, with no chat fallback") {
    Host h(plugin::kCapRead | plugin::kCapChat | plugin::kCapEvents);
    h.write("send.lua", R"(
local client = require('hailstone')
print('status', client.ucs_status())
print('valid', client.ucs_send('a.1-x_y', string.rep('~', 180)))
print('badtopic', client.ucs_send('test\0suffix', 'hello'))
print('badtype', client.ucs_send('test', 42))
print('empty', client.ucs_send('test', ''))
print('long', client.ucs_send('test', string.rep('a', 181)))
print('control', client.ucs_send('test', 'one\ntwo'))
print('case', client.ucs_subscribe('Test', function() end))
print('length', client.ucs_subscribe(string.rep('a', 33), function() end))
)");
    REQUIRE(h.scripts->run("send", {}));
    h.finish("send");
    CHECK(h.printed_line("status offline"));
    CHECK(h.printed_line("valid false offline"));
    CHECK(h.printed_line("badtopic false invalid topic"));
    for (const auto* tag : {"badtype", "empty", "long", "control"})
        CHECK(h.printed_line(std::string(tag) + " false invalid payload"));
    CHECK(h.printed_line("case false invalid topic"));
    CHECK(h.printed_line("length false invalid topic"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
    h.connection = h.world.conn.get();
    REQUIRE(h.scripts->run("send", {}));
    h.finish("send");
    CHECK(h.printed_line("status idle"));
    CHECK(h.printed_line("valid false idle"));
    CHECK(h.sent.empty());
    CHECK(h.packets.empty());
}

TEST_CASE("MQ Lua: a chat command ban disables both named and default UCS channels") {
    Host h;
    h.connection = h.world.conn.get();
    net::GameConnectionTestAccess::set_server_rules(
        *h.connection, plugin::parse_server_cfg("[commands]\nblock=/chat\n"));
    h.write("blocked.lua", R"(
local hs = require('hailstone')
assert(hs.ucs_channel('Team1'))
print('status', hs.ucs_status())
print('send', hs.ucs_send('ready', 'one'))
assert(hs.ucs_channel('Team1', true))
print('manual', hs.ucs_status())
assert(hs.ucs_channel(''))
print('default', hs.ucs_status())
)");
    REQUIRE(h.scripts->run("blocked", {}));
    h.finish("blocked");
    CHECK(h.printed_line("status disabled"));
    CHECK(h.printed_line("send false disabled"));
    CHECK(h.printed_line("manual disabled"));
    CHECK(h.printed_line("default disabled"));
    CHECK(h.sent.empty());
    CHECK(h.packets.empty());
}

TEST_CASE("MQ Lua: UCS channel choices are local to a script and move its existing subscriptions") {
    Host h;
    h.write("team.lua", R"(
local hs = require('hailstone')
local mq = require('mq')
assert(hs.ucs_channel('Team1', false))
local function received(sender, data, topic) print('team', data, topic) end
assert(hs.ucs_subscribe('ready', received))
assert(hs.ucs_subscribe('plan', received))
mq.bind('/ucsfixture', function(name, mode)
    assert(hs.ucs_channel(name == 'default' and '' or name, mode == 'manual'))
end)
)");
    h.write("world.lua", R"(
assert(hailstone.ucs_subscribe('ready', function(sender, data) print('world', data) end))
)");
    REQUIRE(h.scripts->run("team", {}));
    REQUIRE(h.scripts->run("world", {}));
    h.pulses(2);
    h.hooks.ucs("Tara", "ready", "alpha", "TEAM1");
    h.hooks.ucs("Tara", "ready", "beta", "hsaddons");
    h.run("/ucsfixture team1 auto"); // same choice preserves pending messages
    h.pulses(2);
    CHECK(h.printed_line("team alpha ready"));
    CHECK(h.printed_line("world beta"));
    CHECK_FALSE(printed_part(h, "team beta"));
    CHECK_FALSE(printed_part(h, "world alpha"));

    h.hooks.ucs("Tara", "plan", "stale1", "Team1");
    h.run("/ucsfixture Team2 manual");
    h.hooks.ucs("Tara", "ready", "stale2", "Team1");
    h.hooks.ucs("Tara", "plan", "gamma", "Team2");
    h.hooks.ucs("Tara", "ready", "delta", "Team2");
    h.pulses(3);
    CHECK(h.printed_line("team gamma plan"));
    CHECK(h.printed_line("team delta ready"));
    h.hooks.ucs("Tara", "ready", "stale3", "Team2");
    h.run("/ucsfixture Team2 auto"); // changing membership mode also clears the old queue
    h.pulses(1);
    h.run("/ucsfixture default auto");
    h.hooks.ucs("Tara", "ready", "stale4", "Team2");
    h.hooks.ucs("Tara", "ready", "again", "HSAddons");
    h.pulses(2);
    CHECK_FALSE(printed_part(h, "stale"));
    CHECK(h.printed_line("team again ready"));
    CHECK(h.printed_line("world again"));
    CHECK(h.sent.empty());
}

TEST_CASE("MQ Lua: UCS rejects invalid channels and modes without changing the selected channel") {
    Host h(plugin::kCapEvents);
    h.write("choose.lua", R"(
local hs = require('hailstone')
assert(hs.ucs_channel(string.rep('x', 24), false))
assert(hs.ucs_channel('Team1', true))
for _, name in ipairs({42, false, '1Team', 'Two Names', 'Team1:extra', 'a\0b', string.rep('x', 25)}) do
    local ok, why = hs.ucs_channel(name, false)
    assert(not ok and why == 'invalid channel')
end
assert(not hs.ucs_channel('', true))
assert(not hs.ucs_channel(nil, false))
assert(not hs.ucs_channel('Other', 'false'))
assert(not hs.ucs_channel('Other', true, 'extra'))
assert(hs.ucs_subscribe('ready', function(sender, data) print('selected', data) end))
)");
    REQUIRE(h.scripts->run("choose", {}));
    h.pulses(2);
    REQUIRE(h.hooks.ucs_routes().size() == 1);
    CHECK(h.hooks.ucs_routes().front().channel == "Team1");
    CHECK(h.hooks.ucs_routes().front().joined_only);
    h.hooks.ucs("Tara", "ready", "custom", "Team1");
    h.hooks.ucs("Tara", "ready", "default");
    h.pulses(2);
    CHECK(h.printed_line("selected custom"));
    CHECK_FALSE(h.printed_line("selected default"));
}

TEST_CASE("MQ Lua: UCS callbacks run on pulse, support replacement and can unsubscribe themselves") {
    Host h(plugin::kCapRead | plugin::kCapEvents);
    h.write("listen.lua", R"(
local client = require('hailstone')
local function receive(sender, payload, topic)
    print('received', sender, payload, topic)
    print('callback send', pcall(client.ucs_send, topic, 'reply'))
    assert(client.ucs_subscribe(topic, nil))
end
assert(client.ucs_subscribe('party', function() error('replaced') end))
assert(client.ucs_subscribe('party', receive))
assert(client.ucs_subscribe('cures', receive))
print('send', pcall(client.ucs_send, 'party', 'x'))
)");
    REQUIRE(h.scripts->run("listen", {}));
    h.pulses(1);
    CHECK(printed_part(h, "send false"));
    REQUIRE(h.hooks.has_ucs_hooks());
    h.allow_unlisted(plugin::kCapAll); // existing callbacks keep the registration's capability ceiling
    h.scripts->policy_changed();
    h.hooks.ucs("Alyx", "party.alt", "unrelated");
    h.hooks.ucs("Alyx", "party", "next");
    h.hooks.ucs("Alyx", "party", "stale");
    CHECK_FALSE(printed_part(h, "received "));
    h.pulses(3);
    CHECK(h.printed_line("received Alyx next party"));
    CHECK(printed_part(h, "callback send false"));
    CHECK_FALSE(printed_part(h, "stale"));
    CHECK_FALSE(printed_part(h, "unrelated"));
    CHECK(h.hooks.has_ucs_hooks());
    h.hooks.ucs("Rynn", "cures", "ready");
    h.pulses(1);
    CHECK(h.printed_line("received Rynn ready cures"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
}

TEST_CASE("MQ Lua: UCS listeners and queued messages respect pause, policy and script lifetime") {
    Host h(plugin::kCapRead | plugin::kCapChat);
    h.write("denied.lua", R"(
print('listen', pcall(hailstone.ucs_subscribe, 'raid', function() end))
print('channel', pcall(hailstone.ucs_channel, 'Team1', false))
)");
    REQUIRE(h.scripts->run("denied", {}));
    h.finish("denied");
    CHECK(printed_part(h, "listen false"));
    CHECK(printed_part(h, "channel false"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
    h.allow_unlisted(plugin::kCapAll);
    h.write("policy.lua", R"(
assert(hailstone.ucs_subscribe('raid', function(sender, data) print('message', sender, data) end))
require('mq').delay(100000)
)");
    REQUIRE(h.scripts->run("policy", {}));
    h.pulses(1);
    REQUIRE(h.hooks.has_ucs_hooks());
    h.hooks.ucs("Tara", "raid", "stale1");
    REQUIRE(h.scripts->pause("policy", true));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
    REQUIRE(h.scripts->pause("policy", false));
    h.hooks.ucs("Tara", "raid", "stale2");
    h.allow_unlisted(plugin::kCapRead);
    h.scripts->policy_changed();
    CHECK_FALSE(h.hooks.has_ucs_hooks());
    h.hooks.ucs("Tara", "raid", "stale3");
    h.allow_unlisted(plugin::kCapAll);
    h.scripts->policy_changed();
    h.hooks.ucs("Tara", "raid", "stale4");
    h.scripts->policy_changed(); // channel policy can change with the same capabilities
    h.hooks.ucs("Tara", "raid", "current");
    h.pulses(4);
    CHECK_FALSE(printed_part(h, "message Tara stale"));
    CHECK(h.printed_line("message Tara current"));
    CHECK(h.scripts->stop("policy"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
}

TEST_CASE("MQ Lua: UCS bounds subscriptions, pending deliveries and work per pulse") {
    Host h;
    h.write("limit.lua", R"(
local function report(_, data) print('item', data) end
for i = 1, 16 do assert(hailstone.ucs_subscribe('test' .. i, report)) end
print('limit', hailstone.ucs_subscribe('more', report))
assert(hailstone.ucs_subscribe('test1', report))
)");
    REQUIRE(h.scripts->run("limit", {}));
    h.pulses(2);
    REQUIRE(h.printed_line("limit false too many topics"));
    for (int i = 1; i <= 40; ++i) h.hooks.ucs("Alyx", "test1", std::to_string(i));
    h.pulses(1);
    CHECK(h.printed_line("item 1"));
    CHECK_FALSE(h.printed_line("item 9"));
    h.pulses(32);
    CHECK(h.printed_line("item 32"));
    CHECK_FALSE(h.printed_line("item 33"));
    CHECK(h.scripts->stop("limit"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
}

TEST_CASE("MQ Lua: a social cannot subscribe or send through the add-on UCS service") {
    Host h(0);
    allow_buttons(h, plugin::ButtonMode::Full, plugin::kCapAll);
    REQUIRE(h.scripts->press_button(press(R"(
print('limit', pcall(hailstone.set_addon_ucs_per_minute, 1000))
print('channel', hailstone.ucs_channel('Team1', false))
print('listen', hailstone.ucs_subscribe('demo', function() end))
print('send', hailstone.ucs_send('demo', 'hello'))
)")));
    // Even a full social is never granted extend. Check the permission error before the other calls.
    CHECK(printed_part(h, "limit false"));
    CHECK(printed_part(h, "hailstone.set_addon_ucs_per_minute needs the server's 'extend' permission"));
    CHECK(h.printed_line("channel false script only"));
    CHECK(h.printed_line("listen false script only"));
    CHECK(h.printed_line("send false script only"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
}

TEST_CASE("MQ Lua: mq.delay takes math.huge and huge text as a long wait, and NaN as a bad time") {
    Host h;
    h.write("d.lua", R"(
local mq = require('mq')
print('huge', mq._delay_ms(math.huge), mq._delay_ms(-math.huge), mq._delay_ms(1e300), mq._delay_ms('1e300s'))
print('int', mq._delay_ms(math.maxinteger), mq._delay_ms(1500), mq._delay_ms('2s'), mq._delay_ms(2.9))
print('nan', pcall(mq._delay_ms, 0/0))
print('nantext', pcall(mq._delay_ms, 'nan'))
print('inftext', mq._delay_ms('inf'))
print('tloint', mq.TLO.Int('nan')(), mq.TLO.Int('1e300')(), mq.TLO.Int('-inf')(), mq.TLO.Int('7.9')())
mq.delay(math.huge)
print('never')
)");
    REQUIRE(h.scripts->run("d", {}));
    h.pulses(3, 1000);
    CHECK(h.printed_line("huge 9000000000000000 -9000000000000000 9000000000000000 9000000000000000"));
    CHECK(h.printed_line("int 9000000000000000 1500 2000 2"));
    CHECK(printed_part(h, "nan false"));
    CHECK(printed_part(h, "nantext false"));
    CHECK(h.printed_line("inftext 9000000000000000"));
    CHECK(h.printed_line("tloint nil nil nil 7"));
    CHECK_FALSE(h.printed_line("never"));
    CHECK(h.scripts->running("d"));
}

TEST_CASE("MQ Lua: mq.event's patterns, as MQ's: wildcards, arguments by number, case, links, |${...}|") {
    Host h;
    h.write("ev.lua", R"(
local mq = require('mq')
mq.event('slain', '#*#You have slain #1#!#*#', function(line, who) print('slain', who) end)
mq.event('hits', '#2# hits #1# for #3# points.', function(line, a, b, c) print('hits', a, b, c) end)
mq.event('gap', 'gap #3# #1#', function(line, a, b, c) print('gap', a, b == '' and '(empty)' or b, c) end)
mq.event('lit', '(1+1) = [#1#]', function(line, v) print('lit', v) end)
mq.event('hash', '##a## #1#', function(line, v) print('hash', v) end)
mq.event('waves', '#1# waves', function(line, who) print('waves', who, line) end)
mq.event('raw', '#1# nods', function(line, who) print('raw', #who) end, {keepLinks = true})
mq.event('me', 'hello |${String[Soandso]}|', function(line) print('me', line) end)
mq.event('any', '#*#', function(line) if #line > 100 then print('long', #line) end end)
while true do mq.doevents() mq.delay(10) end
)");
    REQUIRE(h.scripts->run("ev", {}));
    h.pulses(1);
    const std::string link_bob = "\x12" "1Bob\x12";
    for (const std::string& text : {std::string("You have slain a rat!"), std::string("A GNOLL HITS you FOR 12 POINTS."),
                                   std::string("gap x y"), std::string("(1+1) = [2]"), std::string("#a# x y"),
                                   std::string("(1+1) = 2"), link_bob + " waves", link_bob + " nods",
                                   std::string("Hello SOANDSO"), std::string(3000, 'z')}) {
        plugin::ChatLine line{text, 0, 0};
        h.hooks.chat(line);
    }
    h.pulses(2, 10);
    CHECK(h.printed_line("slain a rat"));
    CHECK(h.printed_line("hits you A GNOLL 12")); // case ignored, arguments by number
    CHECK(h.printed_line("gap y (empty) x"));      // a number the pattern lacks: ""
    CHECK(h.printed_line("lit 2"));
    CHECK(h.printed_line("hash x y"));
    CHECK(h.printed_line("waves Bob Bob waves")); // the link shown as its text, in the line too
    CHECK(h.printed_line("raw " + std::to_string(link_bob.size()))); // keepLinks: the tag as it came
    CHECK(h.printed_line("me Hello SOANDSO"));     // |${...}| read when the line came
    for (const auto& l : h.printed) CHECK(l.find("long") == std::string::npos); // 2048 bytes or more: no events
}

TEST_CASE("Lua socials: a dry run does nothing but note commands and waits") {
    Host h(0);
    allow_buttons(h, plugin::ButtonMode::Full, plugin::kCapAll & ~plugin::kCapPackets);
    int window_actions = 0;
    h.ctx.window_act = [&](std::string_view, std::string_view, std::string_view) {
        ++window_actions;
        return true;
    };
    auto d = h.scripts->dry_run_button(press(R"(
mq.cmd('/sit')
mq.cmd('/invoke ${Window[InventoryWindow].DoOpen}')
mq.TLO.Window('InventoryWindow').DoClose()
print('bind', pcall(mq.bind, '/drybind', function() end))
print('event', pcall(mq.event, 'e', '#*#', function() end))
print('window', pcall(mq.imgui.init, 'w', function() end))
print('pickle', pcall(mq.pickle, 'dry.lua', {a = 1}))
print('ability', pcall(hailstone.use_ability, 'skill', 'Taunt'))
print('read', mq.TLO.Me.Level())
)"));
    CHECK(d.ok);
    REQUIRE(d.lines.size() == 2);
    CHECK(d.lines[0] == "/sit");
    CHECK(d.lines[1] == "/invoke NULL");
    CHECK(window_actions == 0);
    CHECK(h.sent.empty());
    for (const char* what : {"bind false", "event false", "window false", "pickle false", "ability false"}) {
        INFO(what);
        bool refused = false;
        for (const auto& l : h.printed)
            refused |= l.rfind(what, 0) == 0 && l.find("does nothing in a dry run") != std::string::npos;
        CHECK(refused);
    }
    CHECK(h.printed_line("read 50"));
    CHECK_FALSE(h.hooks.has_command("/drybind"));
    std::error_code ec;
    bool written = false;
    for (auto it = fs::recursive_directory_iterator(h.world.dir, ec); !ec && it != fs::recursive_directory_iterator(); ++it)
        written |= it->path().filename() == "dry.lua";
    CHECK_FALSE(written);
    // A real press still does it.
    CHECK(h.scripts->press_button(press(R"(
mq.bind('/drybind', function() end)
mq.TLO.Window('InventoryWindow').DoOpen()
)")));
    CHECK(h.hooks.has_command("/drybind"));
    CHECK(window_actions == 1);
}

TEST_CASE("MQ Lua: caps_of is list()'s caps for a running or paused script, 0 for any other name") {
    Host h(plugin::kCapRead | plugin::kCapCommands);
    h.write("c.lua", "require('mq').delay(100000)\n");
    REQUIRE(h.scripts->run("c", {}));
    h.pulses(1);
    CHECK(h.scripts->caps_of("c") == (plugin::kCapRead | plugin::kCapCommands));
    REQUIRE(h.scripts->list().size() == 1);
    CHECK(h.scripts->caps_of("c") == h.scripts->list()[0].caps);
    h.scripts->pause("c", true);
    CHECK(h.scripts->caps_of("c") == (plugin::kCapRead | plugin::kCapCommands));
    CHECK(h.scripts->caps_of("C") == 0u); // the tag's name exactly, as plugin_caps compared it
    CHECK(h.scripts->caps_of("other") == 0u);
    h.scripts->stop("c");
    CHECK(h.scripts->caps_of("c") == 0u);
}

TEST_CASE("MQ Lua: a window that starts and stops other scripts while the list is drawn") {
    ImGuiFrame frame;
    Host h;
    h.write("launch.lua", R"(
local mq = require('mq')
local frame = 0
mq.imgui.init('L', function()
  frame = frame + 1
  if frame == 1 then mq.cmd('/lua stop b') end
  if frame == 2 then mq.cmd('/lua run d') mq.cmd('/lua run e') end
end)
mq.delay(100000)
)");
    for (const char* n : {"b", "c", "d", "e"})
        h.write(std::string(n) + ".lua", std::string("local mq = require('mq') mq.imgui.init('") + n +
                                             "', function() print('drew " + n + "') end) mq.delay(100000)\n");
    REQUIRE(h.scripts->run("launch", {}));
    REQUIRE(h.scripts->run("b", {}));
    REQUIRE(h.scripts->run("c", {}));
    h.pulses(1);
    h.scripts->imgui(); // the stop removes nothing from the list being drawn
    CHECK_FALSE(h.scripts->running("b"));
    CHECK(h.scripts->running("c"));
    CHECK(h.printed_line("drew c"));
    CHECK_FALSE(h.printed_line("drew b"));
    std::size_t listed = 0;
    for (const auto& i : h.scripts->list()) listed += i.name == "b";
    CHECK(listed == 0); // reaped once the walk ended
    h.scripts->imgui(); // two more scripts while the list is walked
    CHECK(h.scripts->running("d"));
    CHECK(h.scripts->running("e"));
    h.pulses(1);
    h.scripts->imgui();
    CHECK(h.printed_line("drew d"));
    CHECK(h.printed_line("drew e"));
}

TEST_CASE("MQ Lua: a bind that runs its own command is stopped, not left to overflow the stack") {
    Host h;
    h.write("loop.lua", "local mq = require('mq') mq.bind('/loopme', function() mq.cmd('/loopme') end) mq.delay(100000)\n");
    h.write("other.lua", "local mq = require('mq') mq.delay(100000)\n");
    REQUIRE(h.scripts->run("loop", {}));
    REQUIRE(h.scripts->run("other", {}));
    h.pulses(1);
    h.run("/loopme");
    CHECK(printed_part(h, "ran each other more than 16 deep"));
    h.pulses(1);
    CHECK_FALSE(h.scripts->running("loop"));
    CHECK(h.scripts->running("other"));
}

TEST_CASE("MQ Lua: a bind's command with too many words is refused; the script runs on") {
    Host h;
    h.write("words.lua", "local mq = require('mq') mq.bind('/words', function(...) print('words', select('#', ...)) end)"
                         " mq.cmd('/words' .. string.rep(' w', 1001)) mq.cmd('/words a b') mq.delay(100000)\n");
    REQUIRE(h.scripts->run("words", {}));
    h.pulses(2);
    CHECK(printed_part(h, "too many words for its bind (1001) is refused"));
    CHECK(printed_part(h, "words 2"));
    CHECK(h.scripts->running("words"));
}

TEST_CASE("MQ Lua: the frame's pause never yields a coroutine the script made itself") {
    Host h;
    // Each producer runs well past the 3 ms slice between its yields.
    h.write("gen.lua", R"(
local mq = require('mq')
local function spin() local t = os.clock() while os.clock() - t < 0.02 do end end
local gen = coroutine.wrap(function() spin() coroutine.yield('done') end)
print('got', gen())
local n = 0
for v in coroutine.wrap(function() for i = 1, 3 do spin() coroutine.yield(i) end end) do n = n + v end
print('sum', n)
)");
    REQUIRE(h.scripts->run("gen", {}));
    for (int i = 0; i < 100 && h.scripts->running("gen"); ++i) h.pulses(1);
    CHECK(h.printed_line("got done"));
    CHECK(h.printed_line("sum 6"));
}

TEST_CASE("Lua socials: a `button` table with metamethods of the social's own is set raw") {
    Host h(0);
    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapAll);
    auto p = press(R"(
if state.n then print('pressed', rawget(button, 'presses')) end
state.n = 1
button = setmetatable({}, {__newindex = function() error('x') end, __index = function() error('y') end})
)");
    REQUIRE(h.scripts->press_button(p));
    REQUIRE(h.scripts->press_button(p)); // set_button writes past __newindex, where an error could only abort
    CHECK(h.printed_line("pressed 2"));
}

TEST_CASE("MQ Lua: a script that ends with its heap full is stopped with its error, not an abort") {
    Host h;
    // Fills the 256 MB heap to within a few bytes, every byte reachable, then fails: the host's traceback needs memory.
    h.write("full.lua", R"(
local h
local n = 4096
while n >= 1 do
  pcall(function() while true do h = {h, string.rep('x', n)} end end)
  n = n // 2
end
pcall(function() while true do h = {h} end end)
error('bye')
)");
    REQUIRE(h.scripts->run("full", {}));
    for (int i = 0; i < 20000 && h.scripts->running("full"); ++i) h.pulses(1);
    CHECK_FALSE(h.scripts->running("full"));
    CHECK(printed_part(h, "[Lua] full ended with an error"));
}

TEST_CASE("MQ Lua: a script's error is logged once, with its traceback") {
    Host h;
    h.write("logonce.lua", "error('logonce: the one failure')\n");
    REQUIRE(h.scripts->run("logonce", {}));
    for (int i = 0; i < 10 && h.scripts->running("logonce"); ++i) h.pulses(1);
    CHECK_FALSE(h.scripts->running("logonce"));
    CHECK(printed_part(h, "[Lua] logonce ended with an error"));
    char recent[16 * 200 + 1];
    const std::size_t n = log::copy_recent_lines(recent, sizeof recent);
    const std::string_view lines(recent, n);
    std::size_t count = 0;
    for (std::size_t at = lines.find("logonce: the one failure"); at != std::string_view::npos;
         at = lines.find("logonce: the one failure", at + 1))
        ++count;
    CHECK(count == 1);
    CHECK(lines.find("stack traceback") != std::string_view::npos);
}

namespace {
bool printed_with(const Host& h, const std::string& start, const std::string& part) {
    return std::any_of(h.printed.begin(), h.printed.end(), [&](const std::string& l) {
        return l.rfind(start, 0) == 0 && l.find(part) != std::string::npos;
    });
}
std::size_t count_part(const std::vector<std::string>& lines, const std::string& part) {
    return static_cast<std::size_t>(
        std::count_if(lines.begin(), lines.end(), [&](const std::string& l) { return l.find(part) != std::string::npos; }));
}
} // namespace

TEST_CASE("MQ Lua: mq.event holds a script's events, patterns and names to their limits") {
    Host h;
    h.write("ev.lua", R"(
local mq = require('mq')
local fn = function() end
print('long', pcall(mq.event, 'x', string.rep('a', 1025), fn))
print('name', pcall(mq.event, string.rep('n', 257), 'a', fn))
print('max', pcall(mq.event, 'y', string.rep('a', 1024), fn))
for i = 1, 255 do mq.event('e' .. i, 'p' .. i, fn) end
print('more', pcall(mq.event, 'z', 'q', fn))
print('again', pcall(mq.event, 'e1', 'the same name', fn))
)");
    REQUIRE(h.scripts->run("ev", {}));
    // The scripts pause after kSliceMs of real time, and 255 events can take longer in a sanitizer build: pulse until
    // the script's last line, not once.
    for (int i = 0; i < 500 && !printed_with(h, "again ", ""); ++i) h.pulses(1);
    CHECK(printed_with(h, "long false", "a pattern is at most 1024 bytes"));
    CHECK(printed_with(h, "name false", "a name is at most 256 bytes"));
    CHECK(h.printed_line("max true"));
    CHECK(printed_with(h, "more false", "a script has at most 256 events"));
    CHECK(h.printed_line("again true")); // replacing one is no new event

    Host t;
    t.write("ev.lua", R"(
local mq = require('mq')
for i = 1, 32 do mq.event('b' .. i, string.rep('b', 1024), function() end) end
print('total', pcall(mq.event, 'b33', 'x', function() end))
print('smaller', pcall(mq.event, 'b1', 'x', function() end))
)");
    REQUIRE(t.scripts->run("ev", {}));
    for (int i = 0; i < 500 && !printed_with(t, "smaller ", ""); ++i) t.pulses(1);
    CHECK(printed_with(t, "total false", "a script's patterns hold at most 32768 bytes"));
    CHECK(t.printed_line("smaller true"));
}

TEST_CASE("MQ Lua: another's line runs an event's handler with no more than that code may do") {
    Host h;
    h.write("watch.lua", R"(
local mq = require('mq')
mq.event('inv', "#1# tells you, 'invite'", function(line, who)
    mq.cmd('/sit')
    mq.delay(10)
    mq.cmd('/sit')
    print('handled', who, pcall(mq.bind, '/w2', function() end))
end)
while true do mq.doevents() mq.delay(10) end
)");
    REQUIRE(h.scripts->run("watch", {}));
    h.pulses(1);
    // A read-only add-on's print: the handler runs, but neither /sit is sent, nor before nor after its wait.
    plugin::ChatLine fake{"Bob tells you, 'invite'", 0, 0};
    fake.from_code = true;
    fake.origin_caps = plugin::kCapRead | plugin::kCapEvents;
    h.hooks.chat(fake);
    h.pulses(4, 10);
    CHECK(h.sent.empty());
    CHECK(count_part(h.printed, "/sit needs the server's 'move' permission") == 2);
    CHECK(printed_with(h, "handled Bob false", "'commands' permission"));
    // The server's line: the handler has the script's own.
    plugin::ChatLine real{"Ann tells you, 'invite'", 0, 0};
    h.hooks.chat(real);
    h.pulses(4, 10);
    CHECK(h.sent == std::vector<std::string>{"/sit", "/sit"});
    CHECK(h.printed_line("handled Ann true"));
    // A script with every capability writing it is no narrower than the handler: as the server's.
    plugin::ChatLine full{"Cid tells you, 'invite'", 0, 0};
    full.from_code = true;
    full.origin_caps = plugin::kCapAll;
    h.hooks.chat(full);
    h.pulses(4, 10);
    CHECK(h.sent.size() == 4u);
}

TEST_CASE("MQ Lua: a line written while a script's or plugin's code runs is marked as its") {
    plugin::Hooks hooks;
    net::ConnectionOptions opts;
    opts.hooks = &hooks;
    mq_test::World w("hailstone_mq_lua_origin", opts);
    std::vector<plugin::ChatLine> seen;
    hooks.on_chat(hooks.new_owner("watch"), [&](plugin::ChatLine& l) {
        seen.push_back(l);
        return plugin::Flow::Continue;
    });
    net::GameConnectionTestAccess::chat(*w.conn, "the server's");
    {
        plugin::CallerScope scope(plugin::kCapRead, "addon");
        w.conn->ui_message("the add-on's");
    }
    REQUIRE(seen.size() == 2u);
    CHECK_FALSE(seen[0].from_code);
    CHECK(seen[0].origin_caps == plugin::kCapAll);
    CHECK(seen[1].from_code);
    CHECK(seen[1].origin_caps == plugin::kCapRead);
}

TEST_CASE("MQ Lua: a bind another ran keeps its starter's capabilities after it waits") {
    Host h;
    h.write("a.lua", R"(
local mq = require('mq')
mq.bind('/dosit', function()
    mq.cmd('/sit')
    mq.delay(10)
    mq.cmd('/sit')
    print('after', pcall(mq.event, 'q', 'x', function() end))
end)
while true do mq.delay(10) end
)");
    REQUIRE(h.scripts->run("a", {}));
    h.pulses(1);
    {
        plugin::CallerScope scope(plugin::kCapCommands, "lesser");
        h.run("/dosit");
    }
    h.pulses(3, 10);
    CHECK(h.sent.empty());
    CHECK(count_part(h.printed, "/sit needs the server's 'move' permission") == 2);
    CHECK(printed_with(h, "after false", "'events' permission"));
    h.run("/dosit"); // the player's: the script's own
    h.pulses(3, 10);
    CHECK(h.sent == std::vector<std::string>{"/sit", "/sit"});
    CHECK(h.printed_line("after true"));
}

TEST_CASE("MQ Lua: /lua stop and pause reach only a script that may do no more than the caller") {
    Host h;
    h.write("big.lua", "local mq = require('mq') while true do mq.delay(10) end\n");
    REQUIRE(h.scripts->run("big", {}));
    h.pulses(1);
    {
        plugin::CallerScope scope(plugin::kCapRead | plugin::kCapCommands, "addon");
        h.run("/lua stop big");
        h.run("/lua pause big");
        h.run("/lua stop");
        h.run("/lua pause");
    }
    CHECK(h.scripts->running("big"));
    for (const auto& s : h.scripts->list())
        if (s.name == "big") CHECK(s.status == "RUNNING");
    CHECK(count_part(h.printed, "addon may not stop or pause big") == 2u);
    {
        plugin::CallerScope scope(plugin::kCapAll, "equal");
        h.run("/lua pause big");
    }
    for (const auto& s : h.scripts->list())
        if (s.name == "big") CHECK(s.status == "PAUSED");
    h.run("/lua stop big");
    CHECK_FALSE(h.scripts->running("big"));
}

TEST_CASE("MQ Lua: mq.bind does not take another script's command") {
    Host h;
    h.write("a.lua", "local mq = require('mq') mq.bind('/mine', function() print('a ran') end) while true do mq.delay(10) end\n");
    h.write("b.lua", R"(
local mq = require('mq')
print('b', pcall(mq.bind, '/mine', function() print('b ran') end))
while true do mq.delay(10) end
)");
    REQUIRE(h.scripts->run("a", {}));
    h.pulses(1);
    REQUIRE(h.scripts->run("b", {}));
    h.pulses(1);
    CHECK(printed_with(h, "b false", "/mine is lua:a's command"));
    h.run("/mine");
    h.pulses(1);
    CHECK(h.printed_line("a ran"));
    CHECK_FALSE(h.printed_line("b ran"));
}

TEST_CASE("MQ Lua: no two scripts share a config folder; an old shared name moves when it is only theirs") {
    CHECK(mq::script_folder_name("capped") == "capped");
    CHECK(mq::script_folder_name("a b") == "a b");
    CHECK(mq::script_folder_name("a_b") == "a_b");
    CHECK(mq::script_folder_name("a/b") == "a%2Fb");
    CHECK(mq::script_folder_name("50%") == "50%25");
    CHECK(mq::script_folder_name("x.") == "x%2E");
    CHECK(mq::script_folder_name("..") == ".%2E");
    CHECK(mq::script_folder_name("con") == "%63on");
    CHECK(mq::script_folder_name("caf\xc3\xa9") == "caf%C3%A9");
    CHECK(mq::script_folder_name("") == "%");

    Host h(plugin::kCapRead);
    // "a b" and "a_b" never share a folder; each is made as its script starts.
    h.write("a_b.lua", "print('a_b')\n");
    h.write("a b.lua", "local mq = require('mq') print('dir', mq.configDir)\n");
    REQUIRE(h.scripts->run("a b", {}));
    h.pulses(1);
    CHECK(h.printed_line("dir " + (h.config_dir / "a b").string()));
    CHECK(fs::is_directory(h.config_dir / "a b"));
    CHECK_FALSE(fs::exists(h.config_dir / "a_b"));
}

TEST_CASE("Lua socials: hailstone.server_dir in a dry run gives the folder and makes none") {
    Host h(0);
    plugin::Rules r;
    r.configured = true;
    r.social_mode = plugin::ButtonMode::Full;
    r.social_caps = plugin::kCapAll;
    r.social_faces = true;
    r.dir = h.world.dir / "servers" / "test";
    h.policy.set(r);
    h.scripts->policy_changed();
    auto d = h.scripts->dry_run_button(press("print('dir', hailstone.server_dir())"));
    CHECK(d.ok);
    // The social's name, "social 'Test'", written as a folder name: the quotes are kept, nothing is made.
    const fs::path dir = r.dir / "plugin-config" / "social 'Test'";
    CHECK(h.printed_line("dir " + dir.string()));
    CHECK_FALSE(fs::exists(r.dir / "plugin-config"));
    CHECK(h.scripts->press_button(press("hailstone.server_dir()")));
    CHECK(fs::is_directory(dir));
}

TEST_CASE("MQ Lua: the memory limit comes back after an error skipped a HostWork's end") {
    mq::Script s;
    alignas(mq::HostWork) unsigned char buf[sizeof(mq::HostWork)];
    {
        mq::ScriptRun run(s);
        CHECK(s.limited == 1);
        new (buf) mq::HostWork(s); // its destructor never runs, as when an error longjmps past it
        CHECK(s.limited == 0);
        mq::repair_limit(s); // the next instruction hook
        CHECK(s.limited == 1);
        new (buf) mq::HostWork(s);
    }
    CHECK(s.limited == 0); // the ScriptRun put back what it found
    mq::repair_limit(s);   // outside any run: nothing to repair
    CHECK(s.limited == 0);
    {
        mq::ScriptRun run(s);
        CHECK(s.limited == 1);
        mq::ScriptRun inner(s);
        CHECK(s.limited == 2);
    }
    CHECK(s.limited == 0);
    CHECK(s.runs == 0);
}

TEST_CASE("MQ commands: /docommand, /noparse and /squelch nest at most 16 deep; mq.cmd's line is at most 2047 bytes") {
    Host h;
    auto nest = [](int n, const std::string& tail) {
        std::string line;
        for (int i = 0; i < n; ++i) line += i % 3 == 0 ? "/docommand " : i % 3 == 1 ? "/noparse " : "/docommand ";
        return line + tail;
    };
    h.run(nest(16, "/echo deep enough"));
    CHECK(h.printed_line("deep enough"));
    h.run(nest(17, "/echo too deep"));
    CHECK_FALSE(h.printed_line("too deep"));
    CHECK(printed_part(h, "nest at most 16 deep"));
    // Without end: no stack overflow.
    std::string huge;
    for (int i = 0; i < 100000; ++i) huge += "/docommand ";
    h.run(huge + "/echo never");
    CHECK_FALSE(h.printed_line("never"));
    // Nested /noparse keeps the outer one's: the line is still not parsed after the inner one ends.
    h.run("/noparse /docommand /noparse /tell Groupie ${Me.PctHPs}");
    CHECK(h.sent.back() == "/tell Groupie ${Me.PctHPs}");

    h.write("nest.lua", R"(
local mq = require('mq')
print('long', pcall(mq.cmd, string.rep('/docommand ', 100000) .. '/echo x'))
mq.cmd(string.rep('/docommand ', 100) .. '/echo y')
mq.cmd(string.rep('/docommand ', 15) .. '/echo fits')
print('max', pcall(mq.cmd, '/echo ' .. string.rep('z', 2041)))
print('over', pcall(mq.cmd, '/echo ' .. string.rep('z', 2042)))
)");
    REQUIRE(h.scripts->run("nest", {}));
    h.pulses(1);
    CHECK(printed_part(h, "long false"));
    CHECK(printed_part(h, "mq.cmd: a command line is at most 2047 bytes"));
    CHECK_FALSE(h.printed_line("x"));
    CHECK_FALSE(h.printed_line("y"));
    CHECK(h.printed_line("fits"));
    CHECK(h.printed_line("max true"));
    CHECK(printed_part(h, "over false"));
}

TEST_CASE("MQ Lua: a runaway caught by pcall, xpcall or a coroutine of the script's own still stops it") {
    ImGuiFrame frame;
    for (const char* body : {
             "while true do pcall(function() while true do end end) end",
             "while true do xpcall(function() while true do end end, function(e) return e end) end",
             "while true do coroutine.resume(coroutine.create(function() while true do end end)) end",
             "while true do coroutine.resume(coroutine.create(function() while true do pcall(function() while true do end end) end end)) end",
             "while true do pcall(table.sort, {3, 2, 1, 4, 5}, function(a, b) while true do end end) end",
         }) {
        CAPTURE(body);
        Host h(plugin::kCapAll, nullptr, 200);
        h.write("spin.lua", std::string("local mq = require('mq')\nmq.imgui.init('Spin', function() ") + body +
                                " end)\nmq.delay(100000)\n");
        REQUIRE(h.scripts->run("spin", {}));
        h.pulses(1);
        h.scripts->imgui();
        CHECK(printed_part(h, "ran longer than 200 ms"));
        CHECK_FALSE(h.scripts->running("spin"));
    }
}

TEST_CASE("MQ Lua: pcall, xpcall and coroutine.resume still work, and mq.delay yields through pcall") {
    Host h;
    h.write("pc.lua", R"(
local mq = require('mq')
print('p', pcall(function(a, b) return a + b end, 2, 3))
print('e', select(2, pcall(error, 'boom', 0)))
print('x', xpcall(function() error('bad', 0) end, function(e) return 'handled ' .. e end))
local co = coroutine.create(function(a) local b = coroutine.yield(a + 1) return b * 2 end)
print('c', coroutine.resume(co, 1))
print('c', coroutine.resume(co, 5))
print('closed', coroutine.close(coroutine.create(function() end)))
print('d', pcall(function() mq.delay(10) return 'waited' end))
)");
    REQUIRE(h.scripts->run("pc", {}));
    h.pulses(3, 20);
    CHECK(h.printed_line("p true 5"));
    CHECK(h.printed_line("e boom"));
    CHECK(h.printed_line("x false handled bad"));
    CHECK(h.printed_line("c true 2"));
    CHECK(h.printed_line("c true 10"));
    CHECK(h.printed_line("closed true"));
    CHECK(h.printed_line("d true waited"));
}

TEST_CASE("Lua socials: a press that caught its runaway is stopped, and the next press runs again") {
    Host h;
    allow_buttons(h, plugin::ButtonMode::Press, plugin::kCapAll);
    auto p = press(R"(
if state.ran then mq.cmd('/sit') return end
state.ran = true
while true do pcall(function() while true do end end) end
)");
    CHECK_FALSE(h.scripts->press_button(p));
    CHECK(printed_part(h, "ran longer than 50 ms"));
    CHECK(h.sent.empty());
    CHECK(h.scripts->press_button(p));
    REQUIRE(h.sent.size() == 1);
    CHECK(h.sent.back() == "/sit");
}

TEST_CASE("Lua socials: hailstone.ui_function, option and menu are refused") {
    Host h;
    allow_buttons(h, plugin::ButtonMode::Full, plugin::kCapAll); // (full mode: a social may have 'ui')
    h.scripts->press_button(press("hailstone.ui_function('f', function() end)"));
    CHECK(printed_part(h, "hailstone.ui_function: a Lua social cannot add to the UI"));
    h.scripts->press_button(press("hailstone.option{name = 'o', get = function() return 0 end, set = function(v) end}"));
    CHECK(printed_part(h, "hailstone.option: a Lua social cannot add to the UI"));
    h.scripts->press_button(press("hailstone.menu('M', '/sit')"));
    CHECK(printed_part(h, "hailstone.menu: a Lua social cannot add to the UI"));
}

TEST_CASE("MQ Lua: a narrowed event handler whose own line raises its event again does not hold the client") {
    Host h;
    int fed = 0;
    // A line a read-only add-on writes each time the handler runs: the same event again, with the add-on's origin.
    h.hooks.add_command(h.hooks.new_owner("feeder"), "/feed", [&](std::string_view) {
        ++fed;
        plugin::ChatLine again{"Bob tells you, 'loop'", 0, 0};
        again.from_code = true;
        again.origin_caps = plugin::kCapRead | plugin::kCapEvents;
        h.hooks.chat(again);
    });
    h.write("loop.lua", R"(
local mq = require('mq')
mq.event('loop', "#1# tells you, 'loop'", function() mq.cmd('/feed') end)
while true do mq.doevents() mq.delay(10) end
)");
    REQUIRE(h.scripts->run("loop", {}));
    h.pulses(1);
    plugin::ChatLine first{"Bob tells you, 'loop'", 0, 0};
    first.from_code = true;
    first.origin_caps = plugin::kCapRead | plugin::kCapEvents;
    h.hooks.chat(first);
    h.pulses(2, 10); // each pulse ends: the doevents loop is the script's own Lua, which pauses after its slice
    CHECK(fed > 1);
    CHECK(h.scripts->running("loop"));
}

TEST_CASE("MQ Lua: no script may have a Lua social's name") {
    Host h;
    h.write("social 'test'.lua", "print('ran')\n");
    std::string why;
    CHECK_FALSE(h.scripts->run("social 'test'", {}, &why));
    CHECK(why.find("a script's name cannot start with") != std::string::npos);
    CHECK_FALSE(h.scripts->run("SOCIAL 'Test'", {}, &why));
    h.pulses(1);
    CHECK_FALSE(h.printed_line("ran"));
}

TEST_CASE("MQ Lua: a running script's pulse is timed into its own performance window row") {
    Host h;
    h.write("spin.lua", R"(
local mq = require('mq')
while true do mq.delay(1) end
)");
    REQUIRE(h.scripts->run("spin", {}));
    (void)hailstone::core::frame_sections::take();
    h.pulses(1);
    bool found = false;
    for (const auto& [name, ms] : hailstone::core::frame_sections::take())
        if (std::string(name) == "Script spin pulse") found = ms >= 0.0f;
    CHECK(found);
    CHECK(h.scripts->stop("spin"));
    h.pulses(1);
}

TEST_CASE("MQ Lua: a script whose dependency does not run waits, told once unless asked for by name") {
    Host h;
    h.write("app.lua", "print('app runs')\n");
    int asked = 0;
    bool waiting = true;
    h.blocked = [&](std::string_view name, bool& fresh) -> std::string {
        CHECK(name == "app");
        fresh = ++asked == 1;
        return waiting ? "needs buffcore, which is not running" : "";
    };
    std::string why;
    CHECK_FALSE(h.scripts->run("App", {}, &why));
    CHECK(why == "app waits: it needs buffcore, which is not running");
    CHECK(h.printed_line("[Lua] app waits: it needs buffcore, which is not running"));
    h.printed.clear();
    CHECK_FALSE(h.scripts->run("app", {})); // asked by name: told again
    CHECK(h.printed_line("[Lua] app waits: it needs buffcore, which is not running"));
    h.printed.clear();
    h.scripts->policy_changed({"app"}); // the rules' start: quiet once told
    CHECK_FALSE(h.scripts->running("app"));
    CHECK(h.printed.empty());
    waiting = false;
    h.scripts->policy_changed({"app"});
    CHECK(h.scripts->running("app"));
}

TEST_CASE("MQ Lua: mq.addon gives the running add-on's version, or nil") {
    Host h;
    h.addon_version = [](std::string_view name) -> std::optional<std::string> {
        if (name == "buffcore") return std::string("1.2.0");
        if (name == "byhand") return std::string();
        return std::nullopt;
    };
    h.write("ask.lua", R"lua(
local mq = require('mq')
print('buffcore ' .. tostring(mq.addon('buffcore')))
print('byhand [' .. tostring(mq.addon('byhand')) .. ']')
print('none ' .. tostring(mq.addon('none')))
print('bad ' .. tostring(pcall(mq.addon)))
)lua");
    REQUIRE(h.scripts->run("ask", {}));
    h.pulses(1);
    CHECK(h.printed_line("buffcore 1.2.0"));
    CHECK(h.printed_line("byhand []"));
    CHECK(h.printed_line("none nil"));
    CHECK(h.printed_line("bad false"));
}

TEST_CASE("MQ Lua: lsqlite3 keeps databases in mq.configDir, and mq/PackageMan loads it") {
    Host h;
    h.write("sqlfiles.lua", R"(
local mq = require('mq')
local PackageMan = require('mq/PackageMan')
local sql = PackageMan.Require('lsqlite3')
print('same', sql == require('lsqlite3'), sql == require('lsqlite3complete'), sql.OK, sql.ROW, sql.DONE)
local db = assert(sql.open('test.db'))
print('exec', db:exec("CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT); INSERT INTO t(name) VALUES('a'), ('b');"))
local st = db:prepare('INSERT INTO t(name) VALUES(?)')
st:bind_values('c')
print('step', st:step(), st:finalize())
print('rowid', db:last_insert_rowid())
local names = {}
for row in db:nrows('SELECT name FROM t ORDER BY id') do names[#names + 1] = row.name end
print('nrows', table.concat(names, ','))
for id, name in db:urows('SELECT id, name FROM t WHERE id = 2') do print('urows', id, name) end
local seen = 0
print('callback', db:exec('SELECT * FROM t', function(udata, cols, values, colnames)
    seen = seen + 1
    return 0
end), seen)
print('callback error', db:exec('SELECT 1', function() error('boom') end))
print('close', db:close())
local again = assert(sql.open(mq.configDir .. '/test.db'))
print('again', again:exec('SELECT 1'), again:errmsg())
for mode in again:urows('PRAGMA journal_mode') do print('journal', mode) end
for level in again:urows('PRAGMA synchronous') do print('synchronous', level) end
again:close()
local m = sql.open_memory()
print('memory', m:exec('SELECT 1'))
for mode in m:urows('PRAGMA journal_mode') do print('memory journal', mode) end
m:close()
local open = {}
for i = 1, 32 do open[i] = assert(sql.open_memory()) end
print('too many', sql.open_memory())
open[1]:close()
print('one more', sql.open_memory() ~= nil)
)");
    REQUIRE(h.scripts->run("sqlfiles", {}));
    h.pulses(1);
    CHECK(fs::exists(h.config_dir / "sqlfiles" / "test.db"));
    CHECK(h.printed_line("same true true 0 100 101"));
    CHECK(h.printed_line("exec 0"));
    CHECK(h.printed_line("step 101 0"));
    CHECK(h.printed_line("rowid 3"));
    CHECK(h.printed_line("nrows a,b,c"));
    CHECK(h.printed_line("urows 2 b"));
    CHECK(h.printed_line("callback 0 3"));
    CHECK(h.printed_line("callback error 4")); // SQLITE_ABORT: the error stayed in its own protected call
    CHECK(h.printed_line("close 0"));
    CHECK(h.printed_line("again 0 not an error"));
    CHECK(h.printed_line("journal wal"));
    CHECK(h.printed_line("synchronous 1")); // NORMAL
    CHECK(h.printed_line("memory journal memory"));
    CHECK(h.printed_line("memory 0"));
    CHECK(h.printed_line("too many nil 13 too many open databases"));
    CHECK(h.printed_line("one more true"));
}

TEST_CASE("MQ Lua: lsqlite3 cannot reach past the script's folder, attach a file or load code") {
    Host h(plugin::kCapRead | plugin::kCapCommands); // a folder of its own: config/sqlbox/
    h.write("sqlbox.lua", R"(
local sql = require('lsqlite3')
print('up', sql.open('../outside.db'))
print('read only up', sql.open('../outside.db', sql.OPEN_READONLY))
local db = assert(sql.open('own.db'))
print('attach', db:exec("ATTACH '../attached.db' AS e"))
print('attach memory', db:exec("ATTACH ':memory:' AS m"))
print('vacuum into', db:exec("VACUUM INTO '../copy.db'"))
print('vacuum', db:exec('VACUUM'))
print('max_page_count', db:exec('PRAGMA max_page_count = 1000000000'))
print('page_size', db:exec('PRAGMA page_size = 65536'))
print('extension', pcall(db.load_extension, db, 'x'))
print('function', pcall(db.create_function, db, 'f', 0, function() end))
print('open_ptr', pcall(sql.open_ptr))
print('meta', getmetatable(db))
db:close()
)");
    const std::string abs = generic_path_utf8(h.world.dir / "abs.db");
    h.write("sqlabs.lua", "local sql = require('lsqlite3')\nprint('absolute', sql.open('" + abs + "'))\n"
                          "print('share', sql.open('//nohost.invalid/share/x.db'))\n"
                          "print('share back', sql.open('\\\\\\\\nohost.invalid\\\\share\\\\x.db'))\n");
    REQUIRE(h.scripts->run("sqlbox", {}));
    h.pulses(1);
    CHECK(fs::exists(h.config_dir / "sqlbox" / "own.db"));
    CHECK(printed_part(h, "up nil 3 '../outside.db' is outside the script's folders"));
    CHECK(printed_part(h, "read only up nil 3 "));
    CHECK(h.printed_line("attach 23")); // SQLITE_AUTH
    CHECK(h.printed_line("attach memory 0"));
    CHECK(h.printed_line("vacuum into 23"));
    CHECK(h.printed_line("vacuum 0"));
    CHECK(h.printed_line("max_page_count 23"));
    CHECK(h.printed_line("page_size 23"));
    CHECK(printed_part(h, "extension false lsqlite3: load_extension is not available in Hailstone"));
    CHECK(printed_part(h, "function false lsqlite3: create_function is not available in Hailstone"));
    CHECK(printed_part(h, "open_ptr false lsqlite3: open_ptr is not available in Hailstone"));
    CHECK(h.printed_line("meta :sqlite3"));
    CHECK_FALSE(fs::exists(h.config_dir / "outside.db"));
    CHECK_FALSE(fs::exists(h.config_dir / "attached.db"));
    CHECK_FALSE(fs::exists(h.config_dir / "copy.db"));
    REQUIRE(h.scripts->run("sqlabs", {}));
    h.pulses(1);
    CHECK(printed_part(h, "absolute nil 3 "));
    // On Windows a network share's server is never asked (script_file refuses another root name first).
    CHECK(printed_part(h, "share nil 3 "));
    CHECK(printed_part(h, "share back nil 3 "));
    CHECK_FALSE(fs::exists(h.world.dir / "abs.db"));
}

TEST_CASE("MQ Lua: SQLite keeps temporary tables in memory, whatever PRAGMA temp_store asks") {
    // A temp_store=FILE database would be written to the system's temporary folder, past the script's folder and
    // its size limit; SQLITE_TEMP_STORE=3 keeps every one in memory.
    CHECK(sqlite3_compileoption_used("TEMP_STORE=3") == 1);
    CHECK(sqlite3_compileoption_used("OMIT_LOAD_EXTENSION") == 1);
}

TEST_CASE("MQ Lua: a long lsqlite3 query is stopped at the runaway limit, inside SQLite") {
    Host h(plugin::kCapAll, nullptr, 50);
    h.write("sqlspin.lua", R"(
local db = require('lsqlite3').open_memory()
db:exec('WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c) SELECT count(*) FROM c')
while true do end
)");
    REQUIRE(h.scripts->run("sqlspin", {}));
    h.pulses(1);
    CHECK(printed_part(h, "ran longer than 50 ms (in a database query)"));
    CHECK_FALSE(h.scripts->running("sqlspin"));
}

TEST_CASE("MQ Lua: lfs reads the script's folders and writes only in mq.configDir") {
    Host h;
    fs::create_directories(h.config_dir);
    std::ofstream(h.world.dir / "secret.txt") << "no";
    h.write("files.lua", R"(
local mq = require('mq')
local lfs = require('lfs')
print('pm', require('mq/PackageMan').Require('luafilesystem', 'lfs') == lfs, lfs._VERSION)
print('mkdir', lfs.mkdir(mq.configDir .. '/sub'))
print('exists', lfs.mkdir('sub') == nil)
mq.pickle('sub/a.lua', {1})
print('mode', lfs.attributes('sub', 'mode'), lfs.attributes('sub/a.lua').mode, lfs.attributes('sub/a.lua', 'size') > 0)
local names = {}
for f in lfs.dir(mq.configDir .. '/sub') do names[#names + 1] = f end
table.sort(names)
print('dir', table.concat(names, ','))
local d = select(2, lfs.dir('sub'))
print('next', d:next(), d:next())
d:close()
print('closed', pcall(d.next, d))
print('script', lfs.attributes(mq.luaDir .. '/files.lua', 'mode'))
print('outside', lfs.attributes(mq.luaDir .. '/../secret.txt'))
print('outside dir', pcall(lfs.dir, mq.luaDir .. '/..'))
print('missing', lfs.attributes('nothing.txt') == nil)
print('rmdir full', lfs.rmdir('sub') == nil)
print('write script folder', lfs.mkdir(mq.luaDir .. '/newdir'))
print('touch', lfs.touch('sub/a.lua', 1000000000), lfs.attributes('sub/a.lua', 'modification'))
print('touch nan', pcall(lfs.touch, 'sub/a.lua', 0/0))
print('cwd', lfs.currentdir() == mq.luaDir)
print('chdir', lfs.chdir('/'))
print('bad name', pcall(lfs.attributes, 'sub', 'nope'))
print('rmdir', lfs.rmdir('sub2') == nil, lfs.mkdir('sub2'), lfs.rmdir('sub2'), lfs.attributes('sub2') == nil)
)");
    REQUIRE(h.scripts->run("files", {}));
    h.finish("files");
    CHECK(h.printed_line("pm true LuaFileSystem 1.8.0 (Hailstone)"));
    CHECK(h.printed_line("mkdir true"));
    CHECK(h.printed_line("exists true"));
    CHECK(h.printed_line("mode directory file true"));
    CHECK(h.printed_line("dir .,..,a.lua"));
    CHECK(h.printed_line("next . .."));
    CHECK(printed_part(h, "closed false "));
    CHECK(h.printed_line("script file"));
    CHECK(printed_part(h, "outside nil '"));
    CHECK(printed_part(h, "outside dir false cannot open "));
    CHECK(h.printed_line("missing true"));
    CHECK(h.printed_line("rmdir full true"));
    CHECK(printed_part(h, "write script folder nil '"));
    CHECK_FALSE(fs::exists(h.lua_dir / "newdir"));
    CHECK(h.printed_line("touch true 1000000000"));
    CHECK(printed_part(h, "touch nan false ")); // NaN is refused, not cast to a time
    CHECK(h.printed_line("cwd true"));
    CHECK(printed_part(h, "chdir nil lfs.chdir is not available in Hailstone"));
    CHECK(printed_part(h, "bad name false "));
    CHECK(h.printed_line("rmdir true true true true"));
}

TEST_CASE("MQ Lua: lfs keeps an add-on out of the other scripts' config folders") {
    Host h(plugin::kCapRead | plugin::kCapCommands); // a folder of its own: config/lfsbox/
    fs::create_directories(h.config_dir / "other");
    std::ofstream(h.config_dir / "other" / "x.lua") << "return {}\n";
    h.write("lfsbox.lua", R"(
local mq = require('mq')
local lfs = require('lfs')
print('own', lfs.attributes(mq.configDir, 'mode'))
print('other', lfs.attributes(mq.configDir .. '/../other/x.lua'))
print('shared', pcall(lfs.dir, mq.configDir .. '/..'))
print('script', lfs.attributes(mq.luaDir .. '/lfsbox.lua', 'mode'))
)");
    REQUIRE(h.scripts->run("lfsbox", {}));
    h.pulses(1);
    CHECK(h.printed_line("own directory")); // made as the script started
    CHECK(fs::is_directory(h.config_dir / "lfsbox"));
    CHECK(printed_part(h, "other nil '"));
    CHECK(printed_part(h, "shared false cannot open "));
    CHECK(h.printed_line("script file"));
}

TEST_CASE("MQ Lua: mq/PackageMan installs nothing, and Require ends the script for a package not built in") {
    Host h;
    h.write("pkg.lua", R"(
local PackageMan = require('mq/PackageMan')
print('same', PackageMan == require('mq.PackageMan'))
print('install', PackageMan.Install('lsqlite3'))
print('none', PackageMan.Install())
print('other', (select(1, PackageMan.Install('lua-cjson'))))
print('load', PackageMan.InstallAndLoad('luafilesystem') == require('lfs'))
PackageMan.Require('lua-cjson', 'cjson')
print('not reached')
)");
    REQUIRE(h.scripts->run("pkg", {}));
    h.pulses(1);
    CHECK(h.printed_line("same true"));
    CHECK(h.printed_line("install 0 success"));
    CHECK(h.printed_line("none 4 no package"));
    CHECK(h.printed_line("other 1"));
    CHECK(h.printed_line("load true"));
    CHECK(printed_part(h, "Failed to load package lua-cjson with require cjson :: luarocks not installed"));
    CHECK_FALSE(h.printed_line("not reached"));
    CHECK_FALSE(h.scripts->running("pkg"));
}

TEST_CASE("MQ Lua: debug.getinfo tells a script its folder as MQ's Windows paths read; debug reaches nothing else") {
    Host h;
    h.write("lzb/init.lua", R"(
local name = string.match(string.gsub(debug.getinfo(1, 'S').short_src, '\\init.lua', ''), "[^\\]+$")
print('name', name)
local info = debug.getinfo(1)
print('fields', type(info.currentline), info.what, info.func, info.activelines, debug.getinfo(1, 'f').func)
print('slashes', (debug.getinfo(1, 'S').source:find('/', 1, true)))
print('level', debug.getinfo(1000))
local function f() return debug.getinfo(2, 'n') end
print('function', debug.getinfo(f, 'S').what)
print('traceback', debug.traceback('boom'):find('stack traceback', 1, true) ~= nil, debug.traceback({}) ~= nil)
print('others', debug.getlocal, debug.sethook, debug.getupvalue, debug.getregistry)
)");
    REQUIRE(h.scripts->run("lzb", {}));
    h.pulses(1);
    CHECK(h.printed_line("name lzb"));
    CHECK(h.printed_line("fields number main nil nil nil"));
    CHECK(h.printed_line("slashes nil"));
    CHECK(h.printed_line("level nil"));
    CHECK(h.printed_line("function Lua"));
    CHECK(h.printed_line("traceback true true"));
    CHECK(h.printed_line("others nil nil nil nil"));
}

TEST_CASE("MQ Lua: bit32 as MacroQuest's, with unsigned 32-bit results") {
    Host h;
    h.write("bits.lua", R"(
print('or', bit32.bor(1, 2, 4), bit32.bor(1))
print('and', bit32.band(0xFF, 0x0F), bit32.band(-1, 0xF0F0))
print('xor', bit32.bxor(5, 1, 8))
print('not', bit32.bnot(0), bit32.bnot(0xFFFFFFFF))
print('shift', bit32.lshift(1, 31), bit32.lshift(1, 32), bit32.rshift(0x80000000, 31))
print('rotate', bit32.rol(0x80000000, 1), bit32.ror(1, 1))
print('flag', bit32.setflag(5, 4, false), bit32.setflag(1, 4, true))
print('float', bit32.bor(2.0, 1))
)");
    REQUIRE(h.scripts->run("bits", {}));
    h.pulses(1);
    CHECK(h.printed_line("or 7 1"));
    CHECK(h.printed_line("and 15 61680"));
    CHECK(h.printed_line("xor 12"));
    CHECK(h.printed_line("not 4294967295 0"));
    CHECK(h.printed_line("shift 2147483648 0 1"));
    CHECK(h.printed_line("rotate 1 2147483648"));
    CHECK(h.printed_line("flag 1 5"));
    CHECK(h.printed_line("float 3"));
}

TEST_CASE("MQ Lua: mq.ExtractLinks and mq.ParseItemLink read RoF2's links as MacroQuest's emulator build does") {
    Host h;
    h.write("links.lua", R"(
local mq = require('mq')
local body = '01234' .. string.rep('00000', 6) .. '0' .. '0000' .. '00' .. '00000' .. '1A2B3C4D'
local item = '\x12' .. '0' .. body .. 'Cloth Cap' .. '\x12'
local line = 'Grats on ' .. item .. ' and \x12' .. '1:Soandso\x12!'
local links = mq.ExtractLinks(line)
print('count', #links, mq.LinkTypes.Item, mq.LinkTypes.Player, mq.LinkTypes.Invalid)
print('first', links[1].type, links[1].text, links[1].link == item)
print('second', links[2].type, links[2].text)
local parsed = mq.ParseItemLink(links[1].link)
print('item', parsed.itemID, parsed.itemName, parsed.itemHash, parsed.sockets[1], #parsed.sockets, parsed.luck,
    parsed.isEvolving, parsed:IsSocketed())
local bare = mq.ParseItemLink(body)
print('body', bare.itemID, bare.itemName)
print('junk', mq.ParseItemLink('junk'), mq.ParseItemLink('\x12' .. '1:Soandso\x12'))
print('strip', mq.StripTextLinks('Grats on ' .. item .. '!'))
print('none', #mq.ExtractLinks('plain text'), #mq.ExtractLinks('open \x12' .. '0abc'))
local many = {}
for i = 1, 15 do many[#many + 1] = item end
print('most', #mq.ExtractLinks(table.concat(many, ' ')))
)");
    REQUIRE(h.scripts->run("links", {}));
    h.pulses(1);
    CHECK(h.printed_line("count 2 0 1 -1"));
    CHECK(h.printed_line("first 0 Cloth Cap true"));
    CHECK(h.printed_line("second 1 Soandso"));
    CHECK(h.printed_line("item 4660 Cloth Cap 439041101 0 6 0 false false"));
    CHECK(h.printed_line("body 4660 nil"));
    CHECK(h.printed_line("junk nil nil"));
    CHECK(h.printed_line("strip Grats on Cloth Cap!"));
    CHECK(h.printed_line("none 0 0"));
    CHECK(h.printed_line("most 11"));
}

TEST_CASE("MQ Lua: mq/icons, mq.CreateTexture and Windows paths for a script's files") {
    Host h;
    fs::create_directories(h.config_dir);
    std::vector<std::string> asked;
    h.texture = [&](const fs::path& file, std::string_view game) -> std::optional<mq::ScriptTexture> {
        asked.push_back(file.empty() ? "game:" + std::string(game) : generic_path_utf8(file.filename()));
        if (game == "uifiles/default/missing.tga") return std::nullopt;
        return mq::ScriptTexture{&asked, 30, 20};
    };
    h.write("pic/picture.png", "not read here");
    h.write("pic/init.lua", R"(
local mq = require('mq')
local icons = require('mq/icons')
print('icons', icons == require('mq/Icons'), icons.FA_LOCK == '\xef\x80\xa3', icons.MD_FULLSCREEN_EXIT == '\xee\x97\x91')
local tex = mq.CreateTexture(mq.luaDir .. '/pic/picture.png')
print('texture', tex.size.x, tex.size.y, type(tex:GetTextureID()), tex.fileName == mq.luaDir .. '/pic/picture.png')
print('game', type(mq.CreateTexture('uifiles\\default\\window_pieces01.tga')))
print('missing', mq.CreateTexture('uifiles\\default\\missing.tga'))
print('outside', mq.CreateTexture(mq.luaDir .. '/../secret.png'))
local sql = require('lsqlite3')
local db = assert(sql.open(mq.configDir .. '\\windows.db'))
db:close()
)");
    REQUIRE(h.scripts->run("pic", {}));
    h.pulses(1);
    CHECK(h.printed_line("icons true true true"));
    CHECK(h.printed_line("texture 30 20 userdata true"));
    CHECK(h.printed_line("game table"));
    CHECK(h.printed_line("missing nil"));
    CHECK(h.printed_line("outside nil"));
    CHECK(std::find(asked.begin(), asked.end(), "picture.png") != asked.end());
    CHECK(std::find(asked.begin(), asked.end(), "game:uifiles/default/window_pieces01.tga") != asked.end());
    CHECK(fs::exists(h.config_dir / "pic" / "windows.db"));
}

TEST_CASE("MQ Lua: MQ's ImGui tree, modal, item width, style colour and sort-spec calls") {
    ImGuiFrame frame;
    Host h;
    h.write("imx.lua", R"(
local mq = require('mq')
local done = false
mq.imgui.init('Imx', function()
    if done then return end
    done = true
    ImGui.Begin('Imx')
    print('tree', ImGui.TreeNodeEx('Node', bit32.bor(ImGuiTreeNodeFlags.SpanFullWidth, ImGuiTreeNodeFlags.DefaultOpen)))
    ImGui.TreePop()
    -- MQ's id-and-format forms (lazbis: ImGui.TreeNode('%s', char)).
    print('tree fmt', ImGui.TreeNode('%s', 'Bob'), ImGui.TreeNode('plain'))
    print('tree ex fmt', ImGui.TreeNodeEx('##c', ImGuiTreeNodeFlags.DefaultOpen, 'Char %d of %s', 7, 'nine'))
    ImGui.TreePop()
    -- MQ's results and argument orders: Selectable (selection, pressed), InputText's flags, SetTooltip's format.
    print('selectable', ImGui.Selectable('on', true), ImGui.Selectable('off', false, 0, ImVec2(50, 0)))
    print('selectable wh', select('#', ImGui.Selectable('sized', false, 0, 40, 10)))
    print('input', ImGui.InputText('Name', 'Bob', ImGuiInputTextFlags.CharsUppercase))
    print('hint', ImGui.InputTextWithHint('##f', 'Search...', 'abc', 0))
    ImGui.SetTooltip('%d of %s', 3, 'four')
    print('modal', ImGui.BeginPopupModal('Nothing open'))
    ImGui.PushItemWidth(150)
    ImGui.PopItemWidth()
    ImGui.PopItemWidth() -- one more than pushed: ignored
    print('colour', select('#', ImGui.GetStyleColor(ImGuiCol.Text)))
    ImGui.PushStyleColor(ImGuiCol.Text, ImGui.GetStyleColor(ImGuiCol.ButtonHovered))
    ImGui.PushStyleColor(ImGuiCol.Text, ImVec4(1, 0, 0, 1))
    ImGui.PushStyleColor(ImGuiCol.Text, 0xFF0000FF)
    ImGui.PopStyleColor(3)
    ImGui.SetCursorPosX(50)
    print('cursor', math.floor(ImGui.GetCursorPosX()))
    ImGui.Button('Sized')
    print('rect', select('#', ImGui.GetItemRectSize()))
    print('image', ImGui.ImageButton('img', nil, ImVec2(20, 20), ImVec2(0, 0), ImVec2(0.5, 0.5)))
    if ImGui.BeginTable('t', 2, bit32.bor(ImGuiTableFlags.Sortable, ImGuiTableFlags.ScrollX, ImGuiTableFlags.BordersInner)) then
        ImGui.TableSetupColumn('Name', ImGuiTableColumnFlags.DefaultSort, -1.0, 7)
        ImGui.TableSetupColumn('Count', ImGuiTableColumnFlags.NoSort, -1.0, 0)
        ImGui.TableHeadersRow()
        local specs = ImGui.TableGetSortSpecs()
        local spec = specs:Specs(1)
        print('sort', specs.SpecsCount, specs.SpecsDirty, spec.ColumnUserID, spec.SortDirection == ImGuiSortDirection.Ascending)
        specs.SpecsDirty = false
        print('clean', ImGui.TableGetSortSpecs().SpecsDirty)
        ImGui.EndTable()
    end
    ImGui.End()
end)
mq.delay(100000)
)");
    REQUIRE(h.scripts->run("imx", {}));
    h.pulses(1);
    h.scripts->imgui();
    CHECK(h.printed_line("tree true"));
    CHECK(h.printed_line("tree fmt false false")); // closed, as a node is until opened
    CHECK(h.printed_line("tree ex fmt true"));
    CHECK(h.printed_line("selectable true false false")); // (the first call gives one value: not last)
    CHECK(h.printed_line("selectable wh 2"));
    CHECK(h.printed_line("input Bob false"));
    CHECK(h.printed_line("hint abc false"));
    CHECK(h.printed_line("modal false true"));
    CHECK(h.printed_line("colour 4"));
    CHECK(h.printed_line("cursor 50"));
    CHECK(h.printed_line("rect 2"));
    CHECK(h.printed_line("image false"));
    CHECK(h.printed_line("sort 1 true 7 true"));
    CHECK(h.printed_line("clean false"));
    CHECK(h.scripts->running("imx"));
}
