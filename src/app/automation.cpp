#include "app/automation.h"
#include "app/addon_dependency_gate.h"
#include "app/addon_hosted.h"

#include <chrono>
#include <set>
#include <format>
#include <future>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include <imgui.h>

#include "app/addon_install.h"
#include "app/autoexec.h"
#include "app/plugin_consent_delay.h"
#include "core/file_writer.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "game/eq_names.h"
#include "game/mq_colors.h"
#include "game/nameplate_canvas.h"
#include "game/spells.h"
#include "mq/commands.h"
#include "mq/lua_mq.h"
#include "mq/chat_text_filter.h"
#include "mq/map_filter.h"
#include "mq/tlo.h"
#include "net/actor_bus.h"
#include "net/actor_mesh.h"
#include "net/game_connection.h"
#include "platform/process.h"
#include "plugin/native_plugins.h"
#include "plugin/policy.h"
#include "plugin/ui_bridge.h"
#include "ui/lua/lua_host.h"

namespace hailstone::app {

namespace fs = std::filesystem;

namespace {
// The data folder's own folder first, then the install's when that is another folder and exists (a non-portable
// install: scripts or plugins shipped beside the binary).
std::vector<fs::path> search_dirs(const fs::path& data, const fs::path& install) {
    std::vector<fs::path> dirs{data};
    std::error_code ec;
    if (!install.empty() && fs::is_directory(install, ec) && !fs::equivalent(data, install, ec)) dirs.push_back(install);
    return dirs;
}

mq::CfgLoad to_mq(CfgFile&& file) {
    return mq::CfgLoad{path_utf8(file.file), std::move(file.lines), std::move(file.refused)};
}
} // namespace

struct Automation::Impl {
    AutomationEnv env;
    plugin::Hooks hooks;
    std::shared_ptr<game::ExtensionChain> extensions = std::make_shared<game::ExtensionChain>();
    game::NameplateCanvasRegistry nameplates;
    plugin::UiBridge plugin_ui;
    plugin::Policy policy;
    std::vector<plugin::Ceiling> registry_ceilings;
    bool enforcement_identities_ready = false;
    fs::path enforcement_profile;
    mq::Registry registry;
    mq::Context ctx;
    mq::MapFilters map_filters;
    mq::ChatTextFilters chat_text_filters;
    mq::MapFilterTargetPathState map_filter_target_path;
    std::unique_ptr<mq::Commands> commands;
    std::unique_ptr<net::actors::Bus> actors; // (before scripts: it outlives them)
    std::unique_ptr<mq::ScriptHost> scripts;
    std::unique_ptr<plugin::NativePlugins> plugins;
    // The installed add-ons' dependencies (app/addon_dependency_gate.h): what waits for another to run.
    AddonDependencyGate dependencies;
    // The hosted add-ons (app/addon_hosted.h): what their hosts may load, and what they say they loaded.
    HostedAddons hosted;
    std::set<std::string> kept_orphans; // running without a dependency, but not stopped (the server requires them)
    bool running(std::string_view name) const {
        if ((plugins && plugins->loaded(name)) || (scripts && scripts->running(name))) return true;
        return hosted.running(name, [this](std::string_view host) { return plugins && plugins->loaded(host); });
    }
    // installed.txt changed: the dependencies and the hosted add-ons are the new records'.
    void installed_changed() {
        const AddonRegistry installed = read_addon_registry(env.data_dir);
        // The player's switches are read here too (installed.txt and addons/switched-off.txt change together).
        const AddonOffTest off = as_off_test(addon_switches(env.data_dir, installed.addons));
        dependencies.set_installed(installed.addons, off);
        hosted.set_installed(installed);
        if (scripts) scripts->set_addon_switches(off);
        if (plugins) plugins->set_addon_switches(off);
    }
    int hosted_status(std::string_view host, std::string_view slot, std::string_view name, std::string& why) const {
        HostedAddons::Checks checks;
        const auto is_running = [this](std::string_view n) { return running(n); };
        checks.unmet = [&](std::string_view n) { return dependencies.unmet_now(n, is_running); };
        checks.server_allows = [this](std::string_view source) {
            const auto& rules = policy.current();
            return !rules || !rules->addons.enabled || plugin::addon_allowed(rules->addons, source);
        };
        return static_cast<int>(hosted.status(host, slot, name, checks, why));
    }
    std::string start_blocked(std::string_view name, bool& fresh) {
        return dependencies.blocked(name, [this](std::string_view n) { return running(n); }, &fresh);
    }
    // Once a frame: a waiting add-on whose dependencies now run is started by the rules, and one whose dependency
    // stopped stops too.
    void check_dependencies() {
        const auto is_running = [this](std::string_view n) { return running(n); };
        // Stopping one can orphan another that needs it: a few passes settle a chain. One the server requires stays
        // (NativePlugins::unload says so once) and is not tried again while it runs.
        std::erase_if(kept_orphans, [&](const std::string& n) { return !running(n); });
        for (int pass = 0; pass < 8; ++pass) {
            bool stopped = false;
            for (const auto& [name, why] : dependencies.orphaned(is_running)) {
                if (kept_orphans.contains(name)) continue;
                // Its host loaded it and alone can stop it: told once, and left while it runs.
                if (!plugins->loaded(name) && !scripts->running(name) && hosted.reported(name)) {
                    print("[Add-ons] " + name + " should stop: it " + why + "; unload it in the plugin that runs it", 0);
                    kept_orphans.insert(name);
                    continue;
                }
                print("[Add-ons] " + name + " stops: it " + why, 0);
                if (plugins->loaded(name)) plugins->unload(name);
                else scripts->stop(name);
                if (!running(name)) stopped = true;
                else kept_orphans.insert(name);
            }
            if (!stopped) break;
        }
        if (dependencies.ready(is_running)) recheck();
    }
    std::set<std::string> autoskill_holds; // the scripts holding autoskill off
    std::uint32_t policy_serial = 0;
    bool had_policy = false;
    fs::path class_names_dir; // the server folder the class names were given on (game/eq_names.h)
    char run_name[128] = {};
    std::chrono::steady_clock::time_point consent_checked{};
    PluginConsentDelay consent_delay;
    bool profiling = false;
    // The dev window's compiled plugins: NativePlugins::list() reads and hashes every plugin file and reads the
    // approvals file, so it is asked once a second (and at once after a button there), not every frame.
    std::vector<plugin::NativePlugins::Info> dev_plugins;
    std::optional<std::chrono::steady_clock::time_point> dev_plugins_at;
    std::future<std::vector<plugin::NativePlugins::Listed>> dev_plugins_listing; // on the reader thread
    // MacroQuest's .cfg files (app/autoexec.h, docs/autoexec.md): the names to run at the next frame() and at the
    // one after (zoned.cfg, which MacroQuest runs delayed), run there rather than inside the hook that raised them.
    plugin::Hooks::Owner cfg_owner = 0;
    std::vector<std::string> cfg_now, cfg_next;
    int cfg_state = plugin::kGameStatePreCharSelect;
    bool cfg_autoexec_done = false; // AutoExec.cfg: once a run
    bool cfg_from_select = false;   // character select seen: the next world entry runs InGame.cfg and the rest
    bool cfg_zone_pending = false;  // a zone-in came before the game state said "in game" (the first one)

