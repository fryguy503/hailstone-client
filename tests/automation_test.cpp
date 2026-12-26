// app/automation.h as the client builds it: a script's hold on the Ability Book's autoskill
// (hailstone.hold_autoskill) lasts while it runs, and the player's list reaches it (hailstone.autoskill_list).
#include <doctest/doctest.h>

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>

#include "app/automation.h"
#include "app/addon_install.h"
#include "app/addon_requirements.h"
#include "mq/lua_mq.h"
#include "mq/map_filter.h"
#include "mq_test_world.h"
#include "manual_clock.h"
#include "core/sha256.h"
#include "plugin/policy.h"
#include "plugin/ui_bridge.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {
struct AutomationHost {
    mq_test::World world{"hailstone_automation_test"};
    std::unique_ptr<app::Automation> automation;
    std::vector<std::pair<mq::AbilityKind, std::string>> used;
    explicit AutomationHost(std::string script_autoload = {}) {
        net::GameConnectionTestAccess::set_server_rules(*world.conn, plugin::Rules{}); // no hailstone.cfg: free
        app::AutomationEnv env;
        env.data_dir = world.dir / "data";
        env.install_dir = world.dir / "install";
        env.script_autoload = std::move(script_autoload);
        env.connection = [this] { return world.conn.get(); };
        env.autoskill_list = [] {
            game::AutoskillRule kick;
            kick.key = "skill:30";
            kick.min_endurance_pct = 20;
            kick.target_hp_below = 90;
            game::AutoskillRule mend;
            mend.key = "skill:32";
            mend.self_hp_below = 50;
            mend.when = game::AutoskillWhen::Always;
            mend.keep_buff = true;
            return std::vector<std::pair<game::AutoskillRule, std::string>>{{kick, "Kick"}, {mend, "Mend"}};
        };
        env.use_ability = [this](mq::AbilityKind kind, std::string_view name) {
            used.emplace_back(kind, std::string(name));
            return name != "None";
        };
        automation = std::make_unique<app::Automation>(std::move(env));
    }
    ~AutomationHost() { automation->shutdown(); }
    void write(const std::string& name, const std::string& text) {
        const fs::path file = world.dir / "data" / "scripts" / "lua" / name;
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    }
    std::vector<std::string> chat() {
        std::vector<std::string> out;
        while (auto e = world.conn->poll_chat()) out.push_back(e->text);
        return out;
    }
};
} // namespace

TEST_CASE("Automation: a server's map rule locks vanilla mode without changing the player's choice") {
    AutomationHost h;
    h.automation->frame();
    auto& filters = h.automation->map_filters();
    filters.set_vanilla_enabled(true);
    CHECK(filters.vanilla_mode());

    auto rules = plugin::parse_server_cfg("[map]\nvanilla = on\n");
    rules.dir = h.world.dir / "profile";
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, rules);
    h.automation->frame();
    CHECK(filters.vanilla_locked());
    CHECK(filters.vanilla_enabled());
    filters.set_vanilla_enabled(false);
    CHECK_FALSE(filters.vanilla_enabled());
    CHECK(filters.vanilla_mode()); // the server still locks the effective mode on

    rules = plugin::parse_server_cfg("[map]\nvanilla = off\n");
    rules.dir = h.world.dir / "profile";
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, rules);
    h.automation->frame();
    CHECK_FALSE(filters.vanilla_locked());
    CHECK_FALSE(filters.vanilla_mode());
    filters.set_vanilla_enabled(true);
    CHECK(filters.vanilla_mode());
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, std::nullopt);
    h.automation->frame();
    CHECK_FALSE(filters.vanilla_locked());
    CHECK(filters.vanilla_enabled()); // no server rule leaves the player's own choice alone
}

TEST_CASE("Automation: managed TLO grants use installed registry file identity") {
    AutomationHost h;
    const fs::path data = h.world.dir / "data";
    const std::string code = R"lua(
local mq = require('mq')
print('managed grant: ' .. (mq.TLO.Me.Name() or 'denied'))
mq.delay(10000)
)lua";
    app::InstalledAddon installed;
    installed.name = "MixedCase";
    installed.source = "owner/mixedcase";
    installed.version = "1.0.0";
    installed.caps = plugin::kCapRead;
    installed.autoload = installed.enabled = true;
    installed.files = {{"init.lua", code.size(), sha256(code)}};
    h.write("MixedCase/init.lua", code);
    h.write("copy/init.lua", code);
    fs::create_directories(app::addons_dir(data));
    REQUIRE(app::write_installed_addons(data, {installed}));
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    h.automation->refresh_managed_addons();
    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[scripts]\nplayer = on\n[tlos]\nblock = Me\n"
                                              "addon_allow = owner/mixedcase:Me\n"));
    h.automation->frame();
    REQUIRE(h.automation->scripts().running("mixedcase"));
    REQUIRE(h.automation->scripts().run("copy", {}));
    h.automation->frame();
    const auto chat = h.chat();
    CHECK(std::find(chat.begin(), chat.end(), "managed grant: Tester") != chat.end());
    CHECK(std::find(chat.begin(), chat.end(), "managed grant: denied") != chat.end());
}

