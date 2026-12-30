// plugin/native_plugins.h with the example plugin (plugins/example/MQ2Example.c, built next to the tests): loaded when
// the server's rules allow it, its MQ callbacks on the hook bus, held to its capabilities.
#include <doctest/doctest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <thread>
#include <stdexcept>

#include "core/addon_switch.h"
#include "core/frame_sections.h"
#include "core/ui_revision.h"
#include "core/sha256.h"
#include "core/binary_measurement.h"
#include "net/item_packets.h"
#include "net/packet_io.h"
#include "game/nameplate_canvas.h"
#include "game/server_ext_chain.h"
#include "mq/commands.h"
#include "mq/lua_mq.h"
#include "mq/parse.h"
#include "platform/tcp_socket.h"
#include "platform/websocket.h"
#include "plugin/addon_bus.h"
#include "plugin/imgui_compatibility.h"
#include "plugin/native_nameplates.h"
#include "plugin/native_plugins.h"
#include "plugin/ui_bridge.h"
#include "plugin/policy.h"
#include "mq_test_world.h"
#include "plugin_consent_helper.h"
#include "ws_test_server.h"
#include "app/addon_requirements.h"
#include "app/spell_ui.h"
#include "app/web_service.h"
#include "mock_server/harness.h"
#include "plugin/web_access.h"
#include "web/browser_host.h"

#define HAILSTONE_HOST // the SDK's structs only, not the plugin side
#include "hailstone_plugin.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {

struct Host {
    std::shared_ptr<game::ExtensionChain> extensions = std::make_shared<game::ExtensionChain>();
    mq_test::World world{"hailstone_native_plugins_test", [this] {
        net::ConnectionOptions options; options.plugins = extensions; return options;
    }()};
    fs::path plugin_dir = world.dir / "plugins";
    plugin::Hooks hooks;
    game::NameplateCanvasRegistry canvas;
    plugin::UiBridge bridge;
    std::function<void*()> imgui_context;
    int fake_font = 0; // what ne.ui_font hands out for an EQ font
    plugin::Policy policy;
    mq::Registry reg;
    mq::Context ctx;
    net::GameConnection* connection_override = nullptr;
    std::vector<std::string> printed, sent;
    bool print_is_chat = false; // printed lines run the chat hooks
    int print_depth = 0;
    std::vector<std::string> printed_by; // plugin::caller_name() for each printed line
    std::vector<std::pair<int, std::string>> used, checked; // use_ability, ability_state (kind and name)
    bool ability_ready = true;
    std::vector<plugin::AbilityBulkRow> ability_rows; // get_ability_data_bulk's rows
    std::optional<plugin::WorldPlacementScene> placement_scene;
    std::vector<std::pair<plugin::Stream, net::AppPacket>> packets;
    std::unique_ptr<mq::Commands> commands;
    std::unique_ptr<plugin::NativePlugins> plugins;
    fs::path file;
    // What the app's dependency gate answers (app/addon_dependency_gate.h): why a name waits, and who runs.
    std::function<std::string(std::string_view, bool&)> blocked;
    std::function<std::optional<std::string>(std::string_view)> addon_version;
    // What the app's hosted add-ons answer (app/addon_hosted.h), and what the plugins reported running.
    std::function<int(std::string_view, std::string_view, std::string_view, std::string&)> hosted_status;
    std::vector<std::string> hosted_reports; // "<host> <slot> <name> <0|1>"
    std::vector<std::string> unloaded;       // NativeEnv::unloaded's names

    // own_folder: the binary in the plugin's own folder, plugins/MQ2Example/, not directly in plugins/.
    // `built`: the plugin to put in the folder (the example; tests/plugins/HostProbe.cpp ...).
    explicit Host(bool own_folder = false, plugin::WebAccess* web = nullptr, fs::path built = HAILSTONE_EXAMPLE_PLUGIN) {
        fs::path dir = own_folder ? plugin_dir / "MQ2Example" : plugin_dir;
        fs::create_directories(dir);
        file = dir / built.filename();
        fs::copy_file(built, file, fs::copy_options::overwrite_existing);
        mq::register_game_tlos(reg);
        ctx.registry = &reg;
        ctx.conn = world.conn.get();
        mq::CommandEnv ce;
        ce.hooks = &hooks;
        ce.registry = &reg;
        ce.context = [this]() -> const mq::Context& { return ctx; };
        ce.echo = [this](const std::string& t) { printed.push_back(t); };
        ce.run = [this](const std::string& l) { run(l); };
        commands = std::make_unique<mq::Commands>(ce);
        plugin::NativeEnv ne;
        ne.hooks = &hooks;
        ne.policy = &policy;
        ne.registry = &reg;
        ne.context = ce.context;
        ne.print = [this](const std::string& t, std::uint32_t) {
            printed.push_back(t);
            printed_by.emplace_back(plugin::caller_name());
            // As the client's: a line of its own is chat too (net::GameConnection::ui_message). The depth is a guard:
            // a loop fails the test, not the stack.
            if (!print_is_chat || print_depth >= 20) return;
            ++print_depth;
            plugin::ChatLine line{t, 0, 0};
            hooks.chat(line);
            --print_depth;
        };
        ne.run = ce.run;
        ne.send = [this](plugin::Stream s, const net::AppPacket& p) { packets.emplace_back(s, p); };
        ne.dirs = {plugin_dir};
        ne.cache_dir = world.dir / "cache";
        ne.config_dir = world.dir / "config";
        ne.scripts_config_dir = world.dir / "scripts" / "config";
        ne.web = web;
        ne.connection = [this] { return connection_override ? connection_override : world.conn.get(); };
        ne.world_placement_scene = [this] { return placement_scene; };
        ne.world_placement_input_allowed = [this] { return placement_scene.has_value(); };
        ne.extensions = extensions.get();
        ne.nameplates = &canvas;
        ne.ui = &bridge;
        ne.imgui_context = [this] { return imgui_context ? imgui_context() : nullptr; };
        // The UI's icons: spell icon 7 and gem icon 3, nothing else.
        ne.ui_icon = [](plugin::UiIconKind kind, std::int32_t icon) -> std::optional<plugin::UiIconImage> {
            if (kind == plugin::UiIconKind::Spell && icon == 7) return plugin::UiIconImage{41, 0.25f, 0.5f, 0.75f, 1.0f};
            if (kind == plugin::UiIconKind::Gem && icon == 3) return plugin::UiIconImage{42, 0, 0, 0.5f, 0.5f};
            if (kind == plugin::UiIconKind::Item && icon == 1234) return plugin::UiIconImage{43, 0, 0, 1, 1};
            return std::nullopt;
        };
        // The client's fonts: EQ fonts 0 .. 10, as ui::chat_font has them.
        ne.ui_font = [this](plugin::UiFontKind, std::int32_t index) -> void* {
            return index >= 0 && index <= 10 ? static_cast<void*>(&fake_font) : nullptr;
        };
        ne.use_ability = [this](mq::AbilityKind kind, std::string_view name) {
            used.emplace_back(static_cast<int>(kind), std::string(name));
            return true;
        };
        ne.ability = [this](mq::AbilityKind kind, std::string_view name) -> std::optional<mq::AbilityState> {
            checked.emplace_back(static_cast<int>(kind), std::string(name));
            mq::AbilityState st;
            st.name = std::string(name);
            st.ready = ability_ready;
            st.remaining_ms = ability_ready ? 0 : 1500;
            st.reuse_ms = 6000;
            return st;
        };
        ne.ability_bulk = [this] { return ability_rows; };
        ne.start_blocked = [this](std::string_view name, bool& fresh) {
            return blocked ? blocked(name, fresh) : std::string();
        };
        ne.addon_version = [this](std::string_view name) {
            return addon_version ? addon_version(name) : std::optional<std::string>();
        };
        ne.hosted_status = [this](std::string_view host, std::string_view slot, std::string_view name, std::string& why) {
            return hosted_status ? hosted_status(host, slot, name, why) : 0;
        };
        ne.hosted_running = [this](std::string_view host, std::string_view slot, std::string_view name, bool on) {
            hosted_reports.push_back(std::string(host) + ' ' + std::string(slot) + ' ' + std::string(name) + (on ? " 1" : " 0"));
            return name != "taken";
        };
        ne.unloaded = [this](const std::string& name) { unloaded.push_back(name); };
        // The client's own filled-in description, as client_app_internal.h gives it (no character sheet here).
        ne.spell_description = [this](const game::SpellData& s) {
            if (!world.conn) return std::string();
            return app::spell_description(s, world.conn->strings(), app::description_player(*world.conn, nullptr));
        };
        plugins = std::make_unique<plugin::NativePlugins>(ne);
    }
    ~Host() {
        plugins.reset();
        commands.reset();
    }
    Sha256Digest hash() const {
        std::ifstream f(file, std::ios::binary);
        return sha256(std::string(std::istreambuf_iterator<char>(f), {}));
    }
    // A hailstone.cfg letting the player's own plugins do `caps` (0: not at all).
    void approve(std::uint32_t caps) {
        plugin::Rules r;
        r.configured = true;
        r.player_plugin_caps = caps;
        policy.set(r);
    }
    // A hailstone.cfg with the plugin as the server's own, the player's not allowed.
    void server_plugin() {
        plugin::Rules r;
        r.configured = true;
        r.server_files.push_back({plugin::FileKind::Plugin, "plugins/MQ2Example", hash()});
        policy.set(r);
    }
    // Called with each line no command took (after it goes into `sent`), so a test can look in from inside a
    // plugin's DoCommand.
    std::function<void(const std::string&)> on_sent;
    void run(const std::string& line) {
        std::string l = line;
        if (hooks.command(l)) return;
        sent.push_back(l);
        if (on_sent) on_sent(l);
    }
    std::string p(std::string_view text) { return mq::parse_macro_data(ctx, text); }
    bool printed_line(const std::string& t) const { return std::find(printed.begin(), printed.end(), t) != printed.end(); }
};

game::NameplateCanvasFrame sample_nameplate_frame() {
    game::NameplateCanvasFrame frame;
    frame.viewport = {0, 0, 640, 480};
    game::NameplateCanvasCandidate target;
    target.spawn.id = 10;
    target.spawn.incarnation = 17;
    target.context.name = "Guard";
    target.context.target = true;
    target.context.mana_percent = 0;
    target.context.invisible_undead = true;
    target.context.concealed = true;
    target.x = 200;
    target.y = 100;
    target.depth = 40;
    frame.candidates.push_back(target);
    game::NameplateCanvasCandidate second = target;
    second.spawn.id = 11;
    second.context.target = false;
    second.depth = 50;
    frame.candidates.push_back(std::move(second));
    return frame;
}

void nameplate_test_metrics(game::NameplateCanvasRegistry& canvas) {
    canvas.set_measure([](std::string_view text, float size, int) -> std::optional<game::CanvasTextMetrics> {
        return game::CanvasTextMetrics{static_cast<float>(text.size()) * size, size, 0, 0, 0, 0};
    });
    canvas.set_icon([](std::uint32_t icon) -> std::optional<game::CanvasImage> {
        if (icon != 37) return std::nullopt;
        return game::CanvasImage{123, 0.1f, 0.2f, 0.3f, 0.4f};
    });
}

} // namespace

// Keep the upstream nameplate, spell and UI contribution functions ahead of the local popup services.
static_assert(sizeof(void*) != 8 ||
              (offsetof(PluginHostApi, nameplate_register) == 856 &&
               offsetof(PluginHostApi, nameplate_unregister) == 864 &&
               offsetof(PluginHostApi, nameplate_spell_icon) == 888 &&
               offsetof(PluginHostApi, get_spells_data_bulk) == 896 &&
               offsetof(PluginHostApi, set_ui_contribution) == 904 &&
               offsetof(PluginHostApi, remove_ui_contribution) == 912 &&
               offsetof(PluginHostApi, get_spells_by_name_data_bulk) == 920 &&
               offsetof(PluginHostApi, acquire_bulk_buffer) == 928 &&
               offsetof(PluginHostApi, release_bulk_buffer) == 936 &&
               offsetof(PluginHostApi, spell_id_limit) == 944 &&
               offsetof(PluginHostApi, spell_data_ready) == 952 &&
               offsetof(PluginHostApi, command_exists) == 960 &&
               offsetof(PluginHostApi, lend_thread) == 968 &&
               offsetof(PluginHostApi, get_scripts_config_dir) == 976 &&
               offsetof(PluginHostApi, world_placement_start) == 984 &&
               offsetof(PluginHostApi, world_placement_get) == 992 &&
               offsetof(PluginHostApi, world_placement_cancel) == 1000 &&
               offsetof(PluginHostApi, write_chat_group) == 1008 &&
               offsetof(PluginHostApi, ui_icon) == 1016 &&
               offsetof(PluginHostApi, ui_font) == 1024 &&
               offsetof(PluginHostApi, addon_version) == 1032 &&
               offsetof(PluginHostApi, frame_section) == 1040 &&
               offsetof(PluginHostApi, request_ui_refresh) == 1048 &&
               offsetof(PluginHostApi, register_class) == 1056 &&
               offsetof(PluginHostApi, hosted_addon_status) == 1064 &&
               offsetof(PluginHostApi, hosted_addon_running) == 1072 &&
               offsetof(PluginHostApi, ws_open) == 1080 &&
               offsetof(PluginHostApi, ws_state) == 1088 &&
               offsetof(PluginHostApi, ws_send) == 1096 &&
               offsetof(PluginHostApi, ws_recv) == 1104 &&
               offsetof(PluginHostApi, ws_close) == 1112 &&
               offsetof(PluginHostApi, ws_error) == 1120 &&
               offsetof(PluginHostApi, add_option_in_section) == 1128 &&
               offsetof(PluginHostApi, arg_node) == 1136 &&
               offsetof(PluginHostApi, get_spawn_page) == 1144 &&
               offsetof(PluginHostApi, ucs_status) == 1152 &&
               offsetof(PluginHostApi, ucs_subscribe) == 1160 &&
               offsetof(PluginHostApi, ucs_send) == 1168 &&
               offsetof(PluginHostApi, ucs_channel) == 1176 &&
               offsetof(PluginHostApi, set_addon_ucs_per_minute) == 1184 &&
               offsetof(PluginHostApi, get_service) == 1192 &&
               offsetof(PluginHostApi, get_large_dialog) == 1200 &&
               offsetof(PluginHostApi, answer_large_dialog) == 1208 &&
               sizeof(PluginHostApi) == 1216));

namespace {
net::AppPacket native_game_popup(bool buttons = true) {
    ByteWriter w;
    for (std::string_view text : {"SDK fixture", "SDK question", "Accept", "Decline"}) {
        w.le(static_cast<std::uint32_t>(text.size() + 1));
        net::detail::write_cstring(w, text);
    }
    w.le<std::uint8_t>(buttons ? 1 : 0); w.le<std::uint8_t>(0);
    w.le<std::uint32_t>(30000); w.le<std::uint32_t>(901); w.le<std::uint32_t>(902); w.le<std::uint32_t>(903);
    return net::make_packet(net::Op::OnLevelMessage, std::move(w));
}
struct RestorePluginContext {
    Host& host;
    const net::GameConnection* old;
    ~RestorePluginContext() { host.ctx.conn = old; host.connection_override = nullptr; }
};
} // namespace

TEST_CASE("native plugins: dialog snapshot and answer require live capabilities and current camp") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    auto options = test::quick_options(); options.hooks = &h.hooks;
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    RestorePluginContext restore{h, h.ctx.conn};
    h.ctx.conn = &rig.conn;
    h.connection_override = &rig.conn;
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    rig.conn.camp();
    rig.conn.receive_zone_packet_for_test(native_game_popup());
    h.run("/probedialog");
    CHECK(h.printed_line("[Probe] dialog 1 flags 3 token 1 camp 1 ids 901 902 903 playercamp 1"));
    h.run("/probedialogthread");
    CHECK(h.printed_line("[Probe] dialog thread 0 0"));
    h.approve(plugin::kCapAll & ~plugin::kCapRead); h.plugins->policy_changed({});
    h.run("/probedialog");
    CHECK(h.printed_line("[Probe] dialog 0 flags 0 token 0 camp 0 ids 0 0 0 playercamp 0"));
    h.approve(plugin::kCapAll & ~plugin::kCapActions); h.plugins->policy_changed({});
    h.printed.clear(); h.run("/probedialoganswer 1 1");
    CHECK(h.printed_line("[Probe] dialog answer 0"));
    h.approve(plugin::kCapAll & ~plugin::kCapExtend); h.plugins->policy_changed({});
    h.printed.clear(); h.run("/probedialoganswer 1 1");
    CHECK(h.printed_line("[Probe] dialog answer 0"));
    h.approve(plugin::kCapAll); h.plugins->policy_changed({});
    h.run("/probedialogactive 0");
    h.printed.clear(); h.run("/probedialoganswer 1 1");
    CHECK(h.printed_line("[Probe] dialog answer 0"));
    h.run("/probedialogactive 1");
    h.printed.clear(); h.run("/probedialoganswer 1 8");
    CHECK(h.printed_line("[Probe] dialog answer 0"));
    h.printed.clear(); h.run("/probedialoganswer 1 1");
    CHECK(h.printed_line("[Probe] dialog answer 1"));
    h.printed.clear(); h.run("/probedialoganswer 1 1");
    CHECK(h.printed_line("[Probe] dialog answer 0"));
    REQUIRE(rig.until([&] { return test::MockEqServer::count(rig.server.zone_log, net::Op::PopupResponse) == 1; }));
    CHECK(rig.server.logouts == 0);
    rig.server.zone.send_disconnect();
    REQUIRE(rig.until_state(net::ConnectionState::Disconnected));
    CHECK(rig.conn.camped_out().has_value());
    CHECK_FALSE(rig.conn.link_death());
}

TEST_CASE("native plugins: stale or expired game popup tokens never answer replacement dialogs") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.world.conn->receive_zone_packet_for_test(native_game_popup()); h.run("/probedialog");
    h.world.conn->receive_zone_packet_for_test(native_game_popup());
    h.run("/probedialoganswer 1 0");
    CHECK(h.printed_line("[Probe] dialog answer 0"));
    REQUIRE(h.world.conn->large_dialog());
    h.run("/probedialog");
    net::GameConnectionTestAccess::expire_large_dialog(*h.world.conn);
    h.printed.clear(); h.run("/probedialog"); h.run("/probedialoganswer 3 0");
    CHECK(h.printed_line("[Probe] dialog 0 flags 0 token 0 camp 0 ids 0 0 0 playercamp 0"));
    CHECK(h.printed_line("[Probe] dialog answer 0"));
    CHECK(h.world.conn->large_dialog().has_value());
    PluginHostApi old{};
    old.size = offsetof(PluginHostApi, get_service);
    old.arg_node = [](void*, const HailstoneArgs*, size_t, const size_t*, size_t, HailstoneArgNode*) { return 0; };
    old.get_spawn_page = [](void*, uint64_t, uint32_t, HailstoneSpawnPosition*, size_t, size_t, size_t*, size_t*) {
        return uint64_t{0};
    };
    old.ucs_status = [](void*, char*, size_t) { return 0; };
    old.ucs_channel = [](void*, const char*, int) { return 0; };
    old.set_addon_ucs_per_minute = [](void*, uint32_t) { return 1; };
    old.get_service = [](void*, const char*, uint32_t) -> const void* { return nullptr; };
    old.get_large_dialog = [](void*, HailstoneLargeDialog*) { return 1; };
    CHECK(HAILSTONE_HOST_HAS(&old, arg_node));
    CHECK(HAILSTONE_HOST_HAS(&old, get_spawn_page));
    CHECK(HAILSTONE_HOST_HAS(&old, ucs_status));
    CHECK(HAILSTONE_HOST_HAS(&old, ucs_channel));
    CHECK(HAILSTONE_HOST_HAS(&old, set_addon_ucs_per_minute));
    CHECK_FALSE(HAILSTONE_HOST_HAS(&old, get_service));
    old.size = offsetof(PluginHostApi, get_large_dialog);
    CHECK(HAILSTONE_HOST_HAS(&old, get_service));
    CHECK_FALSE(HAILSTONE_HOST_HAS(&old, get_large_dialog));
    CHECK_FALSE(HAILSTONE_HOST_HAS(&old, answer_large_dialog));
    old.size = offsetof(PluginHostApi, answer_large_dialog);
    CHECK(HAILSTONE_HOST_HAS(&old, get_large_dialog));
    CHECK_FALSE(HAILSTONE_HOST_HAS(&old, answer_large_dialog));
}

TEST_CASE("native plugins: capability loss inside a popup send cannot authorize camp completion") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    auto options = test::quick_options(); options.hooks = &h.hooks;
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    RestorePluginContext restore{h, h.ctx.conn};
    h.ctx.conn = &rig.conn;
    h.connection_override = &rig.conn;
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    rig.conn.camp();
    rig.conn.receive_zone_packet_for_test(native_game_popup()); h.run("/probedialog");
    h.hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out,
        net::to_wire(net::Op::PopupResponse), [&](net::AppPacket&) {
            h.approve(plugin::kCapAll & ~plugin::kCapActions); h.plugins->policy_changed({});
            return plugin::Flow::Continue;
        });
    h.run("/probedialoganswer 1 1");
    CHECK(h.printed_line("[Probe] dialog answer 0"));
    CHECK(rig.conn.large_dialog().has_value());
    CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::PopupResponse) == 0);
    rig.server.zone.send_disconnect();
    REQUIRE(rig.until_state(net::ConnectionState::Disconnected));
    CHECK_FALSE(rig.conn.camped_out());
    CHECK(rig.conn.link_death().has_value());
}

TEST_CASE("native plugins: a replacement applies only to optional plugins and only with permission") {
    Host h;
    const fs::path probe(HAILSTONE_PROBE_PLUGIN);
    fs::copy_file(probe, h.plugin_dir / ("ReplacementProbe" + probe.extension().string()));
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("MQ2Example"));
    SUBCASE("replacement wins in both orders and unloading releases the name") {
        REQUIRE(h.plugins->load("ReplacementProbe"));
        CHECK_FALSE(h.plugins->loaded("MQ2Example"));
        std::string reason;
        CHECK_FALSE(h.plugins->load("mq2example", &reason));
        CHECK(reason.find("ReplacementProbe") != std::string::npos);
        h.plugins->policy_changed({"*"});
        CHECK_FALSE(h.plugins->loaded("MQ2Example"));
        REQUIRE(h.plugins->unload("ReplacementProbe"));
        CHECK(h.plugins->load("MQ2Example"));
    }
    SUBCASE("without extend the existing plugin stays") {
        h.approve(plugin::kCapAll & ~plugin::kCapExtend);
        REQUIRE(h.plugins->load("ReplacementProbe"));
        CHECK(h.plugins->loaded("MQ2Example"));
    }
    SUBCASE("revoking extend releases the name") {
        REQUIRE(h.plugins->load("ReplacementProbe"));
        REQUIRE_FALSE(h.plugins->loaded("MQ2Example"));
        h.approve(plugin::kCapAll & ~plugin::kCapExtend);
        h.plugins->policy_changed({"*"});
        CHECK(h.plugins->loaded("MQ2Example"));
    }
    SUBCASE("a server-owned plugin stays") {
        plugin::Rules rules;
        rules.configured = true;
        rules.player_plugin_caps = plugin::kCapAll;
        rules.server_files.push_back({plugin::FileKind::Plugin, "plugins/MQ2Example", h.hash()});
        h.policy.set(rules);
        REQUIRE(h.plugins->load("ReplacementProbe"));
        CHECK(h.plugins->loaded("MQ2Example"));
    }
}

TEST_CASE("native plugins: placement is advertised without a render frame and remains owner scoped") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));

    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[tlos]\nblock = Hailstone\n"));
    CHECK(h.p("${Hailstone.NativeNameplateManager}") == "NULL");

    auto connection = std::move(h.world.conn);
    h.run("/probeworldplacement status");
    CHECK(h.printed_line("[Probe] placement: 0 0 0 0 0"));
    h.world.conn = std::move(connection);
    h.printed.clear();

    const auto prefix = "[Probe] placement: " +
        std::to_string(HAILSTONE_WORLD_PLACEMENT | HAILSTONE_WORLD_NATIVE_NAMEPLATE_MANAGER |
                       HAILSTONE_WORLD_NAMEPLATE_OVERLAYS);
    h.run("/probeworldplacement status");
    CHECK(h.printed_line(prefix + " 0 0 0 0"));
    h.placement_scene = plugin::WorldPlacementScene{1, 85, 2};
    h.run("/probeworldplacement status");
    CHECK(h.printed_line(prefix + " 1 0 85 2"));
    h.run("/probeworldplacement start");
    CHECK(h.printed_line("[Probe] placement start: 1"));
    REQUIRE(h.plugins->world_placement_aiming());
    h.plugins->world_placement_update(plugin::WorldPlacementPoint{12, -7, 2}, true, true);
    h.run("/probeworldplacement status");
    CHECK(h.printed_line(prefix + " 1 3 85 2"));

    h.run("/probeworldplacement start");
    REQUIRE(h.plugins->world_placement_aiming());
    h.approve(plugin::kCapAll & ~plugin::kCapExtend);
    h.plugins->policy_changed({});
    CHECK_FALSE(h.plugins->world_placement_aiming());
    h.run("/probeworldplacement status");
    CHECK(h.printed_line("[Probe] placement: 0 0 0 0 0"));
}

// submit_decal (h_world_submit_decal) through a real plugin: offered only with HAILSTONE_WORLD_DECALS, taken inside the
// plugin's own world_frame hook, refused outside it, and no hook (so no decal) without UI + EXTEND.
TEST_CASE("native plugins: world decals only from the plugin's own world_frame hook") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    auto frame = [](std::uint64_t token, bool decals) {
        HailstoneWorldFrame f{};
        f.size = sizeof(f);
        f.frame = token;
        f.epoch = 3;
        f.capabilities = static_cast<std::uint32_t>(HAILSTONE_WORLD_GEOMETRY) |
                         (decals ? static_cast<std::uint32_t>(HAILSTONE_WORLD_DECALS) : 0u);
        f.remaining_queries = 8;
        return f;
    };

    // Without the capability no callback is offered.
    h.plugins->world_frame(frame(17, false), {});
    h.run("/probedecal");
    CHECK(h.printed_line("[Probe] decal: 1 0 0 -1 -1"));
    CHECK(h.plugins->world_decals().empty());
    h.plugins->world_finish(false, false);

    // With it: taken inside the hook, refused when the kept callback is called afterwards.
    h.plugins->world_frame(frame(18, true), {});
    h.run("/probedecal");
    CHECK(h.printed_line("[Probe] decal: 2 1 1 1 0"));
    REQUIRE(h.plugins->world_decals().size() == 1);
    CHECK(h.plugins->world_decals()[0].value.tag == 10);
    h.plugins->world_finish(false, false);

    // Without EXTEND the hook is not called, and the kept callback is refused.
    h.approve(plugin::kCapAll & ~plugin::kCapExtend);
    h.plugins->policy_changed({});
    h.printed.clear();
    h.plugins->world_frame(frame(19, true), {});
    h.run("/probedecal");
    CHECK(h.printed_line("[Probe] decal: 2 1 1 1 0"));
    CHECK(h.plugins->world_decals().empty());
}

TEST_CASE("native plugins: a world decal inside the plugin's own hook still needs its permission") {
    // The hook check passes here (the plugin is inside its own world_frame hook); the plugin has just asked for its
    // own unload, so only the permission check (world_allowed) can refuse the decal.
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    HailstoneWorldFrame f{};
    f.size = sizeof(f);
    f.frame = 20;
    f.epoch = 3;
    f.capabilities = static_cast<std::uint32_t>(HAILSTONE_WORLD_GEOMETRY) | static_cast<std::uint32_t>(HAILSTONE_WORLD_DECALS);
    f.remaining_queries = 8;

    h.run("/probedecal unload");
    REQUIRE(h.printed_line("[Probe] decal: unload armed"));
    h.plugins->world_frame(f, {});
    CHECK(h.printed_line("[Probe] decal unloading: 0"));
    CHECK(h.plugins->world_decals().empty());
    h.plugins->world_finish(false, false);
}

