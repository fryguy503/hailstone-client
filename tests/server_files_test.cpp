// net/server_files.h and net/server_files_packets.h: the server's client files, brought into a profile's folder.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include "core/file_writer.h"
#include "core/sha256.h"
#include "mock_server/harness.h"
#include "mq/commands.h"
#include "mq/parse.h"
#include "net/player_packets.h"
#include "net/server_files.h"
#include "net/server_files_packets.h"
#include "net/settings_packets.h"
#include "net/tribute_packets.h"
#include "net/zone_packets.h"
#include "scratch_dir.h"
#include "server_files_fixture.h"

namespace fs = std::filesystem;
using namespace hailstone;
using net::ServerFileSync;
using namespace std::chrono_literals;

namespace {
struct TempDir {
    fs::path path;
    explicit TempDir(const char* tag) {
        auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / (std::string("hailstone_srvfiles_") + tag + "_" + std::to_string(stamp));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

using FakeServer = test::FakeServerFiles;

// Runs a sync against the fake server until it finishes.
// `hashed`: set when the sync hashed files on disk.
// `begin`: false for a sync the test started itself.
void drive(ServerFileSync& sync, FakeServer& server, bool* hashed = nullptr, bool begin = true) {
    auto now = ServerFileSync::Clock::now();
    if (begin) sync.start(now);
    for (int steps = 0; !sync.finished() && steps < 100000; ++steps) {
        if (server.replies.empty() && sync.hashing()) {
            REQUIRE(sync.wait_for_disk(std::chrono::seconds(30))); // the file thread's hashing, not a silent server
            sync.update(now);
            continue;
        }
        if (server.replies.empty()) {
            now += std::chrono::seconds(10);
            sync.update(now);
            continue;
        }
        auto p = server.replies.front();
        server.replies.pop_front();
        auto reply = net::decode_server_files(p);
        REQUIRE(reply);
        sync.handle(*reply, now);
    }
    if (hashed) *hashed = sync.bytes_hashed() > 0;
}

ServerFileSync::State run(const fs::path& profile, FakeServer& server, bool* changed = nullptr,
                          ServerFileSync::Limits limits = {}, std::string* error = nullptr) {
    ServerFileSync sync(profile, [&](net::AppPacket p) { server.receive(p); }, limits);
    drive(sync, server);
    if (changed) *changed = sync.changed();
    if (error) *error = sync.error();
    return sync.state();
}

using test::serve_files;
} // namespace

TEST_CASE("UCS add-ons: ordinary chat command restrictions also apply to add-on channels") {
    test::ScratchDir profile("ucs_commands");
    plugin::Hooks hooks;
    auto options = test::quick_options();
    options.server_files_dir = profile.path();
    options.hooks = &hooks;
    test::Rig rig(test::MockConfig::standard(), options);
    FakeServer files;
    SUBCASE("chat is blocked") { files.files["hailstone.cfg"] = "[commands]\nblock=/chat\n"; }
    SUBCASE("joining is blocked") { files.files["hailstone.cfg"] = "[commands]\nblock=/join\n"; }
    serve_files(rig, files);
    REQUIRE(rig.to_zone());
    hooks.on_ucs(hooks.new_owner("healers"), [](auto, auto, auto) {}, "Raid42");
    CHECK(rig.conn.ucs_status("Raid42") == "disabled");
    CHECK(rig.conn.ucs_send("test", "hello", "Raid42") == "disabled");
}

TEST_CASE("server files: command policy denies actual dispatch after aliases, rewrites and wrappers") {
    test::ScratchDir profile("server_command_policy");
    plugin::Hooks hooks;
    auto options = test::quick_options();
    options.hooks = &hooks;
    options.server_files_dir = profile.path();
    test::Rig rig(test::MockConfig::standard(), options);
    FakeServer files;
    files.files["hailstone.cfg"] = R"(
[commands]
block = /face, /who, /say, /finditem, /raidnotes, /invoke
blocked_message = "Ask a GM in #Support; mention %T."
)";
    serve_files(rig, files);

    mq::Registry registry;
    mq::register_game_tlos(registry);
    mq::Context context;
    context.conn = &rig.conn;
    context.registry = &registry;
    int window_actions = 0;
    context.window_act = [&](std::string_view, std::string_view, std::string_view) {
        ++window_actions;
        return true;
    };
    mq::CommandEnv command_env;
    command_env.hooks = &hooks;
    command_env.registry = &registry;
    command_env.context = [&]() -> const mq::Context& { return context; };
    command_env.run = [&](const std::string& line) { rig.conn.send_command(line); };
    command_env.allow_server_command = [&](std::string_view name) { return rig.conn.allow_server_command(name); };
    int face = 0, facepick = 0, finditem = 0, addon = 0;
    command_env.face = [&](double, bool) { ++face; };
    auto mq_commands = std::make_unique<mq::Commands>(std::move(command_env));
    auto rewriter = hooks.new_owner("rewrite");
    hooks.on_command_line(rewriter, [](std::string& line) {
        if (line == "rewrite this") line = "/FACE heading 120";
        return plugin::Flow::Continue;
    });
    auto guest = hooks.new_guest("add-on");
    REQUIRE(hooks.add_command(guest, "/raidnotes", [&](std::string_view) { ++addon; }));
    rig.conn.set_client_commands([&](std::string_view command, const std::string&) {
        if (command == "Cmd_facepick") { ++facepick; return true; }
        if (command == "Hailstone_finditem") { ++finditem; return true; }
        return false;
    });
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.server_rules());
    REQUIRE(rig.conn.server_rules()->commands.enabled);
    rig.chat();

    const std::string notice = "Ask a GM in #Support; mention %T.";
    for (const char* line : {"/FACE heading 120", "rewrite this", "/docommand /face heading 120",
                             "/squelch /face heading 120", "/noparse /face heading 120", "/wh",
                             "'a blocked say shortcut", "/advi search", "/raidnotes"}) {
        CAPTURE(line);
        rig.conn.send_command(line);
        CHECK(test::has_line(rig.chat(), notice));
    }
    {
        // Add-ons pass the command through their own capability checks and then the same server policy.
        plugin::CallerScope scope(plugin::kCapCommands | plugin::kCapMove, "script");
        rig.conn.send_command("/docommand /face heading 120");
        CHECK(test::has_line(rig.chat(), notice));
        rig.conn.send_command("/raidnotes");
        CHECK(test::has_line(rig.chat(), notice));
    }
    CHECK(face == 0);
    CHECK(facepick == 0);
    CHECK(finditem == 0);
    CHECK(addon == 0);

    // A Window method runs as its expression is evaluated. The command must be allowed even before expansion.
    for (const char* line : {"/invoke ${Window[InventoryWindow].DoOpen}",
                             "/docommand /squelch /INVOKE ${Window[InventoryWindow].DoOpen}",
                             "/docommand /timed 1 /invoke ${Window[InventoryWindow].DoOpen}",
                             "${If[1,/invoke,/echo]} ${Window[InventoryWindow].DoOpen}",
                             "/wh ${Window[InventoryWindow].DoOpen}",
                             "/advi\t${Window[InventoryWindow].DoOpen}",
                             "'${Window[InventoryWindow].DoOpen}",
                             "/invoke${Window[InventoryWindow].DoOpen}",
                             "/docommand\t/invoke ${Window[InventoryWindow].DoOpen}",
                             "/docommand /invoke${Window[InventoryWindow].DoOpen}",
                             // Plain text is said: /say is blocked, so its ${...} does not run.
                             "plain text ${Window[InventoryWindow].DoOpen}",
                             "/docommand plain text ${Window[InventoryWindow].DoOpen}"}) {
        CAPTURE(line);
        rig.conn.send_command(line);
        // rig.chat() drains the queue: one notice for this line, not one left from an earlier one.
        const auto lines = rig.chat();
        CHECK(std::count_if(lines.begin(), lines.end(), [&](const net::ChatEvent& e) { return e.text == notice; }) == 1);
        CHECK(window_actions == 0);
    }
    {
        plugin::CallerScope scope(plugin::kCapRead | plugin::kCapActions, "script");
        rig.conn.send_command("/invoke ${Window[InventoryWindow].DoOpen}");
        CHECK(test::has_line(rig.chat(), notice));
        CHECK(window_actions == 0);
    }
    rig.conn.send_command("/docommand /echo ${Window[InventoryWindow].DoOpen}");
    CHECK(window_actions == 1);

    // A blocked extension cannot turn into a different command when its hook is absent.
    mq_commands.reset();
    rig.conn.send_command("/face");
    CHECK(test::has_line(rig.chat(), notice));
    CHECK(facepick == 0);
    rig.conn.send_command("/facepick");
    CHECK(facepick == 1);

    // Plain chat is said, so the /say rule holds it too; EQEmu's own # commands still go to the server.
    rig.conn.send_command("ordinary chat");
    CHECK(test::has_line(rig.chat(), notice));
    rig.conn.send_command("#help");
    REQUIRE(rig.until([&] {
        for (const auto& packet : rig.server.zone_log)
            if (auto msg = net::decode_channel_message(packet); msg && msg->message == "#help") return true;
        return false;
    }));
    for (const auto& packet : rig.server.zone_log)
        if (auto msg = net::decode_channel_message(packet)) CHECK(msg->message != "ordinary chat");
}