    net::GameConnection* conn() const { return env.connection ? env.connection() : nullptr; }

    const mq::Context& context() {
        ctx.registry = &registry;
        ctx.conn = conn();
        ctx.nav = env.nav ? env.nav() : nullptr;
        ctx.server_name = env.server_name ? env.server_name() : std::string();
        return ctx;
    }

    void print(const std::string& text, std::uint32_t rgb = 0) {
        if (net::GameConnection* c = conn()) c->ui_message(text, rgb);
        else log::info("{}", game::strip_mq_colors(text)); // the log is plain text (game/mq_colors.h)
    }

    void zone_notice(const std::string& text, const std::string& subject, bool stop) {
        if (net::GameConnection* c = conn()) c->zone_client_message(text, subject, stop);
        else log::info("{}", text);
    }

    // A command line as the player's would go (the hooks first: GameConnection::send_command).
    void run(const std::string& line) {
        if (net::GameConnection* c = conn()) {
            c->send_command(line);
        } else {
            std::string l = line;
            hooks.command(l);
        }
    }

    std::vector<std::string> autoload() const {
        std::vector<std::string> out;
        for (auto& s : mq::split_index(env.autoload)) out.push_back(s);
        return out;
    }

    void sync_policy() {
        net::GameConnection* c = conn();
        std::uint32_t serial = c ? c->server_rules_serial() : 0;
        bool has = c && c->server_rules();
        // Keep the vanilla map lock in sync even when the rules serial did not change (e.g. after detaching from a
        // shown box whose frame(true) set it).
        map_filters.set_vanilla_locked(has && c->server_rules()->map_vanilla);
        // The session left the server (disconnected, or another server's rules): the names its plugins and scripts
        // gave the classes go with it, whatever still runs (game/eq_names.h). Character select keeps them.
        if (!has || c->server_rules()->dir != class_names_dir) {
            game::clear_class_name_overrides();
            class_names_dir = has ? c->server_rules()->dir : fs::path();
        }
        if (serial == policy_serial && has == had_policy) return;
        policy_serial = serial;
        had_policy = has;
        fs::path dir;
        if (has) {
            policy.set(*c->server_rules());
            dir = c->server_rules()->dir;
        } else {
            policy.clear();
        }
        map_filters.set_vanilla_locked(has && c->server_rules()->map_vanilla);
        // The server's scripts and plugins are looked for first (servers/<profile>/scripts and plugins).
        // Out of the world (character select, a login, disconnected): the character's autorun list goes until a
        // character's zone-in sets it again (ClientApp's zone-in).
        if (!has || c->server_rules()->provisional) scripts->set_autorun_file({});
        scripts->set_server_dir(dir.empty() ? fs::path() : dir / "scripts");
        plugins->set_server_dir(dir.empty() ? fs::path() : dir / "plugins");
        recheck(has);
    }

    // What runs, checked again against the policy (the server's rules, or the add-ons' ceilings, changed).
    void recheck(bool zone_policy = false) {
        const auto& rules = policy.current();
        if (!rules || !rules->addons.enabled) {
            enforcement_identities_ready = false;
        } else if (!enforcement_identities_ready || enforcement_profile != rules->dir) {
            // Ordinary startup/install reads only the registry. Attribute changed/extra code before an opted-in
            // policy is applied, and again after a managed install refreshes its baseline ceilings.
            auto ceilings = registry_ceilings;
            for (auto& c : addon_ceilings(env.data_dir, true))
                if (!c.verified) ceilings.push_back(std::move(c));
            policy.set_ceilings(std::move(ceilings));
            enforcement_identities_ready = true;
            enforcement_profile = rules->dir;
        }
        std::vector<std::string> script_autoload;
        for (auto& s : mq::split_index(env.script_autoload)) script_autoload.push_back(s);
        scripts->policy_changed(script_autoload, zone_policy);
        plugins->policy_changed(autoload(), zone_policy);
    }