TEST_CASE("native plugins: placement stays on the actual client thread during a lend") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    h.placement_scene = plugin::WorldPlacementScene{1, 85, 2};
    REQUIRE(h.plugins->load("HostProbe"));

    h.run("/probeworldplacement lent");
    CHECK(h.printed_line("[Probe] placement lent: 1 0 0 99 1"));
    CHECK_FALSE(h.plugins->world_placement_aiming());

    h.run("/probeworldplacement start");
    REQUIRE(h.plugins->world_placement_aiming());
    h.printed.clear();
    h.run("/probeworldplacement lent");
    CHECK(h.printed_line("[Probe] placement lent: 1 0 0 99 1"));
    CHECK(h.plugins->world_placement_aiming());
    h.run("/probeworldplacement cancel");
    CHECK_FALSE(h.plugins->world_placement_aiming());
    h.run("/probeworldplacement status");
    CHECK(h.printed_line("[Probe] placement: " +
        std::to_string(HAILSTONE_WORLD_PLACEMENT | HAILSTONE_WORLD_NATIVE_NAMEPLATE_MANAGER |
                       HAILSTONE_WORLD_NAMEPLATE_OVERLAYS) + " 1 4 85 2"));
}

TEST_CASE("native plugins: nameplate status belongs to the active provider and spawn incarnation") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    const auto status = [&](std::uint32_t id, std::uint64_t incarnation) {
        return h.world.conn->server_ext().nameplate_status(*h.world.conn, id, incarnation);
    };
    constexpr auto supported = game::kNameplateDetectsInvis | game::kNameplateMezzed;
    constexpr std::uint64_t incarnation = 4294967297ull;
    CHECK(status(0, 0) == 0);
    REQUIRE(h.plugins->load("HostProbe"));
    CHECK(status(0, 0) == supported);
    CHECK(status(41, incarnation) == supported);
    CHECK(status(41, 1) == 0);
    CHECK(status(41, 0) == 0);
    CHECK(status(0, incarnation) == 0);
    CHECK(status(40, incarnation) == 0);
    CHECK(h.canvas.empty());

    struct Pacify final : game::ServerExtension {
        std::uint32_t nameplate_status(const net::GameConnection&, std::uint32_t id, std::uint64_t) const override {
            return id == 0 || id == 40 ? game::kNameplatePacified : 0;
        }
    };
    const int other = h.extensions->add(std::make_shared<Pacify>());
    CHECK(status(0, 0) == (supported | game::kNameplatePacified));
    CHECK(status(40, incarnation) == game::kNameplatePacified);
    CHECK(status(41, incarnation) == supported); // HostProbe cannot borrow the other provider's permission
    h.extensions->remove(other);

    CHECK(status(42, incarnation) == 0); // deactivates inside the hook
    CHECK(status(0, 0) == 0);
    h.run("/probemapcycle");
    REQUIRE(status(0, 0) == supported);
    for (const auto cap : {plugin::kCapRead, plugin::kCapUi, plugin::kCapExtend}) {
        h.approve(plugin::kCapAll & ~cap);
        h.plugins->policy_changed({});
        CHECK(status(0, 0) == 0);
        CHECK(status(41, incarnation) == 0);
        h.approve(plugin::kCapAll);
        h.plugins->policy_changed({});
        // Losing EXTEND removes the extension until the next load.
        if (cap != plugin::kCapExtend) CHECK(status(41, incarnation) == supported);
    }
    REQUIRE(h.plugins->unload("HostProbe"));
    REQUIRE(h.plugins->load("HostProbe"));
    REQUIRE(status(0, 0) == supported);
    CHECK(status(43, incarnation) == 0); // requests unload inside the hook
    CHECK(status(0, 0) == 0);
}

TEST_CASE("native plugins: nameplate frame lease and canvas ownership") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    nameplate_test_metrics(h.canvas);
    REQUIRE(h.plugins->load("HostProbe"));
    CHECK(h.canvas.empty());
    h.run("/probenameplate outside");
    CHECK(h.printed_line("[Probe] nameplate outside 0 0 0"));
    h.run("/probenameplate on");
    REQUIRE(h.printed_line("[Probe] nameplate register 1"));
    h.printed.clear();
    h.run("/probenameplate on");
    CHECK(h.printed_line("[Probe] nameplate register 0"));
    auto frame = sample_nameplate_frame();
    const auto native = h.canvas.frame(frame);
    REQUIRE(native.size() == 1);
    CHECK(h.printed_line("[Probe] nameplate data 1 measure 1 width 60 icon 1 no_image 0 wrong_frame 0 accepted 1 duplicate 0"));
    CHECK(h.printed_line("[Probe] nameplate stride 1 narrow -1 zero -1 wider -1"));
    CHECK(native[0].candidate_index == 0);
    CHECK(native[0].frame_serial == frame.serial);
    CHECK(native[0].model.clickable);
    REQUIRE(native[0].model.commands.size() == 2);
    CHECK(native[0].model.commands[0].text == "native");
    CHECK(native[0].model.commands[1].texture == 123);
    CHECK(h.canvas.owner_valid(native[0].owner));

    for (const auto cap : {plugin::kCapRead, plugin::kCapUi, plugin::kCapExtend}) {
        h.approve(plugin::kCapAll & ~cap);
        h.plugins->policy_changed({});
        CHECK(h.plugins->loaded("HostProbe"));
        CHECK_FALSE(h.canvas.owner_valid(native[0].owner));
        CHECK(h.canvas.frame(frame).empty());
        h.printed.clear();
        h.run("/probenameplate on");
        CHECK(h.printed_line("[Probe] nameplate register 0"));
    }
    h.approve(plugin::kCapAll);
    h.plugins->policy_changed({});
    CHECK(h.canvas.empty());
    h.run("/probenameplate self-retire");
    CHECK_FALSE(h.canvas.empty());
    CHECK(h.canvas.frame(frame).empty());
    CHECK(h.canvas.empty());
    h.run("/probenameplate on");
    const auto next = h.canvas.frame(frame);
    REQUIRE(next.size() == 1);
    CHECK(next[0].owner != native[0].owner);
    // set_active(0) retires the provider; set_active(1) does not bring it back, so the plugin registers again.
    h.run("/probemapcycle");
    CHECK_FALSE(h.canvas.owner_valid(next[0].owner));
    CHECK(h.canvas.empty());
    CHECK(h.canvas.frame(frame).empty());
    h.printed.clear();
    h.run("/probenameplate on");
    CHECK(h.printed_line("[Probe] nameplate register 1"));
    const auto again = h.canvas.frame(frame);
    REQUIRE(again.size() == 1);
    REQUIRE(h.plugins->unload("HostProbe"));
    CHECK_FALSE(h.canvas.owner_valid(again[0].owner));
    CHECK_FALSE(h.canvas.owner_valid(next[0].owner));
    CHECK(h.canvas.frame(frame).empty());
}

TEST_CASE("native plugins: nameplate records are read by their stride") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    nameplate_test_metrics(h.canvas);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probenameplate stride");
    REQUIRE(h.printed_line("[Probe] nameplate register 1"));
    auto frame = sample_nameplate_frame();
    const auto native = h.canvas.frame(frame);
    // The candidates are found by the host's stride; a command stride shorter than the host's record (or none) is
    // refused, and a longer one (a newer SDK's record, with bytes this host does not know) is read field by field.
    CHECK(h.printed_line("[Probe] nameplate stride 1 narrow 0 zero 0 wider 1"));
    REQUIRE(native.size() == 2);
    CHECK(native[1].candidate_index == 1);
    REQUIRE(native[1].model.commands.size() == 2);
    CHECK(native[1].model.commands[0].text == "wide");
    CHECK(native[1].model.commands[0].color == 0x654321);
    CHECK(native[1].model.commands[1].text == "wide");
    CHECK(native[1].model.commands[1].color == 0x0000ff);
}

TEST_CASE("native plugins: canvas storage keeps capacity and discards borrowed candidate data") {
    game::NameplateCanvasRegistry registry;
    auto frame = sample_nameplate_frame();
    plugin::NativeNameplateFrame::Candidates storage;
    {
        plugin::NativeNameplateFrame lease(registry, frame, &storage);
        CHECK(lease.view().candidates == storage.data());
        CHECK(lease.view().candidate_count == 2);
    }
    REQUIRE(storage.empty());
    const auto capacity = storage.capacity();
    REQUIRE(capacity >= 2);
    frame.candidates.resize(1);
    frame.candidates[0].spawn.id = 82;
    plugin::NativeNameplateFrame lease(registry, frame, &storage);
    CHECK(storage.capacity() == capacity);
    CHECK(lease.view().candidate_count == 1);
    CHECK(hailstone_nameplate_candidate(&lease.view(), 0)->spawn_id == 82);
}

TEST_CASE("native plugins: nameplate frame view steps candidates by its stride") {
    game::NameplateCanvasRegistry registry;
    auto frame = sample_nameplate_frame();
    frame.serial = 9;
    frame.candidates[0].context.secondary_caption = "<Guild of Guards>";
    auto& npc = frame.candidates.emplace_back();
    npc.spawn.id = 12;
    npc.spawn.npc = true;
    npc.context.secondary_caption = "(Guildmaster)";
    plugin::NativeNameplateFrame lease(registry, frame);
    const auto& view = lease.view();
    CHECK(view.size == sizeof(HailstoneNameplateFrame));
    CHECK(view.candidate_size == sizeof(HailstoneNameplateCandidate));
    CHECK(view.reserved == 0);
    REQUIRE(view.candidate_count == 3);
    for (std::uint32_t i = 0; i < view.candidate_count; ++i) {
        const auto* by_stride = reinterpret_cast<const HailstoneNameplateCandidate*>(
            static_cast<const unsigned char*>(view.candidates) + std::size_t{i} * view.candidate_size);
        CHECK(hailstone_nameplate_candidate(&view, i) == by_stride);
        CHECK(by_stride->spawn_id == frame.candidates[i].spawn.id);
    }
    CHECK(hailstone_nameplate_candidate(&view, 3) == nullptr);
    CHECK(HAILSTONE_NAMEPLATE_CANDIDATE_HAS(&view, cast_name));
    REQUIRE(HAILSTONE_NAMEPLATE_CANDIDATE_HAS(&view, secondary_caption));
    const auto guild = hailstone_nameplate_candidate(&view, 0)->secondary_caption;
    REQUIRE(guild.data);
    CHECK(std::string_view(guild.data, guild.bytes) == "<Guild of Guards>");
    const auto hidden = hailstone_nameplate_candidate(&view, 1)->secondary_caption;
    CHECK(hidden.data == nullptr);
    CHECK(hidden.bytes == 0);
    const auto description = hailstone_nameplate_candidate(&view, 2)->secondary_caption;
    REQUIRE(description.data);
    CHECK(std::string_view(description.data, description.bytes) == "(Guildmaster)");
    auto old_view = view;
    old_view.candidate_size = offsetof(HailstoneNameplateCandidate, secondary_caption);
    CHECK(HAILSTONE_NAMEPLATE_CANDIDATE_HAS(&old_view, cast_name));
    CHECK_FALSE(HAILSTONE_NAMEPLATE_CANDIDATE_HAS(&old_view, secondary_caption));
}

TEST_CASE("native plugins: a nameplate overlay leaves the caption and its controls with the original provider") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    nameplate_test_metrics(h.canvas);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probenameplate overlay");
    auto frame = sample_nameplate_frame();
    const auto stock = h.canvas.frame(frame);
    REQUIRE(h.printed_line("[Probe] nameplate overlay 1 duplicate 0"));
    REQUIRE(stock.size() == 1);
    CHECK(stock.front().model.overlay);
    CHECK_FALSE(stock.front().model.clickable);
    CHECK_FALSE(stock.front().model.through_walls);
    CHECK_FALSE(stock.front().model.hide);

    bool hidden = false;
    const auto fallback = h.canvas.add("caption", [&](const auto& current) {
        CHECK(current.already_claimed.none());
        game::NameplateCanvasModel caption;
        caption.token = current.candidates[0].token;
        caption.bounds = {-30, -20, 60, 20};
        caption.commands.emplace_back();
        caption.through_walls = true;
        caption.hide = hidden;
        return std::vector{std::move(caption)};
    }, {}, true);
    const auto custom = h.canvas.frame(frame);
    REQUIRE(custom.size() == 2);
    CHECK(custom[0].owner == fallback);
    CHECK(custom[0].model.clickable);
    CHECK(custom[0].model.through_walls);
    CHECK(custom[0].model.bounds.w == 60);
    CHECK(custom[1].owner == stock.front().owner);
    CHECK(custom[1].model.overlay);
    CHECK(custom[1].candidate_index == custom[0].candidate_index);
    hidden = true;
    const auto suppressed = h.canvas.frame(frame);
    REQUIRE(suppressed.size() == 1);
    CHECK(suppressed[0].model.hide);
    REQUIRE(h.plugins->unload("HostProbe"));
    hidden = false;
    const auto remaining = h.canvas.frame(frame);
    REQUIRE(remaining.size() == 1);
    CHECK(remaining[0].owner == fallback);
}

TEST_CASE("native plugins: native and Lua nameplates share candidate claims") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    plugin::Rules rules;
    rules.configured = true;
    rules.player_script_caps = rules.player_plugin_caps = plugin::kCapAll;
    h.policy.set(rules);
    nameplate_test_metrics(h.canvas);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probenameplate on");
    const auto scripts_dir = h.world.dir / "scripts";
    fs::create_directories(scripts_dir);
    std::ofstream(scripts_dir / "test_canvas.lua") << R"lua(
local np=require('hailstone').nameplates
assert(np.Register('test',function(frame)
  local models={}
  for i,candidate in ipairs(frame.candidates) do
    models[i]={token=candidate.token,hide=true}
  end
  return models
end))
)lua";
    mq::ScriptEnv env;
    env.hooks = &h.hooks;
    env.policy = &h.policy;
    env.registry = &h.reg;
    env.context = [&]() -> const mq::Context& { return h.ctx; };
    env.nameplates = &h.canvas;
    env.dirs = {scripts_dir};
    env.config_dir = h.world.dir / "config";
    mq::ScriptHost scripts(std::move(env));
    REQUIRE(scripts.run("test_canvas", {}));
    scripts.pulse();

    auto frame = sample_nameplate_frame();
    const auto both = h.canvas.frame(frame);
    REQUIRE(both.size() == 2);
    CHECK(both[0].candidate_index == 0);
    CHECK_FALSE(both[0].model.hide);
    CHECK(both[1].candidate_index == 1);
    CHECK(both[1].model.hide);
    CHECK(both[0].owner != both[1].owner);
    REQUIRE(h.plugins->unload("HostProbe"));
    const auto lua = h.canvas.frame(frame);
    REQUIRE(lua.size() == 2);
    CHECK(lua[0].owner == both[1].owner);
    CHECK(lua[0].model.hide);
}

TEST_CASE("native plugins: received item decode commits both outputs only for an accepted prefix") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    net::ItemPacket item;
    item.type = net::kItemPacketTrade;
    item.item.id = 7001;
    item.item.name = "Decoder fixture";
    item.item.slot = net::ItemSlot::possessions(net::kSlotGeneral1, 2);
    item.item.value = 1234;
    item.item.price = 9876;
    auto packet = net::encode_item_packet(false, item);
    REQUIRE(h.hooks.packet(plugin::Stream::Zone, plugin::Direction::In, packet) == plugin::Flow::Continue);
    h.run("/probedecode 3");
    CHECK(h.printed_line("[Probe] decode 0 slot_unchanged 1 item_unchanged 1 id 1515870810"));
    h.run("/probedecode");
    CHECK(h.printed_line("[Probe] decode 1 slot_unchanged 0 item_unchanged 0 id 7001"));
    CHECK(h.printed_line("[Probe] decode base value 1234"));
    h.printed.clear();
    h.run("/probedecode " + std::to_string(offsetof(HailstoneItem, base_value_copper)));
    CHECK(h.printed_line("[Probe] decode 1 slot_unchanged 0 item_unchanged 0 id 7001"));
    CHECK(h.printed_line("[Probe] decode base value 1515870810"));
    h.approve(plugin::kCapAll & ~plugin::kCapRead); h.plugins->policy_changed({});
    h.printed.clear();
    h.run("/probedecode");
    CHECK(h.printed_line("[Probe] decode 0 slot_unchanged 1 item_unchanged 1 id 1515870810"));
    h.approve(plugin::kCapAll); h.plugins->policy_changed({});
    packet.data.clear();
    REQUIRE(h.hooks.packet(plugin::Stream::Zone, plugin::Direction::In, packet) == plugin::Flow::Continue);
    h.printed.clear();
    h.run("/probedecode");
    CHECK(h.printed_line("[Probe] decode 0 slot_unchanged 1 item_unchanged 1 id 1515870810"));
}

TEST_CASE("native plugins: item descriptions receive the base copper value for the displayed item") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    const auto& connection = *h.world.conn;
    net::Item item;
    item.id = 7002;
    item.value = 1234;
    item.price = 9876;
    item.stack_count = 20;
    REQUIRE(connection.server_ext().item_description_append(connection, item) == "Base value 1234");
    item.value = 0;
    CHECK(connection.server_ext().item_description_append(connection, item) == "Base value 0");
}

TEST_CASE("native plugins: a raid member is targeted by spawn id and incarnation, a reused id refused") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    auto& w = net::GameConnectionTestAccess::world(*h.world.conn);
    w.spawns.at(1).incarnation = 100;
    auto& actor = w.spawns.at(12); actor.incarnation = 200; actor.hp_known = true;
    net::GameConnectionTestAccess::group(*h.world.conn).mana_percent[12] = 42;
    auto& raid = net::GameConnectionTestAccess::raid(*h.world.conn);
    raid.active = true; raid.leader = "Tester";
    game::RaidMember member; member.name = "Groupie"; member.group = 0;
    raid.members.push_back(member);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probeservices");
    CHECK(h.printed_line("[Probe] services spawn 1 token 200 flags 3 mana 42"));
    h.run("/probeselectraid stale");
    CHECK(h.printed_line("[Probe] raid selection 0")); CHECK(w.target_id == 10);
    h.run("/probeselectraid");
    CHECK(h.printed_line("[Probe] raid selection 1")); CHECK(w.target_id == 12);
    // Not in the roster any more: refused, though the spawn is the same.
    raid.members.clear(); w.target_id = 10; h.printed.clear();
    h.run("/probeselectraid");
    CHECK(h.printed_line("[Probe] raid selection 0")); CHECK(w.target_id == 10);
}

TEST_CASE("native plugins: raid actor selection requires target permission") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll & ~plugin::kCapTarget);
    auto& w = net::GameConnectionTestAccess::world(*h.world.conn);
    w.spawns.at(1).incarnation = 100; w.spawns.at(12).incarnation = 200;
    auto& raid = net::GameConnectionTestAccess::raid(*h.world.conn);
    raid.active = true;
    game::RaidMember member; member.name = "Groupie"; raid.members.push_back(member);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probeservices"); h.run("/probeselectraid");
    CHECK(h.printed_line("[Probe] raid selection 0")); CHECK(w.target_id == 10);
}

// raid_action numbers groups as get_raid_data_bulk does (0..11, -1 none) and is the raid leader's, in a locked raid.
TEST_CASE("native plugins: raid_action moves a member only as the locked raid's leader, to a group with room") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    auto& raid = net::GameConnectionTestAccess::raid(*h.world.conn);
    raid.active = true; raid.leader = "Someone"; raid.locked = true;
    game::RaidMember member; member.name = "Groupie"; member.group = 0;
    raid.members.push_back(member);
    for (int i = 0; i < 6; ++i) {
        game::RaidMember full; full.name = "Full" + std::to_string(i); full.group = 3;
        raid.members.push_back(full);
    }
    REQUIRE(h.plugins->load("HostProbe"));
    auto move = [&](const std::string& args) {
        h.printed.clear();
        h.run("/proberaidmove " + args);
        return h.printed.empty() ? std::string{} : h.printed.back();
    };
    CHECK(move("Groupie 2") == "[Probe] raid move 0"); // not the leader
    raid.leader = h.world.conn->character_name();
    CHECK(move("Groupie 2") == "[Probe] raid move 1");
    CHECK(move("Groupie -1") == "[Probe] raid move 1");
    CHECK(move("Groupie 3") == "[Probe] raid move 0");  // six there already
    CHECK(move("Groupie 12") == "[Probe] raid move 0"); // no such group
    CHECK(move("Nobody 2") == "[Probe] raid move 0");
    raid.locked = false;
    CHECK(move("Groupie 2") == "[Probe] raid move 0");
}

TEST_CASE("native plugins: binary measurement uses the admitted library copy and preserves failures") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    const auto measured = measure_binary_file(h.file);
    REQUIRE(measured);
    REQUIRE(h.plugins->load("HostProbe"));
    const auto expected = "[Probe] binary kind 2 bytes " + std::to_string(measured->byte_count) +
                          " fnv " + std::to_string(measured->fnv1a63) + " sha " + to_hex(measured->sha256);
    h.run("/probebinary 2");
    CHECK(h.printed_line(expected));
    h.printed.clear();
    { std::ofstream replacement(h.file, std::ios::binary | std::ios::trunc); replacement << "new source file"; }
    h.run("/probebinary 2");
    CHECK(h.printed_line(expected)); // updating the installed file does not change the loaded module's identity
    h.run("/probebinary 99");
    CHECK(h.printed_line("[Probe] binary result 0 untouched 1"));
    h.printed.clear(); h.run("/probebinary 2 3");
    CHECK(h.printed_line("[Probe] binary result 0 untouched 1"));
    h.printed.clear(); h.run("/probebinary 2 4");
    CHECK(h.printed_line("[Probe] binary result 1 untouched 1"));
    h.run("/probebinarythread");
    CHECK(h.printed_line("[Probe] binary thread 0"));
}

TEST_CASE("native plugins: map mark hover labels require a full record and explicit opt-in") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    const auto& client = *h.world.conn;
    const auto& rat = client.world().spawns.at(10);
    for (const int format : {10, 11, 12, 13}) {
        CAPTURE(format);
        h.run("/probemapset 1 " + std::to_string(format));
        const auto mark = client.server_ext().map_spawn(client, rat, {});
        REQUIRE(mark.has_value());
        CHECK(mark->rgb == 0x123456u);
        CHECK(mark->layer == 2);
        CHECK(mark->label == "Probe mark");
        CHECK(mark->hover_label == (format == 11));
    }
}

TEST_CASE("native plugins: a load removes the plugin cache's copies of the same file's other builds") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    const fs::path cache = h.world.dir / "cache";
    fs::create_directories(cache);
    const std::string file = h.file.filename().string();
    auto plant = [&](const std::string& name) {
        std::ofstream(cache / name, std::ios::binary) << "an earlier build";
        return cache / name;
    };
    const fs::path older = plant("0123456789abcdef_" + file);
    const fs::path oldest = plant("fedcba9876543210_" + file);
    const fs::path other_plugin = plant("0123456789abcdef_Other" + file);
    const fs::path not_hex = plant("0123456789abcdeg_" + file);
    const fs::path unrelated = plant("readme.txt");
    const fs::path folder = cache / ("00000000000000aa_" + file);
    fs::create_directories(folder);

    REQUIRE(h.plugins->load("HostProbe"));
    const fs::path loaded = cache / (to_hex(h.hash()).substr(0, 16) + "_" + file);
    CHECK(fs::exists(loaded));
    CHECK_FALSE(fs::exists(older));
    CHECK_FALSE(fs::exists(oldest));
    // Only <16 hex>_<the same file name>, and only files. (No upper-case name: on Windows and macOS it would be the
    // same file as the lower-case one.)
    CHECK(fs::exists(other_plugin));
    CHECK(fs::exists(not_hex));
    CHECK(fs::exists(unrelated));
    CHECK(fs::is_directory(folder));
}

TEST_CASE("native plugins: map policy validates copied hooks, prefixes, capabilities and callback recursion") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll); REQUIRE(h.plugins->load("HostProbe"));
    CHECK(h.world.conn->server_ext().map_policy(*h.world.conn).flags == 0);
    h.run("/probemapset 7");
    auto policy = h.world.conn->server_ext().map_policy(*h.world.conn);
    CHECK(policy.flags == 7); CHECK(policy.name == "Probe map");
    h.run("/probemappolicy");
    CHECK(h.printed_line("[Probe] map result 1 flags 7 untouched 0 name Probe map"));
    h.run("/probemappolicy 3");
    CHECK(h.printed_line("[Probe] map result 0 flags 1515870810 untouched 1 name -"));
    h.run("/probemappolicy 4");
    CHECK(h.printed_line("[Probe] map result 1 flags 1515870810 untouched 1 name -"));
    h.run("/probemapthread"); CHECK(h.printed_line("[Probe] map thread 0"));
    for (int malformed = 1; malformed <= 4; ++malformed) {
        h.run("/probemapset 7 " + std::to_string(malformed));
        CHECK(h.world.conn->server_ext().map_policy(*h.world.conn).flags == 0);
    }
    h.run("/probemapset 7 5");
    CHECK(h.world.conn->server_ext().map_policy(*h.world.conn).flags == 7);
    CHECK(h.printed_line("[Probe] nested map 0"));
    h.run("/probemapset 7 6");
    CHECK(h.world.conn->server_ext().map_policy(*h.world.conn).flags == 0); // retires inside its callback
    CHECK(h.world.conn->server_ext().map_policy(*h.world.conn).flags == 0);
    h.run("/probemapset 7");
    h.approve(plugin::kCapAll & ~plugin::kCapUi); h.plugins->policy_changed({});
    CHECK(h.world.conn->server_ext().map_policy(*h.world.conn).flags == 0);
}

TEST_CASE("native plugins: host provider exceptions return failure before crossing SDK frames") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll); REQUIRE(h.plugins->load("HostProbe"));
    struct Provider final : game::ServerExtension {
        bool fail = true;
        game::MapPolicy map_policy(const net::GameConnection&) const override {
            if (fail) throw std::runtime_error("host policy failed");
            return {game::MapPolicyCustomSpawns, "Host provider", 1};
        }
    };
    auto provider = std::make_shared<Provider>(); h.extensions->add(provider);
    CHECK_NOTHROW(h.run("/probemappolicy"));
    CHECK(h.printed_line("[Probe] map result 0 flags 1515870810 untouched 1 name -"));
    CHECK(h.plugins->loaded("HostProbe"));
    provider->fail = false;
    h.run("/probemappolicy");
    CHECK(h.printed_line("[Probe] map result 1 flags 1 untouched 0 name Host provider"));
}

TEST_CASE("native plugins: map policy reads need READ and old hook tables keep stock defaults") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll & ~plugin::kCapRead); REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probemappolicy");
    CHECK(h.printed_line("[Probe] map result 0 flags 1515870810 untouched 1 name -"));
    Host old;
    old.approve(plugin::kCapAll); REQUIRE(old.plugins->load("MQ2Example"));
    CHECK(old.world.conn->server_ext().map_policy(*old.world.conn).flags == 0);
}