TEST_CASE("server files: plain chat goes to say while /say is allowed") {
    test::ScratchDir profile("server_command_plain_say");
    auto options = test::quick_options();
    options.server_files_dir = profile.path();
    test::Rig rig(test::MockConfig::standard(), options);
    FakeServer files;
    files.files["hailstone.cfg"] = "[commands]\nblock = /face\n";
    serve_files(rig, files);
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.server_rules());
    REQUIRE(rig.conn.server_rules()->commands.enabled);
    rig.chat();
    rig.conn.send_command("ordinary chat");
    REQUIRE(rig.until([&] {
        for (const auto& packet : rig.server.zone_log)
            if (auto msg = net::decode_channel_message(packet); msg && msg->message == "ordinary chat") return true;
        return false;
    }));
}

TEST_CASE("server files: the current server can refuse Hailstone before zone entry") {
    test::ScratchDir profile("server_client_opt_out");
    auto options = test::quick_options();
    options.server_files_dir = profile.path();

    FakeServer files;
    files.files["hailstone.cfg"] = "[client]\ndeny = on\n";
    {
        test::Rig rig(test::MockConfig::standard(), options);
        serve_files(rig, files);
        REQUIRE(rig.to_character_select());
        rig.conn.enter_world("Gennro");
        REQUIRE(rig.until_state(net::ConnectionState::Disconnected));
        CHECK(rig.conn.error() == "This server does not allow Hailstone. Please contact the server owner.");
        CHECK_FALSE(rig.conn.link_death());
        CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::ZoneEntry) == 1);
        CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::ReqClientSpawn) == 0);
        CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::ClientReady) == 0);
    }
    const auto cfg = profile.path() / "hailstone.cfg";
    REQUIRE(read(cfg) == files.files.at("hailstone.cfg"));

    FakeServer updated_files;
    updated_files.files["hailstone.cfg"] = "[client]\ndeny = off\n";
    SUBCASE("the operator enables Hailstone again") {
        test::Rig rig(test::MockConfig::standard(), options);
        serve_files(rig, updated_files);
        REQUIRE(rig.to_zone());
        CHECK(rig.conn.error().empty());
        CHECK(read(cfg) == updated_files.files.at("hailstone.cfg"));
    }
    SUBCASE("a server without a cfg allows Hailstone") {
        FakeServer no_policy;
        test::Rig rig(test::MockConfig::standard(), options);
        serve_files(rig, no_policy);
        REQUIRE(rig.to_zone());
        CHECK(rig.conn.error().empty());
        CHECK_FALSE(fs::exists(cfg));
    }
    SUBCASE("a failed transfer allows Hailstone, though an earlier refusal stays cached") {
        updated_files.damage = true;
        test::Rig rig(test::MockConfig::standard(), options);
        serve_files(rig, updated_files);
        REQUIRE(rig.to_zone());
        CHECK(rig.conn.error().empty());
        CHECK(updated_files.pieces == 1);
        CHECK(read(cfg) == files.files.at("hailstone.cfg"));
    }
    SUBCASE("an edited cache with the same size cannot override the server's refusal") {
        write(cfg, "[client]\ndeny = no\n");
        const auto downloaded = files.pieces;
        test::Rig rig(test::MockConfig::standard(), options);
        serve_files(rig, files);
        REQUIRE(rig.to_character_select());
        rig.conn.enter_world("Gennro");
        REQUIRE(rig.until_state(net::ConnectionState::Disconnected));
        CHECK(rig.conn.error() == "This server does not allow Hailstone. Please contact the server owner.");
        CHECK(files.pieces == downloaded + 1);
        CHECK(read(cfg) == files.files.at("hailstone.cfg"));
    }
}

TEST_CASE("server files: an active download is outside the zone admission deadline") {
    using namespace std::chrono_literals;
    test::ScratchDir cache("zone_sync_wait");
    test::ManualClock clock;
    FakeServer files;
    files.files["hailstone.cfg"] = "[client]\ndeny = off\n";
    plugin::Hooks hooks;
    std::optional<net::AppPacket> chunk;
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::In, net::kOpHsFiles,
                    [&](net::AppPacket& packet) {
                        if (!files.pieces || chunk) return plugin::Flow::Continue;
                        chunk = packet;
                        return plugin::Flow::Drop;
                    });
    auto options = test::quick_options();
    options.session.clock = clock.source();
    options.session.service_interval = 0ms;
    options.hooks = &hooks;
    options.server_access_dir = cache.path();
    test::Rig rig(test::MockConfig::standard(), options);
    serve_files(rig, files);
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until([&] { return chunk && rig.server.zone.unacked() == 0; }));
    REQUIRE(rig.conn.server_files_download());
    REQUIRE(rig.conn.server_files_download()->state() == ServerFileSync::State::Downloading);
    // Advance the admission clock alone. File sync has its own retry and silence limits.
    clock.hold();
    for (int i = 0; i < 4; ++i) {
        clock.advance(60s);
        rig.server.zone.send_keepalive();
        rig.step();
        REQUIRE(rig.conn.state() == net::ConnectionState::ZoneEntering);
    }
    rig.server.zone.send_reliable(*chunk);
    REQUIRE(rig.until_state(net::ConnectionState::InZone));
    CHECK(read(cache.path() / "hailstone.cfg") == files.files.at("hailstone.cfg"));
}

TEST_CASE("server files: access-only sync checks hailstone.cfg without downloading assets") {
    bool allowed = true;
    SUBCASE("allowed") {}
    SUBCASE("denied") { allowed = false; }

    test::ScratchDir cache("server_access_only");
    auto options = test::quick_options();
    options.server_access_dir = cache.path();
    FakeServer files;
    files.files["hailstone.cfg"] = allowed ? "[client]\ndeny = off\n" : "[client]\ndeny = on\n";
    files.files["graphics.txt"] = "unrelated server asset";

    test::Rig rig(test::MockConfig::standard(), options);
    serve_files(rig, files);
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until_state(allowed ? net::ConnectionState::InZone : net::ConnectionState::Disconnected));
    CHECK(files.pieces == 1);
    CHECK_FALSE(fs::exists(cache.path() / "assets"));
    if (allowed) {
        CHECK(rig.conn.error().empty());
        const auto& rules = rig.conn.server_rules();
        REQUIRE(rules);
        CHECK_FALSE(rules->configured);
    } else {
        CHECK(rig.conn.error() == "This server does not allow Hailstone. Please contact the server owner.");
    }
}

TEST_CASE("server files: access-only sync refuses a hailstone.cfg over its bound") {
    test::ScratchDir cache("server_access_bound");
    auto options = test::quick_options();
    options.server_access_dir = cache.path();
    FakeServer files;
    std::string cfg = "[client]\ndeny = on\n";
    cfg.append(ServerFileSync::kConfigOnlyMaxBytes, ';');
    files.files["hailstone.cfg"] = cfg;

    test::Rig rig(test::MockConfig::standard(), options);
    serve_files(rig, files);
    REQUIRE(rig.to_zone());
    CHECK(rig.conn.error().empty());
    CHECK(files.pieces == 0);
    CHECK_FALSE(fs::exists(cache.path() / "hailstone.cfg"));
}

TEST_CASE("server files: command policy also applies to a transient login") {
    test::ScratchDir cache("transient_command_policy");
    auto options = test::quick_options();
    options.server_access_dir = cache.path();
    FakeServer files;
    files.files["hailstone.cfg"] = "[commands]\nblock = /who\nblocked_message = Ask the admin.\n[assets]\nplayer = off\n";
    files.files["graphics.txt"] = "unrelated server asset";

    test::Rig rig(test::MockConfig::standard(), options);
    serve_files(rig, files);
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.server_rules());
    CHECK_FALSE(rig.conn.server_rules()->configured);
    CHECK(rig.conn.server_rules()->player_assets);
    CHECK(files.pieces == 1);
    rig.conn.send_command("/WH");
    CHECK(test::has_line(rig.chat(), "Ask the admin."));
}

TEST_CASE("server files: the client Fast Camp rule applies to saved profiles and transient logins") {
    for (const bool persistent : {false, true}) {
        CAPTURE(persistent);
        test::ScratchDir cache("server_fast_camp");
        auto options = test::quick_options();
        if (persistent) options.server_files_dir = cache.path();
        else options.server_access_dir = cache.path();
        FakeServer files;
        files.files["hailstone.cfg"] = "[camping]\nclient_fast_camp = off\n";
        test::Rig rig(test::MockConfig::standard(), options);
        serve_files(rig, files);
        REQUIRE(rig.to_zone());
        rig.conn.set_fast_camp(true);
        REQUIRE(rig.conn.client_fast_camp_blocked());
        rig.conn.camp();
        REQUIRE(rig.until([&] { return rig.server.camp_requests == 1; }));
        // A server add-on can still send a popup answer through its zone packet service.
        rig.conn.send_zone_packet(net::encode_popup_response(0, 901));
        REQUIRE(rig.until([&] { return test::MockEqServer::count(rig.server.zone_log, net::Op::PopupResponse) == 1; }));
        CHECK(rig.conn.state() == net::ConnectionState::Camping);
        CHECK(rig.server.logouts == 0);
        CHECK(rig.conn.fast_camp());
    }
}