    // The server as the player knows it: the saved server's name, else the world's.
    std::string server_label() const {
        std::string s = env.profile_name ? env.profile_name() : std::string();
        if (s.empty() && env.server_name) s = env.server_name();
        return s.empty() ? std::string("this server") : s;
    }
    CfgFolders cfg_folders() const {
        CfgFolders f;
        f.data = env.data_dir;
        f.global = env.data_dir / "cfg";
        if (fs::path dir = env.server_dir ? env.server_dir() : fs::path(); !dir.empty()) f.server = dir / "cfg";
        if (fs::path dir = env.character_dir ? env.character_dir() : fs::path(); !dir.empty()) f.character = dir / "cfg";
        return f;
    }

    // MQ's PluginsSetGameState: AutoExec once (at the first character select or world entry), CharSelect at each
    // character select, and after one InGame, <server>_<character> and <Class> (GetClassDesc: the stock names).
    void cfg_game_state(int state) {
        cfg_state = state;
        if (state == plugin::kGameStatePreCharSelect) cfg_zone_pending = false;
        if (state != plugin::kGameStateCharSelect && state != plugin::kGameStateInGame) return;
        if (!cfg_autoexec_done) {
            cfg_autoexec_done = true;
            cfg_now.emplace_back("AutoExec");
        }
        if (state == plugin::kGameStateCharSelect) {
            cfg_from_select = true;
            cfg_now.emplace_back("CharSelect");
            return;
        }
        if (cfg_from_select) {
            cfg_from_select = false;
            cfg_now.emplace_back("InGame");
            if (net::GameConnection* c = conn()) {
                const std::string server = env.server_name ? env.server_name() : std::string();
                if (!server.empty() && !c->character_name().empty())
                    cfg_now.push_back(server + "_" + c->character_name());
                if (c->profile()) cfg_now.push_back(game::stock_class_name(c->profile()->class_));
            }
        }
        if (std::exchange(cfg_zone_pending, false)) cfg_zoned();
    }

    // MQ's PluginsEndZone, in game: zoned.cfg delayed (the next pulse), then the zone's own at once, so the zone's
    // lines run first, as in MacroQuest.
    void cfg_zoned() {
        cfg_next.emplace_back("zoned");
        if (net::GameConnection* c = conn(); c && !c->world().zone_short_name.empty())
            cfg_now.push_back(c->world().zone_short_name);
    }

    // The names due, each its most specific file's lines run as the player's typed lines, under one line budget.
    void run_cfgs() {
        std::vector<std::string> names = std::exchange(cfg_now, std::move(cfg_next));
        cfg_next.clear();
        if (names.empty()) return;
        const CfgFolders folders = cfg_folders();
        std::vector<mq::CfgLoad> files;
        for (const std::string& name : names) {
            const auto file = find_cfg(folders, name);
            if (!file) continue;
            auto loaded = read_cfg(*file);
            if (!loaded) continue;
            log::info("cfg: running {} ({} lines)", path_utf8(*file), loaded->lines.size());
            files.push_back(to_mq(std::move(*loaded)));
        }
        if (!files.empty()) commands->run_cfg_files(files);
    }