TEST_CASE("native plugins: map policy accepts old aligned prefixes and changes across unseen owner transitions") {
    Host h(false,nullptr,HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);REQUIRE(h.plugins->load("HostProbe"));
    const auto current=[&]{return h.world.conn->server_ext().map_policy(*h.world.conn);};
    const auto lifecycle=[&]{return h.world.conn->server_ext().lifecycle_revision(*h.world.conn);};
    const auto initial_lifecycle=lifecycle();
    for(const int format:{7,8,0}) {
        h.run("/probemapset 7 "+std::to_string(format)+" 42");
        const auto policy=current();CHECK(policy.flags==7);CHECK(policy.name=="Probe map");CHECK(policy.revision!=0);
        CHECK(lifecycle()==initial_lifecycle); // map-only content and optional record format do not retire Tracking
        for(const int size:{72,80,88,96,104}) {
            h.run("/probemapprefix "+std::to_string(size));
            CHECK(h.printed_line("[Probe] map prefix "+std::to_string(size)+" result 1 flags 7 canary 1 revision "+
                (size>=80?"1":"0")+" context "+(size>=88?"1":"0")+" server find 0 actor guides 0"));
        }
    }
    h.run("/probemapset 3 9 42");
    CHECK(current().npc_find_server_only());
    CHECK_FALSE(current().actor_guides_enabled());
    h.run("/probemapprefix 96");
    CHECK(h.printed_line("[Probe] map prefix 96 result 1 flags 3 canary 1 revision 1 context 1 server find 1 actor guides 0"));
    h.run("/probemapprefix 88");
    CHECK(h.printed_line("[Probe] map prefix 88 result 1 flags 7 canary 1 revision 1 context 1 server find 0 actor guides 0"));
    h.run("/probemapset 2 10 42");
    CHECK(current().npc_find_server_only());
    CHECK(current().actor_guides_enabled());
    h.run("/probemapprefix 96");
    CHECK(h.printed_line("[Probe] map prefix 96 result 1 flags 2 canary 1 revision 1 context 1 server find 1 actor guides 0"));
    h.run("/probemapprefix 104");
    CHECK(h.printed_line("[Probe] map prefix 104 result 1 flags 2 canary 1 revision 1 context 1 server find 1 actor guides 1"));
    h.run("/probemapset 7 10 42");
    CHECK_FALSE(current().npc_find_enabled());
    CHECK_FALSE(current().npc_find_server_only());
    CHECK_FALSE(current().actor_guides_enabled());
    auto before=current().revision;CHECK(current().revision==before);
    h.run("/probemapset 7 0 43");CHECK(current().revision!=before);CHECK(lifecycle()==initial_lifecycle);
    before=current().revision;h.run("/probemapcycle");CHECK(current().revision!=before);CHECK(lifecycle()!=initial_lifecycle);
    before=current().revision;
    const auto before_caps=lifecycle();
    h.approve(plugin::kCapAll&~plugin::kCapUi);h.plugins->policy_changed({});
    h.approve(plugin::kCapAll);h.plugins->policy_changed({});
    CHECK(current().revision!=before); // no policy query observed the revoked interval
    CHECK(lifecycle()!=before_caps);
    before=current().revision;
    REQUIRE(h.plugins->unload("HostProbe"));REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probemapset 7 0 43");CHECK(current().revision!=before);
}

TEST_CASE("native plugins: binary measurement requires read permission") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll & ~plugin::kCapRead);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probebinary 2");
    CHECK(h.printed_line("[Probe] binary result 0 untouched 1"));
}

TEST_CASE("native plugins: off before the zone-in; free without a hailstone.cfg; the player's only when it says") {
    Host h;
    auto all = h.plugins->list();
    REQUIRE(all.size() == 1);
    CHECK(all[0].name == "MQ2Example");
    CHECK(all[0].caps == 0);
    std::string why;
    CHECK_FALSE(h.plugins->load("MQ2Example", &why));
    CHECK(why.find("until the zone-in") != std::string::npos);
    // A hailstone.cfg allowing the player's scripts only.
    plugin::Rules scripts_only;
    scripts_only.configured = true;
    scripts_only.player_script_caps = plugin::kCapAll;
    h.policy.set(scripts_only);
    CHECK_FALSE(h.plugins->load("mq2example", &why));
    CHECK(why.find("runs only its own plugins") != std::string::npos);
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    // No hailstone.cfg: no rules.
    h.policy.set(plugin::Rules{});
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK(h.plugins->list()[0].caps == plugin::kCapAll);
    h.plugins->unload("MQ2Example");
}

// A plugin built against the 0.7.1-beta SDK (tests/plugins/Sdk071Plugin.c, its frozen header): it exports
// hailstone_plugin_set_host and nmsc_plugin_set_host only, and reads the host table by the released positions. The
// table grows at its end, so it loads and its calls land where its header put them.
TEST_CASE("native plugins: a plugin built against the 0.7.1 SDK loads and finds its released host entries") {
    Host h(false, nullptr, HAILSTONE_SDK071_PLUGIN);
    h.approve(plugin::kCapAll);
    std::string why;
    REQUIRE_MESSAGE(h.plugins->load("Sdk071Plugin", &why), why);
    CHECK(h.printed_line("[Sdk071] loaded"));
    h.run("/sdk071");
    // Whole 16-byte xtarget records (remainder 0): the call reached get_xtarget_data_bulk, not a later entry.
    CHECK(h.printed_line("[Sdk071] abi 4 table 1 name Sdk071Plugin xtarget 0")); // the host table's ABI, not its own
}

TEST_CASE("native plugins: the ImGui fallback is limited to the released ABI 4 layout") {
    constexpr plugin::ImGuiLayout released{19300, 3016, 1328, 20, 2, 2};
    CHECK(released.accepts_legacy_plugin(4) == (sizeof(void*) == 8));
    CHECK_FALSE(released.accepts_legacy_plugin(3));
    CHECK_FALSE(released.accepts_legacy_plugin(5));
    auto newer = released;
    ++newer.version;
    CHECK_FALSE(newer.accepts_legacy_plugin(4));
    using Layout = plugin::ImGuiLayout;
    for (auto field : {&Layout::io, &Layout::style, &Layout::vertex, &Layout::index, &Layout::character}) {
        auto changed = released;
        ++(changed.*field);
        CHECK_FALSE(changed.accepts_legacy_plugin(4));
    }
}

TEST_CASE("native plugins: frozen ABI 4 keeps its host prefix when the ImGui build differs") {
    Host h(false, nullptr, HAILSTONE_SDK4_PLUGIN);
    h.approve(plugin::kCapAll);
    h.imgui_context = [&] { return &h.fake_font; };
    REQUIRE(h.plugins->load("Sdk4Plugin"));
    CHECK(h.printed_line("[Sdk4] Sdk4Plugin option 1 context 0 font 0"));
    REQUIRE(h.bridge.options().size() == 1);
    const auto& option = h.bridge.options().front();
    CHECK(option.section == "Frozen SDK");
    option.set(7);
    CHECK(option.get() == 7);
    h.plugins->imgui();
    CHECK_FALSE(h.printed_line("[Sdk4] OnUpdateImGui called"));
}

TEST_CASE("native plugins: a throwing draw leaves the next window's state clean") {
    struct Context {
        ImGuiContext* previous = ImGui::GetCurrentContext();
        ImGuiContext* current = ImGui::CreateContext();
        ~Context() {
            if (current->WithinFrameScope) ImGui::EndFrame();
            ImGui::DestroyContext(current);
            ImGui::SetCurrentContext(previous);
        }
    } imgui;
    ImGui::SetCurrentContext(imgui.current);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {640, 480};
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigErrorRecoveryEnableAssert = false;
    io.ConfigErrorRecoveryEnableTooltip = false;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    bool called = false;
    h.imgui_context = [&] {
        called = true;
        ImGui::Begin("Unbalanced plugin");
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.5f);
        ImGui::SetNextWindowSize({123, 456});
        ImGui::SetNextItemWidth(345);
        return imgui.current;
    };
    ImGui::NewFrame();
    const auto windows = imgui.current->CurrentWindowStack.Size;
    const auto styles = imgui.current->StyleVarStack.Size;
    h.plugins->imgui();
    CHECK(called);
    CHECK(imgui.current->CurrentWindowStack.Size == windows);
    CHECK(imgui.current->StyleVarStack.Size == styles);
    CHECK(imgui.current->NextWindowData.HasFlags == 0);
    CHECK(imgui.current->NextItemData.HasFlags == 0);
    ImGui::Begin("After plugin");
    ImGui::TextUnformatted("independent");
    ImGui::End();
    ImGui::Render();
}

TEST_CASE("native plugins: caller-sized output preserves prefix size and unknown tails") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/proberecords");
    CHECK(h.printed_line("[Probe] old 1 larger 1 short 1"));
}

TEST_CASE("native plugins: the settings service checks ui permission on every call") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands | plugin::kCapUi);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probesettings");
    CHECK(h.printed_line("[Probe] settings 1 1 1 44 1"));
    auto* option = h.bridge.find_option("plugin:HostProbe", "distance");
    REQUIRE(option);
    CHECK(option->get() == 30);
    CHECK(option->section == "Map");
    h.approve(plugin::kCapCommands);
    h.plugins->policy_changed({"*"});
    h.run("/probesettings");
    CHECK(h.printed_line("[Probe] settings 0 0 0 -1 0"));
}

TEST_CASE("native plugins: versioned event polling and service calls retire with the provider") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    plugin::Rules rules;
    rules.configured = true;
    rules.player_script_caps = rules.player_plugin_caps = plugin::kCapAll;
    h.policy.set(rules);
    REQUIRE(h.plugins->load("HostProbe"));
    auto& bus = h.hooks.addons();
    h.run("/probebus start");
    REQUIRE(h.printed_line("[Probe] bus 1 1"));
    {
        plugin::CallerScope restricted(plugin::kCapRead | plugin::kCapEvents, "limited");
        CHECK_FALSE(bus.call("probe.echo", 1, "abc"));
    }
    const auto dir = h.world.dir / "scripts";
    fs::create_directories(dir);
    std::ofstream(dir / "consumer.lua") << R"lua(
local api = require('hailstone').service('services', 1)
assert(api.call('probe.echo', 1, 'abc') == 'reply-abc')
assert(api.publish('external', 1, function(q)
    assert(api.call('probe.echo', 1, 'recursive') == nil)
    return q .. '.ok'
end))
)lua";
    mq::ScriptEnv env;
    env.hooks = &h.hooks;
    env.policy = &h.policy;
    env.registry = &h.reg;
    env.context = [&]() -> const mq::Context& { return h.ctx; };
    env.dirs = {dir};
    env.config_dir = h.world.dir / "config";
    mq::ScriptHost scripts(std::move(env));
    REQUIRE(scripts.run("consumer", {}));
    scripts.pulse();
    REQUIRE(bus.provider("external", 1));
    h.hooks.spawn(45, false);
    h.hooks.spawn(44, false);
    h.run("/probebus poll");
    CHECK(h.printed_line("[Probe] bus 44 lua:consumer abc.ok"));
    REQUIRE(h.plugins->unload("HostProbe"));
    CHECK_FALSE(bus.provider("probe.echo", 1));
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probebus start");
    REQUIRE(bus.provider("probe.echo", 1));
    h.approve(plugin::kCapCommands);
    h.plugins->policy_changed({"*"});
    CHECK_FALSE(bus.provider("probe.echo", 1));
    h.run("/probebus start");
    CHECK(h.printed_line("[Probe] bus 0 0"));
}

TEST_CASE("native plugins: versioned services stay discoverable when read permission changes") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands | plugin::kCapRead);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probegetservice");
    CHECK(h.printed_line("[Probe] service page 1 1/5 id 1"));

    h.approve(plugin::kCapCommands);
    h.plugins->policy_changed({"*"});
    REQUIRE(h.plugins->loaded("HostProbe"));
    h.printed.clear();
    h.run("/probegetservice");
    CHECK(h.printed_line("[Probe] service page 0 0/0 id 0"));
}

TEST_CASE("native plugins: projected spawn pages pin membership but sample live positions") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    auto page = [&](const char* arg, const char* expected) {
        h.printed.clear();
        h.run(std::string("/probepage ") + arg);
        CHECK(h.printed_line(std::string("[Probe] ") + expected));
    };
    auto& w = net::GameConnectionTestAccess::world(*h.world.conn);
    page("start", "page 2/5 last 10 valid 1");
    w.spawns.at(11).position.x = 999;
    page("next", "page 2/5 last 12 valid 1");
    page("next", "page 1/5 last 13 valid 1");
    page("next", "page 0/5 last 13 valid 1");
    page("start", "page 2/5 last 10 valid 1");
    w.spawns.erase(11);
    h.world.add(11, "replacement", true, 20, {});
    page("next", "refused 0 0");
    page("start", "page 2/5 last 10 valid 1");
    page("narrow", "refused 0 0");
    page("large", "refused 0 0");
    h.world.add(21, "added", true, 1, {});
    page("next", "refused 0 0");
    page("start", "page 2/6 last 10 valid 1");
}

// A plugin built for ABI 3 draws against the Dear ImGui before 1.92 (a context of another layout), so the client does
// not call its OnUpdateImGui; one built for this SDK (HostProbe, whose OnUpdateImGui throws) is called.
TEST_CASE("native plugins: OnUpdateImGui is not called for a plugin built for an ABI before Dear ImGui 1.92") {
    Host h(false, nullptr, HAILSTONE_SDK071_PLUGIN);
    h.approve(plugin::kCapAll);
    std::string why;
    REQUIRE_MESSAGE(h.plugins->load("Sdk071Plugin", &why), why);
    h.plugins->imgui();
    CHECK_FALSE(h.printed_line("[Sdk071] OnUpdateImGui called"));
}

TEST_CASE("native plugins: MQ callbacks, commands and TLOs, then unloaded cleanly") {
    Host h;
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK(h.printed_line("[MQ2Example] loaded"));
    h.run("/hello there");
    CHECK(h.printed_line("[MQ2Example] Hello, there!"));
    CHECK(h.p("${Example}") == "Example");
    {
        const auto catalog = h.reg.tlo_catalog();
        const auto row = std::find_if(catalog.begin(), catalog.end(), [](const auto& r) { return r.name == "Example"; });
        REQUIRE(row != catalog.end());
        CHECK(row->origin == mq::TloOrigin::Addon);
    }
    h.hooks.pulse();
    h.hooks.pulse();
    CHECK(h.p("${Example.Pulses}") == "2");
    CHECK(h.p("${Example[abc].Index}") == "abc");
    CHECK(h.p("${Example.Twice[21]}") == "42");
    CHECK(h.p("${Example.MyHP}") == "75");
    CHECK(h.p("${Example.Nope}") == "NULL");
    h.hooks.zone(plugin::ZonePhase::Zoned);
    CHECK(h.p("${Example.Zones}") == "1");
    plugin::ChatLine hi{"hello", 0, 0}, spam{"buy spam now", 0, 0};
    CHECK(h.hooks.chat(hi) == plugin::Flow::Continue);
    CHECK(h.hooks.chat(spam) == plugin::Flow::Drop);
    CHECK(h.p("${Example.Chats}") == "2");
    // Packets: an incoming 0x7e57 dropped, an outgoing 0x7e58 rewritten.
    net::AppPacket in(0x7e57), keep(0x1234), out(0x7e58, std::vector<std::byte>(10));
    CHECK(h.hooks.packet(plugin::Stream::Zone, plugin::Direction::In, in) == plugin::Flow::Drop);
    CHECK(h.hooks.packet(plugin::Stream::Zone, plugin::Direction::In, keep) == plugin::Flow::Continue);
    CHECK(h.hooks.packet(plugin::Stream::World, plugin::Direction::Out, out) == plugin::Flow::Continue);
    REQUIRE(out.data.size() == 4);
    CHECK(out.data[3] == std::byte{4});
    h.run("/plugin list");
    CHECK(h.printed_line("[Plugin] MQ2Example - loaded (" + plugin::caps_text(plugin::kCapAll) + ")"));
    h.run("/plugin MQ2Example unload");
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK_FALSE(h.hooks.has_command("/hello"));
    CHECK(h.p("${Example}") == "NULL");
    CHECK_FALSE(h.hooks.has_packet_hooks(plugin::Stream::Zone, plugin::Direction::In));
}

TEST_CASE("native plugins: a TLO name already taken is refused, and stays after the plugin unloads") {
    Host h;
    h.approve(plugin::kCapAll);
    h.reg.add_tlo("Example", [](const mq::Context&, std::string_view) { return mq::Value::string("client's"); });
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK(h.p("${Example}") == "client's");
    // Its RemoveTopLevelObject("Example") at shutdown leaves the one it did not add.
    h.plugins->unload("MQ2Example");
    CHECK(h.p("${Example}") == "client's");
    CHECK(h.reg.has_tlo("Me"));
}

TEST_CASE("native plugins: TLO policy gates registered roots and SDK macro parsing") {
    Host h;
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK(h.p("${Example.MyHP}") == "75");
    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[tlos]\nblock = Me\n"));
    // Example.MyHP parses Me through the SDK. The example converts the resulting NULL with atoi.
    CHECK(h.p("${Example.MyHP}") == "0");
    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[tlos]\nblock = Example\n"));
    CHECK(h.p("${example.MyHP} ${Me.Name}") == "NULL Tester");
    CHECK(h.reg.has_tlo("Example"));
}

TEST_CASE("native plugins: managed TLO grants require verified bytes at the recorded path") {
    Host h(true);
    h.approve(plugin::kCapAll);
    const plugin::Ceiling verified{
        plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "MQ2Example", "owner/example", true, true, h.file,
    };
    h.policy.set_ceilings({verified});
    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[tlos]\nblock = Me\naddon_allow = owner/example:Me\n"));
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK(h.p("${Me.Name} ${Example.MyHP}") == "NULL 75");
    {
        plugin::CallerScope unverified(plugin::kCapAll, "MQ2Example");
        CHECK(h.p("${Example.MyHP}") == "0");
    }
    auto denied = plugin::parse_server_cfg("[tlos]\nblock = Me\naddon_allow = owner/example:Me\n"
                                          "[addons]\nenforce = on\nblock = owner/example\n");
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, denied);
    CHECK(h.p("${Example.MyHP}") == "0");
    denied.addons = {};
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, denied);
    CHECK(h.p("${Example.MyHP}") == "75");
    auto different_path = verified;
    different_path.installed_path = h.file.parent_path() / "unrelated.dll";
    h.policy.set_ceilings({different_path});
    h.plugins->policy_changed({});
    CHECK(h.plugins->loaded("MQ2Example"));
    CHECK(h.p("${Example.MyHP}") == "0");
}

TEST_CASE("native plugins: callbacks it may not use are left off; the policy can unload it") {
    Host h;
    h.approve(plugin::kCapCommands); // no read, events or packets
    REQUIRE(h.plugins->load("MQ2Example"));
    bool chat_denied = false, packets_denied = false;
    for (const auto& l : h.printed) {
        chat_denied |= l.find("OnIncomingChat needs the server's 'events' permission") != std::string::npos;
        packets_denied |= l.find("OnPacket needs the server's 'packets' permission") != std::string::npos;
    }
    CHECK(chat_denied);
    CHECK(packets_denied);
    CHECK_FALSE(h.hooks.has_packet_hooks(plugin::Stream::Zone, plugin::Direction::In));
    plugin::ChatLine spam{"spam", 0, 0};
    CHECK(h.hooks.chat(spam) == plugin::Flow::Continue);
    CHECK(h.p("${Example.MyHP}") == "NULL"); // its ParseMacroData was refused
    // DoCommand is held to the plugin's capabilities: /hello is its own command (commands), but no chat.
    h.run("/hello");
    CHECK(h.printed_line("[MQ2Example] Hello, world!"));
    h.approve(0);
    h.plugins->policy_changed({});
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    // Approved again with "*" autoload: it comes back by itself.
    h.approve(plugin::kCapAll);
    h.plugins->policy_changed({"*"});
    CHECK(h.plugins->loaded("MQ2Example"));
}

// A narrower policy keeps the plugin loaded (it still has caps), and its hooks stay registered, but it no longer
// sees the chat, packets or spawns it lost the permission for.
TEST_CASE("native plugins: a plugin whose capabilities narrow loses its chat and packet hooks at once") {
    Host h;
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("MQ2Example"));
    plugin::ChatLine spam{"buy spam now", 0, 0};
    net::AppPacket in(0x7e57);
    REQUIRE(h.hooks.chat(spam) == plugin::Flow::Drop);
    REQUIRE(h.hooks.packet(plugin::Stream::Zone, plugin::Direction::In, in) == plugin::Flow::Drop);
    h.approve(plugin::kCapCommands | plugin::kCapRead);
    h.plugins->policy_changed({"*"});
    REQUIRE(h.plugins->loaded("MQ2Example"));
    plugin::ChatLine spam2{"buy spam now", 0, 0};
    net::AppPacket in2(0x7e57);
    CHECK(h.hooks.chat(spam2) == plugin::Flow::Continue);
    CHECK(h.hooks.packet(plugin::Stream::Zone, plugin::Direction::In, in2) == plugin::Flow::Continue);
    CHECK(h.p("${Example.Chats}") == "1"); // the second line never reached it
    // Given back: it sees them again (its hooks were never taken out).
    h.approve(plugin::kCapAll);
    h.plugins->policy_changed({"*"});
    plugin::ChatLine spam3{"buy spam now", 0, 0};
    CHECK(h.hooks.chat(spam3) == plugin::Flow::Drop);
}

TEST_CASE("native plugins: AddCommand needs 'commands'") {
    Host h;
    h.approve(plugin::kCapRead);
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK_FALSE(h.hooks.has_command("/hello"));
    bool denied = false;
    for (const auto& l : h.printed) denied |= l.find("AddCommand needs the server's 'commands' permission") != std::string::npos;
    CHECK(denied);
}

TEST_CASE("native plugins: built-in Beacon replaces only the optional player copy") {
    Host h;
    fs::path beacon = h.plugin_dir / "BeAcOn";
    beacon.replace_extension(h.file.extension());
    fs::rename(h.file, beacon); // the example library in this test's scratch directory
    h.file = beacon;
    h.approve(plugin::kCapAll);
    const auto original = h.hash();
    plugin::Ceiling entry{plugin::FileKind::Plugin, original, plugin::kCapAll, "beacon",
                          "fryguy503/hailstone-beacon@v0.2.3", true, true, h.file};
    h.policy.set_ceilings({entry});
    int native_calls = 0;
    h.plugins->set_beacon_command([&](std::string_view) { ++native_calls; });
    SUBCASE("built-in pings start off, so an installed add-on loads") {
        h.plugins->policy_changed({"beacon"});
        CHECK(h.plugins->loaded("beacon"));
        CHECK(h.plugins->legacy_beacon_active());
    }
    h.world.conn->change_client_option(game::ClientOption::PingEnabled, 1);
    SUBCASE("a host without the native command still loads the plugin") {
        h.plugins->set_beacon_command({});
        h.plugins->policy_changed({"beacon"});
        CHECK(h.plugins->loaded("beacon"));
        CHECK_FALSE(h.plugins->legacy_beacon_active());
    }
    SUBCASE("character options after autoload hand the aliases to the add-on until native pings return") {
        h.plugins->policy_changed({"BEACON"});
        REQUIRE_FALSE(h.plugins->loaded("beacon"));
        h.world.conn->change_client_option(game::ClientOption::PingEnabled, 0);
        h.plugins->sync_beacon();
        REQUIRE(h.plugins->legacy_beacon_active());
        // Register as the example library's guest, the way Beacon checks and takes each free name.
        const auto guest = h.hooks.command_owner("/hello");
        REQUIRE(guest.has_value());
        REQUIRE(h.hooks.is_guest(*guest));
        int plugin_calls = 0;
        for (const auto* name : {"/beacon", "/ping", "/pings"}) {
            REQUIRE_FALSE(h.hooks.has_command(name));
            REQUIRE(h.hooks.add_command(*guest, name, [&](std::string_view) { ++plugin_calls; }));
            h.run(name);
        }
        CHECK(plugin_calls == 3);
        CHECK(native_calls == 0);
        h.world.conn->change_client_option(game::ClientOption::PingEnabled, 1);
        h.plugins->sync_beacon();
        CHECK_FALSE(h.plugins->loaded("beacon"));
        CHECK_FALSE(h.plugins->legacy_beacon_active());
        for (const auto* name : {"/beacon", "/ping", "/pings"}) {
            CHECK(h.hooks.reserved_command(name));
            CHECK(h.hooks.command_required(name) == (plugin::kCapChat | plugin::kCapCommands));
            h.run(name);
        }
        CHECK(native_calls == 3);
        CHECK(plugin_calls == 3);
        h.world.conn->change_client_option(game::ClientOption::PingEnabled, 0);
        h.plugins->sync_beacon();
        CHECK(h.plugins->legacy_beacon_active());
        CHECK_FALSE(h.hooks.has_command("/beacon"));
        CHECK(h.hash() == original);
    }
    SUBCASE("disabled before wildcard autoload allows the player copy and respects a manual unload") {
        h.world.conn->change_client_option(game::ClientOption::PingEnabled, 0);
        h.plugins->policy_changed({"*"});
        REQUIRE(h.plugins->legacy_beacon_active());
        REQUIRE(h.plugins->unload("beacon"));
        h.plugins->sync_beacon();
        CHECK_FALSE(h.plugins->loaded("beacon"));
        h.run("/beacon settings");
        CHECK(native_calls == 1);
    }
    SUBCASE("manual loads work when disabled and never turn into autoloads") {
        h.plugins->policy_changed({});
        h.world.conn->change_client_option(game::ClientOption::PingEnabled, 0);
        h.plugins->sync_beacon();
        CHECK_FALSE(h.plugins->loaded("beacon"));
        REQUIRE(h.plugins->load("beacon"));
        CHECK_FALSE(h.hooks.has_command("/beacon"));
        h.world.conn->change_client_option(game::ClientOption::PingEnabled, 1);
        h.plugins->sync_beacon();
        CHECK_FALSE(h.plugins->loaded("beacon"));
        h.world.conn->change_client_option(game::ClientOption::PingEnabled, 0);
        h.plugins->sync_beacon();
        CHECK_FALSE(h.plugins->loaded("beacon"));
    }
    SUBCASE("managed autoload is quiet, a manual load explains the built-in command") {
        const auto before = h.printed.size();
        h.plugins->policy_changed({"beacon"});
        CHECK_FALSE(h.plugins->loaded("beacon"));
        CHECK_FALSE(h.plugins->legacy_beacon_active());
        CHECK(h.printed.size() == before);
        std::string why;
        CHECK_FALSE(h.plugins->load("BEACON", &why));
        CHECK(why.find("built into Hailstone") != std::string::npos);
        CHECK(why.find("/beacon") != std::string::npos);
        CHECK(h.printed_line("[Plugin] " + why));
        CHECK(h.plugins->has_plugin("beacon"));
        CHECK(h.hash() == original);
    }
    SUBCASE("a manual installation with wildcard autoload also yields to the native command") {
        h.policy.set_ceilings({});
        h.plugins->policy_changed({"*"});
        CHECK_FALSE(h.plugins->loaded("beacon"));
        CHECK(h.hash() == original);
    }
    SUBCASE("the same name from another managed source is unrelated") {
        entry.addon_source = "another/beacon";
        h.policy.set_ceilings({entry});
        h.plugins->policy_changed({"*"});
        CHECK(h.plugins->loaded("beacon"));
        CHECK_FALSE(h.plugins->legacy_beacon_active());
        h.server_plugin();
        h.plugins->policy_changed({});
        CHECK(h.plugins->loaded("beacon"));
        CHECK_FALSE(h.plugins->legacy_beacon_active());
    }
    SUBCASE("the server's own library still loads") {
        h.server_plugin();
        h.plugins->policy_changed({});
        h.world.conn->change_client_option(game::ClientOption::PingEnabled, 0);
        h.plugins->sync_beacon();
        h.world.conn->change_client_option(game::ClientOption::PingEnabled, 1);
        h.plugins->sync_beacon();
        CHECK(h.plugins->loaded("beacon"));
        CHECK(h.plugins->legacy_beacon_active());
        CHECK_FALSE(h.hooks.has_command("/beacon"));
        h.plugins->unload_all();
        CHECK_FALSE(h.plugins->legacy_beacon_active());
        CHECK(h.hooks.reserved_command("/beacon"));
    }
    SUBCASE("a server requirement still needs consent and retires only when no longer required") {
        const fs::path profile = h.world.dir / "servers" / "required";
        fs::create_directories(profile / "plugins");
        h.plugins->set_server_dir(profile / "plugins");
        auto rules = plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\n"
                                              "required = fryguy503/hailstone-beacon\n");
        rules.dir = profile;
        h.policy.set(rules);
        h.plugins->policy_changed({});
        REQUIRE(h.plugins->consent());
        CHECK_FALSE(h.plugins->required_addons_ready());
        CHECK_FALSE(h.plugins->legacy_beacon_active());
        h.plugins->answer_consent(true);
        REQUIRE(h.plugins->loaded("beacon"));
        CHECK(h.plugins->required_addons_ready());
        CHECK(h.plugins->legacy_beacon_active());
        h.approve(plugin::kCapAll);
        h.plugins->policy_changed({"*"});
        CHECK_FALSE(h.plugins->loaded("beacon"));
        CHECK_FALSE(h.plugins->legacy_beacon_active());
        CHECK(h.hash() == original);
    }
}