TEST_CASE("server files: TLO policy applies to both saved profiles and transient logins") {
    for (const bool persistent : {false, true}) {
        CAPTURE(persistent);
        test::ScratchDir cache("server_tlo_policy");
        auto options = test::quick_options();
        if (persistent) options.server_files_dir = cache.path();
        else options.server_access_dir = cache.path();
        FakeServer files;
        files.files["hailstone.cfg"] = "[tlos]\ndefault = deny\nallow = Me, Math\nblock = NearestSpawn\n";
        files.files["graphics.txt"] = "unrelated server asset";
        test::Rig rig(test::MockConfig::standard(), options);
        serve_files(rig, files);
        REQUIRE(rig.to_zone());
        REQUIRE(rig.conn.server_rules());
        CHECK(rig.conn.server_rules()->configured == persistent);
        CHECK(files.pieces == (persistent ? 2 : 1));

        mq::Registry registry;
        mq::register_game_tlos(registry);
        mq::Context ctx{};
        ctx.conn = &rig.conn;
        ctx.registry = &registry;
        CHECK(mq::parse_macro_data(ctx, "${mAtH.Calc[2+3]} ${SpawnCount[npc]} ${NEARESTSPAWN[npc].ID}") ==
              "5.00 NULL NULL");
        CHECK_FALSE(registry.tlo(ctx, "Me").is_nil());
    }
}

TEST_CASE("server files: GM command policy needs current EQEmu account status") {
    test::ScratchDir cache("gm_command_policy");
    test::ManualClock clock;
    plugin::Hooks hooks;
    int runs = 0;
    REQUIRE(hooks.add_command(hooks.new_guest("test addon"), "/exampleaddon", [&](std::string_view) { ++runs; }));
    auto options = test::quick_options();
    options.server_access_dir = cache.path();
    options.session.clock = clock.source();
    options.hooks = &hooks;
    int settings_seen = 0;
    options.zone_packet_tap = [&](const net::AppPacket& packet) {
        if (packet.opcode == net::kOpHailstoneSettings) ++settings_seen;
    };
    FakeServer files;
    files.files["hailstone.cfg"] = "[commands]\ngm = /exampleaddon:200\nblocked_message = GM status required.\n";

    test::Rig rig(test::MockConfig::standard(), options);
    serve_files(rig, files);
    REQUIRE(rig.to_zone());
    (void)rig.chat();
    auto apply_rank = [&](std::optional<std::uint16_t> rank) {
        const int expected = settings_seen + 1;
        rig.server.zone.send_reliable(net::encode(net::HailstoneSettings{0, rank}));
        return rig.until([&] { return settings_seen == expected; });
    };
    auto requests = [&] {
        return std::count_if(rig.server.zone_log.begin(), rig.server.zone_log.end(), [](const net::AppPacket& packet) {
            return packet.opcode == net::kOpHailstoneSettingsRequest;
        });
    };
    // One while the login waits for the file list (is the script there?), one at the zone-in.
    REQUIRE(rig.until([&] { return requests() == 2; }));
    REQUIRE(apply_rank(std::nullopt)); // Legacy replies carry no rank.
    rig.conn.send_command("/exampleaddon");
    CHECK(runs == 0);
    CHECK(test::has_line(rig.chat(), "GM status required."));
    REQUIRE(apply_rank(199));
    rig.conn.send_command("/exampleaddon");
    CHECK(runs == 0);
    REQUIRE(apply_rank(200));
    rig.conn.send_command("/EXAMPLEADDON");
    CHECK(runs == 1);
    REQUIRE(apply_rank(150)); // The next status from the zone supersedes the old value.
    rig.conn.send_command("/exampleaddon");
    CHECK(runs == 1);
    REQUIRE(apply_rank(250));
    clock.hold();
    clock.advance(std::chrono::seconds(31));
    REQUIRE(rig.until([&] { return requests() == 3; }));
    rig.conn.send_command("/exampleaddon");
    CHECK(runs == 2);
    clock.advance(std::chrono::seconds(30));
    REQUIRE(rig.until([&] { return requests() == 4; }));
    rig.conn.send_command("/exampleaddon");
    CHECK(runs == 2);
}

namespace {
// A zone's answers while the client is connecting, each request answered in the order it came: the script's (the file
// list and the settings, `script`), then EQEmu's own (the tributes, `tributes`).
struct ConnectingZone {
    FakeServer files;
    bool script = false;
    bool tributes = true;
    bool hold_list = false; // the script's list is kept back until this is false; the rest is answered
    std::size_t next = 0;
    std::deque<net::AppPacket> held;

    void step(test::MockEqServer& server) {
        while (next < server.zone_log.size()) {
            const net::AppPacket request = server.zone_log[next++];
            if (request.opcode == net::kOpHsFilesRequest) {
                if (script) files.receive(request);
                while (!files.replies.empty()) {
                    held.push_back(files.replies.front());
                    files.replies.pop_front();
                }
                send_held(server);
            } else if (request.opcode == net::kOpHailstoneSettingsRequest) {
                if (script) server.zone.send_reliable(net::encode(net::HailstoneSettings{}));
            } else if (tributes && net::from_wire(request.opcode) == net::Op::SendTributes) {
                net::TributeAbility tribute;
                tribute.id = 1;
                tribute.name = "A tribute";
                server.zone.send_reliable(net::encode(tribute));
            }
        }
        send_held(server);
    }
    void send_held(test::MockEqServer& server) {
        if (hold_list) return;
        while (!held.empty()) {
            server.zone.send_reliable(held.front());
            held.pop_front();
        }
    }
};

void serve(test::Rig& rig, ConnectingZone& zone) {
    rig.on_step = [&rig, &zone] { zone.step(rig.server); };
}

std::size_t count_raw(const test::Rig& rig, std::uint16_t opcode) {
    return static_cast<std::size_t>(std::ranges::count(rig.server.zone_log, opcode, &net::AppPacket::opcode));
}

// Well under ServerFileSync::kListTimeout, and far above what the mock's zone-in takes.
constexpr std::chrono::milliseconds kNoWait{2500};
} // namespace

TEST_CASE("server files: a login does not wait on a server without the script") {
    for (const bool saved : {true, false}) {
        CAPTURE(saved);
        test::ScratchDir profile("no_script_login");
        auto options = test::quick_options();
        (saved ? options.server_files_dir : options.server_access_dir) = profile.path();
        // The second login is as the first: nothing is remembered of a server that has no files.
        for (int login = 0; login < 2; ++login) {
            CAPTURE(login);
            ConnectingZone zone;
            test::Rig rig(test::MockConfig::standard(), options);
            serve(rig, zone);
            REQUIRE(rig.to_character_select());
            rig.conn.enter_world("Gennro");
            REQUIRE(rig.until_state(net::ConnectionState::InZone, kNoWait));
            CHECK(count_raw(rig, net::kOpHsFilesRequest) == 1);
            CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::SendTributes) == 1);
            CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::RequestGuildTributes) == 1);
            CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::ReqClientSpawn) == 1);
            CHECK(rig.conn.tribute().abilities.size() == 1);
            REQUIRE(rig.conn.server_rules());
            CHECK_FALSE(rig.conn.server_rules()->provisional);
            CHECK_FALSE(fs::exists(profile.path() / "server_files.txt"));
        }
    }
}

TEST_CASE("server files: a login still waits when nothing shows that the script is absent") {
    test::ScratchDir profile("no_script_unknown");
    auto options = test::quick_options();
    options.server_files_dir = profile.path();
    auto config = test::MockConfig::standard();
    ConnectingZone zone;
    SUBCASE("a server that has no tributes") { zone.tributes = false; }
    SUBCASE("a world with Hailstone's handshake") {
        config.hailstone_hello = net::ServerHello{.protocol = 1, .min_client_protocol = 1};
    }
    SUBCASE("a server that sent files before") { write(profile.path() / "server_files.txt", ""); }
    test::Rig rig(config, options);
    serve(rig, zone);
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until([&] { return count_raw(rig, net::kOpHsFilesRequest) == 1; }));
    rig.run_for(500ms);
    CHECK(rig.conn.server_files_download());
    CHECK(rig.conn.state() == net::ConnectionState::ZoneEntering);
    CHECK_FALSE(rig.conn.take_zone_to_load());
}

TEST_CASE("server files: the script's files come before the zone, in time, late or in parts") {
    test::ScratchDir profile("script_login");
    auto options = test::quick_options();
    options.server_files_dir = profile.path();
    ConnectingZone zone;
    zone.script = true;
    zone.files.files["hailstone.cfg"] = "[commands]\nblock = /who\n";
    zone.files.files["spells_us.txt"] = "the server's spells";
    zone.files.files["graphics.txt"] = "the server's graphics";
    SUBCASE("in time, a page at a time") { zone.files.page = 1; }
    SUBCASE("the list after the other answers") { zone.hold_list = true; }
    SUBCASE("half: a piece is asked for again") { zone.files.drop = {2}; }
    test::Rig rig(test::MockConfig::standard(), options);
    serve(rig, zone);
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world("Gennro");
    if (zone.hold_list) {
        REQUIRE(rig.until([&] { return !rig.conn.tribute().abilities.empty(); }));
        rig.run_for(100ms);
        CHECK(rig.conn.server_files_download());
        CHECK_FALSE(rig.conn.take_zone_to_load());
        CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::ReqClientSpawn) == 0);
        zone.hold_list = false;
    }
    REQUIRE(rig.until_state(net::ConnectionState::InZone));
    CHECK(read(profile.path() / "assets/spells_us.txt") == "the server's spells");
    CHECK(read(profile.path() / "assets/graphics.txt") == "the server's graphics");
    CHECK(rig.conn.take_server_files_changed());
    REQUIRE(rig.conn.server_rules());
    CHECK(rig.conn.server_rules()->commands.enabled);
    CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::SendTributes) == 1);
}