    void dev_window();
    void consent_window();
    void refresh_consent() {
        // Another Hailstone of a box set may answer the same question: its answer is taken from the file.
        const auto now = std::chrono::steady_clock::now();
        if (plugins->consent() && now - consent_checked > std::chrono::seconds(1)) {
            consent_checked = now;
            plugins->recheck_consent();
        }
        ui::lua::set_consent_guard(plugins->consent().has_value());
    }
};

void* Automation::plugin_imgui_context() const {
    const Impl& m = *impl_;
    return m.env.imgui_context ? m.env.imgui_context() : static_cast<void*>(ImGui::GetCurrentContext());
}

Automation::Automation(AutomationEnv env) : impl_(std::make_unique<Impl>()) {
    Impl& m = *impl_;
    m.env = std::move(env);
    if (m.env.config) {
        m.map_filters.load(*m.env.config);
        m.chat_text_filters.load(*m.env.config);
    }
    mq::register_game_tlos(m.registry);
    m.registry.set_denial_notice([&m](const std::string& t) { m.print(t); });
    m.ctx.window_open = [&m](std::string_view w) { return m.env.window_open && m.env.window_open(w); };
    m.ctx.window_child = m.env.window_child;
    m.ctx.window_act = m.env.window_act;
    m.ctx.cursor_attachment = m.env.cursor_attachment;
    m.ctx.plugin_loaded = [&m](std::string_view p) { return m.plugins && m.plugins->loaded(p); };
    m.ctx.ability = m.env.ability;
    m.ctx.foreground = m.env.foreground;
    m.ctx.can_see = m.env.can_see;
    m.ctx.line_of_sight = m.env.line_of_sight;
    m.ctx.config_path = path_utf8(m.env.data_dir / "scripts" / "config");
    m.ctx.run_command = [&m](std::string_view line) {
        m.run(std::string(line));
        return true;
    };
    m.ctx.act = [&m](std::string_view action, std::int64_t arg) {
        net::GameConnection* c = m.conn();
        if (!c) return false;
        // A read that acts, held to what /removebuff and /removeaura need (as the window methods are).
        if ((plugin::caller_caps() & plugin::kCapActions) == 0) {
            c->ui_message(std::format("{}: the {} method needs the server's 'actions' permission", plugin::caller_name(),
                                      action == "remove_aura" ? "aura's Remove" : "buff's Remove"));
            return false;
        }
        if (action == "remove_buff" && arg >= 0 && arg < game::kBuffSlots) {
            c->remove_buff(static_cast<int>(arg));
            return true;
        }
        if (action == "remove_aura" && arg > 0 && arg <= std::numeric_limits<std::uint32_t>::max()) {
            c->remove_aura(static_cast<std::uint32_t>(arg));
            return true;
        }
        return false;
    };
    m.ctx.lua_dir = path_utf8(m.env.data_dir / "scripts" / "lua");
    m.ctx.lua_modules_dir = path_utf8(m.env.data_dir / "scripts" / "lua_modules");
    m.ctx.lua_scripts = [&m]() {
        std::vector<mq::LuaScriptInfo> out;
        if (!m.scripts) return out;
        for (auto& i : m.scripts->list()) out.push_back({std::move(i.name), std::move(i.status), std::move(i.args)});
        return out;
    }; // the scripts' config_dir below
    // A script's own folder in it (plugin::caller_name() is the running script's or plugin's name; a plugin of a
    // running script's name would get that folder, which it may write anyway).
    m.ctx.caller_config_path = [&m]() -> std::optional<std::string> {
        const std::string_view caller = plugin::caller_name();
        if (caller.empty() || !m.scripts) return std::nullopt;
        return m.scripts->config_dir_of(caller);
    };

    mq::CommandEnv ce;
    ce.hooks = &m.hooks;
    ce.registry = &m.registry;
    ce.map_filters = &m.map_filters;
    ce.context = [&m]() -> const mq::Context& { return m.context(); };
    ce.echo = [&m](const std::string& t) { m.print(t); };
    ce.echo_coded = [&m](const std::string& t) {
        if (net::GameConnection* c = m.conn()) c->client_message(t);
        else log::info("{}", game::strip_mq_colors(t));
    };
    ce.run = [&m](const std::string& l) { m.run(l); };
    ce.allow_server_command = [&m](std::string_view name) {
        auto* connection = m.conn();
        return !connection || connection->allow_server_command(name);
    };
    ce.set_target = [&m](std::uint32_t id) {
        if (net::GameConnection* c = m.conn()) c->set_target(id);
    };
    ce.set_door_target = [&m](std::optional<std::uint8_t> id) {
        if (net::GameConnection* c = m.conn()) c->set_door_target(id);
    };
    ce.set_item_target = [&m](std::optional<std::uint32_t> id) {
        if (net::GameConnection* c = m.conn()) c->set_item_target(id);
    };
    ce.face = m.env.face;
    ce.look = m.env.look;
    ce.keypress = m.env.keypress;
    ce.load_cfg = [&m](std::string_view name, bool typed) -> std::optional<mq::CfgLoad> {
        auto file = load_cfg(m.cfg_folders(), name, typed);
        if (!file) return std::nullopt;
        return to_mq(std::move(*file));
    };
    m.commands = std::make_unique<mq::Commands>(ce);
    m.cfg_owner = m.hooks.new_owner("cfg");
    m.hooks.on_game_state(m.cfg_owner, [&m](int state) { m.cfg_game_state(state); });
    m.hooks.on_zone(m.cfg_owner, [&m](plugin::ZonePhase phase) {
        if (phase != plugin::ZonePhase::End) return;
        if (m.cfg_state == plugin::kGameStateInGame) m.cfg_zoned();
        else m.cfg_zone_pending = true;
    });

    // The actors' post office: the other clients on this machine through the mesh (presence files under
    // <data>/actors), or this client's scripts alone when it is off or cannot start.
    std::unique_ptr<net::actors::Network> actor_network;
    if (m.env.actors_network && !m.env.data_dir.empty()) {
        net::actors::MeshOptions mesh;
        mesh.dir = m.env.data_dir / "actors";
        mesh.wake = m.env.wake;
        std::string why;
        actor_network = net::actors::MeshNetwork::open(std::move(mesh), why);
        if (!actor_network) log::warn("actors: scripts reach only this client: {}", why);
    }
    m.actors = std::make_unique<net::actors::Bus>(net::actors::new_uuid(),
                                                  static_cast<std::uint32_t>(platform::process_id()),
                                                  std::move(actor_network));

    std::error_code ec;
    mq::ScriptEnv se;
    se.actors = m.actors.get();
    se.hooks = &m.hooks;
    se.policy = &m.policy;
    se.registry = &m.registry;
    se.context = ce.context;
    se.print = ce.echo;
    se.zone_notice = [&m](const std::string& t, const std::string& subject, bool stop) { m.zone_notice(t, subject, stop); };
    se.run = ce.run;
    // Scripts run from scripts/lua/ alone; scripts/lua_modules/ holds the modules they share.
    se.dirs = search_dirs(m.env.data_dir / "scripts" / "lua", m.env.install_dir / "scripts" / "lua");
    se.module_dirs = search_dirs(m.env.data_dir / "scripts" / "lua_modules", m.env.install_dir / "scripts" / "lua_modules");
    se.old_script_dirs = search_dirs(m.env.data_dir / "scripts", m.env.install_dir / "scripts");
    se.config_dir = m.env.data_dir / "scripts" / "config";
    // Scripts as plugins (mq/lua_hailstone.cpp): the same chain, UI bridge and packets as the compiled plugins.
    se.extensions = m.extensions.get();
    se.nameplates = &m.nameplates;
    if (!m.env.data_dir.empty()) m.plugin_ui.load_settings(m.env.data_dir / "addon-settings.ini");
    se.ui = &m.plugin_ui;
    se.web = m.env.web;
    se.texture = m.env.script_texture;
    se.open_link = m.env.open_link;
    se.connection = [&m] { return m.conn(); };
    se.hold_autoskill = [&m](const std::string& script, bool hold) {
        if (hold) m.autoskill_holds.insert(script);
        else m.autoskill_holds.erase(script);
    };
    se.autoskill_list = m.env.autoskill_list;
    se.use_ability = m.env.use_ability;
    se.max_camera_distance = m.env.max_camera_distance;
    se.set_max_camera_distance = m.env.set_max_camera_distance;
    se.send = [&m](plugin::Stream s, const net::AppPacket& p) {
        if (net::GameConnection* c = m.conn()) {
            if (s == plugin::Stream::World) c->send_world_packet(p);
            else c->send_zone_packet(p);
        }
    };
    // A compiled plugin's name, also one the add-on manager installed (built later than this env: asked at call time).
    se.plugin_named = [&m](std::string_view name) {
        if (m.plugins && m.plugins->has_plugin(name)) return true;
        const auto addons = read_installed_addons(m.env.data_dir);
        const InstalledAddon* a = find_addon(addons, name);
        return a && a->kind == AddonKind::Plugin;
    };
    se.started = [&m](const std::string& script) { m.cfg_now.push_back(script + "-AutoExec"); };
    se.start_blocked = [&m](std::string_view name, bool& fresh) { return m.start_blocked(name, fresh); };
    se.addon_version = [&m](std::string_view name) {
        return m.dependencies.running_version(name, [&m](std::string_view n) { return m.running(n); });
    };
    fs::create_directories(se.dirs.front(), ec);
    m.scripts = std::make_unique<mq::ScriptHost>(se);

    plugin::NativeEnv ne;
    ne.hooks = &m.hooks;
    ne.policy = &m.policy;
    ne.registry = &m.registry;
    ne.context = ce.context;
    ne.print = [&m](const std::string& t, std::uint32_t rgb) { m.print(t, rgb); };
    ne.zone_notice = se.zone_notice;
    ne.run = ce.run;
    ne.send = [&m](plugin::Stream s, const net::AppPacket& p) {
        if (net::GameConnection* c = m.conn()) {
            if (s == plugin::Stream::World) c->send_world_packet(p);
            else c->send_zone_packet(p);
        }
    };
    ne.imgui_context = [this] { return plugin_imgui_context(); };
    ne.extensions = m.extensions.get();
    ne.ui = &m.plugin_ui;
    ne.nameplates = &m.nameplates;
    ne.web = m.env.web;
    ne.connection = [&m] { return m.conn(); };
    ne.world_placement_scene = m.env.world_placement_scene;
    ne.world_placement_input_allowed = m.env.world_placement_input_allowed;
    ne.max_camera_distance = m.env.max_camera_distance;
    ne.set_max_camera_distance = m.env.set_max_camera_distance;
    ne.ui_icon = m.env.ui_icon;
    ne.ui_font = m.env.ui_font;
    ne.hot_button = m.env.hot_button;
    ne.set_hot_button = m.env.set_hot_button;
    ne.hot_bar_page = m.env.hot_bar_page;
    ne.set_hot_bar_page = m.env.set_hot_bar_page;
    ne.use_ability = m.env.use_ability;
    ne.ability = m.env.ability;
    ne.ability_bulk = m.env.ability_bulk;
    ne.spell_description = m.env.spell_description;
    ne.dirs = search_dirs(m.env.data_dir / "plugins", m.env.install_dir / "plugins");
    ne.cache_dir = m.env.data_dir / "cache" / "plugins";
    ne.config_dir = m.env.data_dir / "plugins";
    ne.scripts_config_dir = se.config_dir; // the scripts' settings folder, as MacroQuest.Path[config]
    ne.loaded = [&m](const std::string& name) { m.cfg_now.push_back(name + "-AutoExec"); };
    ne.unloaded = [&m](const std::string& name) { m.hosted.host_gone(name); };
    ne.hosted_status = [&m](std::string_view host, std::string_view slot, std::string_view name, std::string& why) {
        return m.hosted_status(host, slot, name, why);
    };
    ne.hosted_running = [&m](std::string_view host, std::string_view slot, std::string_view name, bool running) {
        return m.hosted.set_running(host, slot, name, running);
    };
    ne.start_blocked = se.start_blocked;
    ne.addon_version = se.addon_version;
    fs::create_directories(ne.dirs.front(), ec);
    m.plugins = std::make_unique<plugin::NativePlugins>(ne);
}

// The owner may have destroyed the connection already (its members go in reverse order): what the plugins and
// scripts say as they stop goes to the log, not through a dangling GameConnection.
Automation::~Automation() {
    impl_->env.connection = nullptr;
    shutdown();
}

void Automation::set_addon_ceilings(std::vector<plugin::Ceiling> ceilings) {
    Impl& m = *impl_;
    m.registry_ceilings = std::move(ceilings);
    m.enforcement_identities_ready = false;
    // installed.txt changed with them: the dependencies are the new records' before anything starts again.
    m.installed_changed();
    if (!m.policy.current() || !m.policy.current()->addons.enabled)
        m.policy.set_ceilings(m.registry_ceilings);
    m.recheck();
}

std::size_t Automation::retry_required_addons() {
    const std::size_t plugins = impl_->plugins->retry_required_addons();
    return plugins + impl_->scripts->retry_required_addons();
}

void Automation::set_beacon_command(std::function<void(std::string_view)> command) {
    impl_->plugins->set_beacon_command(std::move(command));
}

bool Automation::legacy_beacon_active() const { return impl_->plugins && impl_->plugins->legacy_beacon_active(); }

bool Automation::required_addons_ready(std::string* problem) const {
    if (problem) problem->clear();
    if (!impl_->plugins->required_addons_ready(problem)) return false;
    return impl_->scripts->required_addons_ready(problem);
}

void Automation::refresh_managed_addons() {
    impl_->scripts->set_managed_addons(managed_addon_scripts(impl_->env.data_dir));
    impl_->installed_changed();
}

plugin::Hooks& Automation::hooks() { return impl_->hooks; }
std::shared_ptr<game::ExtensionChain> Automation::extensions() { return impl_->extensions; }
game::NameplateCanvasRegistry& Automation::nameplates() { return impl_->nameplates; }
plugin::UiBridge& Automation::plugin_ui() { return impl_->plugin_ui; }
mq::ScriptHost& Automation::scripts() { return *impl_->scripts; }
void Automation::set_zone_autorun_file(const fs::path& file) { impl_->scripts->set_autorun_file(file, true); }

std::uint32_t Automation::plugin_caps(std::string_view tag) const {
    // By the owner's tag alone (plugin::UiBridge::owner_tag): a script named after a compiled plugin never gets the
    // plugin's capabilities, nor the other way round.
    auto owner = plugin::UiBridge::parse_tag(tag);
    if (!owner) return 0;
    const std::string& name = owner->second;
    // Asked at every switch to a plugin's code in the Lua UI, many times a frame: the loaded plugin's own entry, not
    // NativePlugins::list(), which reads and hashes every plugin file; a script's, not ScriptHost::list().
    if (owner->first == plugin::UiBridge::Kind::Plugin) return impl_->plugins ? impl_->plugins->loaded_caps(name) : 0;
    if (owner->first == plugin::UiBridge::Kind::Script) return impl_->scripts ? impl_->scripts->caps_of(name) : 0;
    return 0;
}

bool Automation::web_owner_alive(const std::string& owner) const {
    if (owner.empty()) return true;
    if (owner.rfind("script:", 0) == 0) return impl_->scripts && impl_->scripts->running(owner.substr(7));
    if (owner.rfind("plugin:", 0) == 0) return plugin_caps(owner) != 0;
    return false;
}
bool Automation::autoskill_held() {
    auto& holds = impl_->autoskill_holds;
    std::erase_if(holds, [this](const std::string& name) { return !impl_->scripts || !impl_->scripts->running(name); });
    return !holds.empty();
}
const mq::Registry& Automation::registry() const { return impl_->registry; }
const mq::Context& Automation::context() { return impl_->context(); }
mq::MapFilters& Automation::map_filters() { return impl_->map_filters; }
const mq::MapFilters& Automation::map_filters() const { return impl_->map_filters; }
mq::ChatTextFilters& Automation::chat_text_filters() { return impl_->chat_text_filters; }

std::optional<plugin::ConsentPrompt> Automation::plugin_consent() const {
    const Impl& m = *impl_;
    auto p = m.plugins ? m.plugins->consent() : std::nullopt;
    if (p) p->server = m.server_label();
    return p;
}

void Automation::answer_plugin_consent(std::optional<bool> allow) {
    if (impl_->plugins) impl_->plugins->answer_consent(allow);
}

bool Automation::login_plugins_ready() {
    Impl& m = *impl_;
    m.sync_policy();
    m.refresh_consent();
    return !m.plugins->consent();
}

void Automation::frame(bool display_only) {
    Impl& m = *impl_;
    const auto now = std::chrono::steady_clock::now();
    net::GameConnection* connection = m.conn();
    const auto* rules = connection && connection->server_rules() ? &*connection->server_rules() : nullptr;
    if (display_only) {
        // Attached to a headless box: keep the display's map filters and vanilla lock in sync with the box's rules
        // without loading or pulsing plugins and scripts (those run in the box).
        m.map_filters.set_vanilla_locked(rules && rules->map_vanilla);
        m.map_filters.set_suspended(connection && !connection->server_command_allowed("/mapfilter"));
        m.map_filters.set_held(mq::MapFilter::Npc, rules && !rules->qol.map_npcs);
        m.map_filters.set_held(mq::MapFilter::TargetLine, rules && !rules->qol.map_target_line);
        if (connection) mq::update_map_filter_target_path(m.map_filters, *connection, m.map_filter_target_path, now);
        return;
    }
    m.sync_policy();
    m.plugins->sync_beacon();
    m.refresh_consent();
    // Checked every frame: a GM status rule can change the answer without a new hailstone.cfg.
    m.map_filters.set_suspended(connection && !connection->server_command_allowed("/mapfilter"));
    // The server's [qol] map_npcs and map_target_line (docs/dev-ui.md "QoL tab").
    m.map_filters.set_held(mq::MapFilter::Npc, rules && !rules->qol.map_npcs);
    m.map_filters.set_held(mq::MapFilter::TargetLine, rules && !rules->qol.map_target_line);
    if (connection) mq::update_map_filter_target_path(m.map_filters, *connection, m.map_filter_target_path, now);
    m.hooks.pulse();
    // Who this client is to the others' scripts (MQ's GetClientIdentification: login name, server, character).
    m.actors->set_client(m.env.account_name ? m.env.account_name() : std::string(),
                         m.env.server_name ? m.env.server_name() : std::string(),
                         connection ? connection->character_name() : std::string());
    m.scripts->pulse();
    m.check_dependencies();
    m.run_cfgs();
}

void Automation::imgui(bool dev) {
    Impl& m = *impl_;
    m.scripts->imgui();
    m.plugins->imgui();
    m.hooks.imgui();
    if (!ui::lua::replaces("PluginConsent")) m.consent_window();
    if (dev) m.dev_window();
    ui::lua::raise_guarded_windows(); // the question above every window drawn this frame
}

bool Automation::draws_every_refresh() const {
    const Impl& m = *impl_;
    return (m.scripts && m.scripts->draws_every_refresh()) || (m.plugins && m.plugins->draws_every_refresh()) ||
           m.hooks.has_imgui_hooks();
}

bool Automation::world_wanted() const { return impl_->plugins && impl_->plugins->world_wanted(); }

void Automation::world_frame(HailstoneWorldFrame frame, plugin::WorldQueries queries) {
    if (impl_->plugins) impl_->plugins->world_frame(frame, std::move(queries));
}

const std::vector<plugin::OwnedWorldBatch>& Automation::world_batches() const {
    static const std::vector<plugin::OwnedWorldBatch> empty;
    return impl_->plugins ? impl_->plugins->world_batches() : empty;
}

const std::vector<plugin::OwnedWorldDecal>& Automation::world_decals() const {
    static const std::vector<plugin::OwnedWorldDecal> empty;
    return impl_->plugins ? impl_->plugins->world_decals() : empty;
}

void Automation::world_recorded(std::size_t batch, std::uint32_t vertices) {
    if (impl_->plugins) impl_->plugins->world_recorded(batch, vertices);
}

void Automation::world_decal_recorded(std::size_t index) {
    if (impl_->plugins) impl_->plugins->world_decal_recorded(index);
}

void Automation::world_finish(bool submitted, bool presented) {
    if (impl_->plugins) impl_->plugins->world_finish(submitted, presented);
}

void Automation::world_unavailable() {
    if (impl_->plugins) impl_->plugins->world_unavailable();
}

bool Automation::world_placement_aiming() const {
    return impl_->plugins && impl_->plugins->world_placement_aiming();
}

void Automation::world_placement_update(std::optional<plugin::WorldPlacementPoint> ground, bool pressed, bool released) {
    if (impl_->plugins) impl_->plugins->world_placement_update(ground, pressed, released);
}

void Automation::world_placement_cancel() {
    if (impl_->plugins) impl_->plugins->world_placement_cancel();
}

void Automation::world_placement_player_cancel() {
    if (impl_->plugins) impl_->plugins->world_placement_player_cancel();
}

void Automation::world_placement_player_input() {
    if (impl_->plugins) impl_->plugins->world_placement_player_input();
}

void Automation::shutdown() {
    Impl& m = *impl_;
    world_unavailable();
    if (m.scripts) m.scripts->stop_all();
    if (m.plugins) m.plugins->unload_all();
}

// The server plugins' question when no UI pack draws it: the server, each plugin's file, size and hash, the
// warning, Allow and Don't allow; the close box puts it away until the next zone-in.
void Automation::Impl::consent_window() {
    auto prompt = plugins->consent();
    if (!prompt) return;
    const std::string server = server_label();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.4f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.95f);
    bool open = true;
    const plugin::ConsentWording words = plugin::consent_wording(*prompt, server);
    const bool visible = ImGui::Begin((words.title + ui::lua::kConsentWindowId).c_str(), &open,
                                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize |
                                          ImGuiWindowFlags_NoCollapse);
    ui::lua::guard_current_window();
    const bool armed = visible &&
                       consent_delay.armed(prompt->serial, ImGui::GetFrameCount(), std::chrono::steady_clock::now());
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
    ImGui::TextUnformatted(words.intro.c_str());
    ImGui::PopTextWrapPos();
    for (const auto& f : prompt->files) {
        ImGui::BulletText("%s  (%s, %llu bytes)", f.name.c_str(), f.file.filename().string().c_str(),
                          static_cast<unsigned long long>(f.size));
        ImGui::TextDisabled("    sha256 %s", to_hex(f.sha256).substr(0, 16).c_str());
    }
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "%s", words.warning.c_str());
    ImGui::TextDisabled("Your answer is kept for this server. The add-on list on the login screen can change it.");
    ImGui::PopTextWrapPos();
    const float em = ImGui::GetFontSize();
    ImGui::BeginDisabled(!armed);
    if (ImGui::Button("Allow", ImVec2(em * 7.0f, 0.0f)) && armed) plugins->answer_consent(true);
    ImGui::SameLine();
    if (ImGui::Button("Don't allow", ImVec2(em * 7.0f, 0.0f)) && armed) plugins->answer_consent(false);
    ImGui::EndDisabled();
    ImGui::End();
    if (!open) plugins->answer_consent(std::nullopt);
}