TEST_CASE("native plugins: the server's own load by themselves and stay; an edited copy is the player's") {
    Host h;
    h.server_plugin();
    h.plugins->policy_changed({}); // nothing named to autoload: the server's load anyway
    REQUIRE(h.plugins->loaded("MQ2Example"));
    CHECK(h.plugins->list()[0].server);
    CHECK(h.plugins->list()[0].kept);
    h.run("/plugin MQ2Example unload");
    CHECK(h.plugins->loaded("MQ2Example"));
    CHECK(h.printed_line("[Plugin] MQ2Example is this server's own plugin: it stays loaded"));
    h.plugins->unload_all();
    { std::ofstream(h.file, std::ios::binary | std::ios::app) << "x"; }
    std::string why;
    CHECK_FALSE(h.plugins->load("MQ2Example", &why));
    CHECK(why.find("runs only its own plugins") != std::string::npos);
}

TEST_CASE("native plugins: a required plugin the player switches off is not ready, and says why; on again it is") {
    Host h;
    const fs::path profile = h.world.dir / "servers" / "required-off";
    fs::create_directories(profile / "plugins");
    h.plugins->set_server_dir(profile / "plugins");
    auto rules = plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\ndefault = deny\n"
                                          "required = owner/example\n");
    rules.dir = profile;
    h.policy.set_ceilings({{plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "MQ2Example", "owner/example"}});
    h.policy.set(rules);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(true);
    REQUIRE(h.plugins->loaded("MQ2Example"));
    std::string problem;
    CHECK(h.plugins->required_addons_ready(&problem));

    // Switched off in Add-ons: it unloads, and the required check says why rather than "did not load".
    AddonSwitches off;
    off.set_off(AddonKind::Plugin, "MQ2Example", true);
    h.plugins->set_addon_switches(as_off_test(off));
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK_FALSE(h.plugins->required_addons_ready(&problem));
    CHECK(problem.find("switched off in Add-ons") != std::string::npos);

    // On again, and the rules come round: it loads, and is ready.
    h.plugins->set_addon_switches(as_off_test(AddonSwitches{}));
    h.plugins->policy_changed({});
    CHECK(h.plugins->loaded("MQ2Example"));
    CHECK(h.plugins->required_addons_ready(&problem));
    CHECK(problem.empty());
}

TEST_CASE("native plugins: the player's switch of a plugin does not hold the server's own of that name") {
    Host h;
    fs::path server = h.world.dir / "server" / "plugins";
    fs::create_directories(server);
    fs::copy_file(h.file, server / h.file.filename());
    h.plugins->set_server_dir(server);
    h.server_plugin();
    REQUIRE(test::answer_server_plugin(server.parent_path(), server / h.file.filename()));
    AddonSwitches off;
    off.set_off(AddonKind::Plugin, "MQ2Example", true);
    h.plugins->set_addon_switches(as_off_test(off));
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK(h.plugins->loaded("MQ2Example"));
}

TEST_CASE("native plugins: the server's plugins folder comes before the player's") {
    Host h;
    fs::path server = h.world.dir / "server" / "plugins";
    fs::create_directories(server);
    fs::copy_file(h.file, server / h.file.filename());
    h.plugins->set_server_dir(server);
    h.server_plugin(); // the server's copy's hash
    REQUIRE(test::answer_server_plugin(server.parent_path(), server / h.file.filename())); // the player said yes
    { std::ofstream(h.file, std::ios::binary | std::ios::app) << "x"; } // the player's differs
    // The same name in both folders: listed once, as the server's, which is the one that loads.
    auto all = h.plugins->list();
    REQUIRE(all.size() == 1);
    CHECK(all[0].file == server / h.file.filename());
    CHECK(all[0].server);
    REQUIRE(h.plugins->load("MQ2Example"));
    all = h.plugins->list();
    REQUIRE(all.size() == 1);
    CHECK(all[0].loaded);
    CHECK(all[0].file == server / h.file.filename());
    h.plugins->unload_all();
    CHECK(h.printed_line("[MQ2Example] loaded"));
}

namespace {
// The example plugin as a server sent it: only in servers/alpha/plugins (the player's copy gone), the server's own
// under its hailstone.cfg. Returns the server's folder (servers/alpha).
fs::path from_server(Host& h) {
    const fs::path profile = h.world.dir / "servers" / "alpha";
    fs::create_directories(profile / "plugins");
    const fs::path copy = profile / "plugins" / h.file.filename();
    fs::copy_file(h.file, copy, fs::copy_options::overwrite_existing);
    fs::remove(h.file);
    h.file = copy;
    h.plugins->set_server_dir(profile / "plugins");
    h.server_plugin();
    return profile;
}
} // namespace

TEST_CASE("native plugins: the server's compiled plugin waits for the player's yes, kept for its bytes") {
    Host h;
    const fs::path profile = from_server(h);
    const std::uint64_t size = fs::file_size(h.file);
    CHECK_FALSE(h.plugins->consent());
    h.plugins->policy_changed({}); // the zone-in: it would load, so it asks
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    auto q = h.plugins->consent();
    REQUIRE(q);
    CHECK(q->profile_dir == profile);
    REQUIRE(q->files.size() == 1);
    CHECK(q->files[0].name == "MQ2Example");
    CHECK(q->files[0].file == h.file);
    CHECK(q->files[0].size == size);
    CHECK_FALSE(q->files[0].required_addon); // the server's own: "Allow this server's plugin?"
    CHECK(q->files[0].sha256 == h.hash());
    CHECK(h.printed_line("[Plugin] MQ2Example waits for your answer: this server's compiled plugins load only once "
                         "you allow them"));
    auto all = h.plugins->list();
    REQUIRE(all.size() == 1);
    CHECK(all[0].asks);
    CHECK(all[0].consent == plugin::Consent::Unasked);
    // Asked once: the rules coming again do not ask twice, nor say it again.
    const auto serial = q->serial;
    const auto said = h.printed.size();
    h.plugins->policy_changed({});
    CHECK(h.plugins->consent()->serial == serial);
    CHECK(h.printed.size() == said);
    h.run("/plugin list");
    CHECK(h.printed_line("[Plugin] MQ2Example - not loaded: waits for your answer (" + plugin::caps_text(plugin::kCapAll) + ")"));

    h.plugins->answer_consent(true);
    CHECK_FALSE(h.plugins->consent());
    CHECK(h.plugins->loaded("MQ2Example"));
    CHECK(plugin::plugin_consent(profile, h.hash()) == plugin::Consent::Allowed);
    CHECK(fs::is_regular_file(profile / plugin::kApprovalsName));
    CHECK(h.plugins->list()[0].consent == plugin::Consent::Allowed);

    // The next login: allowed already (the file says so), it loads without a question.
    h.plugins->unload_all();
    h.policy.clear();
    h.plugins->policy_changed({});
    h.server_plugin();
    h.plugins->policy_changed({});
    CHECK(h.plugins->loaded("MQ2Example"));
    CHECK_FALSE(h.plugins->consent());
    h.plugins->unload_all();
    // Other bytes: asked again (the yes was for the old ones).
    { std::ofstream(h.file, std::ios::binary | std::ios::app) << "x"; }
    h.server_plugin();
    h.plugins->policy_changed({});
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    REQUIRE(h.plugins->consent());
    CHECK(h.plugins->consent()->files[0].sha256 == h.hash());
    CHECK(h.plugins->list()[0].consent == plugin::Consent::Unasked);
}

TEST_CASE("native plugins: a server plugin the player refused stays unloaded and is not asked about at each zone-in") {
    Host h;
    const fs::path profile = from_server(h);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(false);
    CHECK_FALSE(h.plugins->consent());
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK(plugin::plugin_consent(profile, h.hash()) == plugin::Consent::Denied);
    CHECK(h.printed_line("[Plugin] MQ2Example is not loaded: you did not allow it. The add-on list on the login screen "
                         "can ask again."));
    // The next zone-in: no question, nothing loads, nothing said.
    const auto said = h.printed.size();
    h.policy.clear();
    h.plugins->policy_changed({});
    h.server_plugin();
    h.plugins->policy_changed({});
    CHECK_FALSE(h.plugins->consent());
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK(h.printed.size() == said);
    CHECK(h.plugins->list()[0].consent == plugin::Consent::Denied);
    // The player loading it asks again.
    std::string why;
    CHECK_FALSE(h.plugins->load("MQ2Example", &why));
    CHECK(why.find("waits for your answer") != std::string::npos);
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(true);
    CHECK(h.plugins->loaded("MQ2Example"));
    // Taken back (the add-on list's "Don't allow it any more"): the next check of the rules unloads it, though it is
    // the server's own and kept.
    REQUIRE(plugin::revoke_plugin_consent(profile, "MQ2Example"));
    h.plugins->policy_changed({});
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK(h.printed_line("[Plugin] MQ2Example: you no longer allow it on this server"));
    CHECK_FALSE(h.plugins->consent());
    // Forgotten ("Ask me again"): asked at the next check.
    REQUIRE(plugin::forget_plugin_consent(profile, "MQ2Example"));
    h.plugins->policy_changed({});
    CHECK(h.plugins->consent());
}

TEST_CASE("native plugins: a script's /plugin load never puts the question up, after a no or a put away") {
    Host h;
    from_server(h);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(false);
    REQUIRE_FALSE(h.plugins->consent());
    auto from_script = [&] {
        plugin::CallerScope scope(plugin::kCapAll, "serverscript"); // as mq.cmd('/plugin MQ2Example load')
        h.run("/plugin MQ2Example load");
    };
    from_script();
    CHECK_FALSE(h.plugins->consent());
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK(h.printed_line("[Plugin] MQ2Example is not loaded: this server's compiled plugins load only once you allow "
                         "them, and only you can ask for that"));
    // Typed by the player: asked again; put away, a script cannot bring it back either.
    h.run("/plugin MQ2Example load");
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(std::nullopt);
    from_script();
    CHECK_FALSE(h.plugins->consent());
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
}

TEST_CASE("native plugins: a server plugin's question put away comes back; out of the world or on another server it goes") {
    Host h;
    const fs::path profile = from_server(h);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(std::nullopt); // the close box: nothing kept
    CHECK_FALSE(h.plugins->consent());
    CHECK(plugin::plugin_consent(profile, h.hash()) == plugin::Consent::Unasked);
    CHECK_FALSE(fs::exists(profile / plugin::kApprovalsName));
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    // Disconnected: nothing runs, no question.
    h.policy.clear();
    h.plugins->policy_changed({});
    CHECK_FALSE(h.plugins->consent());
    h.server_plugin();
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    // Another server's folder: the question was this server's.
    h.plugins->set_server_dir(h.world.dir / "servers" / "beta" / "plugins");
    CHECK_FALSE(h.plugins->consent());
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
}

TEST_CASE("native plugins: another window's answer in the file settles the question") {
    Host h;
    const fs::path profile = from_server(h);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->recheck_consent();
    REQUIRE(h.plugins->consent()); // nothing answered yet
    REQUIRE(test::answer_server_plugin(profile, h.file)); // a box set's other Hailstone said yes
    h.plugins->recheck_consent();
    CHECK_FALSE(h.plugins->consent());
    CHECK(h.plugins->loaded("MQ2Example"));
}

TEST_CASE("native plugins: the player's own plugins do not ask") {
    Host h;
    const fs::path profile = h.world.dir / "servers" / "alpha";
    fs::create_directories(profile / "plugins");
    h.plugins->set_server_dir(profile / "plugins"); // the server sent none
    h.approve(plugin::kCapAll);
    h.plugins->policy_changed({"*"});
    CHECK(h.plugins->loaded("MQ2Example"));
    CHECK_FALSE(h.plugins->consent());
    CHECK_FALSE(h.plugins->list()[0].asks);
    CHECK_FALSE(fs::exists(profile / plugin::kApprovalsName));
}

TEST_CASE("native plugins: required managed plugins autoload with consent and stay loaded") {
    Host h;
    const fs::path profile = h.world.dir / "servers" / "required";
    fs::create_directories(profile / "plugins");
    h.plugins->set_server_dir(profile / "plugins");
    auto rules = plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\ndefault = deny\n"
                                          "required = owner/example\n");
    rules.dir = profile;
    h.policy.set_ceilings({{plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "MQ2Example", "owner/example"}});
    h.policy.set(rules);
    h.plugins->policy_changed({}); // neither autoload nor a server-delivered file
    REQUIRE(h.plugins->consent());
    CHECK(h.plugins->consent()->files[0].required_addon); // the player's own add-on, which the server requires
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    std::string problem;
    CHECK_FALSE(h.plugins->required_addons_ready(&problem));
    CHECK(problem.empty());
    h.plugins->answer_consent(false);
    CHECK_FALSE(h.plugins->required_addons_ready(&problem));
    CHECK(problem.find("not approved") != std::string::npos);
    CHECK_FALSE(h.plugins->load("MQ2Example")); // the player's explicit retry asks again
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(true);
    REQUIRE(h.plugins->loaded("MQ2Example"));
    CHECK(h.plugins->required_addons_ready(&problem));
    CHECK(problem.empty());
    CHECK_FALSE(h.plugins->unload("MQ2Example"));
    h.run("/plugin MQ2Example unload");
    CHECK(h.plugins->loaded("MQ2Example"));
    rules.addons.required.clear();
    rules.addons.block = {"owner/example"};
    h.policy.set(rules);
    CHECK_FALSE(h.plugins->required_addons_ready(&problem)); // the loaded plugin must retire first
    h.plugins->policy_changed({});
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK(h.plugins->required_addons_ready());
}

TEST_CASE("native plugins: required readiness is worked out again only when the rules, answers or plugins change") {
    Host h;
    const fs::path profile = h.world.dir / "servers" / "required";
    fs::create_directories(profile / "plugins");
    h.plugins->set_server_dir(profile / "plugins");
    auto rules = plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\nrequired = owner/example\n");
    rules.dir = profile;
    h.policy.set_ceilings({{plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "MQ2Example", "owner/example"}});
    h.policy.set(rules);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(true);
    REQUIRE(h.plugins->loaded("MQ2Example"));
    CHECK(h.plugins->required_addons_ready());
    // The answers file is not read each frame: an edit from outside the client shows with the next rules.
    std::ofstream(profile / plugin::kApprovalsName, std::ios::binary | std::ios::trunc)
        << "hailstone-plugin-approvals 1\ndeny " << to_hex(h.hash()) << " MQ2Example\n";
    CHECK(h.plugins->required_addons_ready());
    h.policy.set(rules); // the next zone-in's rules
    std::string problem;
    CHECK_FALSE(h.plugins->required_addons_ready(&problem));
    CHECK(problem.find("not approved") != std::string::npos);
    // An answer the client writes shows at once.
    REQUIRE(plugin::set_plugin_consent(profile, "MQ2Example", h.hash(), true));
    CHECK(h.plugins->required_addons_ready());
    // So does a plugin that goes.
    h.plugins->unload_all();
    CHECK_FALSE(h.plugins->required_addons_ready(&problem));
    CHECK(problem.find("did not load") != std::string::npos);
}

TEST_CASE("native plugins: blocks name an installed plugin by its repository, not a hand-installed one") {
    Host h;
    h.policy.set(plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\ndefault = allow\n"
                                          "block = owner/example\n"));
    CHECK(h.plugins->list().front().caps != 0); // put in by hand: no repository for a list to name
    h.policy.set_ceilings({{plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "MQ2Example", "owner/example"}});
    CHECK(h.plugins->list().front().caps == 0);
    CHECK_FALSE(h.plugins->load("mq2example"));
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK_FALSE(h.plugins->consent());
}

TEST_CASE("native plugins: a required hash also supplied by a blocked add-on refuses readiness without consent") {
    Host h;
    h.policy.set_ceilings({{plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "MQ2Example", "owner/needed"},
                          {plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "blocked", "owner/blocked"}});
    h.policy.set(plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\ndefault = deny\n"
                                         "required = owner/needed\nblock = owner/blocked\n"));
    h.plugins->policy_changed({});
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK_FALSE(h.plugins->consent());
    std::string problem;
    CHECK_FALSE(h.plugins->required_addons_ready(&problem));
    CHECK(problem.find("not permitted") != std::string::npos);
}

TEST_CASE("native plugins: missing or shadowed required libraries cannot disappear from readiness checks") {
    Host h;
    const auto expected = h.hash();
    const fs::path profile = h.world.dir / "servers/required";
    fs::create_directories(profile / "plugins");
    h.plugins->set_server_dir(profile / "plugins");
    auto rules = plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\ndefault = deny\n"
                                          "required = owner/example\n");
    REQUIRE(rules.addons.error.empty());
    h.policy.set_ceilings({{plugin::FileKind::Plugin, expected, plugin::kCapAll, "MQ2Example", "owner/example"}});
    SUBCASE("the managed library is missing") {
        fs::remove(h.file);
    }
    SUBCASE("a different server library shadows the managed entry") {
        const fs::path shadow = profile / "plugins" / h.file.filename();
        fs::copy_file(h.file, shadow);
        std::ofstream(shadow, std::ios::binary | std::ios::app) << "different bytes";
        std::ifstream f(shadow, std::ios::binary);
        const auto hash = sha256(std::string(std::istreambuf_iterator<char>(f), {}));
        rules.server_files.push_back({plugin::FileKind::Plugin, "plugins/" + shadow.filename().string(), hash});
    }
    h.policy.set(rules);
    h.plugins->policy_changed({});
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    std::string problem;
    CHECK_FALSE(h.plugins->required_addons_ready(&problem));
    CHECK_FALSE(problem.empty());
}

TEST_CASE("native plugins: dismissing required consent reports a failure instead of waiting without a prompt") {
    Host h;
    const fs::path profile = h.world.dir / "servers" / "required";
    fs::create_directories(profile / "plugins");
    h.plugins->set_server_dir(profile / "plugins");
    auto rules = plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\nrequired = owner/example\n");
    h.policy.set_ceilings({{plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "MQ2Example", "owner/example"}});
    h.policy.set(rules);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(std::nullopt);
    CHECK_FALSE(h.plugins->consent());
    std::string problem;
    CHECK_FALSE(h.plugins->required_addons_ready(&problem));
    CHECK(problem.find("needs your approval") != std::string::npos);
}

TEST_CASE("native plugins: a required plugin initialization failure prevents readiness after consent") {
    Host h(false, nullptr, HAILSTONE_PROBE_THROW_PLUGIN);
    const fs::path profile = h.world.dir / "servers" / "required";
    fs::create_directories(profile / "plugins");
    h.plugins->set_server_dir(profile / "plugins");
    auto rules = plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\nrequired = owner/throw\n");
    h.policy.set_ceilings({{plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "HostProbeThrow", "owner/throw"}});
    h.policy.set(rules);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(true);
    CHECK_FALSE(h.plugins->loaded("HostProbeThrow"));
    std::string problem;
    CHECK_FALSE(h.plugins->required_addons_ready(&problem));
    CHECK(problem.find("InitializePlugin failed") != std::string::npos);
}

// A required plugin whose callback let an exception out is a requirement not met, worked out again at once.
TEST_CASE("native plugins: a required plugin that throws in the world is a warning, and play goes on") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    const fs::path profile = h.world.dir / "servers" / "required";
    fs::create_directories(profile / "plugins");
    h.plugins->set_server_dir(profile / "plugins");
    auto rules = plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\nrequired = owner/probe\n");
    h.policy.set_ceilings({{plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "HostProbe", "owner/probe"}});
    h.policy.set(rules);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(true);
    REQUIRE(h.plugins->loaded("HostProbe"));

    // The gate as ClientApp::addon_world_allowed drives it.
    app::AddonAdmission admission;
    auto frame = [&] {
        return admission.update(&rules, 1, true, [] { return std::string(); }, [&]() -> std::optional<std::string> {
            std::string problem;
            if (h.plugins->required_addons_ready(&problem)) return std::string();
            if (problem.empty()) return std::nullopt;
            return problem;
        });
    };
    CHECK(frame().step == app::AddonAdmission::Step::Start);
    REQUIRE(frame().step == app::AddonAdmission::Step::Play);
    REQUIRE(admission.admitted());
    CHECK(frame().warning.empty()); // readiness worked out, and kept

    h.run("/probethrow"); // the command's callback lets an exception out
    std::string problem;
    CHECK_FALSE(h.plugins->required_addons_ready(&problem)); // seen although nothing else changed
    CHECK(problem == "Required add-on owner/probe failed with an error in a command");
    auto r = frame();
    CHECK(r.step == app::AddonAdmission::Step::Play); // never a disconnect or a hold
    CHECK(r.warning == problem);
    CHECK(frame().warning.empty()); // said once
    CHECK(h.plugins->loaded("HostProbe"));
    CHECK(admission.admitted());
}

// Retry (the Server add-ons warning): the required plugin that threw is unloaded and loaded again once; the warning
// clears, and a later throw is warned about again.
TEST_CASE("native plugins: Retry reloads a required plugin that threw, once, and the warning clears") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    const fs::path profile = h.world.dir / "servers" / "required";
    fs::create_directories(profile / "plugins");
    h.plugins->set_server_dir(profile / "plugins");
    auto rules = plugin::parse_server_cfg("[plugins]\nplayer = on\n[addons]\nenforce = on\nrequired = owner/probe\n");
    h.policy.set_ceilings({{plugin::FileKind::Plugin, h.hash(), plugin::kCapAll, "HostProbe", "owner/probe"}});
    h.policy.set(rules);
    h.plugins->policy_changed({});
    REQUIRE(h.plugins->consent());
    h.plugins->answer_consent(true);
    REQUIRE(h.plugins->loaded("HostProbe"));
    CHECK(h.plugins->retry_required_addons() == 0); // running fine: left alone

    app::AddonAdmission admission;
    auto frame = [&] {
        return admission.update(&rules, 1, true, [] { return std::string(); }, [&]() -> std::optional<std::string> {
            std::string problem;
            if (h.plugins->required_addons_ready(&problem)) return std::string();
            if (problem.empty()) return std::nullopt;
            return problem;
        });
    };
    frame();
    REQUIRE(frame().step == app::AddonAdmission::Step::Play);
    REQUIRE(admission.admitted());
    CHECK(admission.failure().empty());
    const auto quiet = admission.failure_serial();

    h.run("/probethrow");
    CHECK_FALSE(frame().warning.empty());
    CHECK(admission.failure() == "Required add-on owner/probe failed with an error in a command");
    CHECK(admission.failure_retriable()); // the running add-ons said so: Retry may help
    CHECK(admission.failure_serial() != quiet);
    const auto failed = admission.failure_serial();
    frame();
    CHECK(admission.failure_serial() == failed); // the same failure keeps its serial

    CHECK(h.plugins->retry_required_addons() == 1);
    CHECK(h.plugins->loaded("HostProbe")); // loaded again (approved bytes: no new question)
    CHECK_FALSE(h.plugins->consent());
    std::string problem;
    CHECK(h.plugins->required_addons_ready(&problem));
    CHECK(frame().warning.empty());
    CHECK(admission.failure().empty());
    CHECK(admission.failure_serial() != failed);
    CHECK(h.plugins->retry_required_addons() == 0); // once: nothing failed now

    h.run("/probethrow"); // a new failure after the retry is warned about again
    CHECK(frame().warning == "Required add-on owner/probe failed with an error in a command");
    CHECK(admission.admitted());
}

// A failure the zone's rules give (an add-on missing for this zone's policy), not the running add-ons, is not one
// Retry can help with.
TEST_CASE("addon admission: a failure from the zone's rules is not retriable, and leaving clears it") {
    auto rules = plugin::parse_server_cfg("[addons]\nenforce = on\nrequired = owner/probe\n");
    app::AddonAdmission admission;
    std::string zone;
    auto frame = [&](std::uint32_t serial) {
        return admission.update(&rules, serial, true, [&] { return zone; },
                                [] { return std::optional<std::string>(std::string()); });
    };
    frame(1);
    frame(1);
    REQUIRE(admission.admitted());
    zone = "Required add-on owner/probe is not installed. Open Add-ons to install it.";
    CHECK(frame(2).warning == zone);
    CHECK(admission.failure() == zone);
    CHECK_FALSE(admission.failure_retriable());
    const auto serial = admission.failure_serial();
    admission.update(nullptr, 0, false, [] { return std::string(); },
                     [] { return std::optional<std::string>(std::string()); }); // character select
    CHECK(admission.failure().empty());
    CHECK(admission.failure_serial() != serial);
}

TEST_CASE("native plugins: a binary in the plugin's own folder under plugins/") {
    Host h(true);
    auto all = h.plugins->list();
    REQUIRE(all.size() == 1);
    CHECK(all[0].name == "MQ2Example");
    CHECK(all[0].file == h.file);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK(h.plugins->loaded("MQ2Example"));
    h.plugins->unload("MQ2Example");
}

#ifdef HAILSTONE_MOCK_WEB_HELPER
// ABI 3 (sdk/hailstone_plugin.h web_*) through the example plugin's /webexample, over the app's WebService and the
// stand-in helper: the plugin's own tab, a message both ways, the server's sites, 'web' required, closed at unload.
TEST_CASE("native plugins: web pages of the plugin's own (ABI 3), under 'web', closed when it unloads") {
    web::BrowserHost browser([] { return web::process_transport({HAILSTONE_MOCK_WEB_HELPER}); });
    app::WebService web({[&] { return &browser; }, [] { return nullptr; }, [] { return std::string(); },
                         [] { return std::vector<std::string>{"example.org"}; }, [] {}});
    {
        Host h(false, &web);
        h.approve(plugin::kCapAll);
        REQUIRE(h.plugins->load("MQ2Example"));
        h.run("/webexample https://evil.com/");
        CHECK(web.tabs("plugin:MQ2Example").empty());
        bool said = false;
        for (const auto& line : h.printed) said |= line.find("not on a site") != std::string::npos;
        CHECK(said);
        h.run("/webexample https://example.org/");
        const auto tabs = web.tabs("plugin:MQ2Example");
        REQUIRE(tabs.size() == 1);
        CHECK(h.printed_line("[MQ2Example] page " + std::to_string(tabs[0]) + " open"));
        h.run("/webexample post ping");
        // Up to 10 s of real time (a real process answers through real pipes), not a count of polls: on a loaded
        // machine 3000 polls without a pause passed before the helper was scheduled.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!h.printed_line("[MQ2Example] page: echo:ping") && std::chrono::steady_clock::now() < until) {
            browser.poll(0);
            h.hooks.pulse();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(h.printed_line("[MQ2Example] page: echo:ping"));
        CHECK(web.tabs("").empty()); // not the player's
        REQUIRE(h.plugins->unload("MQ2Example"));
        CHECK(web.tabs("plugin:MQ2Example").empty());
    }
    {
        Host h(false, &web);
        h.approve(plugin::kCapAll & ~plugin::kCapWeb);
        REQUIRE(h.plugins->load("MQ2Example"));
        h.run("/webexample https://example.org/");
        CHECK(web.tabs("plugin:MQ2Example").empty());
        CHECK(h.printed_line("[Plugin] MQ2Example: web_open needs the server's 'web' permission"));
    }
    browser.shutdown();
}
#endif