TEST_CASE("Automation: a server that blocks /mapfilter suspends the saved filters and TargetPath") {
    AutomationHost h;
    auto& filters = h.automation->map_filters();
    filters.set_enabled(mq::MapFilter::Npc, true);
    filters.set_enabled(mq::MapFilter::Target, true);
    filters.set_enabled(mq::MapFilter::TargetPath, true);
    filters.set_vanilla_enabled(true);
    auto rules = plugin::parse_server_cfg("[commands]\nblock = /MapFilter\n");
    rules.dir = h.world.dir / "profile";
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, rules);
    for (int i = 0; i < 3; ++i) h.automation->frame();
    CHECK(filters.suspended());
    CHECK_FALSE(filters.enabled(mq::MapFilter::Npc));
    CHECK_FALSE(filters.enabled(mq::MapFilter::TargetPath));
    CHECK_FALSE(filters.vanilla_mode()); // the player could not turn it off again
    CHECK(net::GameConnectionTestAccess::find_request_count(*h.world.conn) == 0);
    CHECK(filters.state(mq::MapFilter::Npc).enabled); // the saved choice is kept

    // Only a block of the command itself suspends them; a block of add-on commands does not.
    rules = plugin::parse_server_cfg("[commands]\nblock_groups = addon_commands\n");
    rules.dir = h.world.dir / "profile";
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, rules);
    h.automation->frame();
    CHECK_FALSE(filters.suspended());
    CHECK(filters.enabled(mq::MapFilter::Npc));
    CHECK(filters.vanilla_mode());

    // A GM status rule is followed as the status comes and goes.
    rules = plugin::parse_server_cfg("[commands]\ngm = /mapfilter:100\n");
    rules.dir = h.world.dir / "profile";
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, rules);
    h.automation->frame();
    CHECK(filters.suspended());
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, std::nullopt);
    h.automation->frame();
    CHECK_FALSE(filters.suspended());
}

TEST_CASE("Automation: groups routine zone transfer notices after the first sign-in") {
    AutomationHost h("loader,broken");
    auto& conn = *h.world.conn;
    using Access = net::GameConnectionTestAccess;
    h.write("loader.lua", "print('[Lua] from a script')\nwhile true do require('mq').delay(10) end\n");
    h.write("manual.lua", "while true do require('mq').delay(10) end\n");
    h.write("broken.lua", "this is invalid Lua\n");
#ifdef HAILSTONE_EXAMPLE_PLUGIN
    const fs::path built = HAILSTONE_EXAMPLE_PLUGIN;
    const auto dir = h.world.dir / "data" / "plugins" / "MQ2Example";
    fs::create_directories(dir);
    fs::copy_file(built, dir / built.filename());
#endif
    plugin::Rules live;
    live.configured = true;
    const auto caps = plugin::kCapAll & ~plugin::kCapLogin;
    live.player_script_caps = live.player_plugin_caps = caps;
    Access::set_server_rules(conn, live);
    const auto script_started = "[Lua] running loader (" + plugin::caps_text(caps) + ")";
    auto has_line = [](const auto& lines, const auto& text) {
        return std::find(lines.begin(), lines.end(), text) != lines.end();
    };
    h.automation->frame();
    const auto first = h.chat();
    CHECK(has_line(first, script_started));
    CHECK(conn.take_zone_client_messages().empty());
#ifdef HAILSTONE_EXAMPLE_PLUGIN
    const auto plugin_loaded = "[Plugin] MQ2Example loaded (" + plugin::caps_text(caps) + ")";
    CHECK(has_line(first, plugin_loaded));
#endif

    net::ZoneChange answer;
    answer.success = 1;
    Access::handle_zone(conn, net::encode(answer));
    REQUIRE(conn.state() == net::ConnectionState::Zoning);
    auto provisional = live;
    provisional.provisional = true;
    Access::set_server_rules(conn, provisional);
    h.automation->frame();
    CHECK_FALSE(h.automation->scripts().running("loader"));

    Access::state(conn) = net::ConnectionState::InZone;
    Access::set_server_rules(conn, live);
    conn.ui_message("You have entered the destination.");
    h.automation->frame();
    REQUIRE(h.automation->scripts().run("manual", {}));
    const auto chat = h.chat();
    CHECK(has_line(chat, "Zoning..."));
    CHECK(has_line(chat, "You have entered the destination."));
    CHECK(has_line(chat, "[Lua] from a script"));
    CHECK(has_line(chat, "[Lua] running manual (" + plugin::caps_text(caps) + ")"));
    CHECK(std::any_of(chat.begin(), chat.end(), [](const auto& line) { return line.starts_with("[Lua] broken:"); }));
    CHECK_FALSE(has_line(chat, script_started));
    CHECK_FALSE(has_line(chat, "[Lua] loader stopped: it may not run here"));

    std::vector<std::string> expected{"[Lua] loader stopped: it may not run here"};
#ifdef HAILSTONE_EXAMPLE_PLUGIN
    CHECK(has_line(chat, "[MQ2Example] loaded"));
    CHECK_FALSE(has_line(chat, plugin_loaded));
    expected.push_back("[Plugin] MQ2Example: it may not run here");
    expected.push_back("[Plugin] MQ2Example unloaded");
#endif
    expected.push_back(script_started);
#ifdef HAILSTONE_EXAMPLE_PLUGIN
    expected.push_back(plugin_loaded);
#endif
    // Everything stopped was started again: all of it is routine and goes in the group.
    std::vector<net::GameConnection::ZoneClientMessage> taken;
    for (auto& text : expected) taken.push_back({text, false});
    CHECK(conn.take_zone_client_messages() == taken);
    CHECK(conn.take_zone_client_messages().empty());
}