// The developer window: the server's rules, the plugins and scripts found with their hashes, and controls to load,
// run and stop them.
void Automation::Impl::dev_window() {
    ImGui::SetNextWindowSize(ImVec2(620, 420), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Plugins & Lua")) {
        ImGui::End();
        return;
    }
    if (!policy.received()) {
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "Not in the world: plugins and scripts are off.");
    } else if (const auto& r = *policy.current(); !r.configured) {
        ImGui::Text("No hailstone.cfg on this server: plugins and scripts run freely.");
    } else {
        ImGui::Text("This server's hailstone.cfg: %zu scripts and plugins of its own", r.server_files.size());
        ImGui::Text("Your scripts: %s", r.player_script_caps ? plugin::caps_text(r.player_script_caps).c_str() : "not allowed");
        ImGui::Text("Your plugins: %s", r.player_plugin_caps ? plugin::caps_text(r.player_plugin_caps).c_str() : "not allowed");
        ImGui::Text("Your own models and zones in the server's assets: %s", r.player_assets ? "allowed" : "not used");
    }
    const bool changed = ImGui::Checkbox("Profile callbacks", &profiling);
    ImGui::SameLine();
    const bool reset = ImGui::SmallButton("Reset timings");
    if (changed || reset) {
        plugins->profile_callbacks(profiling, reset);
        scripts->profile_callbacks(profiling, reset);
    }
    if (profiling) ImGui::TextDisabled("Recording until unchecked. Times include nested calls.");
    auto show_profile = [](const plugin::CallbackProfile& stats) {
        if (stats.calls)
            ImGui::TextDisabled("  %llu calls  %.1f us avg  %.1f us peak  %.2f ms total",
                                static_cast<unsigned long long>(stats.calls),
                                stats.total_us / static_cast<double>(stats.calls), stats.peak_us,
                                stats.total_us / 1000.0);
        if (stats.lua_bytes)
            ImGui::TextDisabled("  Lua heap now  %.1f KiB", static_cast<double>(stats.lua_bytes) / 1024.0);
    };
    if (ImGui::CollapsingHeader("Compiled plugins", ImGuiTreeNodeFlags_DefaultOpen)) {
        const auto now = std::chrono::steady_clock::now();
        // The folders are listed and the files hashed on the reader thread (core/file_writer.h) every second; the
        // first look, and one after a load or unload, here and now.
        if (dev_plugins_listing.valid() &&
            dev_plugins_listing.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            dev_plugins = plugins->list_from(dev_plugins_listing.get());
        if (!dev_plugins_at) {
            dev_plugins = plugins->list();
            dev_plugins_at = now;
        } else if (!dev_plugins_listing.valid() && now - *dev_plugins_at >= std::chrono::seconds(1)) {
            dev_plugins_at = now;
            dev_plugins_listing = core::file_writer().read(plugins->list_job());
        }
        for (const auto& i : dev_plugins) {
            ImGui::PushID(i.name.c_str());
            if (i.loaded) {
                if (!i.kept && ImGui::SmallButton("Unload")) {
                    plugins->unload(i.name);
                    dev_plugins_at.reset();
                }
            } else if (ImGui::SmallButton("Load")) {
                plugins->load(i.name);
                dev_plugins_at.reset();
            }
            ImGui::SameLine();
            ImGui::Text("%s  [%s%s]", i.name.c_str(), i.loaded ? "loaded" : i.caps ? "allowed" : "not allowed",
                        i.server ? ", the server's" : "");
            ImGui::TextDisabled("  sha256 %s", i.sha256.c_str());
            if (i.loaded) show_profile(plugins->callback_profile(i.name));
            if (i.asks) {
                ImGui::TextDisabled("  from the server's folder: %s",
                                    i.consent == plugin::Consent::Allowed  ? "you allowed it"
                                    : i.consent == plugin::Consent::Denied ? "you did not allow it"
                                                                           : "not answered yet");
                if (i.consent != plugin::Consent::Unasked && policy.received() && !policy.current()->dir.empty()) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Forget my answer")) {
                        std::vector<Sha256Digest> hashes;
                        if (auto h = parse_sha256(i.sha256)) hashes.push_back(*h);
                        plugin::forget_plugin_consent(policy.current()->dir, i.name, hashes);
                        recheck();
                        dev_plugins_at.reset();
                    }
                }
            }
            if (i.caps) ImGui::TextDisabled("  may: %s", plugin::caps_text(i.caps).c_str());
            if (!i.error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "  %s", i.error.c_str());
            ImGui::PopID();
        }
    }
    if (ImGui::CollapsingHeader("Lua scripts", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::SetNextItemWidth(200);
        ImGui::InputText("##run", run_name, sizeof run_name);
        ImGui::SameLine();
        if (ImGui::Button("Run") && run_name[0]) scripts->run(run_name, {});
        for (const auto& i : scripts->list()) {
            ImGui::PushID(i.name.c_str());
            if (ImGui::SmallButton("Stop")) scripts->stop(i.name);
            ImGui::SameLine();
            if (ImGui::SmallButton(i.status == "PAUSED" ? "Resume" : "Pause")) scripts->pause(i.name);
            ImGui::SameLine();
            ImGui::Text("%s  [%s]  %s", i.name.c_str(), i.status.c_str(), plugin::caps_text(i.caps).c_str());
            ImGui::TextDisabled("  sha256 %s", i.sha256.c_str());
            show_profile(scripts->callback_profile(i.name));
            ImGui::PopID();
        }
        std::string folders;
        if (policy.received() && !policy.current()->dir.empty()) folders = (policy.current()->dir / "scripts").string();
        for (const auto& d : search_dirs(env.data_dir / "scripts" / "lua", env.install_dir / "scripts" / "lua"))
            folders += (folders.empty() ? "" : ", ") + d.string();
        ImGui::TextDisabled("Folders: %s", folders.c_str());
    }
    ImGui::End();
}

} // namespace hailstone::app