TEST_CASE("native plugins: ui_icon gives a stock UI icon's texture and cell, with the 'ui' capability only") {
    {
        Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
        h.approve(plugin::kCapCommands | plugin::kCapUi);
        REQUIRE(h.plugins->load("HostProbe"));
        h.run("/probeuiicon");
        CHECK(h.printed_line("[Probe] ui icon: spell 1 41 0.25 0.50 0.75 1.00, gem 1 42, item 1 43, missing 0, kind 0, "
                             "size 0, thread 0"));
    }
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands); // no 'ui': nothing
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probeuiicon");
    CHECK(h.printed_line("[Probe] ui icon: spell 0 0 0.00 0.00 0.00 0.00, gem 0 0, item 0 0, missing 0, kind 0, size 0, "
                         "thread 0"));
}

TEST_CASE("native plugins: ui_font gives EverQuest's fonts 0 to 10, with the 'ui' capability only") {
    {
        Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
        h.approve(plugin::kCapCommands | plugin::kCapUi);
        REQUIRE(h.plugins->load("HostProbe"));
        h.run("/probeuifont");
        CHECK(h.printed_line("[Probe] ui font: eq 4 set, eq 11 null, kind null, thread null"));
    }
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands); // no 'ui': nothing
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probeuifont");
    CHECK(h.printed_line("[Probe] ui font: eq 4 null, eq 11 null, kind null, thread null"));
}

TEST_CASE("native plugins: frame_section charges a plugin's parts to rows of its own, 32 names at most") {
    namespace fsec = core::frame_sections;
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands); // no capability needed
    REQUIRE(h.plugins->load("HostProbe"));
    (void)fsec::take();
    h.run("/probesection");
    CHECK(h.printed_line("[Probe] section: first 1, again 1, bad 0, thread 0, more 33"));
    std::map<std::string, float> rows;
    for (const auto& [name, ms] : fsec::take()) rows[name] += ms;
    CHECK(rows["Plugin HostProbe/alpha"] == doctest::Approx(2.0f)); // the same name in a frame adds up
    CHECK(rows.count("Plugin HostProbe/part30") == 1);              // "alpha" and part0..part30: 32 names
    CHECK(rows.count("Plugin HostProbe/part31") == 0);
    CHECK(rows["Plugin HostProbe/(more)"] == doctest::Approx(0.5f)); // part31 and part32
    CHECK(fsec::kind_of("Plugin HostProbe/alpha") == fsec::Kind::Plugin);
}

TEST_CASE("native plugins: request_ui_refresh asks the HUD to repaint by then, on the client's thread, with 'ui'") {
    using Clock = std::chrono::steady_clock;
    {
        Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
        h.approve(plugin::kCapCommands); // no 'ui': refused
        REQUIRE(h.plugins->load("HostProbe"));
        core::ui_revision::refresh_done(Clock::now() + std::chrono::hours(1)); // (none pending)
        h.run("/proberefresh 0");
        CHECK(h.printed_line("[Probe] refresh: 0, thread 0"));
        CHECK_FALSE(core::ui_revision::refresh_due(Clock::now()));
    }
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands | plugin::kCapUi);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/proberefresh 5000");
    CHECK(h.printed_line("[Probe] refresh: 1, thread 0")); // (another thread: nothing)
    CHECK_FALSE(core::ui_revision::refresh_due(Clock::now()));
    CHECK(core::ui_revision::refresh_due(Clock::now() + std::chrono::seconds(6)));
    h.run("/proberefresh 0"); // the earliest wins
    CHECK(core::ui_revision::refresh_due(Clock::now()));
    core::ui_revision::refresh_done(Clock::now()); // painted: met
    CHECK_FALSE(core::ui_revision::refresh_due(Clock::now() + std::chrono::seconds(6)));
    // A plugin re-arming from its draw callback: the paint meets the due request before the callbacks run
    // (ClientApp::run), so the next one is kept, on every paint, with nothing else asking.
    for (int paint = 0; paint < 3; ++paint) {
        h.run("/proberefresh 0");
        const auto at = Clock::now();
        REQUIRE(core::ui_revision::refresh_due(at));
        core::ui_revision::refresh_done(at); // (the paint, then its callbacks)
        h.run("/proberefresh 250");
        CHECK_FALSE(core::ui_revision::refresh_due(at));
        CHECK(core::ui_revision::refresh_due(Clock::now() + std::chrono::milliseconds(300)));
        core::ui_revision::refresh_done(Clock::now() + std::chrono::hours(1)); // (the next paint met it)
    }
}

// A plugin with OnUpdateImGui that has not asked for a timed repaint keeps every routine refresh painting (its callback
// may open a window from one call to the next); one that asks has opted in to the skipped refreshes.
TEST_CASE("native plugins: OnUpdateImGui draws every refresh until the plugin asks for timed repaints") {
    {
        Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
        h.approve(plugin::kCapCommands); // no 'ui': its OnUpdateImGui does not run
        REQUIRE(h.plugins->load("HostProbe"));
        CHECK_FALSE(h.plugins->draws_every_refresh());
    }
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands | plugin::kCapUi);
    REQUIRE(h.plugins->load("HostProbe"));
    CHECK(h.plugins->draws_every_refresh());
    h.run("/proberefresh 250");
    CHECK_FALSE(h.plugins->draws_every_refresh());
    core::ui_revision::refresh_done(std::chrono::steady_clock::now() + std::chrono::hours(1)); // (none left pending)
}

TEST_CASE("native plugins: write_chat_group writes bounded local chat without chat permission") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probechatgroup");
    CHECK(h.printed_line("[Probe] chat group: accepted 1, count 0, title 0, empty 0, row 0, thread 0"));
    auto event = h.world.conn->poll_chat();
    REQUIRE(event);
    CHECK(event->text == "Probe Status");
    const std::vector<std::string> expected{"First probe row.", "Second probe row."};
    CHECK(event->group == expected);
    CHECK_FALSE(h.world.conn->poll_chat());
    CHECK(h.packets.empty());
}

TEST_CASE("native plugins: host functions from another thread do nothing; the caller's capabilities are none there") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probethread");
    CHECK(h.printed_line("[Probe] thread: add_command 0, caps 0, imgui null"));
    // ability_state's 0 means "on reuse": off the client's thread it is -1 ("unknown"), the times untouched, and the
    // host's state is never asked.
    CHECK(h.printed_line("[Probe] thread: ability_state -1, -2 of -2 ms"));
    CHECK(h.checked.empty());
    CHECK_FALSE(h.printed_line("[Probe] written from the thread"));
    CHECK_FALSE(h.printed_line("from the thread"));
    CHECK_FALSE(h.hooks.has_command("/fromthread"));
    // The caller's state belongs to the client's thread: another sees no capabilities and changes nothing.
    plugin::CallerScope scope(plugin::kCapRead, "script");
    std::uint32_t caps = 1;
    std::string name;
    std::thread([&] {
        plugin::CallerScope other(plugin::kCapAll, "thread");
        caps = plugin::caller_caps();
        name = std::string(plugin::caller_name());
    }).join();
    CHECK(caps == 0);
    CHECK(name == "another thread");
    CHECK(plugin::caller_caps() == plugin::kCapRead);
    CHECK(plugin::caller_name() == "script");
}

TEST_CASE("native plugins: chat written from a plugin's own thread shows at the next pulse") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probechatthread");
    // The worker's other host call is refused; its chat lines wait for the client's thread.
    CHECK(h.printed_line("[Probe] chat thread: add_command 0"));
    CHECK_FALSE(h.hooks.has_command("/fromworker"));
    // write_chat goes to the chat as printed; write_chat_color, with a connection, into its chat as a game colour.
    auto colour_line = [&] {
        bool found = false;
        while (auto e = h.world.conn->poll_chat())
            if (e->text == "[Probe] chat from a worker 2") found = true;
        return found;
    };
    CHECK_FALSE(h.printed_line("[Probe] chat from a worker 1"));
    CHECK_FALSE(colour_line());
    h.hooks.pulse();
    CHECK(h.printed_line("[Probe] chat from a worker 1"));
    // Shown as the plugin's line, so the chat keeps its MacroQuest colour codes (GameConnection::chat strips them
    // from anyone else's).
    for (std::size_t i = 0; i < h.printed.size(); ++i)
        if (h.printed[i] == "[Probe] chat from a worker 1") CHECK(h.printed_by[i] == "HostProbe");
    CHECK(colour_line());
    // Shown once.
    const auto shown = h.printed.size();
    h.hooks.pulse();
    CHECK(h.printed.size() == shown);
    CHECK_FALSE(colour_line());
}

TEST_CASE("native plugins: lend_thread lets the plugin's own thread call the host while its callback waits") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    // Lent: the thread's calls work (a nested lend from it is refused); ended, another thread is refused again.
    h.run("/probelend");
    CHECK(h.printed_line(
        "[Probe] lend 1 2, thread: add_command 1, parse 4 'lent', lend 0; end 1, after: add_command 0"));
    CHECK(h.printed_line("[Probe] written from the lent thread"));
    CHECK(h.hooks.has_command("/fromlent"));
    CHECK_FALSE(h.hooks.has_command("/afterlend"));
    // Lent and never given back: it ends when the callback that lent it returns.
    h.run("/probelend keep");
    CHECK(h.printed_line("[Probe] lend keep 1"));
    h.run("/probelendafter");
    CHECK(h.printed_line("[Probe] after keep: add_command 0"));
    CHECK_FALSE(h.hooks.has_command("/afterkeep"));
    // A callback inside a host call the client's thread makes while the plugin lends (do_command running the plugin's
    // own command) is refused a lend, not told 2: that call holds the lock, so waiting there for a lent thread would
    // never end. The lending itself goes on after it.
    h.run("/probelend nested");
    CHECK(h.printed_line("[Probe] lend nested 1, inner 0, thread: add_command 1, end 1"));
    CHECK(h.hooks.has_command("/afternested"));
    // The client's thread is the client's again, and only it.
    CHECK(plugin::on_main_thread());
    CHECK_FALSE(plugin::on_lent_thread());
    bool other = true;
    std::thread([&] { other = plugin::on_main_thread(); }).join();
    CHECK_FALSE(other);
}

TEST_CASE("native plugins: UCS default requires an active extension and its caller's permission") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    const auto& c = *h.world.conn;
    const auto request = [&](int value, int expected) {
        h.printed.clear();
        h.run("/probeucs limit=" + std::to_string(value));
        CHECK(h.printed_line("[Probe] ucs limit " + std::to_string(expected)));
    };
    CHECK(c.server_ext().addon_ucs_per_minute(c) == 0);
    request(1000, 1);
    request(1001, 0);
    {
        plugin::CallerScope caller(plugin::kCapAll & ~plugin::kCapExtend, "script");
        request(10, 0);
    }
    CHECK(c.server_ext().addon_ucs_per_minute(c) == 1000);
    h.run("/probeucs active=0");
    CHECK(c.server_ext().addon_ucs_per_minute(c) == 0);
    h.run("/probeucs active=1");
    CHECK(c.server_ext().addon_ucs_per_minute(c) == 1000);
    request(0, 1);
    CHECK(c.server_ext().addon_ucs_per_minute(c) == 0);
    request(1, 1);
    CHECK(c.server_ext().addon_ucs_per_minute(c) == 1);
    SUBCASE("unload removes the request") {
        REQUIRE(h.plugins->unload("HostProbe"));
    }
    SUBCASE("the server takes extend away") {
        h.approve(plugin::kCapAll & ~plugin::kCapExtend);
        h.plugins->policy_changed({});
        REQUIRE(h.plugins->loaded("HostProbe"));
        request(50, 0);
    }
    CHECK(c.server_ext().addon_ucs_per_minute(c) == 0);
}

TEST_CASE("native plugins: UCS subscription routes only its topics, releases on callback, policy change and unload") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probeucs status");
    CHECK(h.printed_line("[Probe] ucs state idle"));
    h.run("/probeucs send");
    CHECK(h.printed_line("[Probe] ucs send 0 idle"));
    CHECK(h.sent.empty());
    h.run("/probeucs Bad");
    CHECK(h.printed_line("[Probe] ucs subscribe Bad 0"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());

    h.run("/probeucs test.v1");
    REQUIRE(h.hooks.has_ucs_hooks());
    h.run("/probeucs test.v1");
    h.printed.clear();
    h.hooks.ucs("Dana", "test.v2", "other");
    h.hooks.ucs("Dana", "test.v1", "one two");
    REQUIRE(h.printed.size() == 1);
    CHECK(h.printed.back() == "[Probe] ucs 1 Dana one two test.v1");
    CHECK(h.printed_by.back() == "HostProbe");
    h.hooks.ucs("Dana", "test.v1", "done");
    CHECK(h.printed_line("[Probe] ucs 1 Dana done test.v1"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());

    for (int i = 0; i <= 16; ++i) h.run("/probeucs key" + std::to_string(i));
    CHECK(h.printed_line("[Probe] ucs subscribe key15 1"));
    CHECK(h.printed_line("[Probe] ucs subscribe key16 0"));
    h.approve(plugin::kCapAll & ~plugin::kCapEvents & ~plugin::kCapChat);
    h.plugins->policy_changed({"*"});
    REQUIRE(h.plugins->loaded("HostProbe"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
    h.run("/probeucs blocked");
    CHECK(h.printed_line("[Probe] ucs subscribe blocked 0"));
    h.run("/probeucs send");
    CHECK(h.printed_line("[Probe] ucs send 0 denied"));

    h.approve(plugin::kCapAll);
    h.plugins->policy_changed({"*"});
    CHECK_FALSE(h.hooks.has_ucs_hooks());
    h.run("/probeucs allowed");
    REQUIRE(h.hooks.has_ucs_hooks());
    REQUIRE(h.plugins->unload("HostProbe"));
    CHECK_FALSE(h.hooks.has_ucs_hooks());
}

TEST_CASE("native plugins: UCS channel choice follows the plugin, including a switch inside its callback") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    auto select_channel = [&](const std::string& args, int result) {
        h.printed.clear();
        h.run("/probeucs " + args);
        CHECK(h.printed_line("[Probe] ucs channel " + std::to_string(result)));
    };
    select_channel("joined=Team7", 1);
    CHECK_FALSE(h.hooks.has_ucs_hooks());
    net::GameConnectionTestAccess::set_server_rules(
        *h.world.conn, plugin::parse_server_cfg("[commands]\nblock = /join\n"));
    h.run("/probeucs status");
    h.run("/probeucs send");
    CHECK(h.printed_line("[Probe] ucs state disabled"));
    CHECK(h.printed_line("[Probe] ucs send 0 disabled"));
    net::GameConnectionTestAccess::set_server_rules(*h.world.conn, std::nullopt);
    h.run("/probeucs cue");
    REQUIRE(h.hooks.has_ucs_hooks());
    select_channel("joined=", 0);
    select_channel("channel=1Team", 0);
    select_channel("channel=Team:invalid", 0);
    select_channel("channel=" + std::string(25, 'a'), 0);
    h.printed.clear();
    h.hooks.ucs("Dana", "cue", "wrong", "HSAddons");
    h.hooks.ucs("Dana", "cue", "switch", "team7");
    h.hooks.ucs("Dana", "cue", "stale", "Team7");
    h.hooks.ucs("Dana", "cue", "new", "OTHER");
    REQUIRE(h.printed.size() == 2);
    CHECK(h.printed[0] == "[Probe] ucs 1 Dana switch cue");
    CHECK(h.printed[1] == "[Probe] ucs 1 Dana new cue");

    h.approve(plugin::kCapAll & ~plugin::kCapEvents);
    h.plugins->policy_changed({"*"});
    select_channel("channel=", 0);
    CHECK_FALSE(h.hooks.has_ucs_hooks());
    h.approve(plugin::kCapAll);
    h.plugins->policy_changed({"*"});
    h.run("/probeucs cue");
    h.hooks.ucs("Dana", "cue", "retained", "Other");
    CHECK(h.printed_line("[Probe] ucs 1 Dana retained cue"));

    select_channel("channel=", 1);
    h.hooks.ucs("Dana", "cue", "old", "Other");
    h.hooks.ucs("Dana", "cue", "default", "hsaddons");
    CHECK_FALSE(h.printed_line("[Probe] ucs 1 Dana old cue"));
    CHECK(h.printed_line("[Probe] ucs 1 Dana default cue"));
}

TEST_CASE("native plugins: a connection opened with 'net' closes when the policy takes 'net' away") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    platform::TcpListener listener;
    std::string error;
    REQUIRE(listener.listen(platform::Endpoint::v4(127, 0, 0, 1, 0), error));
    h.run("/probetcp " + std::to_string(listener.local_endpoint()->port));
    REQUIRE(h.printed_line("[Probe] tcp open 1"));
    h.run("/probetcpsend 1");
    CHECK((h.printed_line("[Probe] tcp send 5 state 0") || h.printed_line("[Probe] tcp send 5 state 1")));
    // Everything but 'net': it stays loaded, and its connection is gone.
    h.approve(plugin::kCapAll & ~plugin::kCapNet);
    h.plugins->policy_changed({"*"});
    REQUIRE(h.plugins->loaded("HostProbe"));
    h.run("/probetcpsend 1");
    CHECK(h.printed_line("[Probe] tcp send -1 state -1"));
    h.run("/probetcp " + std::to_string(listener.local_endpoint()->port));
    CHECK(h.printed_line("[Probe] tcp open 0"));
}

namespace {

// Polls `ready` for up to 30 seconds; this only bounds a broken run.
template <typename F> bool ws_eventually(F&& ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < until) {
        if (ready()) return true;
        std::this_thread::yield();
    }
    return ready();
}

bool ws_unsupported() {
    std::string why;
    if (platform::websocket_available(&why)) return false;
    MESSAGE("no WebSocket support on this system, the connection is not checked: " << why);
    return true;
}

} // namespace

TEST_CASE("native plugins: ws_open needs 'net'; a connection carries binary data both ways") {
    {
        Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
        h.approve(plugin::kCapAll & ~plugin::kCapNet);
        REQUIRE(h.plugins->load("HostProbe"));
        h.run("/probews ws://127.0.0.1:1/");
        CHECK(h.printed_line("[Probe] ws open 0"));
        h.run("/probewssend 1");
        CHECK(h.printed_line("[Probe] ws send -1 state -1"));
    }
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probews http://127.0.0.1:1/");
    CHECK(h.printed_line("[Probe] ws open 0")); // not a ws:// address
    if (ws_unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    h.run("/probews " + server.url());
    REQUIRE(h.printed_line("[Probe] ws open 1"));
    REQUIRE(ws_eventually([&] {
        server.pump();
        h.run("/probewsstate 1");
        return h.printed_line("[Probe] ws state 1");
    }));
    h.run("/probewsnull 1"); // a null pointer sends nothing
    CHECK(h.printed_line("[Probe] ws null send 0"));
    h.run("/probewssend 1");
    CHECK(h.printed_line("[Probe] ws send 5 state 1"));
    server.send_binary("world");
    REQUIRE(ws_eventually([&] {
        server.pump();
        h.run("/probewsrecv 1");
        return h.printed_line("[Probe] ws recv 5 'world'");
    }));
    REQUIRE(ws_eventually([&] {
        server.pump();
        return server.binary.size() >= 5;
    }));
    // Exactly one message: the null send added none.
    CHECK(std::string(reinterpret_cast<const char*>(server.binary.data()), server.binary.size()) == "hello");
    CHECK(server.binary_messages == 1);
    CHECK_FALSE(server.header("origin"));
    // The peer's close: state -1, and ws_error says its code.
    server.send_close(1000, "");
    REQUIRE(ws_eventually([&] {
        server.pump();
        h.run("/probewsrecv 1");
        return h.printed_line("[Probe] ws recv -1 ''");
    }));
    h.run("/probewserror 1");
    CHECK(h.printed_line("[Probe] ws error 44 'the server closed the connection (code 1000)'"));
}

TEST_CASE("native plugins: at most HAILSTONE_WS_MAX connections at once; closing one makes room") {
    if (ws_unsupported()) return;
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    // Accepted by the system but never answered: they stay connecting.
    platform::TcpListener listener;
    std::string error;
    REQUIRE(listener.listen(platform::Endpoint::v4(127, 0, 0, 1, 0), error));
    const std::string url = "ws://127.0.0.1:" + std::to_string(listener.local_endpoint()->port) + "/";
    for (int i = 1; i <= HAILSTONE_WS_MAX; ++i) {
        h.run("/probews " + url);
        CHECK(h.printed_line("[Probe] ws open " + std::to_string(i)));
    }
    h.printed.clear();
    h.run("/probews " + url);
    CHECK(h.printed_line("[Probe] ws open 0"));
    h.run("/probewsclose 2"); // closing while connecting
    CHECK(h.printed_line("[Probe] ws closed, state -1"));
    h.run("/probews " + url);
    CHECK(h.printed_line("[Probe] ws open " + std::to_string(HAILSTONE_WS_MAX + 1)));
}

TEST_CASE("native plugins: unloading a plugin and taking 'net' away close its WebSocket connections") {
    if (ws_unsupported()) return;
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    h.run("/probews " + server.url());
    REQUIRE(h.printed_line("[Probe] ws open 1"));
    // Open on the client's side, not only answered on the server's: a close before the client has read the 101 ends
    // the connect, and nobody is owed a close frame.
    REQUIRE(ws_eventually([&] {
        server.pump();
        h.run("/probewsstate 1");
        return h.printed_line("[Probe] ws state 1");
    }));
    // Everything but 'net': it stays loaded, and its connection is closed (cleanly: the server sees 1000).
    h.approve(plugin::kCapAll & ~plugin::kCapNet);
    h.plugins->policy_changed({"*"});
    REQUIRE(h.plugins->loaded("HostProbe"));
    h.run("/probewssend 1");
    CHECK(h.printed_line("[Probe] ws send -1 state -1"));
    REQUIRE(ws_eventually([&] {
        server.pump();
        return server.close_code != -1;
    }));
    CHECK(server.close_code == 1000);

    // Unloaded with a connection open.
    h.approve(plugin::kCapAll);
    h.plugins->policy_changed({"*"});
    REQUIRE(h.plugins->loaded("HostProbe"));
    ws_test::Server second;
    REQUIRE(second.listen(error));
    h.printed.clear();
    h.run("/probews " + second.url());
    REQUIRE(h.printed_line("[Probe] ws open 2"));
    REQUIRE(ws_eventually([&] {
        second.pump();
        h.run("/probewsstate 2");
        return h.printed_line("[Probe] ws state 1"); // printed was cleared above: this is handle 2's
    }));
    REQUIRE(h.plugins->unload("HostProbe"));
    REQUIRE(ws_eventually([&] {
        second.pump();
        return second.close_code != -1;
    }));
    CHECK(second.close_code == 1000);
    CHECK(platform::websocket_wait_stopped(std::chrono::seconds(5)));
}

TEST_CASE("native plugins: has_plugin knows a plugin on disk or loaded, in any case") {
    Host h;
    h.approve(plugin::kCapAll);
    CHECK(h.plugins->has_plugin("mq2example"));
    CHECK_FALSE(h.plugins->has_plugin("nosuch"));
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK(h.plugins->has_plugin("MQ2EXAMPLE"));
}

TEST_CASE("native plugins: a line a script or plugin wrote is not incoming chat") {
    Host h;
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("MQ2Example"));
    plugin::ChatLine spam{"buy spam now", 0, 0};
    spam.from_code = true;
    spam.origin_caps = plugin::kCapRead;
    CHECK(h.hooks.chat(spam) == plugin::Flow::Continue); // neither OnFilterChat's drop
    CHECK(h.p("${Example.Chats}") == "0");               // nor OnIncomingChat
    CHECK(h.p("${Example.ScriptChats}") == "1");         // but OnIncomingPluginScriptChat (MQ's OnWriteChatColor)
    plugin::ChatLine server{"buy spam now", 0, 0};
    CHECK(h.hooks.chat(server) == plugin::Flow::Drop);
    CHECK(h.p("${Example.Chats}") == "1");
    CHECK(h.p("${Example.ScriptChats}") == "1"); // game chat is not a plugin's or script's line
}

TEST_CASE("native plugins: an exception out of a plugin is caught; out of InitializePlugin it leaves nothing behind") {
    {
        Host h(false, nullptr, HAILSTONE_PROBE_THROW_PLUGIN);
        h.approve(plugin::kCapAll);
        std::string why;
        CHECK_FALSE(h.plugins->load("HostProbeThrow", &why));
        CHECK(why == "HostProbeThrow did not load: its InitializePlugin failed with an error");
        CHECK_FALSE(h.plugins->loaded("HostProbeThrow"));
        CHECK_FALSE(h.hooks.has_command("/probethread"));
        CHECK_FALSE(h.hooks.has_command("/probethrow"));
        CHECK_FALSE(h.reg.has_tlo("Probe"));
        CHECK(h.p("${Probe}") == "NULL");
    }
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probethrow");
    CHECK(h.printed_line("[Plugin] HostProbe: a command failed with an error (see the log)"));
    CHECK(h.p("${Probe}") == "probe");
    CHECK(h.p("${Probe.Throw}") == "NULL");
    h.plugins->imgui(); // OnUpdateImGui throws
    h.run("/probethrow");
    CHECK(h.plugins->loaded("HostProbe"));
    REQUIRE(h.plugins->unload("HostProbe"));
    CHECK_FALSE(h.reg.has_tlo("Probe"));
}

// #530: the client's line about a failure or a refusal is chat, which called the same callback again without end.
TEST_CASE("native plugins: a chat callback that throws or is refused is not called with the line that says so") {
    const auto said = [](const Host& h, std::string_view part) {
        return std::count_if(h.printed.begin(), h.printed.end(),
                             [&](const std::string& t) { return t.find(part) != std::string::npos; });
    };
    SUBCASE("throws") {
        Host h(false, nullptr, HAILSTONE_PROBE_CHAT_PLUGIN);
        h.approve(plugin::kCapAll);
        REQUIRE(h.plugins->load("HostProbeChat"));
        h.print_is_chat = true;
        plugin::ChatLine line{"Bob says, 'hi'", 0, 0};
        CHECK(h.hooks.chat(line) == plugin::Flow::Continue);
        CHECK(h.p("${ProbeChats}") == "1");
        CHECK(said(h, "failed with an error") == 1);
        // Another line reaches it as before; its failure is not said twice.
        CHECK(h.hooks.chat(line) == plugin::Flow::Continue);
        CHECK(h.p("${ProbeChats}") == "2");
        CHECK(said(h, "failed with an error") == 1);
        CHECK(h.plugins->unload("HostProbeChat"));
    }
    SUBCASE("is refused a command, then throws") {
        Host h(false, nullptr, HAILSTONE_PROBE_CHAT_PLUGIN);
        h.approve(plugin::kCapAll & ~plugin::kCapCommands);
        REQUIRE(h.plugins->load("HostProbeChat"));
        h.printed.clear();
        h.print_is_chat = true;
        plugin::ChatLine line{"Bob says, 'hi'", 0, 0};
        CHECK(h.hooks.chat(line) == plugin::Flow::Continue);
        CHECK(h.p("${ProbeChats}") == "1");
        CHECK(said(h, "AddCommand needs the server's") == 1);
        CHECK(said(h, "failed with an error") == 1);
    }
}