TEST_CASE("server files: the script answers that it has none") {
    test::ScratchDir profile("script_no_files");
    auto options = test::quick_options();
    options.server_files_dir = profile.path();
    ConnectingZone zone;
    zone.script = true;
    test::Rig rig(test::MockConfig::standard(), options);
    serve(rig, zone);
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until_state(net::ConnectionState::InZone, kNoWait));
    CHECK_FALSE(rig.conn.take_server_files_changed());
}

TEST_CASE("server files: a list that comes after the wait is remembered for the next login") {
    TempDir dir("late_list");
    FakeServer server;
    server.files["spells_us.txt"] = "the server's spells";
    const auto now = ServerFileSync::Clock::now();
    ServerFileSync sync(dir.path / "profile", [&](net::AppPacket p) { server.receive(p); });
    sync.start(now);
    REQUIRE(sync.may_end_early());
    sync.end_unanswered();
    REQUIRE(sync.finished());
    CHECK_FALSE(sync.may_end_early());
    REQUIRE(server.replies.size() == 1);
    const auto late = net::decode_server_files(server.replies.front());
    server.replies.clear();
    REQUIRE(late);
    sync.note_late(*late);
    CHECK(sync.state() == ServerFileSync::State::NoAnswer);
    CHECK_FALSE(fs::exists(dir.path / "profile/assets/spells_us.txt"));

    // The next login: the longer wait of a known server, and the files.
    ServerFileSync next(dir.path / "profile", [&](net::AppPacket p) { server.receive(p); });
    next.start(now);
    CHECK_FALSE(next.may_end_early());
    next.update(now + ServerFileSync::kListTimeout + std::chrono::seconds(1));
    CHECK_FALSE(next.finished());
    drive(next, server, nullptr, false);
    CHECK(next.state() == ServerFileSync::State::Done);
    CHECK(read(dir.path / "profile/assets/spells_us.txt") == "the server's spells");
}

TEST_CASE("server files: a list that comes in play makes the next login wait for it") {
    test::ScratchDir profile("late_list_login");
    auto options = test::quick_options();
    options.server_files_dir = profile.path();
    {
        ConnectingZone zone; // answers the tributes alone, so the wait ends early
        test::Rig rig(test::MockConfig::standard(), options);
        serve(rig, zone);
        REQUIRE(rig.to_character_select());
        rig.conn.enter_world("Gennro");
        REQUIRE(rig.until_state(net::ConnectionState::InZone, kNoWait));
        CHECK_FALSE(fs::exists(profile.path() / "server_files.txt"));
        net::ServerFilesPage page{1, 1, 0, {{4, sha256("abcd"), "spells_us.txt"}}};
        rig.server.zone.send_reliable(net::encode(page));
        REQUIRE(rig.until([&] {
            core::file_writer().settle(profile.path() / "server_files.txt");
            return fs::exists(profile.path() / "server_files.txt");
        }));
        CHECK_FALSE(rig.conn.take_server_files_changed());
    }
    ServerFileSync next(profile.path(), [](net::AppPacket) {});
    next.start(ServerFileSync::Clock::now());
    CHECK_FALSE(next.may_end_early());
}

TEST_CASE("server files: packets round trip") {
    net::ServerFilesPage page{3, 5, 1, {{4, sha256("abcd"), "Resources/SkillCaps.txt"}}};
    auto p = net::encode(page);
    CHECK(p.opcode == 0x1435);
    auto d = net::decode_server_files(p);
    REQUIRE(d);
    const auto& got = std::get<net::ServerFilesPage>(*d);
    CHECK(got.list_id == 3);
    CHECK(got.total == 5);
    CHECK(got.first == 1);
    REQUIRE(got.entries.size() == 1);
    CHECK(got.entries[0].path == "Resources/SkillCaps.txt");
    CHECK(got.entries[0].sha256 == sha256("abcd"));

    auto req = net::encode_server_files_chunk_request(3, 2, 65536, 32768);
    CHECK(req.opcode == 0x1434);
    CHECK(req.data.size() == 24);
    CHECK(req.data[0] == std::byte{'H'});
    CHECK(req.data[3] == std::byte{'L'});

    // A page that claims more entries than its total, and a piece longer than the most, are bad packets.
    page.total = 0;
    CHECK_FALSE(net::decode_server_files(net::encode(page)));
    net::ServerFilesChunk big{1, 0, 0, std::vector<std::byte>(net::kServerFilesChunkMax + 1)};
    CHECK_FALSE(net::decode_server_files(net::encode(big)));
}

TEST_CASE("server files: safe paths") {
    CHECK(net::is_safe_server_file_path("spells_us.txt"));
    CHECK(net::is_safe_server_file_path("Resources/SkillCaps.txt"));
    CHECK(net::is_safe_server_file_path("sounds/x y.wav"));
    CHECK_FALSE(net::is_safe_server_file_path(""));
    CHECK_FALSE(net::is_safe_server_file_path("/etc/passwd"));
    CHECK_FALSE(net::is_safe_server_file_path("../hailstone.ini"));
    CHECK_FALSE(net::is_safe_server_file_path("a/../../b"));
    CHECK_FALSE(net::is_safe_server_file_path("a//b"));
    CHECK_FALSE(net::is_safe_server_file_path("C:/x.txt"));
    CHECK_FALSE(net::is_safe_server_file_path("a\\b.txt"));
    CHECK_FALSE(net::is_safe_server_file_path(".hidden"));
    CHECK_FALSE(net::is_safe_server_file_path("dinput8.dll"));
    CHECK_FALSE(net::is_safe_server_file_path("plugins/x.SO"));
    CHECK_FALSE(net::is_safe_server_file_path("scripts/autorun.lua"));
    // Windows drops a trailing dot or space: "evil.exe." would land as evil.exe.
    CHECK_FALSE(net::is_safe_server_file_path("assets/evil.exe."));
    CHECK_FALSE(net::is_safe_server_file_path("evil.exe "));
    CHECK_FALSE(net::is_safe_server_file_path("dir./x.txt"));
    // Windows device names, in any case and with any extension, refused everywhere.
    for (const char* bad : {"CON", "con.txt", "a/Nul.dds", "prn", "AUX.wav", "com1", "COM9.txt", "lpt1", "Lpt9.x/y.txt",
                            "con .txt", "conin$", "CONOUT$.txt", "com\xc2\xb9.txt", "lpt\xc2\xb2"})
        CHECK_MESSAGE(!net::is_safe_server_file_path(bad), bad);
    for (const char* ok : {"console.txt", "com0.txt", "com10", "lpt.txt", "nul_x.txt", "a/aux2/x.txt", "xcon.txt"})
        CHECK_MESSAGE(net::is_safe_server_file_path(ok), ok);
    CHECK_FALSE(net::server_file_destination("plugins/con.ini"));
}

TEST_CASE("server files: a piece that comes twice or unasked is not counted") {
    TempDir dir("twice");
    FakeServer server;
    server.files["spells_us.txt"] = std::string(100000, 's'); // four pieces
    server.files["b.txt"] = "bee";
    server.twice = true;
    server.stray = true;
    CHECK(run(dir.path, server) == ServerFileSync::State::Done);
    CHECK(read(dir.path / "assets" / "spells_us.txt") == server.files["spells_us.txt"]);
    CHECK(read(dir.path / "assets" / "b.txt") == "bee");
}

TEST_CASE("server files: a piece the server skipped is asked for again, at once") {
    TempDir dir("skipped");
    FakeServer server;
    server.files["a.bin"] = std::string(300000, 'a'); // ten pieces
    server.files["b.bin"] = std::string(70000, 'b');
    server.drop = {2, 5, 6}; // an older script over its limit: later requests are answered, these are not
    ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
    auto now = ServerFileSync::Clock::now();
    sync.start(now);
    while (!sync.finished() && !server.replies.empty()) {
        auto p = server.replies.front();
        server.replies.pop_front();
        sync.handle(*net::decode_server_files(p), now); // no time passes: no timeout is involved
    }
    // a.bin came out of order: update() hashes it from .download/.
    for (int calls = 0; !sync.finished() && calls < 100; ++calls) sync.update(now);
    CHECK(sync.state() == ServerFileSync::State::Done);
    CHECK(server.requests == server.pieces + 3);
    CHECK(read(dir.path / "assets" / "a.bin") == server.files["a.bin"]);
    CHECK(read(dir.path / "assets" / "b.bin") == server.files["b.bin"]);
}

TEST_CASE("server files: the last pieces lost are asked for again after a silence") {
    TempDir dir("tail");
    FakeServer server;
    server.files["a.bin"] = std::string(100000, 'a'); // four pieces, all asked at once
    server.drop = {3, 4};                             // nothing asked after them to show the loss
    ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
    auto now = ServerFileSync::Clock::now();
    sync.start(now);
    auto drain = [&] {
        while (!sync.finished() && !server.replies.empty()) {
            auto p = server.replies.front();
            server.replies.pop_front();
            sync.handle(*net::decode_server_files(p), now);
        }
    };
    drain();
    CHECK(sync.state() == ServerFileSync::State::Downloading);
    CHECK(server.requests == 4);
    now += ServerFileSync::kChunkRetry - std::chrono::seconds(1);
    sync.update(now);
    CHECK(server.requests == 4); // not yet
    now += std::chrono::seconds(1);
    sync.update(now);
    CHECK(server.requests == 6);
    drain();
    CHECK(sync.state() == ServerFileSync::State::Done);
    CHECK(read(dir.path / "assets" / "a.bin") == server.files["a.bin"]);
}