TEST_CASE("Automation: a zone transfer's lasting stop is not hidden in the group") {
    AutomationHost h("loader");
    auto& conn = *h.world.conn;
    using Access = net::GameConnectionTestAccess;
    h.write("loader.lua", "while true do require('mq').delay(10) end\n");
    h.write("manual.lua", "while true do require('mq').delay(10) end\n");
    plugin::Rules live;
    live.configured = true;
    const auto caps = plugin::kCapAll & ~plugin::kCapLogin;
    live.player_script_caps = live.player_plugin_caps = caps;
    Access::set_server_rules(conn, live);
    h.automation->frame();
    REQUIRE(h.automation->scripts().run("manual", {}));
    (void)h.chat();

    net::ZoneChange answer;
    answer.success = 1;
    Access::handle_zone(conn, net::encode(answer));
    REQUIRE(conn.state() == net::ConnectionState::Zoning);
    auto provisional = live;
    provisional.provisional = true;
    Access::set_server_rules(conn, provisional);
    h.automation->frame();
    CHECK_FALSE(h.automation->scripts().running("loader"));
    CHECK_FALSE(h.automation->scripts().running("manual"));
    Access::state(conn) = net::ConnectionState::InZone;
    Access::set_server_rules(conn, live);
    h.automation->frame();
    CHECK(h.automation->scripts().running("loader"));
    CHECK_FALSE(h.automation->scripts().running("manual"));

    // loader is autoloaded and starts again: its stop and start go in the group. Nothing starts manual again after
    // the zone, so its stop is shown as a line of its own.
    const std::vector<net::GameConnection::ZoneClientMessage> expected{
        {"[Lua] loader stopped: it may not run here", false},
        {"[Lua] manual stopped: it may not run here", true},
        {"[Lua] running loader (" + plugin::caps_text(caps) + ")", false},
    };
    CHECK(conn.take_zone_client_messages() == expected);
}

TEST_CASE("Automation: a script holds autoskill off while it runs; stopping it lets go") {
    AutomationHost h;
    h.automation->frame();
    CHECK_FALSE(h.automation->autoskill_held());
    h.write("holder.lua", "local mq = require('mq')\nrequire('hailstone').hold_autoskill(true)\n"
                          "while true do mq.delay(10) end\n");
    REQUIRE(h.automation->scripts().run("holder", {}));
    h.automation->frame();
    CHECK(h.automation->autoskill_held());
    h.automation->scripts().stop("holder");
    CHECK_FALSE(h.automation->autoskill_held());

    // Let go by the script itself.
    h.write("brief.lua", "local mq = require('mq')\nlocal hs = require('hailstone')\nhs.hold_autoskill(true)\n"
                         "mq.delay(0)\nhs.hold_autoskill(false)\nwhile true do mq.delay(0) end\n");
    REQUIRE(h.automation->scripts().run("brief", {}));
    h.automation->frame();
    CHECK(h.automation->autoskill_held());
    bool released = false;
    for (int i = 0; i < 10 && !released; ++i) {
        h.automation->frame();
        released = !h.automation->autoskill_held();
    }
    CHECK(released);
    CHECK(h.automation->scripts().running("brief"));
}

TEST_CASE("Automation: scripts run from scripts/lua/, share scripts/lua_modules/, and have their own config folder") {
    AutomationHost h;
    const fs::path scripts = h.world.dir / "data" / "scripts";
    fs::create_directories(scripts / "lua_modules");
    std::ofstream(scripts / "lua_modules" / "sharedmod.lua", std::ios::binary) << "return {v = 5}\n";
    std::ofstream(scripts / "plain.lua", std::ios::binary) << "print('[T] plain ran')\n"; // left in scripts/ itself
    h.write("pathy/init.lua", R"(
local mq = require('mq')
local own = mq.configDir
print('[T] config', mq.TLO.MacroQuest.Path('config')() == own, mq.TLO.MacroQuest.Path('resources')() == own)
print('[T] parsed', mq.parse('${MacroQuest.Path[config]}') == own)
print('[T] shared', require('sharedmod').v)
)");
    h.automation->frame();
    CHECK_FALSE(h.automation->scripts().run("sharedmod", {}));
    REQUIRE(h.automation->scripts().run("plain", {})); // moved into scripts/lua/ first
    CHECK(fs::exists(scripts / "lua" / "plain.lua"));
    CHECK_FALSE(fs::exists(scripts / "plain.lua"));
    REQUIRE(h.automation->scripts().run("pathy", {}));
    CHECK(fs::is_directory(scripts / "config" / "pathy")); // made as it started
    h.automation->frame();
    const auto chat = h.chat();
    auto said = [&](const std::string& text) {
        return std::any_of(chat.begin(), chat.end(), [&](const std::string& l) { return l.find(text) != std::string::npos; });
    };
    CHECK(said("[T] config true true"));
    CHECK(said("[T] parsed true"));
    CHECK(said("[T] shared 5"));
    CHECK(said("[T] plain ran"));
}

TEST_CASE("Automation: Lua publishes its own titled chat group") {
    AutomationHost h;
    h.write("group.lua", R"(
        local client = require('hailstone')
        assert(not client.chat_group('Bad group', { [1] = 'one', [3] = 'three' }))
        assert(not client.chat_group('Bad group', { 'one', 2 }))
        assert(not client.chat_group('Bad group', { 'one', 'two\nthree' }))
        assert(not client.chat_group('Bad group', {}))
        assert(client.chat_group('Inventory Check', { 'Checked four bags.', 'Seven slots are free.' }))
    )");
    h.automation->frame();
    REQUIRE(h.automation->scripts().run("group", {}));
    h.automation->frame();
    std::vector<net::ChatEvent> groups;
    while (auto event = h.world.conn->poll_chat()) {
        CHECK(event->text.find("ended with an error") == std::string::npos);
        if (!event->group.empty()) groups.push_back(std::move(*event));
    }
    REQUIRE(groups.size() == 1);
    CHECK(groups[0].kind == net::ChatEvent::Kind::System);
    CHECK(groups[0].text == "Inventory Check");
    CHECK(groups[0].group == std::vector<std::string>{"Checked four bags.", "Seven slots are free."});
}