namespace {
// A browser with one tab of the probe's: only its state.
struct OneTab : plugin::WebAccess {
    bool available() override { return true; }
    std::uint32_t open(const std::string&, std::uint32_t, const std::string&, int, int, std::string*) override { return 0; }
    bool navigate(const std::string&, std::uint32_t, std::uint32_t, const std::string&, std::string*) override { return false; }
    bool nav(const std::string&, std::uint32_t, std::uint32_t, const std::string&) override { return false; }
    void close(const std::string&, std::uint32_t) override {}
    bool eval(const std::string&, std::uint32_t, std::uint32_t, const std::string&) override { return false; }
    bool post(const std::string&, std::uint32_t, std::uint32_t, const std::string&) override { return false; }
    bool text(const std::string&, std::uint32_t, std::uint32_t, const std::string&) override { return false; }
    std::deque<std::string> messages; // tab 1's
    std::optional<std::string> take_message(const std::string& owner, std::uint32_t tab) override {
        if (owner != "plugin:HostProbe" || tab != 1 || messages.empty()) return std::nullopt;
        std::string m = messages.front();
        messages.pop_front();
        return m;
    }
    std::optional<std::size_t> next_message_size(const std::string& owner, std::uint32_t tab) override {
        if (owner != "plugin:HostProbe" || tab != 1 || messages.empty()) return std::nullopt;
        return messages.front().size();
    }
    std::optional<plugin::WebState> state(const std::string& owner, std::uint32_t tab) override {
        if (owner != "plugin:HostProbe" || tab != 1) return std::nullopt;
        plugin::WebState s;
        s.url = "https://example.org/";
        s.title = "Example";
        return s;
    }
    std::vector<std::uint32_t> tabs(const std::string&) override { return {}; }
    bool view(const std::string&, std::uint32_t, std::uint32_t, float, float) override { return false; }
    void close_owner(const std::string&) override {}
};
} // namespace

TEST_CASE("native plugins: web_state fills what a shorter HailstoneWebState holds, as the other structs") {
    OneTab web;
    Host h(false, &web, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probestate " + std::to_string(sizeof(HailstoneWebState)));
    CHECK(h.printed_line("[Probe] state 1, size " + std::to_string(sizeof(HailstoneWebState)) +
                         ", url https://example.org/, title Example"));
    // A plugin whose struct ended before the title: the url, the title left alone, its size kept.
    const std::size_t shorter = offsetof(HailstoneWebState, title);
    h.run("/probestate " + std::to_string(shorter));
    CHECK(h.printed_line("[Probe] state 1, size " + std::to_string(shorter) + ", url https://example.org/, title untouched"));
    h.run("/probestate 2"); // not even its size
    CHECK(h.printed_line("[Probe] state 0, size 2, url -, title untouched"));
}

// web_message's length with no buffer leaves the message queued, so a plugin can make room for one too long for
// its buffer; given a buffer the message is taken, cut or not (a loop with a fixed buffer still drains the queue).
TEST_CASE("native plugins: web_message with no buffer gives the length and keeps the message") {
    OneTab web;
    web.messages = {"a long message of thirty-two byte", "next"};
    Host h(false, &web, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probemessage 0");
    CHECK(h.printed_line("[Probe] message 33, -"));
    CHECK(web.messages.size() == 2);
    h.run("/probemessage 64");
    CHECK(h.printed_line("[Probe] message 33, a long message of thirty-two byte"));
    h.run("/probemessage 5");
    CHECK(h.printed_line("[Probe] message 4, next"));
    h.run("/probemessage 0");
    CHECK(h.printed_line("[Probe] message -1, -"));
}
TEST_CASE("native plugins: get_buff_data_bulk and get_pet_buff_data_bulk, laid out as the SDK says") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    using A = net::GameConnectionTestAccess;
    auto& sp = A::spells(*h.world.conn);
    REQUIRE(sp.buffs.size() == 63);
    // The world's Holy Armor (slot 0) and Selo's (slot 3); a disease counter and a song. The duration is the ticks
    // left: the disease counter's 7 came two ticks (12 s) ago, so 5 are left.
    const std::int64_t now = net::GameConnection::now_ms();
    sp.buffs[5].spell = 3004;
    sp.buffs[5].caster_id = 10;
    sp.buffs[5].tics = 7;
    sp.buffs[5].received_ms = now - 2 * game::kBuffTickMs;
    sp.buffs[5].num_hits = 2;
    sp.buffs[42].spell = 3373;
    sp.buffs[42].tics = 3;
    sp.buffs[42].received_ms = now;
    sp.buffs[62].spell = 99999; // the discipline slot; a spell not in the table (type 0, no counter)
    sp.buffs[62].tics = 9;
    sp.buffs[62].received_ms = now;
    h.run("/probebuffs");
    CHECK(h.printed_line("[Probe] buff slot 0: spell 11, caster 0, tics 10, hits 0, spell type 1, counter type -1, "
                         "counters 0, slot type 0"));
    CHECK(h.printed_line("[Probe] buff slot 3: spell 717, caster 0, tics 2, hits 0, spell type 1, counter type -1, "
                         "counters 0, slot type 0"));
    // disease, starts at 4
    CHECK(h.printed_line("[Probe] buff slot 5: spell 3004, caster 10, tics 5, hits 2, spell type 0, counter type 0, "
                         "counters 4, slot type 0"));
    // a song
    CHECK(h.printed_line("[Probe] buff slot 42: spell 3373, caster 0, tics 3, hits 0, spell type 0, counter type -1, "
                         "counters 0, slot type 1"));
    // the disc slot, with room for it
    CHECK(h.printed_line("[Probe] buff slot 62: spell 99999, caster 0, tics 9, hits 0, spell type 0, counter type -1, "
                         "counters 0, slot type 2"));
    CHECK(h.printed_line("[Probe] buffs 1827 bytes, 58 empty")); // slots 0-62 of 29 bytes
    // The counters left, once the client knows them: the counter effect's slot data (Test Plague's disease counter is
    // its second slot). Before that (the profile, a zone-in list), the counters the spell starts with, 4 above.
    sp.buffs[5].slot_data[1] = 2;
    h.printed.clear();
    h.run("/probebuffs");
    CHECK(h.printed_line("[Probe] buff slot 5: spell 3004, caster 10, tics 5, hits 2, spell type 0, counter type 0, "
                         "counters 4, slot type 0"));
    sp.buffs[5].counters_known = true;
    h.printed.clear();
    h.run("/probebuffs");
    CHECK(h.printed_line("[Probe] buff slot 5: spell 3004, caster 10, tics 5, hits 2, spell type 0, counter type 0, "
                         "counters 2, slot type 0"));
    sp.buffs[5].slot_data[1] = 0; // every counter cured, the buff still on
    h.printed.clear();
    h.run("/probebuffs");
    CHECK(h.printed_line("[Probe] buff slot 5: spell 3004, caster 10, tics 5, hits 2, spell type 0, counter type 0, "
                         "counters 0, slot type 0"));
    sp.buffs[5].counters_known = false;
    // Nothing counts down while the buff timers are on hold (SPA 436): the count as the server sent it.
    sp.buff_timers_on_hold = true;
    h.printed.clear();
    h.run("/probebuffs");
    CHECK(h.printed_line("[Probe] buff slot 5: spell 3004, caster 10, tics 7, hits 2, spell type 0, counter type 0, "
                         "counters 4, slot type 0"));
    sp.buff_timers_on_hold = false;
    // A permanent buff is the server's negative count as sent, not a long count: -1 (formula 50), -4 (an aura's).
    sp.buffs[42].tics = -4;
    sp.buffs[62].tics = -1;
    h.printed.clear();
    h.run("/probebuffs");
    CHECK(h.printed_line("[Probe] buff slot 42: spell 3373, caster 0, tics -4, hits 0, spell type 0, counter type -1, "
                         "counters 0, slot type 1"));
    CHECK(h.printed_line("[Probe] buff slot 62: spell 99999, caster 0, tics -1, hits 0, spell type 0, "
                         "counter type -1, counters 0, slot type 2"));
    sp.buffs[42].tics = 3;
    sp.buffs[62].tics = 9;
    // All the slots or nothing: a buffer smaller than 62 records gets none.
    h.printed.clear();
    h.run("/probebuffs 1797");
    CHECK(h.printed_line("[Probe] buffs 0 bytes, 0 empty"));
    // 62 records as before: the disc slot only goes out with room for a 63rd.
    h.run("/probebuffs 1798");
    CHECK(h.printed_line("[Probe] buffs 1798 bytes, 58 empty"));
    h.run("/probebuffs 1826");
    CHECK_FALSE(h.printed_line("[Probe] buff slot 62: spell 99999, caster 0, tics 9, hits 0, spell type 0, "
                               "counter type -1, counters 0, slot type 2"));
    CHECK_FALSE(h.printed_line("[Probe] buffs 1827 bytes, 58 empty"));

    // No pet buffs: nothing. Then the pet window's, in the server's order (the slots are not sent).
    h.run("/probepetbuffs");
    CHECK(h.printed_line("[Probe] pet buffs 0 bytes"));
    auto pet_buff = [now](std::uint32_t spell, std::int32_t tics, std::int64_t ticks_ago = 0) {
        game::BuffSlot b;
        b.spell = spell;
        b.tics = tics;
        b.received_ms = now - ticks_ago * game::kBuffTickMs;
        return b;
    };
    // The first came a tick ago: 6 sent, 5 left.
    A::pet_buffs(*h.world.conn) = {{2, pet_buff(3002, 6, 1)}, {0, pet_buff(11, 1)}, {7, pet_buff(99999, 4)}};
    h.run("/probepetbuffs");
    CHECK(h.printed_line("[Probe] pet buff: spell 3002, tics 5, spell type 0"));
    CHECK(h.printed_line("[Probe] pet buff: spell 11, tics 1, spell type 1"));
    CHECK(h.printed_line("[Probe] pet buff: spell 99999, tics 4, spell type 0")); // a spell not known: type 0
    CHECK(h.printed_line("[Probe] pet buffs 36 bytes")); // 3 records of 12 bytes
    // Only whole records go into a buffer too small for all.
    h.printed.clear();
    h.run("/probepetbuffs 35");
    CHECK(h.printed_line("[Probe] pet buff: spell 3002, tics 5, spell type 0"));
    CHECK(h.printed_line("[Probe] pet buff: spell 11, tics 1, spell type 1"));
    CHECK_FALSE(h.printed_line("[Probe] pet buff: spell 99999, tics 4, spell type 0"));
    CHECK(h.printed_line("[Probe] pet buffs 24 bytes"));
}
TEST_CASE("native plugins: get_buff_name_data_bulk, laid out as docs/plugins.md says") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    using A = net::GameConnectionTestAccess;
    auto& sp = A::spells(*h.world.conn);
    // The world's Holy Armor (slot 0) and Selo's (slot 3), with no caster's name; a disease counter and a song, as
    // get_buff_data_bulk's test, with the caster's name in place of its id.
    const std::int64_t now = net::GameConnection::now_ms();
    sp.buffs[5].spell = 3004;
    sp.buffs[5].caster_id = 12;
    sp.buffs[5].caster_name = "Groupie";
    sp.buffs[5].tics = 7;
    sp.buffs[5].received_ms = now - 2 * game::kBuffTickMs;
    sp.buffs[5].num_hits = 2;
    sp.buffs[42].spell = 3373;
    sp.buffs[42].tics = -4; // an aura's: permanent, as sent
    sp.buffs[42].received_ms = now;
    sp.buffs[62].spell = 99999; // the discipline slot; a spell not in the table (type 0, no counter)
    sp.buffs[62].caster_name = "Tester";
    sp.buffs[62].tics = 9;
    sp.buffs[62].received_ms = now;
    sp.buffs[20].caster_name = "Nobody"; // an empty slot: all zeros, its name not sent
    h.run("/probebuffnames");
    CHECK(h.printed_line("[Probe] buff name slot 0: spell 11, caster -, tics 10, hits 0, spell type 1, "
                         "counter type -1, counters 0, slot type 0"));
    CHECK(h.printed_line("[Probe] buff name slot 3: spell 717, caster -, tics 2, hits 0, spell type 1, "
                         "counter type -1, counters 0, slot type 0"));
    CHECK(h.printed_line("[Probe] buff name slot 5: spell 3004, caster Groupie, tics 5, hits 2, spell type 0, "
                         "counter type 0, counters 4, slot type 0"));
    CHECK(h.printed_line("[Probe] buff name slot 42: spell 3373, caster -, tics -4, hits 0, spell type 0, "
                         "counter type -1, counters 0, slot type 1"));
    CHECK(h.printed_line("[Probe] buff name slot 62: spell 99999, caster Tester, tics 9, hits 0, spell type 0, "
                         "counter type -1, counters 0, slot type 2"));
    // slots 0-62 of 29 bytes, and the names "Groupie" and "Tester"
    CHECK(h.printed_line("[Probe] buff names 1840 bytes, 58 empty, 0 bytes left"));
    // The counters left once known, as get_buff_data_bulk's.
    sp.buffs[5].slot_data[1] = 3;
    sp.buffs[5].counters_known = true;
    h.printed.clear();
    h.run("/probebuffnames");
    CHECK(h.printed_line("[Probe] buff name slot 5: spell 3004, caster Groupie, tics 5, hits 2, spell type 0, "
                         "counter type 0, counters 3, slot type 0"));
    sp.buffs[5].counters_known = false;
    // get_buff_data_bulk is unchanged: the caster's id, 29 bytes a slot.
    h.run("/probebuffs");
    CHECK(h.printed_line("[Probe] buff slot 5: spell 3004, caster 12, tics 5, hits 2, spell type 0, counter type 0, "
                         "counters 4, slot type 0"));
    CHECK(h.printed_line("[Probe] buffs 1827 bytes, 58 empty"));
    // All the buff and song slots, names included, or nothing: 62 records of 29 bytes and "Groupie" is 1805.
    h.printed.clear();
    h.run("/probebuffnames 1804");
    CHECK(h.printed_line("[Probe] buff names 0 bytes, 0 empty, 0 bytes left"));
    h.run("/probebuffnames 1805");
    CHECK(h.printed_line("[Probe] buff names 1805 bytes, 58 empty, 0 bytes left"));
    // The disc slot only goes out with room for its record and its name.
    h.printed.clear();
    h.run("/probebuffnames 1839");
    CHECK_FALSE(h.printed_line("[Probe] buff name slot 62: spell 99999, caster Tester, tics 9, hits 0, "
                               "spell type 0, counter type -1, counters 0, slot type 2"));
    CHECK(h.printed_line("[Probe] buff names 1805 bytes, 58 empty, 0 bytes left"));
}
TEST_CASE("native plugins: get_spawns_data_bulk, laid out as docs/plugins.md says") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    // The test world's five spawns (mq_test_world.h), in no set order; the player (1, level 50) at the origin. The
    // con colours are RoF2's table for a level 50: itself white (10), the level 48 blue (4), the low ones grey (6).
    h.run("/probespawns");
    CHECK(h.printed_line("[Probe] spawn 1: level 50, class 2, race 1, hp 100%, con 10, name Tester"));
    CHECK(h.printed_line("[Probe] spawn 10: level 2, class 1, race 1, hp 80%, con 6, name a_rat01"));
    CHECK(h.printed_line("[Probe] spawn 11: level 8, class 1, race 1, hp 80%, con 6, name Fippy_Darkpaw000"));
    CHECK(h.printed_line("[Probe] spawn 12: level 48, class 2, race 1, hp 100%, con 4, name Groupie"));
    CHECK(h.printed_line("[Probe] spawn 13: level 3, class 1, race 1, hp 80%, con 6, name a_rat02"));
    // Every record's strings framed right: nothing left over.
    CHECK(h.printed_line("[Probe] spawns 5, player 0.00 0.00 0.00, 0 bytes left"));
    // Dead: a corpse (13, the test world's), whatever its stand state; standing only for the living.
    CHECK(h.printed_line("[Probe] spawn 1 posture: dead 0, feigning 0, standing 1"));
    CHECK(h.printed_line("[Probe] spawn 13 posture: dead 1, feigning 0, standing 0"));
    // An NPC that died: the corpse at EQEmu's death appearance (115, the feigning value) is dead, not feigning; a
    // living spawn at 115 is feigning; 120 (MQ's STANDSTATE_DEAD) is dead.
    auto& spawns = net::GameConnectionTestAccess::world(*h.world.conn).spawns;
    spawns[10].is_corpse = true;
    spawns[10].stand_state = 115;
    spawns[11].stand_state = 115;
    spawns[12].stand_state = 120;
    h.printed.clear();
    h.run("/probespawns");
    CHECK(h.printed_line("[Probe] spawn 10 posture: dead 1, feigning 0, standing 0"));
    CHECK(h.printed_line("[Probe] spawn 11 posture: dead 0, feigning 1, standing 0"));
    CHECK(h.printed_line("[Probe] spawn 12 posture: dead 1, feigning 0, standing 0"));
    // Below 4096 bytes nothing; at 4112 (the header and the 4096 kept free) one record, then it stops.
    h.printed.clear();
    h.run("/probespawns 4095");
    CHECK(h.printed_line("[Probe] spawns 0 bytes"));
    h.run("/probespawns 4112");
    CHECK(h.printed_line("[Probe] spawns 1, player 0.00 0.00 0.00, 0 bytes left"));
    CHECK(h.printed_line("[Probe] spawns past the end 0"));
}
TEST_CASE("native plugins: get_spawns_data_bulk stops before a record that would not fit") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    // Names and suffixes come from the server uncapped: give every spawn 20,000-byte ones, so one record is more
    // than 80,000 bytes, far past the 4096 kept free.
    for (auto& [id, s] : net::GameConnectionTestAccess::world(*h.world.conn).spawns) {
        s.name = std::string(20000, 'n');
        s.suffix = std::string(20000, 's');
    }
    // Room for the header and the 4096 only: no record, and nothing written past the end.
    h.run("/probespawns 8192");
    CHECK(h.printed_line("[Probe] spawns 0, player 0.00 0.00 0.00, 0 bytes left"));
    CHECK(h.printed_line("[Probe] spawns past the end 0"));
    // Room for one record but not two: one, whole.
    h.printed.clear();
    h.run("/probespawns 150000");
    CHECK(h.printed_line("[Probe] spawns 1, player 0.00 0.00 0.00, 0 bytes left"));
    CHECK(h.printed_line("[Probe] spawns past the end 0"));
    // The whole buffer: all five.
    h.printed.clear();
    h.run("/probespawns");
    CHECK(h.printed_line("[Probe] spawns 5, player 0.00 0.00 0.00, 0 bytes left"));
}
TEST_CASE("native plugins: get_xtarget_data_bulk, laid out as docs/plugins.md says") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    using A = net::GameConnectionTestAccess;
    // No list yet: nothing.
    h.run("/probextargets");
    CHECK(h.printed_line("[Probe] xtargets 0 bytes"));
    auto& xs = A::xtargets(*h.world.conn).slots;
    xs.resize(5);
    xs[0] = {HS_BULK_XTARGET_AUTO_HATER, 2, 10, "a_rat01"};          // an auto hater, a_rat01 at 80%
    xs[1] = {HS_BULK_XTARGET_AUTO_HATER, 2, 11, "Fippy_Darkpaw000"}; // Fippy, set to 55% below
    xs[2] = {HS_BULK_XTARGET_AUTO_HATER, 2, 13, "a_rat02"};          // the test world's corpse: no HP
    xs[3] = {HS_BULK_XTARGET_SPECIFIC_NPC, 1, 0, "Somebody"};        // a named slot without a spawn in the zone
    // slot 4 empty
    auto& aggro = A::aggro(*h.world.conn).pct;
    aggro[net::kAggroXTarget1] = 100;
    aggro[net::kAggroXTarget1 + 1] = 42;
    aggro[net::kAggroPlayer] = 77;         // the player's own entry, not an extended target's
    aggro[net::kAggroXTarget1 + 2] = 60;   // the corpse still shows its percent, as the window does
    aggro[net::kAggroXTarget1 + 4] = 33;   // left from a mob the slot held before: not sent for an empty slot
    A::world(*h.world.conn).spawns.at(11).hp_percent = 55;
    h.run("/probextargets");
    CHECK(h.printed_line("[Probe] xtarget 0: type 1, spawn 10, aggro 100%, hp 80%"));
    CHECK(h.printed_line("[Probe] xtarget 1: type 1, spawn 11, aggro 42%, hp 55%"));
    CHECK(h.printed_line("[Probe] xtarget 2: type 1, spawn 13, aggro 60%, hp 0%"));
    CHECK(h.printed_line("[Probe] xtarget 3: type 3, spawn 0, aggro 0%, hp 0%"));
    CHECK(h.printed_line("[Probe] xtarget 4: type 1, spawn 0, aggro 0%, hp 0%"));
    CHECK(h.printed_line("[Probe] xtargets 80 bytes")); // 5 records of 16 bytes
    // Only whole records go into a buffer too small for all.
    h.printed.clear();
    h.run("/probextargets 47");
    CHECK(h.printed_line("[Probe] xtarget 1: type 1, spawn 11, aggro 42%, hp 55%"));
    CHECK_FALSE(h.printed_line("[Probe] xtarget 2: type 1, spawn 13, aggro 60%, hp 0%"));
    CHECK(h.printed_line("[Probe] xtargets 32 bytes"));
}
TEST_CASE("native plugins: get_target_buff_data_bulk, laid out as docs/plugins.md says") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    using A = net::GameConnectionTestAccess;
    auto& sp = A::spells(*h.world.conn);
    auto& w = A::world(*h.world.conn);
    REQUIRE(w.target_id == 10); // the test world targets a_rat01
    // No OP_TargetBuffs yet: the header alone, count 0 and total 0.
    h.run("/probetargetbuffs");
    CHECK(h.printed_line("[Probe] target buffs count 0, total 0, 8 bytes, 0 records, 0 empty, 0 bytes left"));
    const std::int64_t now = net::GameConnection::now_ms();
    auto target_buff = [now](std::uint32_t spell, std::int32_t tics, std::string caster, std::int64_t ticks_ago = 0) {
        game::BuffSlot b;
        b.spell = spell;
        b.tics = tics;
        b.received_ms = now - ticks_ago * game::kBuffTickMs;
        b.caster_name = std::move(caster);
        return b;
    };
    sp.target_buffs_entity = 10;
    // An entry with no spell (index 2), with a caster's name, is left out and not counted. The duration is the ticks
    // left: the first came three ticks ago, 8 sent, 5 left.
    sp.target_buffs = {{3, target_buff(3002, 8, "Tester", 3)}, {0, target_buff(11, 1, "Groupie")},
                       {5, target_buff(0, 6, "Nobody")}, {7, target_buff(99999, 4, "")}};
    // In the order the client keeps them (the slots are not sent); a spell not known has type 0, no caster no name.
    h.run("/probetargetbuffs");
    CHECK(h.printed_line("[Probe] target buff slot 3: spell 3002, tics 5, spell type 0, caster Tester"));
    CHECK(h.printed_line("[Probe] target buff slot 0: spell 11, tics 1, spell type 1, caster Groupie"));
    CHECK(h.printed_line("[Probe] target buff slot 7: spell 99999, tics 4, spell type 0, caster -"));
    // 8 for the header, then 20+6, 20+7, 20+0: the entry with no spell is not sent
    CHECK(h.printed_line("[Probe] target buffs count 3, total 3, 81 bytes, 3 records, 0 empty, 0 bytes left"));
    // Only whole records, names included, go into a buffer too small for all, and nothing past its end; the header's
    // count says how many follow and its total how many the client holds, so the plugin sees it was cut short. The third record (20 bytes) would
    // fit where the second (27) does not, but nothing follows the first cut: the records stay in order.
    h.printed.clear();
    h.run("/probetargetbuffs 60");
    CHECK(h.printed_line("[Probe] target buff slot 3: spell 3002, tics 5, spell type 0, caster Tester"));
    CHECK_FALSE(h.printed_line("[Probe] target buff slot 0: spell 11, tics 1, spell type 1, caster Groupie"));
    CHECK_FALSE(h.printed_line("[Probe] target buff slot 7: spell 99999, tics 4, spell type 0, caster -"));
    CHECK(h.printed_line("[Probe] target buffs count 1, total 3, 34 bytes, 1 records, 0 empty, 0 bytes left"));
    CHECK(h.printed_line("[Probe] target buffs past the end 0"));
    h.printed.clear();
    h.run("/probetargetbuffs 61");
    CHECK(h.printed_line("[Probe] target buffs count 2, total 3, 61 bytes, 2 records, 0 empty, 0 bytes left"));
    CHECK(h.printed_line("[Probe] target buffs past the end 0"));
    // The last record needs its 20 bytes: one byte short, it is left out.
    h.printed.clear();
    h.run("/probetargetbuffs 80");
    CHECK_FALSE(h.printed_line("[Probe] target buff slot 7: spell 99999, tics 4, spell type 0, caster -"));
    CHECK(h.printed_line("[Probe] target buffs count 2, total 3, 61 bytes, 2 records, 0 empty, 0 bytes left"));
    CHECK(h.printed_line("[Probe] target buffs past the end 0"));
    h.printed.clear();
    h.run("/probetargetbuffs 27"); // the header and not even one fixed part
    CHECK(h.printed_line("[Probe] target buffs count 0, total 3, 8 bytes, 0 records, 0 empty, 0 bytes left"));
    CHECK(h.printed_line("[Probe] target buffs past the end 0"));
    h.printed.clear();
    h.run("/probetargetbuffs 7"); // not even the header: nothing
    CHECK(h.printed_line("[Probe] target buffs 0 bytes"));
    CHECK(h.printed_line("[Probe] target buffs past the end 0"));
    // A new target whose buffs have not come yet: the old target's are not given as its.
    h.printed.clear();
    w.target_id = 11;
    h.run("/probetargetbuffs");
    CHECK(h.printed_line("[Probe] target buffs count 0, total 0, 8 bytes, 0 records, 0 empty, 0 bytes left"));
    // The player itself targeted: the read does not hide the player's own list, though the client's target buff
    // list draws nothing then (docs/plugins.md).
    h.printed.clear();
    w.target_id = w.player_id;
    sp.target_buffs_entity = w.player_id;
    sp.target_buffs = {{1, target_buff(11, 2, "Self")}};
    h.run("/probetargetbuffs");
    CHECK(h.printed_line("[Probe] target buff slot 1: spell 11, tics 2, spell type 1, caster Self"));
    CHECK(h.printed_line("[Probe] target buffs count 1, total 1, 32 bytes, 1 records, 0 empty, 0 bytes left"));
    // No target at all.
    h.printed.clear();
    w.target_id = 0;
    sp.target_buffs_entity = 0;
    h.run("/probetargetbuffs");
    CHECK(h.printed_line("[Probe] target buffs count 0, total 0, 8 bytes, 0 records, 0 empty, 0 bytes left"));
    // No game connection at all (the login screen): count 0 and total 0 too, as the other list reads.
    h.printed.clear();
    auto conn = std::move(h.world.conn);
    h.run("/probetargetbuffs");
    CHECK(h.printed_line("[Probe] target buffs count 0, total 0, 8 bytes, 0 records, 0 empty, 0 bytes left"));
    h.world.conn = std::move(conn);
}
TEST_CASE("native plugins: get_target_buff_data_bulk holds the countdowns the target window holds") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    using A = net::GameConnectionTestAccess;
    net::GameConnection& conn = *h.world.conn;
    auto& sp = A::spells(conn);
    auto& w = A::world(conn);
    // 3010 suspendable, 3011 not, 3012 suspendable with SPA 0x1b4 (excused from the player's hold only).
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "3010"}, {1, "Test Ward"}, {83, "1"}, {200, "1"}}) + "\n" +
                         mq_test::spell_line({{0, "3011"}, {1, "Test Plain"}, {83, "1"}}) + "\n" +
                         mq_test::spell_line({{0, "3012"}, {1, "Test Stasis"}, {83, "1"}, {86, "436"}, {200, "1"}})) ==
            3);
    conn.set_spell_table_for_test(table);
    const std::int64_t now = net::GameConnection::now_ms();
    auto target_buff = [now](std::uint32_t spell) {
        game::BuffSlot b;
        b.spell = spell;
        b.tics = 10;
        b.received_ms = now - 3 * game::kBuffTickMs; // three ticks ago
        return b;
    };
    REQUIRE(w.target_id == 10);
    sp.target_buffs_entity = 10;
    sp.target_buffs = {{0, target_buff(3010)}, {1, target_buff(3011)}, {2, target_buff(3012)}};
    auto read = [&h] {
        h.printed.clear();
        h.run("/probetargetbuffs");
    };
    // Stock: everything counts down.
    read();
    CHECK(h.printed_line("[Probe] target buff slot 0: spell 3010, tics 7, spell type 1, caster -"));
    CHECK(h.printed_line("[Probe] target buff slot 1: spell 3011, tics 7, spell type 1, caster -"));
    CHECK(h.printed_line("[Probe] target buff slot 2: spell 3012, tics 7, spell type 1, caster -"));
    // The player's hold does not reach another spawn's buffs.
    sp.buff_timers_on_hold = true;
    read();
    CHECK(h.printed_line("[Probe] target buff slot 0: spell 3010, tics 7, spell type 1, caster -"));
    // A zone that suspends buffs holds anyone's suspendable ones, SPA 0x1b4 or not.
    sp.buff_timers_on_hold = false;
    sp.zone_suspends_buffs = true;
    read();
    CHECK(h.printed_line("[Probe] target buff slot 0: spell 3010, tics 10, spell type 1, caster -"));
    CHECK(h.printed_line("[Probe] target buff slot 1: spell 3011, tics 7, spell type 1, caster -"));
    CHECK(h.printed_line("[Probe] target buff slot 2: spell 3012, tics 10, spell type 1, caster -"));
    // The player its own target: its hold holds the list, but not the spell with SPA 0x1b4 (@0x4dcf20).
    sp.zone_suspends_buffs = false;
    sp.buff_timers_on_hold = true;
    w.target_id = w.player_id;
    sp.target_buffs_entity = w.player_id;
    CHECK(conn.target_buffs_are_own());
    read();
    CHECK(h.printed_line("[Probe] target buff slot 0: spell 3010, tics 10, spell type 1, caster -"));
    CHECK(h.printed_line("[Probe] target buff slot 1: spell 3011, tics 7, spell type 1, caster -"));
    CHECK(h.printed_line("[Probe] target buff slot 2: spell 3012, tics 7, spell type 1, caster -"));
    sp.target_buffs_entity = 10;
    CHECK_FALSE(conn.target_buffs_are_own());
}