TEST_CASE("server files: a piece that never comes is asked kChunkRetries times, then the sync waits out kChunkTimeout") {
    TempDir dir("never");
    FakeServer server;
    server.files["a.bin"] = "never sent";
    server.never = "a.bin";
    ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
    auto now = ServerFileSync::Clock::now();
    sync.start(now);
    std::optional<ServerFileSync::Clock::time_point> downloading_since;
    for (int steps = 0; !sync.finished() && steps < 100; ++steps) {
        while (!server.replies.empty()) {
            auto p = server.replies.front();
            server.replies.pop_front();
            sync.handle(*net::decode_server_files(p), now);
        }
        if (!downloading_since && sync.state() == ServerFileSync::State::Downloading) downloading_since = now;
        now += ServerFileSync::kChunkRetry;
        sync.update(now);
    }
    CHECK(sync.state() == ServerFileSync::State::Failed);
    CHECK(server.requests == static_cast<std::size_t>(ServerFileSync::kChunkRetries));
    // The retries (one every kChunkRetry) did not end it early: the silence did, after kChunkTimeout.
    REQUIRE(downloading_since);
    CHECK(now - *downloading_since > ServerFileSync::kChunkTimeout);
    CHECK(now - *downloading_since <= ServerFileSync::kChunkTimeout + ServerFileSync::kChunkRetry);
    CHECK(sync.error() == "the server stopped sending its files");
}

TEST_CASE("server files: a piece skipped kChunkRetries times while others come fails the sync") {
    TempDir dir("skipped_always");
    FakeServer server;
    server.files["a.bin"] = "never sent";
    server.never = "a.bin";
    server.files["b.bin"] = std::string(8000000, 'b'); // enough pieces asked after each request for a.bin
    ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
    auto now = ServerFileSync::Clock::now();
    sync.start(now);
    while (!sync.finished() && !server.replies.empty()) {
        auto p = server.replies.front();
        server.replies.pop_front();
        sync.handle(*net::decode_server_files(p), now); // no time passes: only the skips count
    }
    CHECK(sync.state() == ServerFileSync::State::Failed);
    CHECK(sync.error().find("did not come after 5 requests") != std::string::npos);
}