TEST_CASE("Automation: enforcement lazily attributes current code and refreshes identities after managed installs") {
    AutomationHost h;
    const fs::path data = h.world.dir / "data";
    const std::string original = "local tag = 0 while true do require('mq').delay(10) end\n";
    app::InstalledAddon addon;
    addon.name = "managed";
    addon.source = "owner/managed";
    addon.version = "1.0.0";
    addon.caps = plugin::kCapRead;
    addon.files = {{"init.lua", original.size(), sha256(original)}};
    fs::create_directories(app::addons_dir(data));
    REQUIRE(app::write_installed_addons(data, {addon}));
    h.write("managed/init.lua", original);
    auto change = [&](int tag) {
        const std::string code = "local tag = " + std::to_string(tag) +
                                 " while true do require('mq').delay(10) end\n";
        h.write("managed/extra.lua", code);
        h.write("copy.lua", code); // a renamed copy needs the scanned hash's source, not a runtime name match
    };
    change(1);
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    h.automation->frame();
    REQUIRE(h.automation->scripts().run("copy", {}));
    h.automation->frame();
    REQUIRE(h.automation->scripts().running("copy"));

    auto enforced = plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\ndefault = allow\n"
                                             "block = owner/managed\n");
    enforced.dir = h.world.dir / "profile";
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, enforced);
    h.automation->frame();
    CHECK_FALSE(h.automation->scripts().running("copy"));
    CHECK_FALSE(h.automation->scripts().run("copy", {}));

    // The normal install/update call passes registry ceilings; an enforced server must refresh current identities.
    change(2);
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    CHECK_FALSE(h.automation->scripts().run("copy", {}));

    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, plugin::Rules{});
    h.automation->frame();
    REQUIRE(h.automation->scripts().run("copy", {}));
    h.automation->frame();
    CHECK(h.automation->scripts().running("copy"));
    REQUIRE(h.automation->scripts().stop("copy"));
    change(3);
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, enforced);
    h.automation->frame();
    CHECK_FALSE(h.automation->scripts().run("copy", {})); // re-enabling scans current bytes again

    auto closed = plugin::parse_server_cfg("[scripts]\nplayer = on\n[addons]\nenforce = on\ndefault = deny\n"
                                          "required = owner/managed\n");
    closed.dir = enforced.dir;
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, closed);
    h.automation->frame();
    CHECK(h.automation->scripts().running("managed"));
    CHECK(h.automation->scripts().caps_of("managed") == plugin::kCapRead);
    CHECK_FALSE(h.automation->scripts().run("copy", {}));
}

TEST_CASE("Automation: required managed scripts preserve activation and UI packages never become autorun scripts") {
    AutomationHost h;
    const auto data = h.world.dir / "data";
    const std::string code = "while true do require('mq').delay(10) end\n";
    app::InstalledAddon script;
    script.name = "managed"; script.source = "maker/managed"; script.version = "1.0.0";
    script.caps = plugin::kCapRead | plugin::kCapUi;
    script.autoload = script.enabled = true;
    script.files = {{"init.lua", code.size(), sha256(code)}};
    h.write("managed/init.lua", code);
    app::InstalledAddon interface;
    interface.name = "interface"; interface.source = "maker/interface"; interface.version = "1.0.0";
    interface.kind = AddonKind::Ui;
    const std::string descriptor = "name=Interface\nbase=builtin:modern\n";
    const auto folder = app::addon_folder(data, AddonKind::Ui, interface.name) / "ui/skin";
    fs::create_directories(folder);
    std::ofstream(folder / "ui.ini", std::ios::binary) << descriptor;
    interface.files = {{"ui/skin/ui.ini", descriptor.size(), sha256(descriptor)}};
    fs::create_directories(app::addons_dir(data));
    REQUIRE(app::write_installed_addons(data, {script, interface}));
    CHECK(app::modified_addon_files(data, interface).empty());
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    h.automation->refresh_managed_addons();
    auto rules = plugin::parse_server_cfg("[scripts]\nplayer=on\n[addons]\nenforce=on\ndefault=deny\n"
                                          "required=maker/managed,maker/interface\n");
    rules.dir = h.world.dir / "profile";
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, rules);
    h.automation->frame();
    CHECK(h.automation->scripts().running("managed"));
    CHECK(h.automation->plugin_caps("script:managed") == (plugin::kCapRead | plugin::kCapUi));
    std::string problem;
    CHECK(h.automation->required_addons_ready(&problem));
    CHECK(problem.empty());
    CHECK_FALSE(h.automation->scripts().running("interface"));
    CHECK_FALSE(h.automation->scripts().run("interface", {}));
    const auto managed = app::managed_addon_scripts(data);
    REQUIRE(managed.size() == 1);
    CHECK(managed.front().name == "managed");
    CHECK(app::addon_requirement_problems(rules,
        {{interface.name, interface.source, AddonKind::Ui, 0, true, false}}).size() == 1); // only script is missing
    REQUIRE(app::set_addon_enabled(data, "managed", false));
    h.automation->refresh_managed_addons();
    h.automation->frame();
    CHECK_FALSE(h.automation->scripts().running("managed"));
    CHECK_FALSE(h.automation->required_addons_ready(&problem));
    CHECK_FALSE(problem.empty());
    CHECK(problem.find("switched off in Add-ons") != std::string::npos);
    const auto registry = app::read_installed_addons(data);
    REQUIRE(app::find_addon(registry, "managed"));
    CHECK_FALSE(app::find_addon(registry, "managed")->enabled); // server requirements do not rewrite player activation
}