TEST_CASE("native plugins: get_avail_aa_data_bulk and get_avail_disc_data_bulk, laid out as docs/plugins.md says") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    using A = net::GameConnectionTestAccess;
    // Nothing owned, no disciplines: the header alone, count 0 and total 0.
    h.run("/probeaas");
    CHECK(h.printed_line("[Probe] aas count 0, total 0, 8 bytes, 0 bytes left"));
    h.run("/probediscs");
    CHECK(h.printed_line("[Probe] discs count 0, total 0, 8 bytes, 0 bytes left"));

    // Owned ranks by their ability (group) id with the rank's name (dbstr type 1), in the owned list's order: an empty
    // slot and a rank the AA table does not hold (no group id known) are left out. A title the game folder's
    // dbstr_us.txt lacks gives an empty name.
    auto& aa = A::alt_adv(*h.world.conn);
    auto rank = [](std::uint32_t id, std::int32_t group, std::int32_t number, std::int32_t title) {
        game::AltAbility a;
        a.id = id;
        a.group = group;
        a.rank = number;
        a.title_sid = title;
        return a;
    };
    aa.add(rank(1003, 5, 3, 9001)); // the third rank of ability 5, Innate Strength
    aa.add(rank(2001, 77, 1, -1));  // no title
    aa.owned = {{1003, 3, 0}, {0, 0, 0}, {9999, 1, 0}, {2001, 1, 0}};
    h.run("/probeaas");
    CHECK(h.printed_line("[Probe] aas 0: ability 5, name Innate Strength"));
    CHECK(h.printed_line("[Probe] aas 1: ability 77, name -"));
    CHECK(h.printed_line("[Probe] aas count 2, total 2, 39 bytes, 0 bytes left")); // 8, 8+15, 8+0
    // As many whole records, names included, as fit after the header, whose total still says how many the client
    // holds; below the header's 8 bytes nothing, and nothing past the end.
    h.printed.clear();
    h.run("/probeaas 38");
    CHECK(h.printed_line("[Probe] aas 0: ability 5, name Innate Strength"));
    CHECK_FALSE(h.printed_line("[Probe] aas 1: ability 77, name -"));
    CHECK(h.printed_line("[Probe] aas count 1, total 2, 31 bytes, 0 bytes left"));
    CHECK(h.printed_line("[Probe] aas past the end 0"));
    h.printed.clear();
    h.run("/probeaas 8"); // the header alone: no record fits
    CHECK(h.printed_line("[Probe] aas count 0, total 2, 8 bytes, 0 bytes left"));
    h.printed.clear();
    h.run("/probeaas 7");
    CHECK(h.printed_line("[Probe] aas 0 bytes"));
    CHECK(h.printed_line("[Probe] aas past the end 0"));

    // The profile's discipline list without its empty entries, in list order, each with its spell's name (none for
    // a spell not in spells_us.txt).
    A::profile(*h.world.conn)->disciplines = {4498, 0, 99999, 0, 0};
    h.run("/probediscs");
    CHECK(h.printed_line("[Probe] discs 0: spell 4498, name Test Discipline"));
    CHECK(h.printed_line("[Probe] discs 1: spell 99999, name -"));
    CHECK(h.printed_line("[Probe] discs count 2, total 2, 39 bytes, 0 bytes left")); // 8, 8+15, 8+0
    h.printed.clear();
    h.run("/probediscs 38");
    CHECK(h.printed_line("[Probe] discs 0: spell 4498, name Test Discipline"));
    CHECK_FALSE(h.printed_line("[Probe] discs 1: spell 99999, name -"));
    CHECK(h.printed_line("[Probe] discs count 1, total 2, 31 bytes, 0 bytes left"));
    CHECK(h.printed_line("[Probe] discs past the end 0"));
    h.printed.clear();
    h.run("/probediscs 7");
    CHECK(h.printed_line("[Probe] discs 0 bytes"));
    CHECK(h.printed_line("[Probe] discs past the end 0"));
    // Before the profile: the header, count 0 and total 0.
    h.printed.clear();
    A::profile(*h.world.conn).reset();
    h.run("/probediscs");
    CHECK(h.printed_line("[Probe] discs count 0, total 0, 8 bytes, 0 bytes left"));
    h.run("/probeaas"); // the owned list is still there, but goes out only with the profile
    CHECK(h.printed_line("[Probe] aas count 0, total 0, 8 bytes, 0 bytes left"));
    // No game connection at all (the login screen): count 0 and total 0 too.
    h.printed.clear();
    auto conn = std::move(h.world.conn);
    h.run("/probeaas");
    CHECK(h.printed_line("[Probe] aas count 0, total 0, 8 bytes, 0 bytes left"));
    h.run("/probediscs");
    CHECK(h.printed_line("[Probe] discs count 0, total 0, 8 bytes, 0 bytes left"));
    h.world.conn = std::move(conn);
}
TEST_CASE("native plugins: get_spells_data_bulk, laid out as docs/plugins.md says") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    net::GameConnection& conn = *h.world.conn;
    // 3020: a heal (SPA 0, 40), mana 25, single target, magic resist, cleric 5 (no other class), cancelled by sitting,
    // with a description (dbstr_us.txt type 6, id 3020, in the test world's file) and category 42, subcategory 43
    // (type 5, Heals and Direct), no second subcategory. 3021: a proc of 3020 and a mana slot, no description. 3022:
    // 3020 again under another id, not in the player's spell book. The slots they do not use are 254.
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "3020"}, {1, "Test Heal"}, {19, "25"}, {20, "40"}, {85, "1"},
                                              {86, "0"}, {87, "254"}, {88, "254"}, {89, "254"}, {90, "254"}, {91, "254"},
                                              {92, "254"}, {93, "254"}, {94, "254"}, {95, "254"}, {96, "254"},
                                              {97, "254"}, {98, "5"}, {105, "5"}, {124, "1"}, {155, "3020"},
                                              {156, "42"}, {157, "43"}}) +
                         "\n" +
                         mq_test::spell_line({{0, "3021"}, {1, "Test Proc"}, {20, "3020"}, {21, "10"}, {86, "85"},
                                              {87, "15"}, {88, "254"}, {89, "254"}, {90, "254"}, {91, "254"},
                                              {92, "254"}, {93, "254"}, {94, "254"}, {95, "254"}, {96, "254"},
                                              {97, "254"}}) +
                         "\n" +
                         mq_test::spell_line({{0, "3022"}, {1, "Test Heal"}, {19, "25"}, {20, "40"}, {86, "0"},
                                              {87, "254"}, {88, "254"}, {89, "254"}, {90, "254"}, {91, "254"},
                                              {92, "254"}, {93, "254"}, {94, "254"}, {95, "254"}, {96, "254"},
                                              {97, "254"}, {98, "5"}, {124, "1"}, {155, "3020"}})) == 3);
    conn.set_spell_table_for_test(table);
    // 3020 and 3021 are in the player's spell book; 3022 is not (until it is a discipline, then an AA's spell).
    auto& profile = net::GameConnectionTestAccess::profile(conn);
    if (!profile) profile.emplace();
    profile->spell_book = {0xffffffffu, 3020, 3021};

    // One record per id, in the order asked: an unknown id gets the fixed record alone (265 bytes, every count 0). A
    // known one adds its 12 effect slots (20 bytes each), its 16 class levels (a byte each) and its fourteen strings,
    // as its counts say (the name, seven empty ones here at 2 bytes each, the description, then the target type's,
    // resist type's and categories' names) and its effect lines. A spell in the player's book has its description
    // filled in for the player, as the spell display shows it.
    h.run("/probespells 16384 3020 9999 3021");
    CHECK(h.printed_line("[Probe] spell 0: id 3020, found 1, 642 bytes, name Test Heal, mana 25, target 5, flags 1, "
                         "slots 12, classes 16, strings 14, effects 1")); // 265 + 240 + 16 + 11 + 14 + 30 + 39 + 27
    // The classes that can use it, class 1 first: only the cleric (class 2).
    CHECK(h.printed_line("[Probe] spell 0 class 2: level 5"));
    // The slots, slot 1 first; the 11 unused ones (SPA 254) are not printed.
    CHECK(h.printed_line("[Probe] spell 0 slot 1: effect 0, base 40, base2 0, max 0, formula 0"));
    CHECK_FALSE(h.printed_line("[Probe] spell 0 slot 2: effect 254, base 0, base2 0, max 0, formula 0"));
    CHECK(h.printed_line("[Probe] spell 0 description 3020: Heals you for 40 hit points."));
    CHECK(h.printed_line("[Probe] spell 0 target Single, resist Magic, category 42 Heals, subcategory 43 Direct, "
                         "subcategory2 0 Unknown"));
    CHECK(h.printed_line("[Probe] spell 0 effect: Slot 1: Increase HP by 40"));
    CHECK(h.printed_line("[Probe] spell 1: id 9999, found 0, 265 bytes, name -, mana 0, target 0, flags 0, slots 0, "
                         "classes 0, strings 0, effects 0"));
    CHECK(h.printed_line("[Probe] spell 2: id 3021, found 1, 653 bytes, name Test Proc, mana 0, target 0, flags 0, "
                         "slots 12, classes 16, strings 14, effects 2")); // 265 + 240 + 16 + 11 + 16 + 47 + 29 + 29
    CHECK(h.printed_line("[Probe] spell 2 slot 1: effect 85, base 3020, base2 0, max 0, formula 0"));
    CHECK(h.printed_line("[Probe] spell 2 slot 2: effect 15, base 10, base2 0, max 0, formula 0"));
    // Target type 0 is MacroQuest's "None", resist type 0 "Unresistable"; a category of 0 is "Unknown".
    CHECK(h.printed_line("[Probe] spell 2 target None, resist Unresistable, category 0 Unknown, subcategory 0 Unknown, "
                         "subcategory2 0 Unknown"));
    CHECK(h.printed_line("[Probe] spell 2 description 0: -")); // no description id: an empty string
    CHECK(h.printed_line("[Probe] spell 2 effect: Slot 1: Add Proc: Test Heal"));
    CHECK(h.printed_line("[Probe] spell 2 effect: Slot 2: Increase Mana by 10"));
    CHECK(h.printed_line("[Probe] spells count 3, 1564 bytes, 0 bytes left"));
    // A spell not in the book keeps dbstr_us.txt's text, its codes left in.
    h.printed.clear();
    h.run("/probespells 16384 3022");
    CHECK(h.printed_line("[Probe] spell 0 description 3020: Heals you for #1 hit points."));
    // 4 + 265 + 240 + 16 + 11 + 14 + 30 + 49 + 27
    CHECK(h.printed_line("[Probe] spells count 1, 656 bytes, 0 bytes left"));
    // A discipline is the player's own too, though not in the book.
    profile->disciplines = {3022};
    h.printed.clear();
    h.run("/probespells 16384 3022");
    CHECK(h.printed_line("[Probe] spell 0 description 3020: Heals you for 40 hit points."));
    // The filled text happens to be as long as the unfilled ("40" for "#1").
    CHECK(h.printed_line("[Probe] spells count 1, 656 bytes, 0 bytes left"));
    // So is the spell of an AA the player owns.
    profile->disciplines.clear();
    auto& aa = net::GameConnectionTestAccess::alt_adv(conn);
    game::AltAbility rank;
    rank.id = 7001;
    rank.group = 9;
    rank.rank = 1;
    rank.spell = 3022;
    aa.add(rank);
    aa.owned = {{7001, 1, 0}};
    h.printed.clear();
    h.run("/probespells 16384 3022");
    CHECK(h.printed_line("[Probe] spell 0 description 3020: Heals you for 40 hit points."));
    // An AA rank the player does not own does not count.
    aa.owned.clear();
    h.printed.clear();
    h.run("/probespells 16384 3022");
    CHECK(h.printed_line("[Probe] spell 0 description 3020: Heals you for #1 hit points."));
    CHECK(std::none_of(h.printed.begin(), h.printed.end(),
                       [](const std::string& line) { return line.find("bytes unread") != std::string::npos; }));

    // Only whole records: the third does not fit in 1200 bytes, and nothing goes past them.
    h.printed.clear();
    h.run("/probespells 1200 3020 9999 3021");
    CHECK(h.printed_line("[Probe] spells count 2, 911 bytes, 0 bytes left"));
    CHECK(h.printed_line("[Probe] spells past the end 0"));
    // Below the count's 4 bytes nothing; no ids, the count alone.
    h.printed.clear();
    h.run("/probespells 3 3020");
    CHECK(h.printed_line("[Probe] spells 0 bytes"));
    CHECK(h.printed_line("[Probe] spells past the end 0"));
    h.printed.clear();
    h.run("/probespells 64");
    CHECK(h.printed_line("[Probe] spells count 0, 4 bytes, 0 bytes left"));

    // Without 'read': nothing, and the chat window says why.
    Host denied(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    denied.approve(plugin::kCapAll & ~plugin::kCapRead);
    REQUIRE(denied.plugins->load("HostProbe"));
    denied.run("/probespells 4096 3020");
    CHECK(denied.printed_line("[Probe] spells 0 bytes"));
    CHECK(denied.printed_line("[Plugin] HostProbe: get_spells_data_bulk needs the server's 'read' permission"));
}
TEST_CASE("native plugins: get_spells_by_name_data_bulk, every spell of the name as get_spells_data_bulk lays them out") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    net::GameConnection& conn = *h.world.conn;
    // Three spells share a name (as Third Spire of Necromancy's three ranks do in spells_us.txt), given out of id
    // order, a mana cost apiece to tell them apart; and one other spell.
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "16292"}, {1, "Third Spire of Necromancy"}, {19, "30"}}) + "\n" +
                         mq_test::spell_line({{0, "16290"}, {1, "Third Spire of Necromancy"}, {19, "10"}}) + "\n" +
                         mq_test::spell_line({{0, "3020"}, {1, "Test Heal"}, {19, "25"}}) + "\n" +
                         mq_test::spell_line({{0, "16291"}, {1, "Third Spire of Necromancy"}, {19, "20"}})) == 4);
    conn.set_spell_table_for_test(table);
    auto has_record = [&h](int index, int id, int mana) {
        const std::string head = "[Probe] spell " + std::to_string(index) + ": id " + std::to_string(id) + ", found 1, ";
        const std::string mid = " bytes, name Third Spire of Necromancy, mana " + std::to_string(mana) + ",";
        return std::any_of(h.printed.begin(), h.printed.end(), [&](const std::string& line) {
            return line.starts_with(head) && line.find(mid) != std::string::npos;
        });
    };

    // Every spell of the name, lowest id first, whatever the case asked.
    h.run("/probespellsbyname third SPIRE of necromancy");
    CHECK(has_record(0, 16290, 10));
    CHECK(has_record(1, 16291, 20));
    CHECK(has_record(2, 16292, 30));
    CHECK_FALSE(std::any_of(h.printed.begin(), h.printed.end(),
                            [](const std::string& line) { return line.starts_with("[Probe] spell 3:"); }));
    CHECK(std::none_of(h.printed.begin(), h.printed.end(),
                       [](const std::string& line) { return line.find("bytes unread") != std::string::npos; }));

    // Byte for byte what get_spells_data_bulk gives for those ids, into a buffer of the same size.
    h.printed.clear();
    h.run("/probespells 16384 16290 16291 16292");
    const std::vector<std::string> by_id = h.printed;
    h.printed.clear();
    h.run("/probespellsbyname 16384 Third Spire of Necromancy");
    CHECK(h.printed == by_id);
    CHECK(h.printed_line("[Probe] spells past the end 0"));
    // Too small for all three: only whole records, lowest id first, and nothing past the end. Each record here is 926
    // bytes (2782 for the count and three), so 2781 holds two.
    REQUIRE(h.printed_line("[Probe] spells count 3, 2782 bytes, 0 bytes left"));
    h.printed.clear();
    h.run("/probespellsbyname 2781 Third Spire of Necromancy");
    CHECK(has_record(0, 16290, 10));
    CHECK(has_record(1, 16291, 20));
    CHECK_FALSE(has_record(2, 16292, 30));
    CHECK(h.printed_line("[Probe] spells count 2, 1856 bytes, 0 bytes left"));
    CHECK(h.printed_line("[Probe] spells past the end 0"));
    h.printed.clear();
    h.run("/probespellsbyname 930 Third Spire of Necromancy"); // the count and the first record exactly
    CHECK(has_record(0, 16290, 10));
    CHECK(h.printed_line("[Probe] spells count 1, 930 bytes, 0 bytes left"));
    CHECK(h.printed_line("[Probe] spells past the end 0"));
    h.printed.clear();
    h.run("/probespellsbyname 929 Third Spire of Necromancy"); // a byte short of the first: the count alone
    CHECK(h.printed_line("[Probe] spells count 0, 4 bytes, 0 bytes left"));
    CHECK(h.printed_line("[Probe] spells past the end 0"));
    h.printed.clear();
    h.run("/probespellsbyname 3 Third Spire of Necromancy"); // not even the count: nothing
    CHECK(h.printed_line("[Probe] spells 0 bytes"));
    CHECK(h.printed_line("[Probe] spells past the end 0"));
    // One spell of its name: that one alone.
    h.printed.clear();
    h.run("/probespellsbyname Test Heal");
    CHECK(std::any_of(h.printed.begin(), h.printed.end(), [](const std::string& line) {
        return line.starts_with("[Probe] spell 0: id 3020, found 1, ");
    }));
    // A name no spell has, a part of one, or none: the count alone.
    for (const char* name : {"Fourth Spire of Necromancy", "Third Spire", ""}) {
        h.printed.clear();
        h.run(std::string("/probespellsbyname ") + name);
        CHECK(h.printed_line("[Probe] spells count 0, 4 bytes, 0 bytes left"));
    }
    // No game connection (the login screen): the count alone.
    h.printed.clear();
    auto held = std::move(h.world.conn);
    h.run("/probespellsbyname Third Spire of Necromancy");
    CHECK(h.printed_line("[Probe] spells count 0, 4 bytes, 0 bytes left"));
    h.world.conn = std::move(held);

    // Without 'read': nothing, and the chat window names this call.
    Host denied(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    denied.approve(plugin::kCapAll & ~plugin::kCapRead);
    REQUIRE(denied.plugins->load("HostProbe"));
    denied.run("/probespellsbyname Third Spire of Necromancy");
    CHECK(denied.printed_line("[Probe] spells 0 bytes"));
    CHECK(denied.printed_line("[Plugin] HostProbe: get_spells_by_name_data_bulk needs the server's 'read' permission"));
}
TEST_CASE("native plugins: each plugin's own bulk buffer, its hold, nesting and unload") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    // A second copy of the probe beside the first: its commands are /hostprobeb..., the first's /hostprobe....
    std::string second = h.file.filename().string();
    second.insert(second.find("HostProbe") + 9, "B");
    fs::copy_file(h.file, h.file.parent_path() / second, fs::copy_options::overwrite_existing);
    REQUIRE(h.plugins->load("HostProbe"));
    REQUIRE(h.plugins->load("HostProbeB"));
    // /check (no such command) records, from inside a plugin's command, whether each copy holds its buffer.
    std::vector<std::pair<bool, bool>> holds;
    h.on_sent = [&](const std::string& line) {
        if (line != "/check") return;
        holds.emplace_back(h.plugins->bulk_buffer_for_test("HostProbe")->held,
                           h.plugins->bulk_buffer_for_test("HostProbeB")->held);
    };

    // None until asked for.
    CHECK(h.plugins->bulk_buffers_for_test() == 0);
    CHECK(h.plugins->bulk_buffer_for_test("HostProbe")->data == nullptr);
    // 2 MiB, and asked again the same buffer.
    h.run("/hostprobebuf");
    CHECK(h.printed_line("[Probe] HostProbe acquire: 2097152 bytes"));
    CHECK(h.printed_line("[Probe] HostProbe again: same, 2097152 bytes"));
    CHECK(h.plugins->bulk_buffers_for_test() == 1);
    // Never released by the command, but the hold ends with the callback it began in; the buffer stays.
    auto a = h.plugins->bulk_buffer_for_test("HostProbe");
    REQUIRE(a);
    CHECK(a->data != nullptr);
    CHECK_FALSE(a->held);

    // Both plugins hold their own at once: the second's, asked from inside the first's command, is another buffer,
    // and writing it leaves the first's alone.
    h.printed.clear();
    h.run("/hostprobebufhold 11 /hostprobebbufwrite 22;/check");
    CHECK(h.printed_line("[Probe] HostProbeB acquire: 2097152 bytes"));
    CHECK(h.printed_line("[Probe] HostProbe still: same, read 11 11"));
    REQUIRE(holds.size() == 1);
    CHECK(holds[0] == std::pair{true, false}); // the second's own command released it
    CHECK(h.plugins->bulk_buffers_for_test() == 2);
    CHECK(h.plugins->bulk_buffer_for_test("HostProbe")->data != h.plugins->bulk_buffer_for_test("HostProbeB")->data);
    CHECK_FALSE(h.plugins->bulk_buffer_for_test("HostProbe")->held);
    h.printed.clear();
    h.run("/hostprobebufread");
    h.run("/hostprobebbufread");
    CHECK(h.printed_line("[Probe] HostProbe read 11 11"));
    CHECK(h.printed_line("[Probe] HostProbeB read 22 22")); // never zeroed: what each left

    // Nested in its own command, the plugin gets the same buffer (it reads what the outer wrote), and a release
    // there leaves the outer's hold alone.
    holds.clear();
    h.printed.clear();
    h.run("/hostprobebufhold 5 /hostprobebufread;/hostprobebufrelease;/check");
    CHECK(h.printed_line("[Probe] HostProbe read 5 5"));
    CHECK(h.printed_line("[Probe] HostProbe still: same, read 5 5"));
    REQUIRE(holds.size() == 1);
    CHECK(holds[0].first);
    CHECK_FALSE(h.plugins->bulk_buffer_for_test("HostProbe")->held);
    // A release in the callback that acquired it ends the hold there.
    holds.clear();
    h.run("/hostprobebufpass /check");
    REQUIRE(holds.size() == 1);
    CHECK_FALSE(holds[0].first);

    // From another thread: none, and the size says 0.
    h.printed.clear();
    h.run("/hostprobebufthread");
    CHECK(h.printed_line("[Probe] HostProbe thread: none, size 0"));

    // Unloading a plugin frees its buffer; the other keeps its own.
    REQUIRE(h.plugins->unload("HostProbe"));
    CHECK(h.plugins->bulk_buffers_for_test() == 1);
    CHECK_FALSE(h.plugins->bulk_buffer_for_test("HostProbe"));
    h.printed.clear();
    h.run("/hostprobebbufread");
    CHECK(h.printed_line("[Probe] HostProbeB read 22 22"));

    // It needs no permission of its own ('read' is for the reads).
    Host plain(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    plain.approve(plugin::kCapAll & ~plugin::kCapRead);
    REQUIRE(plain.plugins->load("HostProbe"));
    plain.run("/hostprobebuf");
    CHECK(plain.printed_line("[Probe] HostProbe acquire: 2097152 bytes"));
}
TEST_CASE("native plugins: get_raid_data_bulk roster, pets, positions and edge cases") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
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

    h.run("/proberaid");
    CHECK(h.printed_line("[Probe] raid active 1, count 3, total 3, leader 0, target 1, locked 1, loot 3, 412 bytes"));
    // Leader, group leader, main assist, looter (the leader) and present; 100% HP from the test spawn.
    CHECK(h.printed_line("[Probe] raid 0: Groupie 12 g0 f167 l48 c2 hp100 mp-1 ep-1 pet0 ph-1"));
    // The listed looter, in the zone and the player: own HP 75%, mana 25%, endurance 50%.
    CHECK(h.printed_line("[Probe] raid 1: Tester 1 g0 f416 l50 c2 hp75 mp25 ep50 pet0 ph-1"));
    // No spawn in this zone: the roster's level and class, the marker flag, and no percentages.
    CHECK(h.printed_line("[Probe] raid 2: Third 0 g1 f12 l45 c1 hp-1 mp-1 ep-1 pet0 ph-1"));

    h.printed.clear();
    h.run("/proberaid 39"); // not even the header: nothing
    CHECK(h.printed_line("[Probe] raid 0 bytes"));
    h.run("/proberaid 40"); // the header alone; count < total says the buffer was too small
    CHECK(h.printed_line("[Probe] raid active 1, count 0, total 3, leader 0, target 1, locked 1, loot 3, 40 bytes"));
    h.run("/proberaid 164"); // header + one whole record
    CHECK(h.printed_line("[Probe] raid active 1, count 1, total 3, leader 0, target 1, locked 1, loot 3, 164 bytes"));
    CHECK(h.printed_line("[Probe] raid 0: Groupie 12 g0 f167 l48 c2 hp100 mp-1 ep-1 pet0 ph-1"));
    CHECK_FALSE(h.printed_line("[Probe] raid 1: Tester 1 g0 f416 l50 c2 hp75 mp25 ep50 pet0 ph-1"));

    // 4 Entire Raid: every member may loot, so the unlisted third member gains the looter flag too.
    h.printed.clear();
    raid.loot_type = 4;
    h.run("/proberaid");
    CHECK(h.printed_line("[Probe] raid active 1, count 3, total 3, leader 0, target 1, locked 1, loot 4, 412 bytes"));
    CHECK(h.printed_line("[Probe] raid 0: Groupie 12 g0 f167 l48 c2 hp100 mp-1 ep-1 pet0 ph-1"));
    CHECK(h.printed_line("[Probe] raid 1: Tester 1 g0 f416 l50 c2 hp75 mp25 ep50 pet0 ph-1"));
    CHECK(h.printed_line("[Probe] raid 2: Third 0 g1 f44 l45 c1 hp-1 mp-1 ep-1 pet0 ph-1"));

    raid.clear();
    h.printed.clear();
    h.run("/proberaid");
    CHECK(h.printed_line("[Probe] raid active 0, count 0, total 0, leader 4294967295, target 4294967295, locked 0, loot 1, 40 bytes"));

    // Pets, position and distance, group mana/endurance, an ungrouped member, a mercenary's clean-name fallback
    // and an ordinary NPC of the same name. One Host for the whole test: the reference reader is loaded once.
    auto& w = A::world(*h.world.conn);
    h.world.add(50, "Pin", false, 10, {3, 4, 0});
    h.world.add(51, "Pin`s_pet", true, 5, {3, 4, 0});
    h.world.add(52, "Mercenary001", true, 20, {1, 2, 3});
    h.world.add(53, "Guard", true, 30, {0, 0, 0});
    w.spawns[51].pet_owner_id = 50;
    w.spawns[51].hp_percent = 55;
    w.spawns[52].mercenary = true;
    auto& group = A::group(*h.world.conn);
    group.mana_percent[50] = 40;
    group.endurance_percent[50] = 60;
    raid.active = true;
    raid.locked = false;
    raid.leader.clear();
    raid.target.clear();
    raid.looters.clear();
    raid.loot_type = 1;
    raid.members = {
        mq_test::raid_member("Pin", 0, 1, 10),
        mq_test::raid_member("Mercenary"), // the cleaned-name fallback, for a mercenary
        mq_test::raid_member("Guard", 0),  // an ordinary NPC with that name is not a raid member
    };
    h.printed.clear();
    h.run("/proberaid");
    CHECK(h.printed_line("[Probe] raid active 1, count 3, total 3, leader 4294967295, target 4294967295, locked 0, loot 1, 412 bytes"));
    CHECK(h.printed_line("[Probe] raid 0: Pin 50 g0 f128 l10 c1 hp100 mp40 ep60 pet51 ph55"));
    CHECK(h.printed_line("[Probe] raid pos 0: 3.00 4.00 0.00 5.00"));
    CHECK(h.printed_line("[Probe] raid 1: Mercenary 52 g-1 f128 l20 c1 hp80 mp-1 ep-1 pet0 ph-1"));
    CHECK(h.printed_line("[Probe] raid pos 1: 1.00 2.00 3.00 3.74"));
    CHECK(h.printed_line("[Probe] raid 2: Guard 0 g0 f0 l0 c0 hp-1 mp-1 ep-1 pet0 ph-1"));
    CHECK(h.printed_line("[Probe] raid pos 2: 0.00 0.00 0.00 0.00"));

    // A mercenary and a temporary pet carry their owner in pet_owner_id too (EQEmu's FillSpawnStruct), but neither is
    // the member's pet: with a real pet up that one answers, and with only a mercenary and a swarm pet there is none.
    h.world.add(54, "Pinmerc001", true, 20, {3, 4, 0});
    h.world.add(55, "Solo", false, 30, {0, 0, 0});
    h.world.add(56, "Solomerc001", true, 30, {0, 0, 0});
    h.world.add(57, "Solo`s_swarm", true, 30, {0, 0, 0});
    w.spawns[54].mercenary = true;
    w.spawns[54].pet_owner_id = 50;
    w.spawns[56].mercenary = true;
    w.spawns[56].pet_owner_id = 55;
    w.spawns[57].temp_pet = true;
    w.spawns[57].pet_owner_id = 55;
    raid.members = {mq_test::raid_member("Pin", 0, 1, 10), mq_test::raid_member("Solo", 1, 2, 30)};
    h.printed.clear();
    h.run("/proberaid");
    CHECK(h.printed_line("[Probe] raid 0: Pin 50 g0 f128 l10 c1 hp100 mp40 ep60 pet51 ph55"));
    CHECK(h.printed_line("[Probe] raid 1: Solo 55 g1 f128 l30 c2 hp100 mp-1 ep-1 pet0 ph-1"));
    for (std::uint32_t id : {54u, 55u, 56u, 57u}) w.spawns.erase(id);

    // The player's own record with no spawn and max HP 0: HP is unknown, not 0, but the roster's level and class
    // and the player's own mana and endurance still answer.
    auto& ps = A::status(*h.world.conn);
    ps.hp = 0;
    ps.max_hp = 0;
    w.spawns.erase(1);
    raid.members = {mq_test::raid_member("Tester", 0, 2, 50)};
    h.printed.clear();
    h.run("/proberaid");
    CHECK(h.printed_line("[Probe] raid active 1, count 1, total 1, leader 4294967295, target 4294967295, locked 0, loot 1, 164 bytes"));
    CHECK(h.printed_line("[Probe] raid 0: Tester 0 g0 f256 l50 c2 hp-1 mp25 ep50 pet0 ph-1"));
    CHECK(h.printed_line("[Probe] raid pos 0: 0.00 0.00 0.00 0.00"));

    // Mana and endurance past RoF2's limits: cur * 100 does not fit 32 bits, and the percent is still right.
    ps.mana = 30'000'000;
    ps.max_mana = 40'000'000;
    ps.endurance = 25'000'000;
    ps.max_endurance = 50'000'000;
    h.printed.clear();
    h.run("/proberaid");
    CHECK(h.printed_line("[Probe] raid 0: Tester 0 g0 f256 l50 c2 hp-1 mp75 ep50 pet0 ph-1"));

    // The player's spawn is in the world but world.player_id is not known yet: the character name says which member
    // is the player, and the distance is measured from that spawn.
    h.world.add(1, "Tester", false, 50, {0, 0, 0});
    h.world.add(58, "Farther", false, 20, {0, 0, 7});
    w.player_id = 0;
    raid.members = {mq_test::raid_member("Tester", 0, 2, 50), mq_test::raid_member("Farther", 0, 2, 20)};
    h.printed.clear();
    h.run("/proberaid");
    CHECK(h.printed_line("[Probe] raid 0: Tester 1 g0 f384 l50 c2 hp-1 mp75 ep50 pet0 ph-1"));
    CHECK(h.printed_line("[Probe] raid 1: Farther 58 g0 f128 l20 c2 hp100 mp-1 ep-1 pet0 ph-1"));
    CHECK(h.printed_line("[Probe] raid pos 1: 0.00 0.00 7.00 7.00"));
    w.player_id = 1;
    w.spawns.erase(58);

    // No 72-member cap: every whole record fits, and reserved says how many the roster has.
    raid.members.clear();
    for (int i = 0; i < 73; ++i)
        raid.members.push_back(mq_test::raid_member("M" + std::to_string(i), static_cast<std::uint32_t>(i % 12), 1, 50));
    h.printed.clear();
    h.run("/proberaid");
    CHECK(h.printed_line("[Probe] raid active 1, count 73, total 73, leader 4294967295, target 4294967295, locked 0, loot 1, 9092 bytes"));
    CHECK(h.printed_line("[Probe] raid 72: M72 0 g0 f0 l50 c1 hp-1 mp-1 ep-1 pet0 ph-1"));
}
TEST_CASE("native plugins: cursor_origin gives the cursor item's origin, and needs 'read'") {
    using A = net::GameConnectionTestAccess;
    auto server_item = [](std::uint32_t id) {
        net::ItemPacket ip;
        ip.type = net::kItemPacketTrade;
        ip.item.id = id;
        ip.item.name = "Found";
        ip.item.slot = net::ItemSlot::possessions(net::kSlotCursor);
        return net::encode_item_packet(false, ip);
    };
    {
        Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
        h.approve(plugin::kCapAll);
        REQUIRE(h.plugins->load("HostProbe"));
        h.run("/probecursor");
        CHECK(h.printed_line("[Probe] cursor origin 0")); // nothing held
        A::handle_zone(*h.world.conn, server_item(2001));
        REQUIRE(h.world.conn->inventory().cursor());
        h.run("/probecursor");
        CHECK(h.printed_line("[Probe] cursor origin 2")); // HAILSTONE_CURSOR_ORIGIN_SERVER
    }
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll & ~plugin::kCapRead);
    REQUIRE(h.plugins->load("HostProbe"));
    A::handle_zone(*h.world.conn, server_item(2001));
    REQUIRE(h.world.conn->inventory().cursor());
    h.run("/probecursor");
    CHECK(h.printed_line("[Probe] cursor origin 0"));
    CHECK(h.printed_line("[Plugin] HostProbe: cursor_origin needs the server's 'read' permission"));
}
TEST_CASE("native plugins: the buff bulk reads need 'read'") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll & ~plugin::kCapRead);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probebuffs 4096");
    CHECK(h.printed_line("[Probe] buffs 0 bytes, 0 empty"));
    CHECK(h.printed_line("[Plugin] HostProbe: get_buff_data_bulk needs the server's 'read' permission"));
    h.run("/probebuffnames 4096");
    CHECK(h.printed_line("[Probe] buff names 0 bytes, 0 empty, 0 bytes left"));
    h.run("/probepetbuffs 1024");
    CHECK(h.printed_line("[Probe] pet buffs 0 bytes"));
    h.run("/probespawns 16384");
    CHECK(h.printed_line("[Probe] spawns 0 bytes")); // the denial is said once per plugin, above
    h.run("/probextargets 512");
    CHECK(h.printed_line("[Probe] xtargets 0 bytes"));
    h.run("/proberaid 512");
    CHECK(h.printed_line("[Probe] raid 0 bytes"));
    h.run("/probetargetbuffs 2048");
    CHECK(h.printed_line("[Probe] target buffs 0 bytes"));
    h.run("/probeaas 2048");
    CHECK(h.printed_line("[Probe] aas 0 bytes"));
    h.run("/probediscs 2048");
    CHECK(h.printed_line("[Probe] discs 0 bytes"));
}