TEST_CASE("server files: download, keep, replace, delete") {
    TempDir dir("sync");
    fs::path assets = dir.path / "assets";
    FakeServer server;
    server.files["spells_us.txt"] = std::string(100000, 's'); // several pieces
    server.files["Resources/SkillCaps.txt"] = "caps";
    server.files["empty.txt"] = "";
    write(assets / "mine.txt", "the player's own"); // not the server's: kept

    bool changed = false;
    CHECK(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK(changed);
    CHECK(read(assets / "spells_us.txt") == server.files["spells_us.txt"]);
    CHECK(read(assets / "Resources/SkillCaps.txt") == "caps");
    CHECK(fs::exists(assets / "empty.txt"));
    CHECK(read(assets / "mine.txt") == "the player's own");
    CHECK_FALSE(fs::exists(dir.path / ".download"));
    CHECK(fs::exists(dir.path / "server_files.txt"));

    // Nothing changed: nothing comes.
    server.pieces = 0;
    CHECK(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK_FALSE(changed);
    CHECK(server.pieces == 0);

    // One file changed, one gone: the changed one comes, the gone one is deleted, the player's stays.
    server.files["Resources/SkillCaps.txt"] = "new caps";
    server.files.erase("empty.txt");
    server.list_id = 8;
    CHECK(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK(changed);
    CHECK(server.pieces == 1);
    CHECK(read(assets / "Resources/SkillCaps.txt") == "new caps");
    CHECK_FALSE(fs::exists(assets / "empty.txt"));
    CHECK(fs::exists(assets / "mine.txt"));

    // The server has none any more: what it brought goes.
    server.files.clear();
    CHECK(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK_FALSE(fs::exists(assets / "spells_us.txt"));
    CHECK(fs::exists(assets / "mine.txt"));
}

TEST_CASE("server files: a failed deletion keeps the record for the next login") {
    test::ScratchDir dir("server_delete_retry");
    FakeServer server;
    server.files["old.txt"] = "old";
    REQUIRE(run(dir.path(), server) == ServerFileSync::State::Done);
    const auto file = dir.path() / "assets" / "old.txt";
    const auto record = dir.path() / "server_files.txt";
    const auto before = read(record);
    REQUIRE(before.find("old.txt") != std::string::npos);
    server.files.clear();
    std::string error;
#ifdef _WIN32
    // Wine allows removing a read-only file. An open stream denies delete sharing on Windows and Wine.
    std::ifstream held(file, std::ios::binary);
    REQUIRE(held.is_open());
    const auto result = run(dir.path(), server, nullptr, {}, &error);
    held.close();
#else
    const auto blocked = file.parent_path();
    const auto original = fs::status(blocked).permissions();
    fs::permissions(blocked, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                    fs::perm_options::remove);
    const auto result = run(dir.path(), server, nullptr, {}, &error);
    fs::permissions(blocked, original);
    if (!fs::exists(file)) {
        MESSAGE("filesystem permits deletion despite read-only permissions");
        return;
    }
#endif
    CHECK(fs::exists(file));
    CHECK(result == ServerFileSync::State::Failed);
    CHECK(error.find("old.txt") != std::string::npos);
    CHECK(read(record) == before);
    REQUIRE(run(dir.path(), server) == ServerFileSync::State::Done);
    CHECK_FALSE(fs::exists(file));
    CHECK(read(record).find("old.txt") == std::string::npos);
}

TEST_CASE("server files: a file over the size limit is refused; a list over the total limit writes nothing") {
    TempDir dir("limits");
    fs::path assets = dir.path / "assets";
    FakeServer server;
    server.files["big.txt"] = std::string(2000, 'b');
    server.files["small.txt"] = "small";
    ServerFileSync::Limits limits;
    limits.max_file = 1000;
    CHECK(run(dir.path, server, nullptr, limits) == ServerFileSync::State::Done);
    CHECK_FALSE(fs::exists(assets / "big.txt"));
    CHECK(read(assets / "small.txt") == "small");

    // Three files of 600 bytes, at most 1000 in all: nothing asked for, nothing in .download/, the old files stay.
    server.files.clear();
    server.files["a.txt"] = std::string(600, 'a');
    server.files["b.txt"] = std::string(600, 'b');
    server.files["small.txt"] = std::string(600, 'c');
    server.list_id = 8;
    server.pieces = 0;
    limits.max_total = 1000;
    std::string error;
    CHECK(run(dir.path, server, nullptr, limits, &error) == ServerFileSync::State::Failed);
    CHECK(error.find("more than the limit") != std::string::npos);
    CHECK(server.pieces == 0);
    CHECK_FALSE(fs::exists(dir.path / ".download"));
    CHECK(read(assets / "small.txt") == "small");
}

TEST_CASE("server files: a file the player put there by hand is taken as is when it matches") {
    TempDir dir("adopt");
    FakeServer server;
    server.files["spells_us.txt"] = "spells";
    write(dir.path / "assets" / "SPELLS_US.TXT", "spells");
    bool changed = true;
    CHECK(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK_FALSE(changed);
    CHECK(server.pieces == 0);
}

TEST_CASE("server files: damaged pieces change nothing; no answer; unsafe names refused") {
    TempDir dir("damage");
    fs::path assets = dir.path / "assets";
    write(assets / "spells_us.txt", "old");
    FakeServer server;
    server.files["spells_us.txt"] = "new spells";
    server.damage = true;
    CHECK(run(dir.path, server) == ServerFileSync::State::Failed);
    CHECK(read(assets / "spells_us.txt") == "old");

    server.answer = false;
    CHECK(run(dir.path, server) == ServerFileSync::State::NoAnswer);

    server.answer = true;
    server.damage = false;
    server.files.clear();
    server.files["../escape.txt"] = "x";
    server.files["dinput8.dll"] = "x";
    server.files["ok.txt"] = "fine";
    CHECK(run(dir.path, server) == ServerFileSync::State::Done);
    CHECK(read(assets / "ok.txt") == "fine");
    CHECK_FALSE(fs::exists(dir.path / "escape.txt"));
    CHECK_FALSE(fs::exists(assets / "dinput8.dll"));
}

TEST_CASE("server files: where each file goes; scripts and this platform's plugins only in their folders") {
    using net::server_file_destination;
    const std::string plat(net::plugin_platform());
#if defined(_WIN32)
    const std::string lib = ".dll", other_lib = ".so";
#elif defined(__APPLE__)
    const std::string lib = ".dylib", other_lib = ".so";
#else
    const std::string lib = ".so", other_lib = ".dll";
#endif
    CHECK(server_file_destination("hailstone.cfg") == "hailstone.cfg");
    CHECK(server_file_destination("spells_us.txt") == "assets/spells_us.txt");
    CHECK(server_file_destination("Resources/SkillCaps.txt") == "assets/Resources/SkillCaps.txt");
    CHECK(server_file_destination("assets/commons.s3d") == "assets/commons.s3d");
    CHECK(server_file_destination("scripts/hud/init.lua") == "scripts/hud/init.lua");
    CHECK(server_file_destination("scripts/hud/icons.json") == "scripts/hud/icons.json");
    CHECK_FALSE(server_file_destination("scripts/setup.sh"));
    CHECK_FALSE(server_file_destination("assets/x.lua"));
    CHECK_FALSE(server_file_destination("autorun.lua"));
    CHECK(server_file_destination("plugins/MQ2Hud" + lib) == "plugins/MQ2Hud" + lib);
    CHECK(server_file_destination("plugins/" + plat + "/MQ2Hud/MQ2Hud" + lib) == "plugins/MQ2Hud/MQ2Hud" + lib);
    CHECK(server_file_destination("plugins/MQ2Hud/MQ2Hud.ini") == "plugins/MQ2Hud/MQ2Hud.ini");
    CHECK_FALSE(server_file_destination("plugins/setup.exe"));
    for (const char* path : {"scripts/libdemo.so.1", "plugins/demo/libDemo.SO.2.10", "assets/a.so.data.so.0",
                             "libdemo.so.01.0.1"}) {
        CHECK_FALSE(net::is_safe_server_file_path(path));
        CHECK_FALSE(server_file_destination(path));
    }
    CHECK_FALSE(server_file_destination("plugins/" + plat + "/demo/libdemo.so.1"));
    CHECK(server_file_destination("scripts/libdemo.so.1.json") == "scripts/libdemo.so.1.json");
    // A plugin's Lua windows (plugins/<name>/ui/...), and no Lua elsewhere in plugins/.
    CHECK(server_file_destination("plugins/nms/ui/modern/nmsloot.lua") == "plugins/nms/ui/modern/nmsloot.lua");
    CHECK(server_file_destination("plugins/" + plat + "/nms/ui/gamepad/lib/x.lua") == "plugins/nms/ui/gamepad/lib/x.lua");
    CHECK_FALSE(server_file_destination("plugins/nms/init.lua"));
    CHECK_FALSE(server_file_destination("plugins/ui/x.lua"));
    CHECK_FALSE(server_file_destination("plugins/nms/data/ui/x.lua"));
    bool other = false;
    CHECK_FALSE(server_file_destination("plugins/MQ2Hud" + other_lib, &other));
    CHECK(other);
    std::string other_plat = plat == "linux-x64" ? "windows-x64" : "linux-x64";
    CHECK_FALSE(server_file_destination("plugins/" + other_plat + "/MQ2Hud" + lib, &other));
    CHECK(other);
    CHECK_FALSE(server_file_destination("plugins/x.exe", &other));
    CHECK_FALSE(other);
    CHECK_FALSE(server_file_destination("../hailstone.cfg"));

    // The browser build takes its own folder and .wasm libraries; this build skips the folder.
    const std::string_view web = "web-wasm32";
    CHECK(server_file_destination("plugins/web-wasm32/MQ2Hud/MQ2Hud.wasm", &other, web) == "plugins/MQ2Hud/MQ2Hud.wasm");
    CHECK(server_file_destination("plugins/MQ2Hud/MQ2Hud.ini", &other, web) == "plugins/MQ2Hud/MQ2Hud.ini");
    CHECK_FALSE(server_file_destination("plugins/linux-x64/MQ2Hud/MQ2Hud.so", &other, web));
    CHECK(other);
    CHECK_FALSE(server_file_destination("plugins/MQ2Hud/MQ2Hud.so", &other, web));
    CHECK(other);
    CHECK_FALSE(server_file_destination("plugins/web-wasm32/MQ2Hud/MQ2Hud.wasm", &other));
    CHECK(other);
    CHECK(server_file_destination("plugins/MQ2Hud/filter.wasm", &other) == "plugins/MQ2Hud/filter.wasm"); // data
}

TEST_CASE("server files: hailstone.cfg, scripts and plugins land beside assets/; only assets count as changed") {
    TempDir dir("kinds");
    FakeServer server;
    server.files["hailstone.cfg"] = "[scripts]\nplayer = off\n";
    server.files["scripts/hud.lua"] = "print('hud')";
    server.files["plugins/" + std::string(net::plugin_platform()) + "/MQ2Hud/MQ2Hud.ini"] = "[x]";
    server.files["assets/commons.s3d"] = "zone";
    bool changed = false;
    REQUIRE(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK(changed);
    CHECK(read(dir.path / "hailstone.cfg") == server.files["hailstone.cfg"]);
    CHECK(read(dir.path / "scripts/hud.lua") == "print('hud')");
    CHECK(read(dir.path / "plugins/MQ2Hud/MQ2Hud.ini") == "[x]");
    CHECK(read(dir.path / "assets/commons.s3d") == "zone");

    ServerFileSync sync(dir.path, {});
    auto installed = sync.installed();
    CHECK(installed.size() == 4);

    server.files["scripts/hud.lua"] = "print('hud 2')";
    server.list_id = 9;
    REQUIRE(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK_FALSE(changed); // a script: no game files to read again
    CHECK(read(dir.path / "scripts/hud.lua") == "print('hud 2')");

    server.files.erase("hailstone.cfg");
    REQUIRE(run(dir.path, server) == ServerFileSync::State::Done);
    CHECK_FALSE(fs::exists(dir.path / "hailstone.cfg"));
}

TEST_CASE("server files: a record from before scripts and plugins is read as assets/") {
    TempDir dir("record1");
    write(dir.path / "assets" / "spells_us.txt", "spells");
    write(dir.path / "server_files.txt", "# The files Hailstone downloaded from this server into assets/: SHA-256, size, path.\n" +
                                             to_hex(sha256(std::string_view("spells"))) + " 6 spells_us.txt\n");
    FakeServer server;
    server.files["spells_us.txt"] = "spells";
    bool changed = true;
    CHECK(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK_FALSE(changed);
    CHECK(server.pieces == 0);
    CHECK(read(dir.path / "server_files.txt").find(" assets/spells_us.txt") != std::string::npos);
}

TEST_CASE("server files: the last login's rules, provisional, for before the zone-in") {
    TempDir dir("cached");
    plugin::Rules none = net::cached_server_rules(dir.path); // a server never visited
    CHECK(none.provisional);
    CHECK_FALSE(none.configured);
    CHECK(net::cached_server_rules({}).provisional); // a login without a server folder

    FakeServer server;
    server.files["hailstone.cfg"] = "[plugins]\nplayer = on\nplayer_caps = read,login\n";
    server.files["plugins/ext/settings.txt"] = "x";
    REQUIRE(run(dir.path, server) == ServerFileSync::State::Done);
    plugin::Rules r = net::cached_server_rules(dir.path);
    CHECK(r.provisional);
    CHECK(r.configured);
    CHECK(r.player_plugin_caps == (plugin::kCapRead | plugin::kCapLogin));
    REQUIRE(r.server_files.size() == 1);
    CHECK(r.server_files[0].kind == plugin::FileKind::Plugin);
    CHECK(r.dir == dir.path);
}

TEST_CASE("server files: [assets] player = off keeps the server's files and textures of the assets folder") {
    TempDir dir("assetrule");
    FakeServer server;
    server.files["spells_us.txt"] = "spells";
    REQUIRE(run(dir.path, server) == ServerFileSync::State::Done);
    CHECK_FALSE(net::server_asset_only(dir.path)); // no hailstone.cfg

    server.files["hailstone.cfg"] = "[assets]\nplayer = off\n";
    REQUIRE(run(dir.path, server) == ServerFileSync::State::Done);
    auto only = net::server_asset_only(dir.path);
    REQUIRE(only);
    CHECK(only->contains("spells_us.txt"));
    CHECK(net::asset_counts(*only, "spells_us.txt"));
    CHECK_FALSE(net::asset_counts(*only, "commons.s3d"));
    CHECK(net::asset_counts(*only, "uifiles/default/window.dds"));

    server.files["hailstone.cfg"] = "[assets]\nplayer = on\n";
    REQUIRE(run(dir.path, server) == ServerFileSync::State::Done);
    CHECK_FALSE(net::server_asset_only(dir.path));
}

TEST_CASE("server files: files the record does not know are hashed on the file thread before the download") {
    // A profile whose server_files.txt is gone but whose files are there (copied in by hand): every one is hashed
    // before the download is planned, on the file thread, while update() keeps returning.
    TempDir dir("verify");
    FakeServer server;
    server.page = 10;
    server.files["a.bin"] = std::string(5000, 'a');
    server.files["b.bin"] = std::string(3000, 'b');
    server.files["c.bin"] = std::string(4000, 'c'); // not there yet: downloaded
    write(dir.path / "assets" / "a.bin", server.files["a.bin"]);
    write(dir.path / "assets" / "b.bin", std::string(3000, 'x')); // the right size, other bytes: downloaded again
    write(dir.path / ".download" / "assets" / "c.bin", server.files["c.bin"]); // came complete in an earlier try
    core::FileWriter writer; // a running file thread (the tests' shared one is stopped)
    ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
    sync.set_file_writer(&writer);
    auto now = ServerFileSync::Clock::now();
    sync.start(now);
    while (sync.state() == ServerFileSync::State::Listing && !server.replies.empty()) {
        auto p = server.replies.front();
        server.replies.pop_front();
        sync.handle(*net::decode_server_files(p), now);
    }
    // (The file thread may have finished already: then the download began in the list's reply.)
    for (int calls = 0; sync.state() == ServerFileSync::State::Verifying && calls < 1000; ++calls) {
        CHECK(sync.status().starts_with("Checking the files on disk"));
        REQUIRE(sync.wait_for_disk(std::chrono::seconds(30)));
        now += std::chrono::seconds(10); // no list timeout while hashing
        sync.update(now);
    }
    REQUIRE(sync.state() == ServerFileSync::State::Downloading);
    CHECK(sync.files_needed() == 2); // b.bin, and c.bin already in .download/
    CHECK(sync.bytes_hashed() == 12000);
    drive(sync, server, nullptr, false);
    CHECK(sync.state() == ServerFileSync::State::Done);
    CHECK(server.requests == 1); // b.bin's one piece; a.bin matched, c.bin came before
    CHECK(read(dir.path / "assets" / "a.bin") == server.files["a.bin"]);
    CHECK(read(dir.path / "assets" / "b.bin") == server.files["b.bin"]);
    CHECK(read(dir.path / "assets" / "c.bin") == server.files["c.bin"]);
    CHECK(read(dir.path / "server_files.txt").find("a.bin") != std::string::npos); // the player's copy recorded
    CHECK(writer.stats().reads > 0); // hashed on the reader thread
}

TEST_CASE("server files: a file whose pieces came out of order is hashed from disk on the file thread") {
    // A piece asked for again comes after later ones, so the file cannot be hashed as it comes: it is read back from
    // .download/ on the file thread instead (a large file would stop the frame).
    TempDir dir("rehash");
    FakeServer server;
    server.files["a.bin"] = std::string(100000, 'a'); // four pieces
    server.drop = {1};                                // the first: asked again after the others came
    ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
    auto now = ServerFileSync::Clock::now();
    sync.start(now);
    for (int steps = 0; !server.replies.empty() && steps < 1000; ++steps) {
        auto p = server.replies.front();
        server.replies.pop_front();
        sync.handle(*net::decode_server_files(p), now);
    }
    CHECK(server.requests == 5);
    REQUIRE(sync.state() == ServerFileSync::State::Downloading); // all came; the hash is the file thread's
    for (int calls = 0; sync.state() == ServerFileSync::State::Downloading && calls < 1000; ++calls) {
        REQUIRE(sync.wait_for_disk(std::chrono::seconds(30)));
        now += std::chrono::seconds(10); // no chunk timeout while hashing: nothing is asked for
        sync.update(now);
    }
    CHECK(sync.state() == ServerFileSync::State::Done);
    CHECK(read(dir.path / "assets" / "a.bin") == server.files["a.bin"]);
}

TEST_CASE("server files: a file whose pieces came out of order and does not match its hash fails the sync") {
    TempDir dir("rehash_bad");
    FakeServer server;
    server.files["a.bin"] = std::string(100000, 'a');
    server.drop = {1};
    ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
    auto now = ServerFileSync::Clock::now();
    sync.start(now);
    bool spoiled = false;
    for (int steps = 0; !sync.finished() && steps < 1000; ++steps) {
        if (server.replies.empty()) {
            if (sync.hashing()) REQUIRE(sync.wait_for_disk(std::chrono::seconds(30)));
            now += std::chrono::seconds(1);
            sync.update(now);
            continue;
        }
        auto p = server.replies.front();
        server.replies.pop_front();
        auto reply = net::decode_server_files(p);
        REQUIRE(reply);
        if (auto* c = std::get_if<net::ServerFilesChunk>(&*reply); c && c->offset == 0 && !spoiled) {
            c->data[5] ^= std::byte{1}; // the piece asked for again, damaged
            spoiled = true;
        }
        sync.handle(*reply, now);
    }
    CHECK(spoiled);
    CHECK(sync.state() == ServerFileSync::State::Failed);
    CHECK(sync.error().find("arrived damaged") != std::string::npos);
    CHECK_FALSE(fs::exists(dir.path / ".download" / "assets" / "a.bin"));
}

TEST_CASE("server files: a sync dropped while it hashes leaves the file thread's work to end on its own") {
    TempDir dir("dropped");
    FakeServer server;
    server.files["big.bin"] = std::string(8 << 20, 'b');
    write(dir.path / "assets" / "big.bin", std::string(8 << 20, 'x')); // the right size: hashed
    {
        core::FileWriter writer; // a running file thread (the tests' shared one is stopped); stopped after the sync
        ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
        sync.set_file_writer(&writer);
        auto now = ServerFileSync::Clock::now();
        sync.start(now);
        while (!server.replies.empty()) {
            auto p = server.replies.front();
            server.replies.pop_front();
            sync.handle(*net::decode_server_files(p), now);
        }
        CHECK(sync.state() == ServerFileSync::State::Verifying); // 8 MB do not hash in the list's reply
    } // the sync gone, perhaps mid-file: the reader's job ends at its next read, and nothing it touches is gone
    bool changed = false;
    CHECK(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK(changed);
    CHECK(read(dir.path / "assets" / "big.bin") == server.files["big.bin"]);
}

TEST_CASE("server files: the stale errors for every piece in flight list the files again once") {
    // The server's files changed with a window of pieces asked for: it answers each of those requests with a stale
    // error. The first lists again; the others are for the old list and are left, so the download still finishes.
    TempDir dir("stale_window");
    FakeServer server;
    server.files["a.bin"] = std::string(64 * net::kServerFilesChunkMax, 'a');
    ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
    auto now = ServerFileSync::Clock::now();
    sync.start(now);
    while (sync.state() == ServerFileSync::State::Listing && !server.replies.empty()) {
        auto p = server.replies.front();
        server.replies.pop_front();
        sync.handle(*net::decode_server_files(p), now);
    }
    REQUIRE(sync.state() == ServerFileSync::State::Downloading);
    const std::size_t asked = server.replies.size();
    REQUIRE(asked >= 4);
    server.replies.clear(); // the pieces were not sent: the list changed first
    const std::uint32_t old_id = server.list_id;
    server.list_id = old_id + 1;
    for (std::size_t i = 0; i < asked; ++i)
        server.replies.push_back(net::encode(net::ServerFilesError{old_id, 0, net::kServerFilesStale}));
    for (int steps = 0; !sync.finished() && steps < 10000; ++steps) {
        if (server.replies.empty()) {
            now += std::chrono::seconds(1);
            sync.update(now);
            continue;
        }
        auto p = server.replies.front();
        server.replies.pop_front();
        sync.handle(*net::decode_server_files(p), now);
    }
    CHECK(sync.state() == ServerFileSync::State::Done);
    CHECK(read(dir.path / "assets" / "a.bin") == server.files["a.bin"]);
}

namespace {

// A sync whose asset folder is `game`'s layers below the overlay (as ClientApp gives it).
struct AssetFolderRun {
    ServerFileSync::State state{};
    bool changed = false;
    std::size_t in_asset_folder = 0;
    std::size_t needed = 0;
};
AssetFolderRun run_with_asset_folder(const fs::path& profile, FakeServer& server, const GameDir& game,
                                     const fs::path& hash_cache = {}, bool* hashed = nullptr) {
    ServerFileSync sync(profile, [&](net::AppPacket p) { server.receive(p); });
    sync.set_asset_folder([&](std::string_view name) { return game.find_below_overlay(name); });
    sync.set_hash_cache(hash_cache);
    drive(sync, server, hashed);
    return {sync.state(), sync.changed(), sync.files_in_asset_folder(), sync.files_needed()};
}

std::set<std::string> link_names(const fs::path& profile) {
    std::set<std::string> out;
    for (const auto& l : net::asset_folder_links(profile)) out.insert(l.relative);
    return out;
}

} // namespace

TEST_CASE("server files: a file the asset folder has with the same hash is not downloaded") {
    TempDir dir("assetfolder");
    fs::path base = dir.path / "everquest";
    fs::path profile = dir.path / "profile";
    fs::path assets = profile / "assets";
    write(base / "Resources" / "BaseData.txt", "rof2 base data");
    write(base / "gfaydark.s3d", std::string(100000, 'g'));
    write(base / "eqstr_us.txt", "live strings!"); // the same size as the server's, another hash
    write(base / "loadingbackgrounds" / "one.png", "picture");
    GameDir game(base);

    FakeServer server;
    server.files["resources/basedata.txt"] = "rof2 base data"; // another case: GameDir's names are case-blind
    server.files["assets/gfaydark.s3d"] = std::string(100000, 'g');
    server.files["eqstr_us.txt"] = "rof2 strings!";
    server.files["newzone.s3d"] = "new zone";
    server.files["assets/loadingbackgrounds/one.png"] = "picture"; // read from the profile's folder itself
    server.files["scripts/x.txt"] = "script data";

    const fs::path cache = dir.path / "asset_folder_hashes.txt";
    auto r = run_with_asset_folder(profile, server, game, cache);
    REQUIRE(r.state == ServerFileSync::State::Done);
    CHECK(r.changed);
    CHECK(r.in_asset_folder == 2);
    CHECK(r.needed == 4);
    CHECK(server.pieces == 4); // eqstr_us.txt, newzone.s3d, the picture and the script: one piece each
    CHECK_FALSE(fs::exists(assets / "resources" / "basedata.txt"));
    CHECK_FALSE(fs::exists(assets / "gfaydark.s3d"));
    CHECK(read(assets / "eqstr_us.txt") == "rof2 strings!");
    CHECK(read(assets / "newzone.s3d") == "new zone");
    CHECK(read(assets / "loadingbackgrounds" / "one.png") == "picture");
    CHECK(link_names(profile) == std::set<std::string>{"gfaydark.s3d", "resources/basedata.txt"});
    for (const auto& l : net::asset_folder_links(profile))
        CHECK(read(l.path) == (l.relative == "gfaydark.s3d" ? std::string(100000, 'g') : "rof2 base data"));
    // Not among the files in the profile's folder (the plugin rules' list), which they are not.
    ServerFileSync record(profile, {});
    for (const auto& f : record.installed()) CHECK(f.path.find("gfaydark") == std::string::npos);

    // Nothing changed: nothing comes, nothing changes, and the asset folder's files are not hashed again.
    server.pieces = 0;
    {
        ServerFileSync sync(profile, [&](net::AppPacket p) { server.receive(p); });
        bool asked = false;
        sync.set_asset_folder([&](std::string_view name) {
            asked = true;
            return game.find_below_overlay(name);
        });
        sync.set_hash_cache(cache); // eqstr_us.txt, which differs, is not hashed again either
        auto now = ServerFileSync::Clock::now();
        sync.start(now);
        while (!server.replies.empty() && !sync.finished()) {
            auto p = server.replies.front();
            server.replies.pop_front();
            sync.handle(*net::decode_server_files(p), now);
        }
        CHECK(asked);
        CHECK(sync.state() == ServerFileSync::State::Done); // in the list's reply
        CHECK(sync.bytes_hashed() == 0);
        CHECK_FALSE(sync.changed());
        CHECK(sync.files_in_asset_folder() == 2);
    }
    CHECK(server.pieces == 0);

    // The asset folder's file changes (same size, another time): it is no longer the server's, so it is downloaded.
    write(base / "gfaydark.s3d", std::string(100000, 'h'));
    fs::last_write_time(base / "gfaydark.s3d", fs::last_write_time(base / "gfaydark.s3d") + std::chrono::hours(1));
    CHECK(link_names(profile) == std::set<std::string>{"resources/basedata.txt"});
    r = run_with_asset_folder(profile, server, game);
    REQUIRE(r.state == ServerFileSync::State::Done);
    CHECK(r.changed);
    CHECK(r.in_asset_folder == 1);
    CHECK(read(assets / "gfaydark.s3d") == std::string(100000, 'g'));

    // The server stops listing it: nothing is linked any more.
    server.files.erase("resources/basedata.txt");
    server.list_id = 8;
    r = run_with_asset_folder(profile, server, game);
    REQUIRE(r.state == ServerFileSync::State::Done);
    CHECK(r.changed);
    CHECK(link_names(profile).empty());
    CHECK_FALSE(fs::exists(profile / "asset_folder_files.txt"));
}

TEST_CASE("server files: a copy in the profile's folder of a file the asset folder has is deleted") {
    TempDir dir("assetshadow");
    fs::path base = dir.path / "everquest";
    fs::path profile = dir.path / "profile";
    write(base / "spells_us.txt", "rof2 spells");
    write(profile / "assets" / "Spells_US.txt", "old spells, longer"); // added by hand, not the server's
    GameDir game(base);
    FakeServer server;
    server.files["spells_us.txt"] = "rof2 spells";
    auto r = run_with_asset_folder(profile, server, game);
    REQUIRE(r.state == ServerFileSync::State::Done);
    CHECK(r.changed);
    CHECK(server.pieces == 0);
    CHECK_FALSE(fs::exists(profile / "assets" / "Spells_US.txt"));
    CHECK(link_names(profile) == std::set<std::string>{"spells_us.txt"});

    // A copy from an earlier download goes too, to free its space; the record forgets it.
    TempDir dir2("assetfree");
    fs::path profile2 = dir2.path / "profile";
    server.files["other.txt"] = "the asset folder has no such file";
    REQUIRE(run(profile2, server) == ServerFileSync::State::Done);
    REQUIRE(fs::exists(profile2 / "assets" / "spells_us.txt"));
    server.pieces = 0;
    r = run_with_asset_folder(profile2, server, game);
    REQUIRE(r.state == ServerFileSync::State::Done);
    CHECK(r.changed);
    CHECK(server.pieces == 0);
    CHECK_FALSE(fs::exists(profile2 / "assets" / "spells_us.txt"));
    CHECK(fs::exists(profile2 / "assets" / "other.txt"));
    CHECK(link_names(profile2) == std::set<std::string>{"spells_us.txt"});
    CHECK(read(profile2 / "server_files.txt").find("spells_us.txt") == std::string::npos);

    // An earlier download the asset folder has another file of the same size for stays.
    write(base / "other.txt", std::string(server.files["other.txt"].size(), '?'));
    game.rescan();
    r = run_with_asset_folder(profile2, server, game);
    REQUIRE(r.state == ServerFileSync::State::Done);
    CHECK_FALSE(r.changed);
    CHECK(read(profile2 / "assets" / "other.txt") == server.files["other.txt"]);
}

TEST_CASE("server files: [assets] player = off counts the server's files kept in the asset folder") {
    TempDir dir("assetfolderrule");
    fs::path base = dir.path / "everquest";
    fs::path profile = dir.path / "profile";
    write(base / "commons.s3d", "commons");
    GameDir game(base);
    FakeServer server;
    server.files["hailstone.cfg"] = "[assets]\nplayer = off\n";
    server.files["commons.s3d"] = "commons";
    REQUIRE(run_with_asset_folder(profile, server, game).state == ServerFileSync::State::Done);
    auto only = net::server_asset_only(profile);
    REQUIRE(only);
    CHECK(only->contains("commons.s3d"));
}

TEST_CASE("server files: the hash cache keeps the asset folder's hashes for every server") {
    TempDir dir("hashcache");
    fs::path base = dir.path / "everquest";
    fs::path cache = dir.path / "cache" / "asset_folder_hashes.txt";
    write(base / "same.s3d", "the server's archive");
    write(base / "other.s3d", "the live archive!!!!"); // the size of the server's, other bytes
    GameDir game(base);
    FakeServer server;
    server.files["same.s3d"] = "the server's archive";
    server.files["other.s3d"] = "the rof2 archive!!!!";

    bool hashed = false;
    auto r = run_with_asset_folder(dir.path / "one", server, game, cache, &hashed);
    REQUIRE(r.state == ServerFileSync::State::Done);
    CHECK(hashed);
    CHECK(r.in_asset_folder == 1);
    core::file_writer().flush();
    REQUIRE(fs::exists(cache));

    // Another server listing the same files: neither the match nor the file that differs is hashed again.
    server.pieces = 0;
    r = run_with_asset_folder(dir.path / "two", server, game, cache, &hashed);
    REQUIRE(r.state == ServerFileSync::State::Done);
    CHECK_FALSE(hashed);
    CHECK(r.in_asset_folder == 1);
    CHECK(server.pieces == 1); // other.s3d
    CHECK_FALSE(fs::exists(dir.path / "two" / "assets" / "same.s3d"));

    // A file changed since (another time): hashed again.
    write(base / "same.s3d", "the server's archive");
    fs::last_write_time(base / "same.s3d", fs::last_write_time(base / "same.s3d") + std::chrono::hours(2));
    r = run_with_asset_folder(dir.path / "three", server, game, cache, &hashed);
    REQUIRE(r.state == ServerFileSync::State::Done);
    CHECK(hashed);
    CHECK(r.in_asset_folder == 1);
}

TEST_CASE("server files: the record vouches for a file only while its modification time is unchanged") {
    TempDir dir("recordtime");
    fs::path assets = dir.path / "assets";
    FakeServer server;
    server.files["spells_us.txt"] = "server spells";
    REQUIRE(run(dir.path, server) == ServerFileSync::State::Done);
    CHECK(read(dir.path / "server_files.txt").starts_with("# hailstone server files 3"));

    // Edited by hand to the same size: no longer taken as the server's, so it comes again.
    write(assets / "spells_us.txt", "edited spells");
    fs::last_write_time(assets / "spells_us.txt", fs::last_write_time(assets / "spells_us.txt") + std::chrono::hours(1));
    server.pieces = 0;
    bool changed = false;
    REQUIRE(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK(changed);
    CHECK(server.pieces == 1);
    CHECK(read(assets / "spells_us.txt") == "server spells");

    // Only touched: hashed, found the same, kept without a download.
    fs::last_write_time(assets / "spells_us.txt", fs::last_write_time(assets / "spells_us.txt") + std::chrono::hours(1));
    server.pieces = 0;
    REQUIRE(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK_FALSE(changed);
    CHECK(server.pieces == 0);
}

TEST_CASE("server files: a record without modification times vouches for its files once") {
    TempDir dir("recordv2");
    FakeServer server;
    server.files["spells_us.txt"] = "server spells";
    write(dir.path / "assets" / "spells_us.txt", "server spells");
    write(dir.path / "server_files.txt", "# hailstone server files 2\n" + to_hex(sha256(std::string("server spells"))) +
                                             " 13 assets/spells_us.txt\n");
    ServerFileSync sync(dir.path, [&](net::AppPacket p) { server.receive(p); });
    auto now = ServerFileSync::Clock::now();
    sync.start(now);
    while (!server.replies.empty()) {
        auto p = server.replies.front();
        server.replies.pop_front();
        sync.handle(*net::decode_server_files(p), now);
    }
    CHECK(sync.state() == ServerFileSync::State::Done);
    CHECK(sync.bytes_hashed() == 0);
    CHECK(server.pieces == 0);
    const std::string record = read(dir.path / "server_files.txt");
    CHECK(record.starts_with("# hailstone server files 3"));
    CHECK(record.find(" 13 0 ") == std::string::npos); // the time recorded
}

TEST_CASE("server files: native zones, maps, ambient data and GLB models arrive intact in the overlay") {
    TempDir dir("native");
    FakeServer server;
    for (const auto* path : {"sample.hszone", "maps/sample.hsmap", "sample.hsaudio", "wind.wav", "model.glb"})
        server.files[path] = std::string("a\0b\r\n", 5) + path;
    bool changed = false;
    REQUIRE(run(dir.path, server, &changed) == ServerFileSync::State::Done);
    CHECK(changed);
    for (const auto& [path, contents] : server.files)
        CHECK(read(dir.path / "assets" / path) == contents);
}