TEST_CASE("Automation: hailstone.autoskill_list gives the player's list with names and conditions") {
    AutomationHost h;
    h.automation->frame();
    h.write("list.lua", R"lua(
local hs = require('hailstone')
for i, r in ipairs(hs.autoskill_list()) do
  print(string.format('[list] %d %s %s %d %d %d %d %d %s %s', i, r.key, r.name, r.endurance, r.mana,
    r.target_hp_below, r.target_hp_above, r.self_hp_below, r.when, tostring(r.keep_buff)))
end
)lua");
    REQUIRE(h.automation->scripts().run("list", {}));
    h.automation->frame();
    const auto lines = h.chat();
    auto has = [&](const std::string& t) { return std::find(lines.begin(), lines.end(), t) != lines.end(); };
    CHECK(has("[list] 1 skill:30 Kick 20 0 90 0 0 fighting false"));
    CHECK(has("[list] 2 skill:32 Mend 0 0 0 0 50 always true"));
}

TEST_CASE("Automation: hailstone.use_ability by kind and name") {
    AutomationHost h;
    h.automation->frame();
    h.write("use.lua", R"lua(
local hs = require('hailstone')
print('[use] ' .. tostring(hs.use_ability('skill', 'Kick')) .. ' ' .. tostring(hs.use_ability('disc', 'Fury'))
      .. ' ' .. tostring(hs.use_ability('aa', 'None')) .. ' ' .. tostring(pcall(hs.use_ability, 'spell', 'x')))
)lua");
    REQUIRE(h.automation->scripts().run("use", {}));
    h.automation->frame();
    const auto lines = h.chat();
    CHECK(std::find(lines.begin(), lines.end(), "[use] true true false false") != lines.end());
    REQUIRE(h.used.size() == 3);
    CHECK(h.used[0] == std::pair{mq::AbilityKind::Skill, std::string("Kick")});
    CHECK(h.used[1] == std::pair{mq::AbilityKind::Discipline, std::string("Fury")});
    CHECK(h.used[2] == std::pair{mq::AbilityKind::AltAbility, std::string("None")});
}