TEST_CASE("native plugins: use_ability and ability_state, by kind and name, held to 'read' and 'actions'") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probeability 0 Kick"); // HS_ABILITY_SKILL
    REQUIRE(h.used.size() == 1);
    CHECK(h.used[0].first == static_cast<int>(mq::AbilityKind::Skill));
    CHECK(h.used[0].second == "Kick");
    REQUIRE(h.checked.size() == 1);
    CHECK(h.checked[0].first == static_cast<int>(mq::AbilityKind::Skill));
    CHECK(h.checked[0].second == "Kick");
    CHECK(h.printed_line("[Probe] ability 0 Kick: state 1, 0 of 6000 ms, use 1"));

    // On reuse: ability_state says so, with the remaining time; use_ability is still the plugin's to try.
    h.ability_ready = false;
    h.run("/probeability 1 Guard"); // HS_ABILITY_DISCIPLINE
    REQUIRE(h.used.size() == 2);
    CHECK(h.used[1].first == static_cast<int>(mq::AbilityKind::Discipline));
    CHECK(h.used[1].second == "Guard");
    CHECK(h.printed_line("[Probe] ability 1 Guard: state 0, 1500 of 6000 ms, use 1"));

    Host denied(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    denied.approve(plugin::kCapAll & ~(plugin::kCapRead | plugin::kCapActions));
    REQUIRE(denied.plugins->load("HostProbe"));
    denied.run("/probeability 2 Innate");
    CHECK(denied.printed_line("[Plugin] HostProbe: ability_state needs the server's 'read' permission"));
    CHECK(denied.printed_line("[Plugin] HostProbe: use_ability needs the server's 'actions' permission"));
    CHECK(denied.used.empty());
    CHECK(denied.checked.empty());
}

TEST_CASE("native plugins: command_exists answers as a typed line would run") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands); // no other capability needed
    REQUIRE(h.plugins->load("HostProbe"));
    auto answer = [&](const std::string& name) {
        h.printed.clear();
        h.run("/probecommand " + name);
        return h.printed.empty() ? std::string() : h.printed.back();
    };
    // Added ones: the plugin's own (any case, the '/' optional) and the client's MQ commands.
    CHECK(answer("/probecommand") == "[Probe] command '/probecommand' 1");
    CHECK(answer("PROBECOMMAND") == "[Probe] command 'PROBECOMMAND' 1");
    CHECK(answer("/echo") == "[Probe] command '/echo' 1");
    // The game's own, a prefix too ("/wh" runs /who).
    CHECK(answer("sit") == "[Probe] command 'sit' 2");
    CHECK(answer("/wh") == "[Probe] command '/wh' 2");
    // None: unknown, "/" alone (a prefix of everything), a word with a space.
    CHECK(answer("/nosuchcommandhere") == "[Probe] command '/nosuchcommandhere' 0");
    CHECK(answer("/") == "[Probe] command '/' 0");
    CHECK(answer("/sit down") == "[Probe] command '/sit down' 0");
    // A GM command exists only for a GM.
    CHECK(answer("/becomenpc") == "[Probe] command '/becomenpc' 0");
    net::GameConnectionTestAccess::world(*h.world.conn).spawns.at(1).gm = true;
    CHECK(answer("/becomenpc") == "[Probe] command '/becomenpc' 2");
    // An added command comes before the game's, as Hooks::command runs it first.
    const auto owner = h.hooks.new_owner("test");
    REQUIRE(h.hooks.add_command(owner, "/sit", [](std::string_view) {}));
    CHECK(answer("/sit") == "[Probe] command '/sit' 1");
    h.hooks.remove(owner);
    CHECK(answer("/sit") == "[Probe] command '/sit' 2");
    // Unloaded, the plugin's command is gone.
    REQUIRE(h.plugins->unload("HostProbe"));
    CHECK_FALSE(h.hooks.has_command("/probecommand"));
}

TEST_CASE("native plugins: get_scripts_config_dir gives the scripts' settings folder, made on demand") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands); // only for /probescriptsdir: the function needs no capability
    REQUIRE(h.plugins->load("HostProbe"));
    const fs::path dir = h.world.dir / "scripts" / "config";
    REQUIRE_FALSE(fs::exists(dir));
    h.printed.clear();
    h.run("/probescriptsdir");
    const std::string text = dir.string();
    CHECK(h.printed_line("[Probe] scripts dir " + std::to_string(text.size()) + " " + text));
    CHECK(fs::is_directory(dir));
}

TEST_CASE("native plugins: unloading one C++ wrapper keeps the other plugin's commands and TLOs") {
    Host h(false, nullptr, HAILSTONE_CPP_PLUGIN);
    h.approve(plugin::kCapAll);
    fs::path peer = h.plugin_dir / "CppPeer";
    peer.replace_extension(h.file.extension());
    fs::copy_file(h.file, peer);
    REQUIRE(h.plugins->load("CppWrapper"));
    for (int pass = 0; pass < 2; ++pass) {
        REQUIRE(h.plugins->load("CppPeer"));
        CHECK(h.p("${PeerValue}") == "42");
        CHECK(h.hooks.has_command("/peerhello"));
        REQUIRE(h.plugins->unload("CppPeer"));
        CHECK_FALSE(h.reg.has_tlo("PeerValue"));
        CHECK_FALSE(h.hooks.has_command("/peerhello"));
    }
    // Check ownership through a plain C callback before invoking wrapper callbacks.
    h.run("/cppcheckowner");
    REQUIRE(h.printed_line("[Cpp] retained 1 1"));
    h.run("/cpphello");
    CHECK(h.printed_line("[Cpp] hi /cpphello '' 1"));
}

TEST_CASE("native plugins: the SDK's C++ wrapper, capturing lambdas as commands and TLOs") {
    Host h(false, nullptr, HAILSTONE_CPP_PLUGIN);
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("CppWrapper"));
    auto only = [&](const std::string& line) {
        h.printed.clear();
        h.run(line);
        return h.printed;
    };
    using Lines = std::vector<std::string>;

    // One handler for two names: each call sees `this` and the name it was added under.
    CHECK(only("/cppgreet one two") == Lines{"[Cpp] hi /cppgreet 'one two' 1"});
    CHECK(only("/CPPHELLO") == Lines{"[Cpp] hi /cpphello '' 2"});

    // A handler that replaces or removes itself finishes its call; the next call finds the change.
    CHECK(only("/cppreplace") == Lines{"[Cpp] original"});
    CHECK(only("/cppreplace") == Lines{"[Cpp] replaced"});
    CHECK(only("/cppremoveself") == Lines{"[Cpp] removed 1"});
    CHECK_FALSE(h.hooks.has_command("/cppremoveself"));

    // An exception stays in the plugin.
    CHECK(only("/cppthrow").empty());
    CHECK(h.plugins->loaded("CppWrapper"));
    CHECK(only("/cppgreet") == Lines{"[Cpp] hi /cppgreet '' 3"});

    // TLOs: the answer, an index, an unknown member, and an answer replaced in place (any case of the name).
    CHECK(h.p("${CppWrap}") == "first");
    CHECK(h.p("${CppWrap[abc].Index}") == "abc");
    CHECK(h.p("${CppWrap.Nope}") == "NULL");
    CHECK(only("/cppretlo second") == Lines{"[Cpp] retlo 1"});
    CHECK(h.p("${CppWrap}") == "second");

    // The readers fill the size themselves.
    CHECK(only("/cppplayer") == Lines{"[Cpp] player Tester 1 spawn yes"});
    CHECK(only("/cppexists /cppgreet") == Lines{"[Cpp] exists 1"});
    CHECK(only("/cppexists sit") == Lines{"[Cpp] exists 2"});
    CHECK(only("/cppexists /nosuchcommandhere") == Lines{"[Cpp] exists 0"});

    // hs::Commands takes its commands with it; the others stay.
    CHECK(only("/cppdrop") == Lines{"[Cpp] dropped"});
    CHECK_FALSE(h.hooks.has_command("/cppgreet"));
    CHECK_FALSE(h.hooks.has_command("/cpphello"));
    CHECK(h.hooks.has_command("/cppreplace"));

    REQUIRE(h.plugins->unload("CppWrapper"));
    CHECK_FALSE(h.hooks.has_command("/cppreplace"));
    CHECK_FALSE(h.reg.has_tlo("CppWrap"));
}

TEST_CASE("native plugins: get_ability_data_bulk, its layout, truncation and the read gate") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapAll);
    h.ability_rows = {
        {mq::AbilityKind::Skill, 30, true, 0, 6000, "Kick"},
        {mq::AbilityKind::Discipline, 4498, false, 1500, 60000, "Test Discipline"},
        {mq::AbilityKind::AltAbility, 5, true, 0, 6000, "Innate Strength"},
    };
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probeabilities");
    CHECK(h.printed_line("[Probe] ability 0: kind 0, id 30, ready 1, 0 of 6000 ms, name Kick"));
    CHECK(h.printed_line("[Probe] ability 1: kind 1, id 4498, ready 0, 1500 of 60000 ms, name Test Discipline"));
    CHECK(h.printed_line("[Probe] ability 2: kind 2, id 5, ready 1, 0 of 6000 ms, name Innate Strength"));
    CHECK(h.printed_line("[Probe] abilities count 3, total 3, 138 bytes, 3 records, 0 bytes left"));

    // Whole records only: the third needs 47 bytes, 100 leaves 9 after the first two.
    h.printed.clear();
    h.run("/probeabilities 100");
    CHECK(h.printed_line("[Probe] ability 0: kind 0, id 30, ready 1, 0 of 6000 ms, name Kick"));
    CHECK(h.printed_line("[Probe] ability 1: kind 1, id 4498, ready 0, 1500 of 60000 ms, name Test Discipline"));
    CHECK_FALSE(h.printed_line("[Probe] ability 2: kind 2, id 5, ready 1, 0 of 6000 ms, name Innate Strength"));
    CHECK(h.printed_line("[Probe] abilities count 2, total 3, 91 bytes, 2 records, 0 bytes left"));
    CHECK(h.printed_line("[Probe] abilities past the end 0"));
    h.printed.clear();
    h.run("/probeabilities 8"); // the header alone
    CHECK(h.printed_line("[Probe] abilities count 0, total 3, 8 bytes, 0 records, 0 bytes left"));
    h.printed.clear();
    h.run("/probeabilities 7"); // below the header
    CHECK(h.printed_line("[Probe] abilities 0 bytes"));
    CHECK(h.printed_line("[Probe] abilities past the end 0"));

    // Nothing to list: the header alone, count 0 and total 0.
    Host empty(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    empty.approve(plugin::kCapAll);
    REQUIRE(empty.plugins->load("HostProbe"));
    empty.run("/probeabilities");
    CHECK(empty.printed_line("[Probe] abilities count 0, total 0, 8 bytes, 0 records, 0 bytes left"));

    // Without read: 0 bytes, and the denial said once.
    Host denied(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    denied.approve(plugin::kCapAll & ~plugin::kCapRead);
    REQUIRE(denied.plugins->load("HostProbe"));
    denied.run("/probeabilities");
    CHECK(denied.printed_line("[Probe] abilities 0 bytes"));
    CHECK(denied.printed_line("[Plugin] HostProbe: get_ability_data_bulk needs the server's 'read' permission"));

    // No game connection at all (the login screen): the header alone, count and total 0, as get_avail_aa_data_bulk
    // and get_avail_disc_data_bulk; the rows are not asked for.
    Host disconnected(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    disconnected.approve(plugin::kCapAll);
    disconnected.ability_rows = {{mq::AbilityKind::Skill, 30, true, 0, 6000, "Kick"}};
    REQUIRE(disconnected.plugins->load("HostProbe"));
    auto conn = std::move(disconnected.world.conn);
    disconnected.run("/probeabilities");
    CHECK(disconnected.printed_line("[Probe] abilities count 0, total 0, 8 bytes, 0 records, 0 bytes left"));
    disconnected.printed.clear();
    disconnected.run("/probeabilities 7"); // below the header: nothing written
    CHECK(disconnected.printed_line("[Probe] abilities 0 bytes"));
    CHECK(disconnected.printed_line("[Probe] abilities past the end 0"));
    disconnected.world.conn = std::move(conn);
}

TEST_CASE("native plugins: one whose dependency does not run waits, told once unless asked for by name") {
    Host h;
    h.approve(plugin::kCapRead);
    int asked = 0;
    bool waiting = true;
    h.blocked = [&](std::string_view name, bool& fresh) -> std::string {
        CHECK(name == "MQ2Example");
        fresh = ++asked == 1;
        return waiting ? "needs buffcore, which is not running" : "";
    };
    std::string why;
    CHECK_FALSE(h.plugins->load("MQ2Example", &why));
    CHECK(why == "MQ2Example waits: it needs buffcore, which is not running");
    CHECK(h.printed_line("[Plugin] MQ2Example waits: it needs buffcore, which is not running"));
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    // The player asks again: told again, though it is not fresh.
    h.printed.clear();
    CHECK_FALSE(h.plugins->load("MQ2Example"));
    CHECK(h.printed_line("[Plugin] MQ2Example waits: it needs buffcore, which is not running"));
    // The rules' own load is quiet once told.
    h.printed.clear();
    h.plugins->policy_changed({"*"});
    CHECK_FALSE(h.plugins->loaded("MQ2Example"));
    CHECK_FALSE(h.printed_line("[Plugin] MQ2Example waits: it needs buffcore, which is not running"));
    waiting = false;
    h.plugins->policy_changed({"*"});
    CHECK(h.plugins->loaded("MQ2Example"));
}

TEST_CASE("native plugins: a host asks about its hosted add-ons and reports them running") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands);
    std::vector<std::string> asked;
    h.hosted_status = [&](std::string_view host, std::string_view slot, std::string_view name, std::string& why) {
        asked.push_back(std::string(host) + ' ' + std::string(slot) + ' ' + std::string(name));
        if (name == "e3") return 1;
        if (name == "off") {
            why = "it is switched off in Add-ons, and this reason is longer than the plugin's buffer of 64";
            return 2;
        }
        return 0;
    };
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probehosted apps e3");
    CHECK(h.printed_line("[Probe] hosted 1 '' null -1"));
    REQUIRE(asked.size() == 1);
    CHECK(asked[0] == "HostProbe apps e3"); // the host is the calling plugin, by its own name
    h.run("/probehosted apps off");
    // The reason is cut to the buffer, NUL-terminated.
    CHECK(h.printed_line("[Probe] hosted 2 'it is switched off in Add-ons, and this reason is longer than t' null -1"));
    h.run("/probehosted apps byhand");
    CHECK(h.printed_line("[Probe] hosted 0 '' null -1"));
    h.run("/probehosted apps " + std::string(40, 'a')); // longer than any add-on's name: not asked
    CHECK(h.printed_line("[Probe] hosted -1 'x' null -1"));
    CHECK(asked.size() == 3);

    h.run("/probehostedrun apps e3 1");
    CHECK(h.printed_line("[Probe] hosted run 1"));
    h.run("/probehostedrun apps taken 1");
    CHECK(h.printed_line("[Probe] hosted run 0"));
    h.run("/probehostedrun apps e3 0");
    CHECK(h.hosted_reports == std::vector<std::string>{"HostProbe apps e3 1", "HostProbe apps taken 1", "HostProbe apps e3 0"});
    // Unloading it tells the app, so nothing it reported runs on.
    REQUIRE(h.plugins->unload("HostProbe"));
    CHECK(std::find(h.unloaded.begin(), h.unloaded.end(), "HostProbe") != h.unloaded.end());
}

TEST_CASE("native plugins: addon_version says which add-on runs, and its version") {
    Host h(false, nullptr, HAILSTONE_PROBE_PLUGIN);
    h.approve(plugin::kCapCommands);
    h.addon_version = [](std::string_view name) -> std::optional<std::string> {
        if (name == "buffcore") return std::string("1.2.0");
        if (name == "byhand") return std::string();
        return std::nullopt;
    };
    REQUIRE(h.plugins->load("HostProbe"));
    h.run("/probeaddon buffcore");
    CHECK(h.printed_line("[Probe] addon 1 '1.2' 1 '1.2.0' null 0"));
    h.run("/probeaddon byhand");
    CHECK(h.printed_line("[Probe] addon 1 '' 1 '' null 0"));
    h.run("/probeaddon nothere");
    CHECK(h.printed_line("[Probe] addon 0 '' 0 '' null 0"));
    h.run("/probeaddon " + std::string(40, 'a')); // longer than any add-on's name
    CHECK(h.printed_line("[Probe] addon 0 '' 0 '' null 0"));
}

TEST_CASE("native plugins: callback timings belong to the loaded instance") {
    Host h;
    h.approve(plugin::kCapAll);
    REQUIRE(h.plugins->load("MQ2Example"));
    h.hooks.pulse();
    CHECK(h.plugins->callback_profile("MQ2Example").calls == 0);
    h.plugins->profile_callbacks(true);
    h.hooks.pulse();
    const auto stats = h.plugins->callback_profile("MQ2Example");
    REQUIRE(stats.calls > 0);
    CHECK(stats.total_us >= stats.peak_us);
    h.plugins->profile_callbacks(false);
    h.hooks.pulse();
    CHECK(h.plugins->callback_profile("MQ2Example").calls == stats.calls);
    REQUIRE(h.plugins->unload("MQ2Example"));
    REQUIRE(h.plugins->load("MQ2Example"));
    CHECK(h.plugins->callback_profile("MQ2Example").calls == 0);
}