TEST_CASE("Automation: hailstone.alt_abilities lists the AA window's abilities; hailstone.train_aa buys one rank") {
    AutomationHost h;
    auto& aa = net::GameConnectionTestAccess::alt_adv(*h.world.conn);
    auto rank = [](std::uint32_t id, std::int32_t group, std::int32_t r, std::int32_t prev, std::int32_t next,
                   std::int32_t type, std::int32_t title) {
        game::AltAbility a;
        a.id = id;
        a.group = group;
        a.rank = r;
        a.prev_id = prev;
        a.next_id = next;
        a.max_rank = 2;
        a.cost = 3 * r;
        a.total_cost = 3 * r;
        a.level_req = 40 + r;
        a.classes = 1u << 2; // cleric
        a.type = type;
        a.title_sid = title;
        a.prereq_groups = {0};
        a.prereq_ranks = {0};
        return a;
    };
    // Innate Strength (general, two ranks, the first owned); Mystical Shielding (class, needs Innate Strength 2).
    aa.add(rank(100, 10, 1, -1, 101, 1, 9001));
    aa.add(rank(101, 10, 2, 100, -1, 1, 9001));
    game::AltAbility shield = rank(200, 20, 1, -1, -1, 3, 9002);
    shield.max_rank = 1;
    shield.prereq_groups = {10};
    shield.prereq_ranks = {2};
    aa.add(shield);
    aa.owned = {{100, 3, 0}};
    aa.points = 10;
    aa.spent = 3;
    h.automation->frame();
    h.write("aa.lua", R"lua(
local hs = require('hailstone')
local p = hs.player()
print('[aa] points ' .. p.aa_points .. ' spent ' .. p.aa_spent)
for _, a in ipairs(hs.alt_abilities()) do
  local pre = {}
  for _, q in ipairs(a.prereqs) do pre[#pre + 1] = q.group .. ':' .. q.rank .. ':' .. tostring(q.met) end
  print(string.format('[aa] %d %d %s tab%d %d/%d cost %d level %d %s %s [%s]', a.id, a.group, a.name, a.tab, a.rank,
    a.max_rank, a.cost, a.level, tostring(a.can_train), tostring(a.maxed), table.concat(pre, ',')))
end
print('[aa] train ' .. tostring(hs.train_aa(20)) .. ' ' .. tostring(hs.train_aa(10)) .. ' ' .. tostring(hs.train_aa(99)))
)lua");
    REQUIRE(h.automation->scripts().run("aa", {}));
    h.automation->frame();
    const auto lines = h.chat();
    INFO(lines.size());
    auto has = [&](const std::string& t) { return std::find(lines.begin(), lines.end(), t) != lines.end(); };
    CHECK(has("[aa] points 10 spent 3"));
    CHECK(has("[aa] 101 10 Innate Strength tab1 1/2 cost 6 level 42 true false []"));
    CHECK(has("[aa] 200 20 Mystical Shielding tab3 0/1 cost 3 level 41 false false [10:2:false]"));
    // Mystical Shielding needs Innate Strength 2 (nothing sent); Innate Strength's next rank is bought; no group 99.
    CHECK(has("[aa] train false true false"));

    // At the maximum: no cost, maxed, nothing to buy.
    aa.owned = {{101, 6, 0}};
    h.write("maxed.lua", R"lua(
local hs = require('hailstone')
for _, a in ipairs(hs.alt_abilities()) do
  if a.group == 10 then print('[max] ' .. a.id .. ' ' .. a.rank .. ' ' .. a.cost .. ' ' .. tostring(a.maxed)) end
end
print('[max] train ' .. tostring(hs.train_aa(10)) .. ' ' .. tostring(hs.train_aa(20)))
)lua");
    REQUIRE(h.automation->scripts().run("maxed", {}));
    h.automation->frame();
    const auto more = h.chat();
    auto has2 = [&](const std::string& t) { return std::find(more.begin(), more.end(), t) != more.end(); };
    CHECK(has2("[max] 101 2 0 true"));
    CHECK(has2("[max] train false true")); // the prerequisite is met now
}

#ifdef HAILSTONE_EXAMPLE_PLUGIN
// The client's members go in reverse order, so the connection can be gone before Automation is: a Windows crash
// (0.7.2) had the "[Plugin] ... unloaded" line from ~Automation go through a freed GameConnection after run() threw.
TEST_CASE("Automation: destroyed with a plugin loaded, it no longer asks for the connection") {
    mq_test::World world{"hailstone_automation_teardown_test"};
    net::GameConnectionTestAccess::set_server_rules(*world.conn, plugin::Rules{});
    bool owner_gone = false;
    int late_asks = 0;
    app::AutomationEnv env;
    env.data_dir = world.dir / "data";
    env.install_dir = world.dir / "install";
    env.connection = [&]() -> net::GameConnection* {
        if (owner_gone) {
            ++late_asks;
            return nullptr;
        }
        return world.conn.get();
    };
    const fs::path built = HAILSTONE_EXAMPLE_PLUGIN;
    const fs::path plugin_dir = world.dir / "data" / "plugins" / "MQ2Example";
    fs::create_directories(plugin_dir);
    fs::copy_file(built, plugin_dir / built.filename(), fs::copy_options::overwrite_existing);
    auto automation = std::make_unique<app::Automation>(std::move(env));
    automation->frame();
    REQUIRE(automation->plugin_caps("plugin:MQ2Example") == plugin::kCapAll);

    owner_gone = true; // as when ClientApp's conn_ is destroyed before automation_
    automation.reset();
    CHECK(late_asks == 0);
}

// A script add-on that names itself after a compiled plugin (a "read,ui" script called "nms" beside the NMS server's
// plugin) gets neither the plugin's capabilities in its windows nor its folder, functions, options or menu: each is
// the owner's by kind and name (plugin::UiBridge::owner_tag).
TEST_CASE("Automation: a script named after a compiled plugin takes none of its place") {
    AutomationHost h;
    const fs::path built = HAILSTONE_EXAMPLE_PLUGIN;
    const fs::path plugin_dir = h.world.dir / "data" / "plugins" / "MQ2Example";
    fs::create_directories(plugin_dir);
    fs::copy_file(built, plugin_dir / built.filename(), fs::copy_options::overwrite_existing);
    h.automation->frame(); // the rules: no hailstone.cfg, every plugin loads
    const std::uint32_t plugin_caps = h.automation->plugin_caps("plugin:MQ2Example");
    REQUIRE(plugin_caps == plugin::kCapAll);
    auto& ui = h.automation->plugin_ui();
    ui.add_function("MQ2Example", "secret", [](const std::vector<plugin::UiValue>&) {
        return plugin::UiValue::string("plugin");
    });

    h.write("mq2example/init.lua", R"lua(
local hs = require('hailstone')
hs.ui_function('secret', function() return 'script' end)
hs.menu('Mine', '/echo mine')
while true do require('mq').delay(10) end
)lua");
    h.write("mq2example/ui/modern/w.lua", "ui.window('W', function() end)\n");
    std::string why;
    REQUIRE_MESSAGE(h.automation->scripts().run("mq2example", {}, &why), why);
    h.automation->frame();
    // Its ceiling as an add-on that declared read and ui.
    std::string hex;
    for (const auto& s : h.automation->scripts().list())
        if (s.name == "mq2example") hex = s.sha256;
    auto hash = parse_sha256(hex);
    REQUIRE(hash);
    h.automation->set_addon_ceilings({{plugin::FileKind::Script, *hash, plugin::kCapRead | plugin::kCapUi}});
    h.automation->frame();
    REQUIRE(h.automation->scripts().running("mq2example"));

    CHECK(h.automation->plugin_caps("script:mq2example") == (plugin::kCapRead | plugin::kCapUi));
    CHECK(h.automation->plugin_caps("plugin:MQ2Example") == plugin::kCapAll);
    CHECK(h.automation->plugin_caps("MQ2Example") == 0); // a bare name is no one
    CHECK(h.automation->plugin_caps("plugin:mq2example") == 0); // the exact name
    CHECK(h.automation->plugin_caps("plugin:NoSuchPlugin") == 0);
    // Answered from the loaded plugin, not by reading and hashing the plugin files (it is asked many times a frame):
    // with the file gone from the folder, the loaded plugin still has its capabilities.
    {
        std::error_code ec;
        fs::remove(plugin_dir / built.filename(), ec);
        REQUIRE_FALSE(ec);
        CHECK(h.automation->plugin_caps("plugin:MQ2Example") == plugin::kCapAll);
        fs::copy_file(built, plugin_dir / built.filename(), fs::copy_options::overwrite_existing);
    }
    // Both folders, each under its owner's tag; the plugin's is still its own.
    REQUIRE(ui.folders().size() == 2);
    CHECK(ui.folders()[0].first == "plugin:MQ2Example");
    CHECK(ui.folders()[0].second == plugin_dir);
    CHECK(ui.folders()[1].first == "script:mq2example");
    // hs.Plugin("MQ2Example") is the compiled plugin's; the script's by its tag.
    CHECK(ui.call("MQ2Example", "secret", {})->s == "plugin");
    CHECK(ui.call("script:mq2example", "secret", {})->s == "script");
    REQUIRE(ui.menu().size() == 1);
    CHECK(ui.menu()[0].owner() == "script:mq2example");

    // The script stops: only its own entries go.
    h.automation->scripts().stop("mq2example");
    REQUIRE(ui.folders().size() == 1);
    CHECK(ui.folders()[0].first == "plugin:MQ2Example");
    CHECK(ui.call("MQ2Example", "secret", {})->s == "plugin");
    CHECK(ui.menu().empty());
}

// A plugin the player switched off in Add-ons has no windows: its folder goes with it, and stays gone while it is off.
TEST_CASE("Automation: a plugin switched off in Add-ons takes its windows' folder away, and gives it back on") {
    AutomationHost h;
    const fs::path built = HAILSTONE_EXAMPLE_PLUGIN;
    const fs::path plugin_dir = h.world.dir / "data" / "plugins" / "MQ2Example";
    fs::create_directories(plugin_dir);
    fs::copy_file(built, plugin_dir / built.filename(), fs::copy_options::overwrite_existing);
    const auto has_folder = [&] {
        const auto& folders = h.automation->plugin_ui().folders();
        return std::any_of(folders.begin(), folders.end(),
                           [](const auto& f) { return f.first == "plugin:MQ2Example"; });
    };
    h.automation->frame();
    REQUIRE(has_folder());

    const auto data = h.world.dir / "data";
    REQUIRE(app::set_manual_addon_enabled(data, AddonKind::Plugin, "MQ2Example", false));
    h.automation->refresh_managed_addons();
    h.automation->frame();
    CHECK_FALSE(has_folder());
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    h.automation->frame();
    CHECK_FALSE(has_folder());

    REQUIRE(app::set_manual_addon_enabled(data, AddonKind::Plugin, "MQ2Example", true));
    // As the client does after a switch (ClientApp's add-on frame): the ceilings, then the refresh.
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    h.automation->refresh_managed_addons();
    h.automation->frame();
    CHECK(has_folder());
}
#endif

TEST_CASE("Automation: hailstone.item gives an item's click effect, and how long its recast has to go") {
    AutomationHost h;
    using A = net::GameConnectionTestAccess;
    net::Item clicky;
    clicky.name = "Mask of Tests";
    clicky.id = 4242;
    clicky.req_level = 60;
    net::ItemEffect& click = clicky.effects[net::kEffectClick];
    click.effect = 1234;
    click.type = 4;
    click.level = 55;
    click.extra = {static_cast<std::uint32_t>(-1), 3000, 120, 7, 0}; // charges, cast ms, recast s, timer group
    clicky.last_cast_time = static_cast<std::uint32_t>(std::time(nullptr)) + 90; // 90 s to go
    A::inventory(*h.world.conn).put(net::ItemSlot::possessions(net::kSlotGeneral1 + 2), clicky);
    h.automation->frame();
    h.write("clicky.lua", R"lua(
local hs = require('hailstone')
local it = hs.item(25)
print(string.format('[item] %s %d %d %d %d %d %d %d %d %d', it.name, it.click_spell, it.click_type, it.click_level,
  it.click_cast_time, it.click_recast, it.click_recast_type, it.click_max_charges, it.req_level, it.bag_slots))
print('[ready] ' .. tostring(it.click_ready_in >= 85 and it.click_ready_in <= 90))
local bag = hs.item(24)
print('[bag] ' .. bag.bag_slots .. ' ' .. tostring(bag.click_spell) .. ' ' .. tostring(bag.click_ready_in))
)lua");
    REQUIRE(h.automation->scripts().run("clicky", {}));
    h.automation->frame();
    const auto lines = h.chat();
    auto has = [&](const std::string& t) { return std::find(lines.begin(), lines.end(), t) != lines.end(); };
    CHECK(has("[item] Mask of Tests 1234 4 55 3000 120 7 -1 60 0"));
    CHECK(has("[ready] true"));
    CHECK(has("[bag] 4 0 nil")); // no click effect: no click fields
}

TEST_CASE("Automation: an add-on waits for the one it requires, starts with it and stops without it") {
    AutomationHost h;
    const auto data = h.world.dir / "data";
    const std::string code = "while true do require('mq').delay(10) end\n";
    auto managed = [&](const std::string& name, const std::string& requires_) {
        app::InstalledAddon a;
        a.name = name; a.source = "maker/" + name; a.version = "1.0.0";
        a.caps = plugin::kCapRead;
        a.autoload = a.enabled = true;
        a.files = {{"init.lua", code.size(), sha256(code)}};
        if (!requires_.empty()) a.dependencies.push_back(*parse_addon_dependency(requires_, true));
        h.write(name + "/init.lua", code);
        return a;
    };
    // app is listed (and so started) first: it must wait for core, whatever the order.
    fs::create_directories(app::addons_dir(data));
    REQUIRE(app::write_installed_addons(data, {managed("app", "core 1.0.0"), managed("core", "")}));
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    h.automation->refresh_managed_addons();
    h.automation->frame();
    CHECK(h.automation->scripts().running("core"));
    h.automation->frame();
    CHECK(h.automation->scripts().running("app"));

    // core stops: app stops with it, and says why.
    h.chat();
    REQUIRE(h.automation->scripts().stop("core"));
    h.automation->frame();
    CHECK_FALSE(h.automation->scripts().running("app"));
    const auto lines = h.chat();
    CHECK(std::find(lines.begin(), lines.end(), "[Add-ons] app stops: it needs core, which is not running") !=
          lines.end());

    // A record asking for a newer core than the one installed keeps app waiting.
    REQUIRE(app::write_installed_addons(data, {managed("app", "core 2.0.0"), managed("core", "")}));
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    h.automation->refresh_managed_addons();
    for (int i = 0; i < 3; ++i) h.automation->frame();
    CHECK(h.automation->scripts().running("core")); // enabled again: started by the rules
    CHECK_FALSE(h.automation->scripts().running("app"));
    std::string why;
    CHECK_FALSE(h.automation->scripts().run("app", {}, &why));
    CHECK(why == "app waits: it needs core 2.0.0 or later");
}

TEST_CASE("Automation: an add-on the player switches off stops what requires it, and says why; on again, both run") {
    AutomationHost h;
    const auto data = h.world.dir / "data";
    const std::string code = "while true do require('mq').delay(10) end\n";
    auto managed = [&](const std::string& name, const std::string& requires_) {
        app::InstalledAddon a;
        a.name = name; a.source = "maker/" + name; a.version = "1.0.0";
        a.caps = plugin::kCapRead;
        a.autoload = a.enabled = true;
        a.files = {{"init.lua", code.size(), sha256(code)}};
        if (!requires_.empty()) a.dependencies.push_back(*parse_addon_dependency(requires_, true));
        h.write(name + "/init.lua", code);
        return a;
    };
    fs::create_directories(app::addons_dir(data));
    REQUIRE(app::write_installed_addons(data, {managed("app", "core 1.0.0"), managed("core", "")}));
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    h.automation->refresh_managed_addons();
    h.automation->frame();
    h.automation->frame();
    REQUIRE(h.automation->scripts().running("core"));
    REQUIRE(h.automation->scripts().running("app"));

    // core is switched off: app stops with it, and the chat and a new start say why.
    h.chat();
    REQUIRE(app::set_addon_enabled(data, "core", false));
    h.automation->refresh_managed_addons();
    for (int i = 0; i < 3; ++i) h.automation->frame();
    CHECK_FALSE(h.automation->scripts().running("core"));
    CHECK_FALSE(h.automation->scripts().running("app"));
    const auto lines = h.chat();
    CHECK(std::find(lines.begin(), lines.end(),
                    "[Add-ons] app stops: it needs core, which is switched off in Add-ons") != lines.end());
    std::string why;
    CHECK_FALSE(h.automation->scripts().run("app", {}, &why));
    CHECK(why == "app waits: it needs core, which is switched off in Add-ons");

    // On again: the rules start core, and then app.
    REQUIRE(app::set_addon_enabled(data, "core", true));
    h.automation->set_addon_ceilings(app::addon_ceilings(data));
    h.automation->refresh_managed_addons();
    for (int i = 0; i < 3; ++i) h.automation->frame();
    CHECK(h.automation->scripts().running("core"));
    CHECK(h.automation->scripts().running("app"));
}

TEST_CASE("Automation: the callback profiler reports Lua memory and only counts recorded runs") {
    AutomationHost h;
    h.write("profiling.lua", "local mq = require('mq')\nwhile true do mq.delay(0) end");
    h.automation->frame();
    auto& scripts = h.automation->scripts();
    REQUIRE(scripts.run("profiling", {}));
    h.automation->frame();
    CHECK(scripts.callback_profile("profiling").calls == 0);
    CHECK(scripts.callback_profile("profiling").lua_bytes > 0);
    scripts.profile_callbacks(true);
    h.automation->frame();
    const auto profile = scripts.callback_profile("profiling");
    REQUIRE(profile.calls > 0);
    CHECK(profile.total_us >= profile.peak_us);
    scripts.profile_callbacks(false);
    h.automation->frame();
    CHECK(scripts.callback_profile("profiling").calls == profile.calls);
    scripts.profile_callbacks(false, true);
    CHECK(scripts.callback_profile("profiling").calls == 0);
    CHECK(scripts.callback_profile("profiling").lua_bytes > 0);
    scripts.stop("profiling");
    CHECK(scripts.callback_profile("profiling").lua_bytes == 0);
}

TEST_CASE("Automation: callback profile separates peak and total elapsed time") {
    test::ManualClock time;
    time.hold();
    const auto now = time.source();
    plugin::CallbackProfile profile;
    profile.begin(now());
    time.advance(std::chrono::milliseconds(5));
    profile.end(now());
    time.advance(std::chrono::milliseconds(100));
    profile.begin(now());
    time.advance(std::chrono::milliseconds(2));
    profile.end(now());
    CHECK(profile.calls == 2);
    CHECK(profile.total_us == doctest::Approx(7000));
    CHECK(profile.peak_us == doctest::Approx(5000));
}
