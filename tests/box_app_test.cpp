// The box (app/box_app.h): its arguments, the login choices it shares with a box window (app/login_launch.h), and a
// login against the mock server from the login server to the world.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <glm/geometric.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "app/addon_install.h"
#include "app/lua_ui_plugins.h"
#include "app/world_click.h"
#include "app/box_app.h"
#include "app/box_console.h"
#include "app/box_copies.h"
#include "app/box_frame_cost.h"
#include "app/box_launcher.h"
#include "app/box_remote_draw.h"
#include "app/box_remote_input.h"
#include "app/box_ui_call.h"
#include "app/box_remote_ui.h"
#include "app/box_stream_link.h"
#include "app/box_view_input.h"
#include "app/box_windows.h"
#include "core/sha256.h"
#include "game/client_options.h"
#include "plugin/policy.h"
#include "game/mechanics/controls.h"
#include "app/login_launch.h"
#include "core/ui_revision.h"
#include "game/appearance.h"
#include "game/coords.h"
#include "mq/lua_mq.h"
#include "net/box_link.h"
#include "net/box_receiver.h"
#include "net/box_stream.h"
#include "game/doors.h"
#include "net/door_packets.h"
#include "plugin/ui_bridge.h"
#include "net/item_packets.h"
#include "net/notice_packets.h"
#include "net/mirror_session.h"
#include "net/opcodes.h"
#include "net/packet_io.h"
#include "net/spell_packets.h"
#include "net/trade_packets.h"
#include "net/world_packets.h"
#include "net/tribute_packets.h"
#include "net/zone_packets.h"
#include "app/vehicle_hulls.h"
#include "core/byte_io.h"
#include "assets/character.h"
#include "assets/race_models.h"
#include "fuzz_support.h"
#include "game_files.h"
#include "mock_server/harness.h"
#include "platform/process.h"
#include "platform/zmq_pubsub.h"
#include "ipc_data_dir.h"
#include "scratch_dir.h"
#include "core/file_writer.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/log.h"
#include "core/atomic_file.h"
#include "core/path_utf8.h"
#include "ui/lua/lua_host.h"
#include "ui/ui_textures.h"
#include "mq_test_world.h"

using namespace hailstone;
using namespace hailstone::test;

namespace {

app::BoxOptions parse(std::vector<std::string_view> args) { return app::parse_box_args(args); }

std::vector<net::ServerInfo> worlds(std::vector<std::string> names) {
    std::vector<net::ServerInfo> out;
    std::uint32_t id = 1;
    for (auto& n : names) {
        net::ServerInfo s;
        s.id = id++;
        s.name = std::move(n);
        out.push_back(std::move(s));
    }
    return out;
}

struct BoxRig {
    MockEqServer server;
    EmptyGameDir dir;
    GameDir game;
    test::ScratchDir servers{"hailstone_box_servers"}; // the character's files, with `character_files`
    app::BoxLogin box;

    // `files`: a real game folder (the zone's collision loads), else an empty one.
    // `automation`: the plugins and scripts, from `data` (a scratch folder), starting `scripts`; else none, so a test
    // never reads the player's own folders.
    // `console`: the box's console lines (box.console_chat's default kinds); none without.
    // `character_files`: a saved server's id, so the character's files (hot buttons) load and save, in `servers`.
    BoxRig(std::string character, MockConfig config = MockConfig::standard(), const GameDir* files = nullptr,
           const std::filesystem::path* data = nullptr, std::string scripts = {},
           std::function<void(const std::string&)> console = {}, bool character_files = false)
        : server(std::move(config)), game(dir.path()),
          box(files ? *files : game,
              setup(std::move(character), data, std::move(scripts), std::move(console), character_files)) {}

    app::BoxLogin::Setup setup(std::string character, const std::filesystem::path* data, std::string scripts,
                               std::function<void(const std::string&)> console, bool character_files) {
        app::BoxLogin::Setup s;
        if (character_files) {
            s.profile_id = "mockserver";
            s.servers_dir = servers.path();
        }
        if (console) {
            s.console_chat = app::box_console_chat(app::kBoxConsoleChatDefault);
            s.console = std::move(console);
        }
        s.automation = data != nullptr;
        if (data) {
            s.data_dir = *data / "data";
            s.install_dir = *data / "install";
            s.plugin_autoload = "";
            s.script_autoload = std::move(scripts);
            s.actors_network = false;
            s.broadcast_network = false;
        }
        s.host = "127.0.0.1";
        s.port = server.login.port();
        s.username = "tester";
        s.password = "secret";
        s.character = std::move(character);
        s.options = quick_options();
        s.adjust_ticket = [this](net::WorldTicket& t) { t.world_port = server.world.port(); };
        return s;
    }
    void step() {
        box.update();
        server.poll();
    }
    bool until(const std::function<bool()>& done, std::chrono::milliseconds limit = 10s) {
        return pump([&] { step(); }, [&] { return done() || box.done(); }, limit) && done();
    }
    bool until_status(BoxWindowState s) {
        return until([&] { return box.status().state == s; });
    }
};

// What a copy shows that differs from the box's own connection (empty: the same).
std::vector<std::string> copy_differences(const net::GameConnection& box, const net::GameConnection& copy) {
    std::vector<std::string> out;
    const auto& mine = box.world();
    const auto& theirs = copy.world();
    if (copy.state() != net::ConnectionState::InZone) out.push_back("the copy is not in the zone");
    if (mine.zone_long_name != theirs.zone_long_name)
        out.push_back("zone " + theirs.zone_long_name + " for " + mine.zone_long_name);
    if (mine.player_id != theirs.player_id) out.push_back("player id");
    if (mine.target_id != theirs.target_id) out.push_back("target");
    if (mine.spawns.size() != theirs.spawns.size()) out.push_back("spawn count");
    for (const auto& [id, s] : mine.spawns) {
        const auto it = theirs.spawns.find(id);
        if (it == theirs.spawns.end()) {
            out.push_back("spawn " + std::to_string(id) + " missing");
            continue;
        }
        const auto& t = it->second;
        std::string what;
        if (t.name != s.name) what += " name";
        if (t.level != s.level) what += " level";
        if (t.race != s.race) what += " race";
        if (t.hp_percent != s.hp_percent)
            what += " hp " + std::to_string(t.hp_percent) + " for " + std::to_string(s.hp_percent);
        if (glm::distance(t.position, s.position) > 0.01f)
            what += " position (" + std::to_string(t.position.x) + ", " + std::to_string(t.position.y) + ", " +
                    std::to_string(t.position.z) + ") for (" + std::to_string(s.position.x) + ", " +
                    std::to_string(s.position.y) + ", " + std::to_string(s.position.z) + ")";
        if (!what.empty()) out.push_back("spawn " + std::to_string(id) + " (" + s.name + "):" + what);
    }
    const auto& a = box.player_status();
    const auto& b = copy.player_status();
    if (a.hp != b.hp || a.max_hp != b.max_hp || a.mana != b.mana || a.endurance != b.endurance ||
        a.level != b.level || a.stand_state != b.stand_state)
        out.push_back("the player's status");
    if (glm::distance(box.player_position(), copy.player_position()) > 0.01f) out.push_back("the player's position");
    auto inventory = [](const net::GameConnection& c) {
        std::vector<net::Item> items;
        for (const auto& [key, item] : c.inventory().items()) items.push_back(item);
        return net::encode_char_inventory(items).data;
    };
    if (inventory(box) != inventory(copy)) out.push_back("the inventory");
    const auto& ca = box.coins();
    const auto& cb = copy.coins();
    if (ca.platinum != cb.platinum || ca.gold != cb.gold || ca.silver != cb.silver || ca.copper != cb.copper)
        out.push_back("the carried coins");
    if (box.cursor_coins() != copy.cursor_coins()) out.push_back("the cursor's coins");
    if (box.bank_coins().platinum != copy.bank_coins().platinum ||
        box.bank_coins().shared_platinum != copy.bank_coins().shared_platinum)
        out.push_back("the bank's coins");
    return out;
}

// The display's end of one box's stream: a receiver and its copy, an observer connection over mirror sessions fed
// what the stream gives. A new zone generation is the box's zone change.
struct CopyRig {
    const GameDir& game;
    std::string character;
    net::box::StreamReceiver receiver;
    std::shared_ptr<net::MirrorSession::Feed> world_feed, zone_feed;
    std::unique_ptr<net::GameConnection> copy;
    int builds = 0, zone_changes = 0;
    std::vector<std::vector<std::byte>> to_box;
    // A display that keeps no copy of the box reads its own state alone (the box list) and counts what else came.
    bool wanted = true;
    std::optional<net::box::OwnState> latest_own;
    int unwanted_messages = 0;

    CopyRig(const GameDir& g, std::string name, bool want = true) : game(g), character(std::move(name)), wanted(want) {}
    // The display asks for a copy: a watch, which the box answers with the catch-up.
    void want() {
        wanted = true;
        to_box.push_back(net::box::encode_watch({}, net::box::Watch::Copy));
    }
    void receive(std::span<const std::byte> bytes) {
        if (const auto m = net::box::parse_box_message(bytes)) {
            if (m->own) latest_own = m->own;
            if (!wanted && m->header.kind != net::box::Kind::OwnState) ++unwanted_messages;
        }
        if (!wanted) return;
        auto r = receiver.receive(bytes, net::box::StreamReceiver::Clock::now());
        if (r.reset) {
            world_feed = std::make_shared<net::MirrorSession::Feed>();
            zone_feed = std::make_shared<net::MirrorSession::Feed>();
            copy = std::make_unique<net::GameConnection>(game, quick_options());
            copy->start_observe(std::make_unique<net::MirrorSession>(world_feed),
                                std::make_unique<net::MirrorSession>(zone_feed), character);
            ++builds;
        } else if (copy && r.zone_changed) {
            copy->observe_zone_change();
            ++zone_changes;
        }
        if (copy) {
            for (const auto& p : r.packets)
                (p.stream == net::box::Stream::World ? world_feed : zone_feed)->in.push_back(p.packet);
            copy->update();
            if (r.own) copy->apply_own_state(*r.own);
            if (r.possessions) copy->apply_own_possessions(*r.possessions);
        }
        if (r.resync) to_box.push_back(*r.resync);
    }
    // What the copy shows that differs from the box's own connection (empty: the same).
    std::vector<std::string> differences(const net::GameConnection& box) const {
        if (!copy) return {"no copy"};
        return copy_differences(box, *copy);
    }
    std::string report(const net::GameConnection& box) const {
        std::string out;
        for (const auto& d : differences(box)) out += (out.empty() ? "" : "; ") + d;
        return out;
    }
};

} // namespace

TEST_CASE("box: a window showing a box takes the keys that touch only itself, and refuses the rest") {
    using C = game::KeyCommand;
    const auto ok = [](C c) { return app::box_view_command(static_cast<int>(c)); };
    // This window's: its windows, the chat input, the camera, the hot bars' pages, a screenshot.
    for (const C c : {C::INVENTORY, C::TOGGLE_OPTIONSWIN, C::CLOSE_TOP_WINDOW, C::FULLSCREEN, C::CHASE_CAMERA,
                      C::TOGGLECAM, C::MOUSELOOK, C::HOTPAGE1_1, C::HOTPAGE10_10, C::SCREENCAP, C::REPLY})
        CHECK(ok(c));
    CHECK(app::box_view_command(game::kChatKeyFirst));
    CHECK(app::box_view_command(app::kInventoryManagerCommand));
    CHECK(app::box_view_command(app::kAugmentManagerCommand));
    // The box's (step 4 sends them): moving, targeting, attacking, a hot button, sitting, the spell book (it sits).
    for (const C c : {C::TARGETME, C::CLEAR_TARGET, C::AUTOPRIM, C::HOT1_1, C::SIT_STAND, C::CAMP, C::SPELLBOOK,
                      C::CONSIDER, C::USE})
        CHECK_FALSE(ok(c));
    CHECK_FALSE(app::box_view_command(game::mechanics::kCmdForward));
}

TEST_CASE("box: where a key acts while a box is shown: the display's own, the character's, picked here, refused") {
    using C = game::KeyCommand;
    using H = app::BoxKeyHome;
    const auto home = [](C c) { return app::box_key_home(static_cast<int>(c)); };
    for (const C c : {C::INVENTORY, C::TOGGLE_OPTIONSWIN, C::CHASE_CAMERA, C::HOTPAGE1_1, C::SCREENCAP})
        CHECK(home(c) == H::Display);
    for (const C c : {C::CAST1, C::CAST12, C::AUTOPRIM, C::SIT_STAND, C::CONSIDER, C::HAIL, C::TARGETME, C::PARTY3,
                      C::CLEAR_TARGET, C::TARGET_XTARGET_20, C::CMD_OPENING_ATTACK8, C::POTION_SLOT_5, C::CAMP,
                      C::CMD_STOP_ACTION})
        CHECK_MESSAGE(home(c) == H::Character, static_cast<int>(c));
    for (const C c : {C::TARGETNPC, C::CYCLENPCTARGETS, C::TARGETPC, C::TARGETCORPSE, C::TOGGLETARGET})
        CHECK(home(c) == H::Target);
    CHECK(home(C::HOT1_1) == H::HotButton);
    CHECK(home(C::HOT10_12) == H::HotButton);
    CHECK(app::box_key_home(game::mechanics::kCmdForward) == H::Movement);
    CHECK(home(C::DUCK) == H::Movement);
    for (const C c : {C::USE, C::SPELLBOOK, C::TOGGLE_POTION_BELT}) CHECK(home(c) == H::Refused);
    // The keys of the box's windows are the display's keys (sent on only while it draws the box's windows), never a
    // character's or refused.
    for (const C c : {C::INVENTORY, C::TOGGLE_INV_BAGS, C::MAIN, C::TOGGLE_ALTADVWIN, C::CMD_TOGGLETASKWIN,
                      C::TOGGLE_PLAYERWIN, C::TOGGLE_TARGETWIN, C::TOGGLE_BUFFWIN, C::TOGGLE_HOTBOX2WIN, C::NETSTAT, C::TOGGLE_OPTIONSWIN,
                      C::HOTPAGE1_1, C::HOTPAGE10_10}) // (the HUD and the hot bars' pages are the box's too)
        CHECK_MESSAGE(app::box_window_key(static_cast<int>(c)), static_cast<int>(c));
    // The display's few windows' keys stay its own: the map, the compass, the video modes.
    for (const C c : {C::TOGGLE_MAPWIN, C::TOGGLE_COMPASSWIN, C::TOGGLE_VIDEOMODEWIN})
        CHECK_FALSE_MESSAGE(app::box_window_key(static_cast<int>(c)), static_cast<int>(c));
    for (int k = 0; k < game::kKeyCommands; ++k)
        if (app::box_window_key(k)) CHECK_MESSAGE(app::box_key_home(k) == H::Display, k);
    CHECK_FALSE(app::box_window_key(static_cast<int>(C::SPELLBOOK)));
    CHECK_FALSE(app::box_window_key(static_cast<int>(C::CAST1)));
    // One table: a character key is the box's (never the display's), and every key has one home.
    for (int k = 0; k < game::kKeyCommands; ++k) {
        CHECK((app::box_key_home(k) == H::Character) == (app::is_character_key(k) && !app::box_view_command(k)));
        CHECK_FALSE((app::box_view_command(k) && app::is_character_key(k)));
    }
}

TEST_CASE("box: a key, a target and a hot button from the display run in the box, attached, in their zone") {
    BoxRig rig("gEnNrO", MockConfig::standard(), nullptr, nullptr, {}, {}, true); // use the roster spelling
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    std::uint64_t sequence = 0;
    const auto send = [&](net::box::Command c, int zone_offset = 0) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = conn.xtargets().zone + static_cast<std::uint32_t>(zone_offset);
        rig.box.stream_request(net::box::encode_command(h, c));
        for (int i = 0; i < 5; ++i) rig.step();
    };
    const auto key = [](game::KeyCommand k) {
        return net::box::Command{net::box::CommandKind::Key, {}, {static_cast<std::int32_t>(k), 0, 0}};
    };
    REQUIRE(conn.world().spawns.count(101));

    // Not attached: dropped, as a line is.
    send({net::box::CommandKind::Target, {}, {101, 0, 0}});
    CHECK(conn.world().target_id != 101);

    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    REQUIRE(rig.box.attached());
    send({net::box::CommandKind::Target, {}, {101, 0, 0}});
    CHECK(conn.world().target_id == 101);
    send({net::box::CommandKind::Target, {}, {99999, 0, 0}}); // (gone meanwhile: nothing)
    CHECK(conn.world().target_id == 101);
    send(key(game::KeyCommand::CLEAR_TARGET));
    CHECK(conn.world().target_id == 0);
    // A world click the display picked (4e): a spawn's targets it, as the window's left click.
    send({net::box::CommandKind::WorldClick, {}, {net::box::kWorldClickSpawn, 101, 0}});
    CHECK(conn.world().target_id == 101);
    send(key(game::KeyCommand::CLEAR_TARGET));
    // The ground's with nothing on the cursor: nothing; with an item, the box's drop question (its confirmation
    // window, drawn on the display), as the window asks (CEverQuest::LMouseUp).
    send({net::box::CommandKind::WorldClick, {}, {net::box::kWorldClickGround, 0, 0}});
    CHECK_FALSE(rig.box.drop_confirm());
    REQUIRE(conn.inventory().at(net::ItemSlot::possessions(net::kSlotPrimary)));
    conn.click_slot(net::ItemSlot::possessions(net::kSlotPrimary)); // (picked up)
    REQUIRE(conn.inventory().cursor());
    send({net::box::CommandKind::WorldClick, {}, {net::box::kWorldClickGround, 0, 0}});
    CHECK(rig.box.drop_confirm());
    CHECK(conn.inventory().cursor()); // (not dropped until the yes)
    rig.box.drop_confirm() = false;
    conn.click_slot(net::ItemSlot::possessions(net::kSlotPrimary)); // (put back)
    CHECK_FALSE(conn.inventory().cursor());
    send(key(game::KeyCommand::SIT_STAND));
    CHECK(conn.sitting());
    send(key(game::KeyCommand::SIT_STAND), 1); // (another zone's: dropped)
    CHECK(conn.sitting());
    send(key(game::KeyCommand::INVENTORY)); // (the display's own: not the box's to run)
    send(key(game::KeyCommand::SIT_STAND));
    CHECK_FALSE(conn.sitting());
    // Duck, the body's: the box crouches and stands up again (step 4d).
    send(key(game::KeyCommand::DUCK));
    CHECK(conn.player_status().stand_state == net::kStandCrouching);
    send(key(game::KeyCommand::DUCK));
    CHECK(conn.player_status().stand_state == net::kStandStanding);
    // A hot button out of range is dropped; one in range is pressed on the page given (an empty button: nothing).
    send({net::box::CommandKind::HotButton, {}, {10, 0, 0}});
    send({net::box::CommandKind::HotButton, {}, {0, 3, 5}});
    CHECK(rig.box.body().actions().hot_bar_page(0) == 3);
    // A button made on the display (a gem dragged to the bar) comes with its press: the box keeps it there.
    game::HotButton gem;
    gem.type = game::HotButtonType::SpellGem;
    gem.slot = 0;
    gem.label = "Minor Healing";
    const std::string spec = game::format_hot_button(gem);
    send({net::box::CommandKind::HotButton, spec, {0, 3, 6}});
    CHECK(rig.box.body().actions().hot_button_spec(0, 3, 6) == spec);
    CHECK(rig.box.body().actions().hot_button_spec(0, 3, 7) == std::string());
    // The box keeps it in the character's hotbuttons.ini (its zone-in loaded that file, as a window's does).
    rig.box.body().actions().save_character();
    core::file_writer().flush();
    bool saved = false;
    for (const auto& f : std::filesystem::recursive_directory_iterator(rig.servers.path()))
        if (f.path().filename() == "hotbuttons.ini")
            if (const auto text = read_text_file(f.path())) saved = text->find(spec) != std::string::npos;
    CHECK(saved);
    // A typed /who and the Who key both reach the server from the box.
    const auto whos = [&] { return MockEqServer::count(rig.server.zone_log, net::Op::WhoAllRequest); };
    const int before = whos();
    send({net::box::CommandKind::Line, "/who"});
    CHECK(whos() == before + 1);
    send(key(game::KeyCommand::WHO));
    CHECK(whos() == before + 2);
    // An emote typed on the display (/wave): the box sends its animation, and the server's echo (EQEmu's DoAnim sends
    // it to the sender too) plays it on the box's character, which the stream carries to the display.
    const std::uint32_t seq = conn.world().player()->action_seq;
    send({net::box::CommandKind::Line, "/wave"});
    CHECK(rig.server.animations == 1);
    CHECK(rig.until([&] { return conn.world().player()->action_seq != seq; }));
    // The mock answers each (the character alone), as a live session's lines come back.
    CHECK(rig.until([&] { return conn.who_count() >= 2; }));
    REQUIRE(conn.last_who());
    REQUIRE(conn.last_who()->entries.size() == 1);
    CHECK(conn.last_who()->entries[0].name == "Gennro");
}

TEST_CASE("box: the display moves the shown box's body by default, the box only for a reason") {
    // app/box_view_input.h display_moves_body: the display moves it unless a box mover runs, the copy has no body to
    // step yet, the zone is still loading or the character is dead.
    using app::BoxBodyState;
    CHECK(app::display_moves_body({true, false, false, false}));
    CHECK_FALSE(app::display_moves_body({true, false, false, true}));  // (a mover runs: /nav, /follow, a script's)
    CHECK_FALSE(app::display_moves_body({false, false, false, false})); // (no player in the copy yet)
    CHECK_FALSE(app::display_moves_body({true, true, false, false}));  // (behind the loading screen)
    CHECK_FALSE(app::display_moves_body({true, false, true, false}));  // (dead: the server places the corpse)
}

TEST_CASE("box: a body the display left on a ladder is held there, until a mover or the display moves it") {
    test::ScratchDir scratch("hailstone_box_ladder_hold");
    const std::filesystem::path data = scratch.path(); // (the box's scripts and /moveto)
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data);
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    REQUIRE(rig.box.attached());
    std::uint64_t sequence = 0;
    const auto motion = [&](net::box::Motion m) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = conn.xtargets().zone;
        m.body_resets = rig.box.own_state().body_resets; // (the take-backs the display has seen)
        rig.box.stream_request(net::box::encode_motion(h, m));
        rig.step();
    };
    const glm::vec3 start = conn.player_position();
    net::box::Motion m;
    m.x = start.x;
    m.y = start.y;
    m.z = start.z + 10.0f; // (up the ladder)
    m.colliding_type = 6;  // (CollidingType 6: on a ladder)
    motion(m);
    REQUIRE(rig.box.body().display_drives());
    CHECK(rig.box.body().ladder_hold());
    // The display goes quiet: the box takes the body, and holds it on the ladder.
    REQUIRE(rig.until([&] { return !rig.box.body().display_drives(); }, 2s));
    CHECK(rig.box.body().ladder_hold());
    for (int i = 0; i < 10; ++i) rig.step();
    CHECK(rig.box.body().step().feet.z + rig.box.body().step().floor_offset == doctest::Approx(start.z + 10.0f));
    // The display moves it again, off the ladder: no hold.
    m.colliding_type = 0;
    motion(m);
    CHECK(rig.box.body().display_drives());
    CHECK_FALSE(rig.box.body().ladder_hold());
    // On the ladder again, then a box mover (/follow): the mover takes it, and the hold is over for good.
    m.colliding_type = 6;
    motion(m);
    REQUIRE(rig.box.body().ladder_hold());
    {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = conn.xtargets().zone;
        const std::string to = std::format("/moveto loc {:.0f} {:.0f}", start.y + 30.0f, start.x + 30.0f);
        rig.box.stream_request(net::box::encode_command(h, {net::box::CommandKind::Line, to}));
    }
    REQUIRE(rig.until([&] { return rig.box.own_state().box_moves; }));
    rig.step();
    CHECK_FALSE(rig.box.body().display_drives());
    CHECK_FALSE(rig.box.body().ladder_hold());
}

TEST_CASE("box: the display moves the body: the box takes its motion, reports it, and takes the body back") {
    BoxRig rig("Gennro");
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    std::uint64_t sequence = 0;
    const auto motion = [&](net::box::Motion m, int zone_offset = 0) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = conn.xtargets().zone + static_cast<std::uint32_t>(zone_offset);
        m.body_resets = rig.box.own_state().body_resets; // (the take-backs the display has seen)
        rig.box.stream_request(net::box::encode_motion(h, m));
        rig.step();
    };
    const glm::vec3 start = conn.player_position();
    net::box::Motion m;
    m.player_moved = true;
    m.x = start.x + 5.0f;
    m.y = start.y;
    m.z = start.z;
    m.heading = 64.0f;
    m.velocity_x = 0.5f;
    m.moving = true;
    m.speed_run = 0.7f;
    m.events = {{net::box::MotionEventKind::Jump, 10}};

    // Not attached: nothing taken.
    motion(m);
    CHECK_FALSE(rig.box.body().display_drives());
    CHECK(conn.player_position().x == doctest::Approx(start.x));

    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    REQUIRE(rig.box.attached());
    // Another zone's: dropped.
    motion(m, 1);
    CHECK_FALSE(rig.box.body().display_drives());
    // Taken: the body is where the display put it, its jump told the server, and the position goes out.
    const int jumps = MockEqServer::count(rig.server.zone_log, net::Op::Jump);
    const std::size_t updates = rig.server.client_updates.size();
    motion(m);
    CHECK(rig.box.body().display_drives());
    CHECK(conn.player_position().x == doctest::Approx(start.x + 5.0f));
    CHECK(conn.player_heading() == doctest::Approx(64.0f));
    CHECK(rig.box.own_state().speed_run == doctest::Approx(0.7f)); // (the walk animation's, for the display)
    // (macOS brings a datagram over the loopback a moment after its send)
    CHECK(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::Jump) == jumps + 1; }));
    CHECK(rig.until([&] { return rig.server.client_updates.size() > updates; }));
    CHECK(rig.box.own_state().x == doctest::Approx(start.x + 5.0f));
    // The box's own steps leave it alone meanwhile.
    m.events.clear();
    m.player_moved = false;
    motion(m);
    // Its walk goes to the server too (SpeedRun x 40, the update's animation field), so other clients animate it:
    // the display's motions kept coming (as a display moving it sends them) until the next update.
    {
        const std::size_t sent = rig.server.client_updates.size();
        const auto until = std::chrono::steady_clock::now() + 3s;
        while (rig.server.client_updates.size() == sent && std::chrono::steady_clock::now() < until) {
            m.x += 0.05f;
            motion(m);
        }
        REQUIRE(rig.server.client_updates.size() > sent);
        CHECK(rig.server.client_updates.back().motion.animation == 28);
        m.x = start.x + 5.0f;
        motion(m);
    }
    for (int i = 0; i < 5; ++i) rig.step();
    CHECK(conn.player_position().x == doctest::Approx(start.x + 5.0f));
    // Given back: the box steps it again from there.
    net::box::Motion back = m;
    back.drives = false;
    motion(back);
    CHECK_FALSE(rig.box.body().display_drives());
    CHECK(rig.box.body().step().feet.x == doctest::Approx(start.x + 5.0f));
    // Taken again, then quiet past kDisplayQuiet: the box takes it back on its own.
    motion(m);
    REQUIRE(rig.box.body().display_drives());
    CHECK(rig.until([&] { return !rig.box.body().display_drives(); }, 2s));
    // A detach gives it back at once.
    motion(m);
    REQUIRE(rig.box.body().display_drives());
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Copy));
    rig.step();
    CHECK_FALSE(rig.box.body().display_drives());
    CHECK_FALSE(rig.box.own_state().box_moves); // (no /nav, /stick or /follow on)
}

TEST_CASE("box: /face while the display moves the body turns it, and the display takes the new heading") {
    test::ScratchDir scratch("hailstone_box_face");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data);
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    REQUIRE(rig.box.automation());
    auto& conn = *rig.box.connection();
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    REQUIRE(rig.box.attached());
    net::box::Motion m;
    const glm::vec3 at = conn.player_position();
    m.x = at.x;
    m.y = at.y;
    m.z = at.z;
    m.heading = 64.0f;
    net::box::Header h;
    h.sequence = 1;
    h.zone_generation = conn.xtargets().zone;
    m.body_resets = rig.box.own_state().body_resets; // (the take-backs the display has seen)
    rig.box.stream_request(net::box::encode_motion(h, m));
    rig.step();
    REQUIRE(rig.box.body().display_drives());
    const std::uint32_t resets = rig.box.own_state().body_resets;

    // MQ's /face heading is degrees clockwise from north: 90 is east, 384 of the 512 units (game/coords.h).
    const auto expected = game::mq_degrees_to_heading(90.0);
    REQUIRE(expected);
    conn.send_command("/face fast heading 90");
    CHECK(conn.player_heading() == doctest::Approx(*expected));
    CHECK(rig.box.body().step().yaw == doctest::Approx(game::heading_to_yaw(*expected)));
    // The box takes the body back, so the display starts again from the heading the own state now carries.
    CHECK_FALSE(rig.box.body().display_drives());
    CHECK(rig.box.own_state().body_resets == resets + 1);
    CHECK(rig.box.own_state().heading == doctest::Approx(*expected));
    // And the server is told.
    CHECK(rig.until([&] {
        if (rig.server.client_updates.empty()) return false;
        const float d = std::fmod(std::abs(rig.server.client_updates.back().motion.heading - *expected), 512.0f);
        return std::min(d, 512.0f - d) < 2.0f; // (a heading read back is signed)
    }));
}

TEST_CASE("box: /keypress holds a movement key on the body (E3's /rtz), and takes it from the display") {
    test::ScratchDir scratch("hailstone_box_keypress");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data);
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    REQUIRE(rig.box.automation());
    auto& conn = *rig.box.connection();
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    REQUIRE(rig.box.attached());
    std::uint64_t sequence = 0;
    const auto motion = [&](net::box::Motion m) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = conn.xtargets().zone;
        m.body_resets = rig.box.own_state().body_resets; // (the take-backs the display has seen)
        rig.box.stream_request(net::box::encode_motion(h, m));
        rig.step();
    };
    const glm::vec3 start = conn.player_position();
    net::box::Motion m;
    m.x = start.x;
    m.y = start.y;
    m.z = start.z;
    motion(m);
    REQUIRE(rig.box.body().display_drives());
    const std::uint32_t resets = rig.box.own_state().body_resets;

    // E3's line: the box takes the body from the display, says a mover runs, and walks it.
    conn.send_command("/nomodkey /keypress forward hold");
    rig.step();
    CHECK(rig.box.body().keys_held());
    CHECK_FALSE(rig.box.body().display_drives());
    CHECK(rig.box.own_state().body_resets == resets + 1);
    CHECK(rig.box.own_state().box_moves);
    CHECK(rig.until([&] { return glm::distance(conn.player_position(), start) > 2.0f; }, 3s));
    // A display's motion meanwhile is not the body's, until its player moves: their keys let go of the script's.
    motion(m);
    CHECK_FALSE(rig.box.body().display_drives());
    CHECK(rig.box.body().keys_held());
    m.player_moved = true;
    motion(m);
    CHECK_FALSE(rig.box.body().keys_held());
    CHECK(rig.box.body().display_drives());

    // Held again, then let go: no key held, and the box no longer moves the body.
    net::box::Motion back = m;
    back.drives = false;
    motion(back);
    REQUIRE_FALSE(rig.box.body().display_drives());
    conn.send_command("/keypress FORWARD hold");
    rig.step();
    CHECK(rig.box.body().keys_held());
    conn.send_command("/keypress forward release");
    rig.step();
    CHECK_FALSE(rig.box.body().keys_held());
    CHECK_FALSE(rig.box.own_state().box_moves);
    // Drive the body's steps explicitly: a tap after a step must survive passes with no step of its own.
    auto& body = rig.box.body();
    core::StepClock::Step st{2000, 17};
    const auto step = [&] {
        body.update(conn, std::span(&st, 1), 0.0);
        st.ms += st.elapsed_ms;
    };
    const auto no_step = [&] { body.update(conn, {}, 0.0); };
    step();
    conn.send_command("/keypress strafe_left");
    no_step();
    CHECK(body.keys_held());
    no_step();
    CHECK(body.keys_held());
    step();
    no_step();
    CHECK_FALSE(body.keys_held());

    // The previous tap's release and the next tap's press arrive in the same pass.
    conn.send_command("/keypress strafe_left");
    step();
    conn.send_command("/keypress strafe_left");
    no_step();
    CHECK(body.keys_held());
    no_step();
    CHECK(body.keys_held());
    step();
    no_step();
    CHECK_FALSE(body.keys_held());

    // Two taps before a step, or a tap of an already held key, also let go after stepping.
    conn.send_command("/keypress strafe_left");
    no_step();
    conn.send_command("/keypress strafe_left");
    no_step();
    CHECK(body.keys_held());
    step();
    no_step();
    CHECK_FALSE(body.keys_held());
    conn.send_command("/keypress strafe_left hold");
    step();
    conn.send_command("/keypress strafe_left");
    no_step();
    CHECK(body.keys_held());
    step();
    no_step();
    CHECK_FALSE(body.keys_held());

    // A jump takes the body even without a step due yet, and keeps it through the jump's crouch window.
    m.player_moved = false;
    m.body_resets = body.body_resets();
    body.apply_motion(conn, m, std::chrono::steady_clock::now());
    REQUIRE(body.display_drives());
    const auto jump_resets = body.body_resets();
    conn.send_command("/keypress jump");
    no_step();
    CHECK_FALSE(body.display_drives());
    CHECK(body.body_resets() == jump_resets + 1);
    CHECK(rig.box.own_state().box_moves);
    step();
    const auto& ctl = body.step().movement.controller();
    REQUIRE(ctl.jump_pending());
    for (int i = 0; i < 60 && body.keys_held(); ++i) step();
    CHECK(ctl.jump_ended() != 0);
    CHECK_FALSE(rig.box.own_state().box_moves);
    m.body_resets = body.body_resets();
    body.apply_motion(conn, m, std::chrono::steady_clock::now());
    CHECK(body.display_drives());
}

TEST_CASE("box: a spell gem key from the display casts in the box, and the server's reply ends the cast") {
    const GameDir* files = test::game_dir();
    if (!files) return; // EQ_GAME_DIR unset (the spell table is the game's)
    MockConfig config = MockConfig::standard();
    config.characters.front().class_ = 2; // a cleric: the profile's first gem holds Minor Healing (200)
    config.cast_reply = [](std::uint32_t) { return std::optional(std::chrono::milliseconds(3000)); };
    BoxRig rig("Gennro", std::move(config), files);
    CopyRig display(*files, "Gennro"); // (the display's copy, built from the box's stream)
    rig.box.set_stream_sink([&](std::vector<std::byte> b) { display.receive(b); });
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); },
                      60s));
    auto& conn = *rig.box.connection();
    // The mock answers 3000 ms after the cast goes out, just when the client would give up on it (1500 ms of cast time
    // and as much grace): only the answer may end the cast here.
    conn.set_cast_reply_timeout(false);
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    const auto pass = [&] {
        rig.step();
        for (auto& m : std::exchange(display.to_box, {})) rig.box.stream_request(m);
    };
    pass();
    REQUIRE(rig.box.attached());
    (void)rig.until([] { return false; }, 1s); // (the zone-in's stand and the first update)
    std::uint64_t sequence = 0;
    const auto press = [&](game::KeyCommand k) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = conn.xtargets().zone;
        rig.box.stream_request(
            net::box::encode_command(h, {net::box::CommandKind::Key, {}, {static_cast<std::int32_t>(k), 0, 0}}));
    };
    press(game::KeyCommand::TARGETME); // (Minor Healing wants a target, as in a window: F1, then the gem)
    press(game::KeyCommand::CAST1);
    CHECK(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::CastSpell) == 1; }));
    CHECK(conn.spell_state().casting.casting());
    // The copy shows the box's cast (its bar) and the gem's and the recovery's timers, which no packet carries.
    const auto shown = [&](auto&& f) { return pump(pass, [&] { return display.copy && f(*display.copy); }, 5s); };
    CHECK(shown([](const net::GameConnection& c) { return c.spell_state().casting.spell == 200u; }));
    REQUIRE(display.copy);
    const auto& copied = display.copy->spell_state();
    CHECK(copied.casting.cast_time == conn.spell_state().casting.cast_time);
    CHECK(std::abs(copied.casting.eta_ms - conn.spell_state().casting.eta_ms) <= 5);
    CHECK(std::abs(static_cast<std::int32_t>(copied.gems[0].ready - conn.spell_state().gems[0].ready)) <= 5);
    CHECK(std::abs(static_cast<std::int32_t>(copied.recovery_ready - conn.spell_state().recovery_ready)) <= 5);
    // The server's answer ends the cast in the box, and so in the copy; the spell's landing (its first OP_Action)
    // plays the casting animation on the caster, in the box and, forwarded, in the copy.
    const std::uint32_t box_seq = conn.world().player()->action_seq;
    const std::uint32_t copy_seq = display.copy->world().player()->action_seq;
    CHECK(rig.until([&] { return !conn.spell_state().casting.casting(); }, 10s));
    CHECK(rig.server.spell_landings == 1);
    CHECK(conn.world().player()->action_seq != box_seq);
    CHECK(shown([](const net::GameConnection& c) { return !c.spell_state().casting.casting(); }));
    CHECK(shown([&](const net::GameConnection& c) { return c.world().player()->action_seq != copy_seq; }));
}

TEST_CASE("box: a line while a box is shown: the box runs it, but the display's own commands, which it sends back") {
    const auto home = [](std::string_view line) { return app::box_line_home(line, false, nullptr); };
    using H = app::BoxLineHome;
    // The display's: the map, the display, sound and mouse settings, the chat windows' look, the skin, the camera,
    // the debug and client hooks.
    for (const char* line : {"/viewport 0 0 800 600", "/loadskin default 1", "/LOADSKIN default", "/showgrass off",
                             "/clearchat", "/map", "/mousespeed 3", "/debug_hudstats", "/perf", " /screenshot",
                             "/camera", "/foreground", "/settingsprofiles",
                             "/hssetting light_tweak \"dark mode\""})
        CHECK_MESSAGE(home(line) == H::Display, line);
    // The box's: chat, the game's commands, a plugin's or script's, the window's two that change the box, and the
    // windows' commands (its windows are the box's).
    for (const char* line : {"hello there", "/say hi", "/g inc", "/target Fippy", "/camp", "/quit", "/loc",
                             "/xtarget 1 autohater", "/hotbutton Hi 1 /say hi", "/e3 bark", "/lua run x",
                             "/echo hi", "/petitionqueue", ";chat", "/lootnodrop never", "/anon", "/filter",
                             "/chattabs", "/finditem sword", "/advi", "/chatmanager", "/layoutprofiles", "/note hi",
                             "/copylayout", "/abilitybook", "/keydiagnostics", "/clickcast"})
        CHECK_MESSAGE(home(line) == H::Box, line);
    CHECK(app::display_client_handler("Cmd_viewport"));
    CHECK(app::display_client_handler("Hailstone_camera"));
    CHECK(app::display_client_handler("Hailstone_settingsprofiles"));
    CHECK_FALSE(app::display_client_handler("Hailstone_finditem"));
    CHECK_FALSE(app::display_client_handler("Cmd_note"));
    // Every handler kept on the display is one of the table's, so a typed word reaches it.
    for (const std::string_view handler : app::kDisplayCommandHandlers) {
        const auto t = game::slash_commands();
        CHECK_MESSAGE(std::any_of(t.begin(), t.end(), [&](const game::SlashCommand& c) { return handler == c.handler; }),
                      handler);
    }
}

TEST_CASE("box: its console shows the chat kinds box.console_chat names; a script's output only when asked") {
    using K = net::ChatEvent::Kind;
    const auto line = [](K kind, std::string text, bool from_code = false) {
        net::ChatEvent c;
        c.kind = kind;
        c.text = std::move(text);
        c.from_code = from_code;
        return c;
    };
    const app::BoxConsoleChat d = app::box_console_chat(app::kBoxConsoleChatDefault);
    CHECK(d.unknown.empty());
    for (const K k : {K::Tell, K::Group, K::Raid, K::Guild, K::Shout, K::System}) CHECK(d.shows(line(k, "x")));
    for (const K k : {K::Say, K::Auction, K::OOC, K::Emote, K::Combat, K::Spell, K::Other})
        CHECK_FALSE(d.shows(line(k, "x")));
    CHECK_FALSE(d.shows(line(K::System, "E3 says", true))); // (a plugin's or script's own)

    const app::BoxConsoleChat c = app::box_console_chat("TELL,ooc  scripts, nonsense");
    CHECK(c.shows(line(K::Tell, "x")));
    CHECK(c.shows(line(K::OOC, "x")));
    CHECK_FALSE(c.shows(line(K::System, "x")));
    CHECK(c.shows(line(K::Tell, "x", true)));
    CHECK(c.unknown == std::vector<std::string>{"nonsense"});
    const app::BoxConsoleChat none = app::box_console_chat("none");
    CHECK(none.unknown.empty());
    CHECK_FALSE(none.shows(line(K::Tell, "x")));

    // The kind first; an item link as its name, a tag that is not one as its own text.
    CHECK(app::box_console_line(line(K::Tell, "Fippy tells you, 'hi'")) == "[tell] Fippy tells you, 'hi'");
    const std::string tag = "0" + std::string("00000001") + std::string(6 * 8 + 12, '0') + "0000ABCD" + "Rusty Sword";
    CHECK(app::box_console_line(line(K::Shout, "Bob shouts, 'look: \x12" + tag + "\x12!'")) ==
          "[shout] Bob shouts, 'look: Rusty Sword!'");
    CHECK(game::item_tags_as_text("odd \x12not a link\x12 and \x12unclosed") == "odd not a link and \x12unclosed");
}

TEST_CASE("box: the server's tells and shouts reach the box's console; its OOC does not, by default") {
    std::vector<std::string> console;
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, nullptr, {},
               [&](const std::string& line) { console.push_back(line); });
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    const auto has = [&](std::string_view text) {
        return std::any_of(console.begin(), console.end(),
                           [&](const std::string& l) { return l.find(text) != std::string::npos; });
    };
    rig.server.chat("Mock_Friend", 7, "a tell for you", "Gennro");
    rig.server.chat("Mock_Player", 3, "a shout for all");
    rig.server.chat("Mock_Player", 5, "an ooc line");
    REQUIRE(rig.until([&] { return has("a tell for you") && has("a shout for all"); }));
    for (int i = 0; i < 10; ++i) rig.step();
    CHECK_FALSE(has("an ooc line"));
    // (the MOTD and the zone's name come first, as system lines)
    CHECK(std::any_of(console.begin(), console.end(), [](const std::string& l) {
        return l.starts_with("[tell] ") && l.find("a tell for you") != std::string::npos;
    }));
}

TEST_CASE("box: the display's management commands, attached or not: camp, enter a character, switch, quit; and a launcher's") {
    // With the game's files: without its tables the character sheet is empty, and the HP it gives the connection
    // stands the camper up, which ends the camp (as in a window; the quit test above says so).
    const GameDir* files = test::game_dir();
    if (!files) return; // EQ_GAME_DIR unset
    MockConfig config = MockConfig::standard();
    auto other = config.characters.front();
    other.name = "Amalia";
    config.characters.push_back(other);
    // With its automation, as a box runs (its scripts' host and the stock windows read the connection).
    test::ScratchDir scratch("hailstone_box_management");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", config, files, &data);
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    // In the world with the zone-in done (the server's stand state of the zone-in comes after its last packets, and
    // stands a camper up, as a real zone's would).
    // (OP_ClientReady can come before the client's OP_WorldObjectsSent, which that stand state answers: some passes
    // more let the exchange end.)
    const auto settled = [&] {
        if (rig.box.status().state != BoxWindowState::InWorld || !rig.box.body().ready() || !rig.server.client_ready)
            return false;
        for (int i = 0; i < 50; ++i) rig.step();
        return true;
    };
    REQUIRE(rig.until(settled));
    CHECK_FALSE(rig.box.attached()); // (none of these needs the display attached)
    std::uint64_t sequence = 0;
    const auto send = [&](net::box::CommandKind kind, std::string text = {}) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = 12345; // (not read for these)
        rig.box.stream_request(net::box::encode_command(h, {kind, std::move(text)}));
    };
    const auto in_world_as = [&](std::string_view name) {
        const BoxStatus s = rig.box.status();
        return s.state == BoxWindowState::InWorld && s.character == name;
    };
    // (the camp's logout at once: the mock's zone does not run the 29 s)
    const auto fast_camp = [&] { rig.box.connection()->set_fast_camp(true); };

    // Camp: to character select, and it stays there.
    fast_camp();
    send(net::box::CommandKind::Camp);
    REQUIRE(rig.until_status(BoxWindowState::CharacterSelect));
    for (int i = 0; i < 20; ++i) rig.step();
    CHECK(rig.box.status().state == BoxWindowState::CharacterSelect);
    CHECK(rig.box.status().character.empty());
    CHECK_FALSE(rig.box.done());

    // Enter from character select.
    send(net::box::CommandKind::EnterCharacter, "Gennro");
    REQUIRE(rig.until([&] { return in_world_as("Gennro") && settled(); }));

    // Enter another while in the world: camped out first, then entered.
    fast_camp();
    send(net::box::CommandKind::EnterCharacter, "Amalia");
    REQUIRE(rig.until([&] { return in_world_as("Amalia") && settled(); }));
    const int camps = rig.server.camp_requests;
    send(net::box::CommandKind::EnterCharacter, "amalia"); // (the one it plays: nothing)
    for (int i = 0; i < 20; ++i) rig.step();
    CHECK(rig.server.camp_requests == camps);
    CHECK(in_world_as("Amalia"));

    // The same from a launcher's command file, for a window that does not reach the box over the link (a normal
    // login's launch panel): camp, then enter.
    CHECK_FALSE(rig.box.launcher_command("focus")); // (a window's: a box has none)
    CHECK_FALSE(rig.box.launcher_command("enter ")); // (no character)
    fast_camp();
    CHECK(rig.box.launcher_command("camp"));
    REQUIRE(rig.until_status(BoxWindowState::CharacterSelect));
    CHECK(rig.box.launcher_command("enter Amalia"));
    REQUIRE(rig.until([&] { return in_world_as("Amalia") && settled(); }));

    // Quit: in the world, /exit at once.
    send(net::box::CommandKind::Quit);
    REQUIRE(rig.until([&] { return rig.box.done(); }));
    CHECK(rig.box.exit_code() == 0);
}

TEST_CASE("box: a display's command runs once, attached, in the zone it was typed in; a new display counts again") {
    test::ScratchDir scratch("hailstone_box_command");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data); // (with its automation, which has /echo)
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    const auto said = [&](std::string_view text) {
        std::size_t n = 0;
        for (const auto& l : rig.box.streamer()->chat_ring())
            if (l.event.text.find(text) != std::string::npos) ++n;
        return n;
    };
    const auto send = [&](std::uint64_t sequence, std::string text, int zone_offset = 0) {
        net::box::Header h;
        h.sequence = sequence;
        h.zone_generation = rig.box.connection()->xtargets().zone + static_cast<std::uint32_t>(zone_offset);
        rig.box.stream_request(net::box::encode_command(h, {net::box::CommandKind::Line, std::move(text)}));
        for (int i = 0; i < 5; ++i) rig.step();
    };
    const auto watch = [&](net::box::Watch w) {
        rig.box.stream_request(net::box::encode_watch({}, w));
        rig.step();
    };

    // Not attached: dropped (a gameplay command is the attached box's only).
    send(1, "/echo unattached");
    CHECK(said("unattached") == 0);
    watch(net::box::Watch::Copy);
    send(2, "/echo kept");
    CHECK(said("kept") == 0);

    // Attached: run as typed in a window (a script's command here), once.
    watch(net::box::Watch::Attached);
    REQUIRE(rig.box.attached());
    send(3, "/echo typed on the display");
    CHECK(said("typed on the display") == 1);
    send(3, "/echo typed on the display"); // (the same again)
    send(2, "/echo an older one");
    CHECK(said("typed on the display") == 1);
    CHECK(said("an older one") == 0);

    send(4, "/ech by a short form");
    CHECK(said("by a short form") == 1);

    // Typed in another zone: dropped.
    send(5, "/echo another zone", 1);
    CHECK(said("another zone") == 0);

    // Another display counts its commands from 1 again.
    rig.box.display_changed();
    watch(net::box::Watch::Attached);
    send(1, "/echo a new display");
    CHECK(said("a new display") == 1);
}

TEST_CASE("box: arguments are a box window's") {
    auto o = parse({"--server", "mock", "--account", "tester", "--character", "Gennro", "--world", "Mock EQEmu",
                    "--minimized", "--background-fps", "-1", "--box-child", "--game-dir", "/eq"});
    CHECK(o.error.empty());
    CHECK(o.server == "mock");
    CHECK(o.account == "tester");
    CHECK(o.character == "Gennro");
    CHECK(o.world == "Mock EQEmu");
    CHECK(o.box_child);
    CHECK(o.game_dir == "/eq");
    CHECK_FALSE(o.no_enter);

    CHECK(parse({"--server", "mock", "--account", "tester", "--no-enter"}).no_enter);
    CHECK_FALSE(parse({"--account", "tester"}).error.empty());           // no server
    CHECK_FALSE(parse({"--server", "mock"}).error.empty());              // no account
    CHECK_FALSE(parse({"--server", "mock", "--account"}).error.empty()); // a value missing
    CHECK_FALSE(parse({"--server", "mock", "--account", "a", "--zone", "x"}).error.empty());
    CHECK(parse({"--help"}).help);
}

TEST_CASE("box: it takes the command line a box set starts a headless entry with") {
    BoxSet set;
    set.background_fps = -1;
    const BoxEntry e{"tester", "Mock EQEmu", "Gennro", "", true, true, true};
    app::BoxStartArgs a;
    a.server_id = "mock";
    a.game_dir = "/eq";
    a.classic_dir = "/classic";
    const auto args = app::box_start_args(e, set, a);
    REQUIRE(std::filesystem::path(args[0]).filename() == "hailstone_box");
    const std::vector<std::string_view> rest(args.begin() + 1, args.end());
    const auto o = app::parse_box_args(rest);
    CHECK(o.error.empty());
    CHECK(o.server == "mock");
    CHECK(o.account == "tester");
    CHECK(o.character == "Gennro");
    CHECK(o.world == "Mock EQEmu");
    CHECK(o.box_child);
    CHECK(o.game_dir == "/eq");
    CHECK(o.classic_dir == "/classic");
    CHECK_FALSE(o.console);

    BoxSet with_console = set;
    with_console.show_console = true;
    const auto con_args = app::box_start_args(e, with_console, a);
    const std::vector<std::string_view> con_rest(con_args.begin() + 1, con_args.end());
    CHECK(app::parse_box_args(con_rest).console);
}

TEST_CASE("box: its loop passes box.fps times a second, 144 unset, never fewer than 30") {
    Config config;
    CHECK(app::box_fps(config) == 144);
    config.set_int("box.fps", 60);
    CHECK(app::box_fps(config) == 60);
    config.set_int("box.fps", 10); // below OnPulse's floor
    CHECK(app::box_fps(config) == 30);
    config.set_int("box.fps", 100000);
    CHECK(app::box_fps(config) == 1000);
}

TEST_CASE("box: the world an automatic Play picks") {
    const auto list = worlds({"Alpha", "Beta", "Beta Two"});
    // the launcher's world, by name or id; never another when it is missing
    CHECK(app::auto_play_world(list, "beta", "Alpha", "", true).world == &list[1]);
    CHECK(app::auto_play_world(list, "3", "", "", true).world == &list[2]);
    CHECK(app::auto_play_world(list, "Gamma", "", "", true).world == nullptr);
    // a box login's saved world, then the server's last played, then the first
    CHECK(app::auto_play_world(list, "", "Beta", "Alpha", true).world == &list[1]);
    CHECK(app::auto_play_world(list, "", "Gamma", "Alpha", true).world == nullptr);
    CHECK(app::auto_play_world(list, "", "", "Beta Two", true).world == &list[2]);
    CHECK(app::auto_play_world(list, "", "", "Gamma", true).world == &list[0]);
    // a test login (not a box) plays the first, whatever was saved
    CHECK(app::auto_play_world(list, "", "Beta", "Beta", false).world == &list[0]);
    // an empty list waits unless a world is named
    CHECK(app::auto_play_world({}, "", "", "", true).wait);
    CHECK_FALSE(app::auto_play_world({}, "", "Beta", "", true).wait);
}

TEST_CASE("box: the character a box login enters") {
    CHECK(app::box_login_character("Saved", "", false) == "Saved");
    CHECK(app::box_login_character("Saved", "Named", false) == "Named");
    CHECK(app::box_login_character("Saved", "Named", true).empty());
}

TEST_CASE("box: logs in, plays the world and enters its character") {
    BoxRig rig("Gennro");
    rig.box.start();
    REQUIRE(rig.until_status(BoxWindowState::InWorld));
    CHECK(rig.box.status().character == "Gennro");
    REQUIRE(rig.box.connection());
    CHECK(rig.box.connection()->state() == net::ConnectionState::InZone);
    CHECK(rig.server.login_user == "tester");
    CHECK_FALSE(rig.box.done());

    // Asked to quit in the world, it exits at once (/exit), not camping.
    rig.box.quit();
    CHECK(rig.until([&] { return rig.box.done(); }));
    CHECK(rig.box.exit_code() == 0);
    CHECK(rig.server.camp_requests == 0);
}

TEST_CASE("box: its log goes on in the character's file at the zone-in, as a window's") {
    test::ScratchDir tmp("box_run_log");
    REQUIRE(log::open_run_log(tmp.path(), "box"));
    const std::filesystem::path startup = log::file_path();
    log::info("box run log test: before the zone-in");
    BoxRig rig("Gennro");
    rig.box.start();
    // (the zone-in's pass, once the chat server has named the server)
    REQUIRE(rig.until([&] { return path_utf8(log::file_path().filename()).find("_Gennro_") != std::string::npos; }));
    const std::filesystem::path now = log::file_path();
    log::close_file();
    const std::string start_name = path_utf8(startup.filename()), name = path_utf8(now.filename());
    REQUIRE(start_name.ends_with("-box.log"));
    const std::string prefix = start_name.substr(0, start_name.size() - std::string_view("-box.log").size());
    CHECK(name.starts_with(prefix + "_Gennro_"));
    CHECK(name.ends_with(".log"));
    std::ifstream in(now);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text.find("box run log test: before the zone-in") != std::string::npos); // (the start-up file's, copied in)
}

TEST_CASE("box: /quit or /exit typed in a box ends it, as in a window") {
    for (const char* line : {"/quit", "/exit"}) {
        BoxRig rig("Gennro");
        rig.box.start();
        REQUIRE(rig.until_status(BoxWindowState::InWorld));
        rig.box.connection()->send_command(line);
        CHECK_MESSAGE(rig.until([&] { return rig.box.done(); }), line);
        CHECK(rig.box.exit_code() == 0);
    }
}

TEST_CASE("box: --no-enter stops at character select, and quits from there at once") {
    BoxRig rig("");
    rig.box.start();
    REQUIRE(rig.until_status(BoxWindowState::CharacterSelect));
    rig.box.quit();
    CHECK(rig.box.done());
    CHECK(rig.box.exit_code() == 0);
}

TEST_CASE("box: a character not on the account stops at character select, saying why") {
    BoxRig rig("Nobody");
    rig.box.start();
    REQUIRE(rig.until([&] { return !rig.box.status().note.empty(); }));
    CHECK(rig.box.status().state == BoxWindowState::CharacterSelect);
    CHECK(rig.box.status().note.find("Nobody") != std::string::npos);
    CHECK_FALSE(rig.box.done());
}

TEST_CASE("box: a character still in the world is removed, and the box plays on") {
    MockConfig config = MockConfig::standard();
    config.play_error = net::login_error::CharacterOnline; // 302
    config.kick_reply = net::login_error::NoError;
    BoxRig rig("Gennro", config);
    rig.box.start();
    REQUIRE(rig.until_status(BoxWindowState::InWorld));
    CHECK(rig.server.kick_requests == 1);
    CHECK(rig.server.play_requests == 2);
}

TEST_CASE("box: the body stands at its spawn and reports its position") {
    BoxRig rig("Gennro");
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready(); }));
    const game::Spawn* me = rig.box.connection()->world().player();
    REQUIRE(me);
    // (the mock's files are not there: no collision, so the body stays where the zone-in put it)
    CHECK_FALSE(rig.box.body().collision_loaded());
    const glm::vec3 feet = rig.box.body().step().feet;
    CHECK(feet.x == doctest::Approx(me->position.x));
    CHECK(feet.y == doctest::Approx(me->position.y));
    CHECK(feet.z == doctest::Approx(me->position.z - me->heights.avatar_height));
    const std::size_t sent = rig.server.client_updates.size();
    CHECK(rig.until([&] { return rig.server.client_updates.size() > sent; }));
}

TEST_CASE("box: NPCs near the player are walls to its body") {
    BoxRig rig("Gennro");
    // The mock's own NPCs made swarm pets (not targetable by hotkey: no wall), out of the count: a guard that is
    // targetable, 20 units from the player, and one 300 away, past the reach of 100.
    for (auto& [zone_id, zone] : rig.server.config.zones)
        for (auto& npc : zone.spawns) npc.targetable_with_hotkey = false;
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready(); }));
    const glm::vec3 me = game::world_to_server(rig.box.body().step().feet);
    for (auto [id, dx] : {std::pair<std::uint32_t, float>{160, 20.0f}, {161, 300.0f}}) {
        net::Spawn s = make_spawn("Guard_Near", id, 1, 1, me.x + dx, me.y, me.z + 3.0f);
        s.targetable = s.targetable_with_hotkey = true;
        rig.server.add_spawn(s);
    }
    REQUIRE(rig.until([&] { return rig.box.connection()->world().spawns.count(161) != 0; }));
    REQUIRE(rig.until([&] { return !rig.box.body().step().npc_bodies.empty(); }));
    CHECK(rig.box.body().step().npc_bodies.size() == 1);
    CHECK(rig.box.body().step().npc_bodies.front().id == 160);
    CHECK(rig.box.body().step().riding_id == 0);
}

TEST_CASE("box: the character's blocked buffs are sent at each zone-in and kept in its ini, as a window's") {
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, nullptr, {}, {}, true);
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready() && !rig.box.body().actions().char_ini_path().empty(); }));
    auto& conn = *rig.box.connection();
    // The connection has the character's ini: what the server's answer sets is saved there (Handle_OP_BlockedBuffs
    // writes all 30 slots), as the window's.
    net::BlockedBuffs answer;
    answer.spells = {13};
    answer.initialise = true;
    rig.server.zone.send_reliable(net::encode(answer));
    REQUIRE(rig.until([&] { return conn.blocked_buffs(false) == std::vector<std::int32_t>{13}; }));
    CHECK(rig.box.body().actions().char_ini_int("BlockedSpells", "BlockedSpellID0", -1) == 13);
    CHECK(rig.box.body().actions().char_ini_int("BlockedSpells", "BlockedSpellID1", 0) == -1);
    // The next zone-in sends the list from the ini (EQEmu keeps it for the session only).
    const auto sent = [&] {
        for (const auto& packet : rig.server.zone_log)
            if (net::is_op(packet, net::Op::BlockedBuffs))
                if (auto b = net::decode_blocked_buffs(packet); b && b->initialise && !b->pet &&
                                                                 b->spells == std::vector<std::int32_t>{13})
                    return true;
        return false;
    };
    CHECK_FALSE(sent());
    const std::string first = rig.box.body().zone();
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(rig.until([&] { return rig.box.body().ready() && rig.box.body().zone() != first; }));
    CHECK(rig.until([&] { return sent(); }));
    CHECK(rig.box.connection()->blocked_buffs(false) == std::vector<std::int32_t>{13});
}

TEST_CASE("box: MacroQuest's player commands run in the box, as in a window (E3's /removebuff, /nomodkey /itemnotify)") {
    test::ScratchDir scratch("hailstone_box_player_commands");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data);
    rig.box.start();
    REQUIRE(rig.box.automation());
    // The window's (app/player_commands.h): each the client's in the box too, so the box's interpreter takes it.
    for (const char* name : {"/makemevisible", "/removelev", "/removeaura", "/removebuff", "/removepetbuff", "/popup",
                             "/popcustom", "/popupecho", "/memspell", "/itemnotify", "/notify", "/nomodkey",
                             "/shiftkey", "/ctrlkey", "/click", "/luasocial"})
        CHECK_MESSAGE(rig.box.automation()->hooks().reserved_command(name), name);
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    REQUIRE(conn.inventory().at(net::ItemSlot::possessions(net::kSlotPrimary)));
    // /nomodkey /itemnotify: the primary slot's left click picks its item up, told to the server.
    const int moves = MockEqServer::count(rig.server.zone_log, net::Op::MoveItem);
    conn.send_command("/nomodkey /itemnotify 13 leftmouseup");
    CHECK(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::MoveItem) > moves; }));
}

TEST_CASE("box: a zone change while the display moves the body is the box's until it stands in the next zone") {
    // The display took the body straight back at the zone line and went on from where it was in the last zone after
    // its own zone-in, putting the box there. The box takes it at the request, says so (box_moves) until its body is
    // ready in the next zone, and a motion of the last zone's is dropped.
    BoxRig rig("Gennro");
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    const glm::vec3 start = conn.player_position();
    const std::uint32_t old_zone = conn.xtargets().zone;
    std::uint64_t sequence = 0;
    const auto motion = [&](std::uint32_t zone) {
        net::box::Motion m;
        m.x = start.x + 3.0f;
        m.y = start.y;
        m.z = start.z;
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = zone;
        m.body_resets = rig.box.own_state().body_resets; // (the take-backs the display has seen)
        rig.box.stream_request(net::box::encode_motion(h, m));
        rig.step();
    };
    motion(old_zone);
    REQUIRE(rig.box.body().display_drives());
    CHECK_FALSE(rig.box.own_state().box_moves);
    const std::string first = rig.box.body().zone();
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    // On the way: the box's.
    REQUIRE(rig.until([&] { return rig.box.own_state().box_moves; }));
    CHECK_FALSE(rig.box.body().display_drives());
    motion(old_zone); // (the display's, sent before it knew: another zone's)
    CHECK_FALSE(rig.box.body().display_drives());
    // In the next zone, where the server put it: the display may take it again.
    REQUIRE(rig.until([&] { return rig.box.body().ready() && rig.box.body().zone() != first; }));
    CHECK(rig.until([&] { return !rig.box.own_state().box_moves; }));
    const glm::vec3 there = game::server_to_world({20.0f, 10.0f, 3.0f});
    CHECK(conn.player_position().x == doctest::Approx(there.x));
    CHECK(conn.player_position().y == doctest::Approx(there.y));
    motion(old_zone);
    CHECK_FALSE(rig.box.body().display_drives());
    CHECK(conn.player_position().x == doctest::Approx(there.x));
}

TEST_CASE("box: a zone change takes the last zone's door objects from the connection") {
    // The door riders' reach reads the zone's WorldObjects. The connection kept it over the zone load that frees them
    // and asked it for the next zone's doors, processed before the body's first step there: every box that zoned
    // crashed when a door there was moving.
    BoxRig rig("Gennro");
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    REQUIRE(rig.until([&] { return conn.door_riders() != nullptr; })); // (the body's steps set it)
    const std::string first = rig.box.body().zone();
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    // The pass that loaded the next zone, its doors yet to come.
    REQUIRE(rig.until([&] { return rig.box.body().zone() != first; }));
    REQUIRE_FALSE(rig.box.body().ready());
    CHECK(conn.door_riders() == nullptr);
    // Standing in it, the body is the doors' rider again.
    CHECK(rig.until([&] { return rig.box.body().ready() && conn.door_riders() != nullptr; }));
}

TEST_CASE("box: an item on a hot button acts in the box, as in a window") {
    // The hot buttons' reach outside the actions code (HotButtonHooks) was the window's alone: an item's button did
    // nothing in a box (its socials worked). A right click on one is the item's right click: a bag opens.
    test::ScratchDir scratch("hailstone_box_item_button");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    MockConfig config = MockConfig::standard();
    net::Item bag = make_item(1003, "Backpack", 27);
    bag.item_class = 1;
    bag.bag_slots = 8;
    config.characters[0].inventory.push_back(bag);
    BoxRig rig("Gennro", std::move(config), nullptr, &data);
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    REQUIRE(rig.box.ui_api());
    auto& conn = *rig.box.connection();
    REQUIRE(rig.until([&] { return conn.inventory().at(net::ItemSlot::possessions(27)) != nullptr; }));
    game::HotButton button;
    button.type = game::HotButtonType::InventorySlot;
    button.slot = 27;
    button.label = "Backpack";
    rig.box.body().actions().set_hot_button(0, 0, button);
    const auto& host = rig.box.ui_host();
    REQUIRE(host.hot_button_menu);
    // What a bag's right click plays (its window opening), as a right click on its slot.
    const auto cues = [&] {
        std::vector<std::pair<int, std::uint32_t>> out;
        for (const net::SoundCue& cue : conn.take_sound_cues())
            out.emplace_back(static_cast<int>(cue.kind), static_cast<std::uint32_t>(cue.spell));
        return out;
    };
    (void)cues();
    rig.box.ui_api()->right_click_item(net::ItemSlot::possessions(27)); // opened by hand
    const auto by_hand = cues();
    REQUIRE_FALSE(by_hand.empty());
    rig.box.ui_api()->right_click_item(net::ItemSlot::possessions(27)); // and closed
    (void)cues();
    host.hot_button_menu(0, 0); // the button's right click: the same
    CHECK(cues() == by_hand);
    rig.box.ui_api()->right_click_item(net::ItemSlot::possessions(27)); // (closed again)
    (void)cues();
    REQUIRE(host.press_hot_button);
    // Its key (DoHotButton, mouse 0: the slot's right click). A mouse press of an item button runs nothing there
    // (DoHotButton returns for types 5 and 13), in a window too.
    host.press_hot_button(0, 0, false);
    CHECK(cues() == by_hand);
}

TEST_CASE("box: a teleport in the zone while the display moves the body: the display takes the new place") {
    // A teleport item or spell (the server's request for the zone the box is in: DoTeleportB). The box takes the body
    // back, and its own state must carry the new place with that: the display started again from the place in it,
    // which was still the old one, and its next motion moved the box back.
    BoxRig rig("Gennro");
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    const glm::vec3 start = conn.player_position();
    net::box::Motion m;
    m.x = start.x;
    m.y = start.y;
    m.z = start.z;
    net::box::Header h;
    h.sequence = 1;
    h.zone_generation = conn.xtargets().zone;
    m.body_resets = rig.box.own_state().body_resets; // (the take-backs the display has seen)
    rig.box.stream_request(net::box::encode_motion(h, m));
    rig.step();
    REQUIRE(rig.box.body().display_drives());
    const std::uint32_t resets = rig.box.own_state().body_resets;
    const std::string zone = rig.box.body().zone();
    rig.server.request_zone_change(rig.server.current_zone(), 40.0f, 30.0f, 3.0f); // (server y, x, z)
    REQUIRE(rig.until([&] { return rig.box.own_state().body_resets != resets; }));
    CHECK(rig.box.body().zone() == zone); // (no zone change)
    const net::box::OwnState own = rig.box.own_state();
    const glm::vec3 there = game::server_to_world({40.0f, 30.0f, 3.0f});
    CHECK(own.x == doctest::Approx(there.x).epsilon(0.01));
    CHECK(own.y == doctest::Approx(there.y).epsilon(0.01));
    CHECK_FALSE(rig.box.body().display_drives());
    // The display's motion sent before it saw the take-back, of the old place (in flight): dropped, or it moved the
    // box back there.
    h.sequence = 2;
    rig.box.stream_request(net::box::encode_motion(h, m));
    rig.step();
    CHECK_FALSE(rig.box.body().display_drives());
    CHECK(conn.player_position().x == doctest::Approx(there.x).epsilon(0.01));
    // Once it has seen it, it takes the body again from the new place.
    m.x = there.x;
    m.y = there.y;
    m.body_resets = own.body_resets;
    h.sequence = 3;
    rig.box.stream_request(net::box::encode_motion(h, m));
    rig.step();
    CHECK(rig.box.body().display_drives());
}

TEST_CASE("box: the windows a box shows or hides are kept in its character's UI.ini, at its exit") {
    // A box loaded the character's UI.ini and never saved it: the group window closed in a box was open again at its
    // next login. It saves as a window does, at an exit (and a camp, and a new UI).
    test::ScratchDir scratch("hailstone_box_layout_save");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, {}, {}, true);
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    app::BoxUi ui;
    ui.pack_id = "modern";
    ui.pack_dir = std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    ui.settings_file = data / "modern.txt";
    ui.data_root = data / "ui-data";
    ui.width = 1280.0f;
    ui.height = 800.0f;
    rig.box.set_ui(ui);
    REQUIRE(rig.box.lua_ui());
    rig.step(); // (the character's layout loaded)
    REQUIRE(rig.box.ui_api());
    rig.box.ui_api()->show("GroupWindow", true);
    rig.step();
    rig.box.ui_api()->show("GroupWindow", false);
    rig.step();
    rig.box.quit();
    REQUIRE(rig.until([&] { return rig.box.done(); }));
    core::file_writer().flush();
    std::optional<std::string> text;
    for (const auto& f : std::filesystem::recursive_directory_iterator(rig.servers.path()))
        if (f.path().filename() == "UI.ini") text = read_text_file(f.path());
    REQUIRE(text);
    const auto section = text->find("[GroupWindow]");
    REQUIRE(section != std::string::npos);
    const auto next = text->find('[', section + 1);
    const std::string group = text->substr(section, next == std::string::npos ? std::string::npos : next - section);
    CHECK(group.find("Show=0") != std::string::npos);
}

TEST_CASE("box: a server move to another zone takes the body there") {
    BoxRig rig("Gennro");
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready(); }));
    const std::string first = rig.box.body().zone();
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(rig.until([&] { return rig.box.body().ready() && rig.box.body().zone() != first; }));
    CHECK(rig.box.body().zone() == "qeynos");
    CHECK(rig.box.status().state == BoxWindowState::InWorld);
}

TEST_CASE("box: with the game's files the body stands on the zone's floor") {
    const GameDir* files = test::game_dir();
    if (!files) return; // EQ_GAME_DIR unset
    BoxRig rig("Gennro", MockConfig::standard(), files);
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready(); }, 60s)); // (the collision build takes a while)
    REQUIRE(rig.box.body().collision_loaded());
    // A second of steps: the first landing check stands the body on the floor, as the window's does.
    (void)rig.until([] { return false; }, 1s);
    const glm::vec3 feet = rig.box.body().step().feet;
    const auto floor = rig.box.body().collision()->floor_below(feet + glm::vec3(0, 0, 2.0f), 0.0f);
    REQUIRE(floor);
    CHECK(std::abs(feet.z - *floor) < 0.5f);
}

TEST_CASE("box: with the game's files the character swings at its target") {
    const GameDir* files = test::game_dir();
    if (!files) return; // EQ_GAME_DIR unset (the character sheet needs the game's tables)
    BoxRig rig("Gennro", MockConfig::standard(), files);
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready() && rig.box.body().character(); }, 60s));
    (void)rig.until([] { return false; }, 1s); // (standing on the floor)
    // A rat three units in front of the player.
    const auto& step = rig.box.body().step();
    const glm::vec3 at = step.feet + glm::vec3(0, 0, step.floor_offset) +
                         3.0f * glm::vec3(std::cos(step.yaw), std::sin(step.yaw), 0.0f);
    const glm::vec3 s = game::world_to_server(at);
    rig.server.add_spawn(make_spawn("a_rat002", 150, 1, 54, s.x, s.y, s.z));
    auto& conn = *rig.box.connection();
    REQUIRE(rig.until([&] { return conn.world().spawns.count(150) != 0; }));
    conn.set_target(150);
    conn.set_auto_attack(true);
    // The swing timers run in the box's step (ActionsUi's, as the window's): the first swing waits a whole delay.
    REQUIRE(conn.auto_attack());
    CHECK(rig.until([&] { return rig.box.body().actions().attack_state().last_primary != 0; }, 10s));

    // Asked to quit, it exits at once (/exit), not camping.
    conn.set_auto_attack(false);
    rig.box.quit();
    CHECK(rig.until([&] { return rig.box.done(); }));
    CHECK(rig.box.exit_code() == 0);
    CHECK(rig.server.camp_requests == 0);
}

TEST_CASE("box: with the game's files a door gets its model's collision") {
    const GameDir* files = test::game_dir();
    if (!files) return; // EQ_GAME_DIR unset
    BoxRig rig("Gennro", MockConfig::standard(), files);
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready(); }, 60s));
    const assets::Zone* zone = rig.box.body().objects_zone();
    REQUIRE(zone);
    REQUIRE(rig.box.body().objects());
    // A door wearing one of the zone's own object models (as the server's doors do), beside the player.
    std::string model;
    for (const auto& [name, mesh] : zone->objects)
        if (!mesh.indices.empty()) {
            model = name;
            break;
        }
    REQUIRE_FALSE(model.empty());
    auto& conn = *rig.box.connection();
    const glm::vec3 at = conn.world().player()->position;
    net::DoorRecord door;
    door.door_id = 38;
    door.name = model;
    door.x = at.y + 10.0f;
    door.y = at.x;
    door.z = at.z;
    rig.server.zone.send_reliable(net::encode_spawn_doors({door}));
    REQUIRE(rig.until([&] { return conn.door(38) != nullptr; }));
    // Its model read as geometry alone (no renderer), so the door collides and has its reach.
    CHECK(rig.until([&] { return rig.box.body().objects()->modelled_doors() == 1; }));
    CHECK(rig.box.body().objects()->door_radius(38) > 0.0f);
}

TEST_CASE("box: a door the display clicked is used in the box, and the mock opens and closes it") {
    // A door of the zone's (the mock's --door): beside where the character stands, closed, plain.
    MockConfig config = MockConfig::standard();
    MockZone& zone = config.zones.at(2);
    net::DoorRecord record;
    record.door_id = 1;
    record.name = "DOOR1";
    record.x = zone.start_x + 5.0f;
    record.y = zone.start_y;
    record.z = zone.start_z;
    zone.doors = {record};
    const GameDir* files = test::game_dir(); // (the door's model, for its reach: North Qeynos's DOOR1)
    BoxRig rig("Gennro", config, files);
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); },
                      60s));
    auto& conn = *rig.box.connection();
    REQUIRE(rig.until([&] { return conn.door(1) != nullptr; })); // (sent at the zone-in)
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    REQUIRE(rig.box.attached());
    std::uint64_t sequence = 0;
    const auto send = [&](net::box::Command c) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = conn.xtargets().zone;
        rig.box.stream_request(net::box::encode_command(h, c));
        for (int i = 0; i < 5; ++i) rig.step();
    };
    const glm::vec3 point = conn.door(1)->world_position();
    const net::box::Command click{net::box::CommandKind::WorldClick, app::world_click_point_text(point),
                                  {net::box::kWorldClickDoor, 1, 1}};
    // An item on the cursor that is no key: not used on the door; to the ground, asked first, as the window's click.
    REQUIRE(conn.inventory().at(net::ItemSlot::possessions(net::kSlotPrimary)));
    conn.click_slot(net::ItemSlot::possessions(net::kSlotPrimary));
    REQUIRE(conn.inventory().cursor());
    send(click);
    CHECK(rig.server.door_clicks.empty());
    CHECK(rig.box.drop_confirm());
    rig.box.drop_confirm() = false;
    conn.click_slot(net::ItemSlot::possessions(net::kSlotPrimary)); // (put back)
    REQUIRE_FALSE(conn.inventory().cursor());
    // An empty cursor: the box uses the door (OP_ClickDoor, no key), and the server's answer opens it; the next
    // click closes it. Without the game's files the box has no door model (no reach): nothing is sent.
    if (!rig.box.body().objects() || !rig.until([&] { return rig.box.body().objects()->modelled_doors() == 1; }, 10s)) {
        send(click);
        CHECK(rig.server.door_clicks.empty());
        return;
    }
    send(click);
    REQUIRE(rig.until([&] { return rig.server.door_clicks.size() == 1; }));
    CHECK(rig.server.door_clicks[0].door_id == 1);
    CHECK(rig.server.door_clicks[0].item_id == 0xffffffffu);
    CHECK(rig.until([&] { return conn.door(1)->state != game::kSwitchClosed; }));
    CHECK(rig.until([&] { return conn.door(1)->state == game::kSwitchOpen; }, 10s));
    send(click);
    REQUIRE(rig.until([&] { return rig.server.door_clicks.size() == 2; }));
    CHECK(rig.until([&] { return conn.door(1)->state == game::kSwitchClosed; }, 10s));
}

TEST_CASE("box: a right click on a spawn from the display does the window's right click in the box") {
    BoxRig rig("Gennro");
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    REQUIRE(rig.box.attached());
    std::uint64_t sequence = 0;
    const auto send = [&](net::box::Command c) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = conn.xtargets().zone;
        rig.box.stream_request(net::box::encode_command(h, c));
        for (int i = 0; i < 5; ++i) rig.step();
    };
    // Guard_Bob (an NPC, not a merchant) with the display's "right click considers" on: a consider, as the window's.
    const auto considers = MockEqServer::count(rig.server.zone_log, net::Op::Consider);
    send({net::box::CommandKind::WorldClick, "640 360",
          {net::box::kWorldClickSpawnRight, 102, net::box::kRightClickConsiderNpc}});
    CHECK(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::Consider) == considers + 1; }));
    // With it off: nothing sent (the original's right click on an NPC that offers nothing).
    send({net::box::CommandKind::WorldClick, "640 360", {net::box::kWorldClickSpawnRight, 102, 0}});
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::Consider) == considers + 1);
    // A spawn not here: nothing.
    send({net::box::CommandKind::WorldClick, "640 360",
          {net::box::kWorldClickSpawnRight, 9999, net::box::kRightClickConsiderNpc}});
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::Consider) == considers + 1);
}

TEST_CASE("box: an item dropped from the display lands on the ground, and a click on it picks it up again") {
    BoxRig rig("Gennro");
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    REQUIRE(rig.box.attached());
    std::uint64_t sequence = 0;
    const auto send = [&](net::box::Command c) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = conn.xtargets().zone;
        rig.box.stream_request(net::box::encode_command(h, c));
        for (int i = 0; i < 5; ++i) rig.step();
    };
    // The sword picked up (the mock follows the move), the ground clicked: the box asks, and its yes drops it.
    const auto sword = net::ItemSlot::possessions(net::kSlotPrimary);
    REQUIRE(conn.inventory().at(sword));
    const std::uint32_t id = conn.inventory().at(sword)->id;
    conn.click_slot(sword);
    REQUIRE(conn.inventory().cursor());
    REQUIRE(rig.until([&] {
        return std::ranges::any_of(rig.server.held_items(), [](const net::Item& i) { return i.slot.slot == net::kSlotCursor; });
    }));
    send({net::box::CommandKind::WorldClick, {}, {net::box::kWorldClickGround, 0, 0}});
    REQUIRE(rig.box.drop_confirm());
    rig.box.drop_confirm() = false;
    REQUIRE(conn.drop_cursor_on_ground(true)); // (the confirmation's yes)
    CHECK_FALSE(conn.inventory().cursor());
    // The mock puts it at the character's feet, as EQEmu's DropItem.
    REQUIRE(rig.until([&] { return conn.ground_objects().size() == 1; }));
    CHECK(rig.server.ground_drops == 1);
    const std::uint32_t drop = conn.ground_objects()[0].drop_id;
    // A click on it from the display: the box picks it up; it leaves the ground and is on the cursor again.
    send({net::box::CommandKind::WorldClick, {}, {net::box::kWorldClickObject, static_cast<std::int32_t>(drop), 0}});
    REQUIRE(rig.until([&] { return rig.server.ground_pickups == 1; }));
    CHECK(rig.until([&] { return conn.ground_objects().empty() && conn.inventory().cursor() != nullptr; }));
    REQUIRE(conn.inventory().cursor());
    CHECK(conn.inventory().cursor()->id == id);
}

TEST_CASE("box: a world click's point goes as text and back, exactly") {
    const glm::vec3 p{-285.125f, 1e-7f, 3.5f};
    CHECK(app::world_click_point(app::world_click_point_text(p)) == p);
    CHECK_FALSE(app::world_click_point(""));
    CHECK_FALSE(app::world_click_point("1 2"));
    CHECK_FALSE(app::world_click_point("1 nan 3"));
    CHECK_FALSE(app::world_click_point("1 2 x"));
}

TEST_CASE("box: a boat near the body becomes collision at its pose") {
    BoxRig rig("Gennro");
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready(); }));
    auto& conn = *rig.box.connection();
    // A rowboat (race 502, a vehicle) 50 units from the player, turned a quarter (heading 128).
    const glm::vec3 me = conn.world().player()->position;
    game::Spawn boat;
    boat.id = 900;
    boat.name = "a_rowboat";
    boat.race = 502;
    boat.position = me + glm::vec3(50.0f, 0.0f, 0.0f);
    boat.heading = 128.0f;
    REQUIRE(game::is_vehicle_race(boat.race, boat.gender));
    conn.world_for_test().spawns[boat.id] = boat;
    // The shared placement (app/vehicle_hulls.h) with a hull given by hand: one triangle along its x.
    app::VehicleHulls hulls;
    hulls.update(conn, me - glm::vec3(0, 0, 3.0f), [](std::uint32_t, const game::Spawn&, app::VehicleHull& h) {
        if (h.model) return;
        h.set_triangles({{0, 0, 0}, {10, 0, 0}, {0, 1, 0}}, std::chrono::steady_clock::now());
        h.model = &h;
    });
    REQUIRE(hulls.placed.size() == 1);
    CHECK(hulls.placed[0].id == 900);
    REQUIRE(hulls.placed[0].triangles.size() == 1);
    // Its x points along the boat's heading: a quarter turn puts the far corner 10 along world y.
    const auto& tri = hulls.placed[0].triangles[0];
    CHECK(std::abs(std::abs(tri.v1.y - tri.v0.y) - 10.0f) < 0.01f);
    CHECK(std::abs(tri.v1.x - tri.v0.x) < 0.01f);
    // The box takes its own boats' hulls (none here: the mock's files have no models), and leaves the rest alone.
    CHECK(rig.until([&] { return rig.box.body().step().vehicles.hulls.count(900) == 1; }));
}

TEST_CASE("box: with the game's files a boat's hull is its model at rest") {
    const GameDir* files = test::game_dir();
    if (!files) return; // EQ_GAME_DIR unset
    if (!files->exists("butcher_chr.s3d")) return; // (the SHI ship's zone)
    const auto library = assets::CharacterLibrary::load(*files, "butcher");
    game::Spawn ship;
    ship.race = 533; // SHI
    for (std::uint8_t g : {std::uint8_t{2}, std::uint8_t{0}, std::uint8_t{1}})
        if (game::is_vehicle_race(ship.race, g)) {
            ship.gender = g;
            break;
        }
    REQUIRE(game::is_vehicle_race(ship.race, ship.gender));
    ship.heights.model_scale = 1.0f;
    const auto hull = app::rest_pose_hull(library, nullptr, ship);
    REQUIRE(hull);
    CHECK(hull->size() % 3 == 0);
    CHECK(hull->size() > 300); // (a ship, not a stand-in)
    glm::vec3 lo(1e9f), hi(-1e9f);
    for (const auto& p : *hull) {
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
    }
    MESSAGE("SHI at rest: ", hull->size() / 3, " triangles, ", lo.x, ",", lo.y, ",", lo.z, " .. ", hi.x, ",", hi.y, ",", hi.z);
    CHECK(hi.x - lo.x > 20.0f); // a ship's length
}

TEST_CASE("box: its scripts run, and see the world it plays") {
    test::ScratchDir scratch("hailstone_box_scripts");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data" / "scripts" / "lua" / "sitter");
    std::filesystem::create_directories(data / "install");
    // ${EverQuest.Server} is the world played, as the login server lists it; the script targets the guard only when
    // it is, and once it is in the world (it starts at the box's start too, and again at the zone-in).
    std::ofstream(data / "data" / "scripts" / "lua" / "sitter" / "init.lua")
        << "local mq = require('mq')\n"
        << "if mq.TLO.Me.ID() and mq.TLO.EverQuest.Server() == 'Mock EQEmu' then mq.cmd('/target Guard_Bob') end\n";
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, "sitter");
    rig.box.start();
    REQUIRE(rig.box.automation());
    REQUIRE(rig.box.navigator());
    REQUIRE(rig.until_status(BoxWindowState::InWorld));
    CHECK(rig.until([&] { return rig.box.connection()->world().target_id == 102; }));
}

TEST_CASE("box: a script the player switched off in Add-ons does not run, and the others do") {
    test::ScratchDir scratch("hailstone_box_switched");
    const std::filesystem::path data = scratch.path() / "data";
    std::filesystem::create_directories(data / "install");
    const std::string code = "while true do require('mq').delay(10) end\n";
    for (const char* name : {"held", "free", "auto"}) {
        const auto folder = data / "scripts" / "lua" / name;
        std::filesystem::create_directories(folder);
        std::ofstream(folder / "init.lua", std::ios::binary) << code;
    }
    const auto record = [&](const char* name, bool autoload) {
        app::InstalledAddon a;
        a.name = name;
        a.source = std::string("maker/") + name;
        a.version = "1.0.0";
        a.caps = plugin::kCapRead;
        a.autoload = autoload;
        a.enabled = true;
        a.files = {{"init.lua", code.size(), sha256(code)}};
        return a;
    };
    app::InstalledAddon held = record("held", false);
    held.switched_off = true;
    const app::InstalledAddon plain = record("free", false);
    const app::InstalledAddon auto_run = record("auto", true);
    std::filesystem::create_directories(app::addons_dir(data));
    REQUIRE(app::write_installed_addons(data, {held, plain, auto_run}));

    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &scratch.path(), "held,free");
    rig.box.start();
    REQUIRE(rig.box.automation());
    CHECK(rig.until([&] {
        return rig.box.automation()->scripts().running("free") && rig.box.automation()->scripts().running("auto");
    }));
    CHECK_FALSE(rig.box.automation()->scripts().running("held"));
    CHECK(rig.box.automation()->plugin_caps("script:auto") == plugin::kCapRead);
}

TEST_CASE("box: the stock windows' state answers without a UI") {
    test::ScratchDir scratch("hailstone_box_windows");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data" / "scripts" / "lua" / "watcher");
    std::filesystem::create_directories(data / "install");
    // The script waits for the inventory to open (MQ's Window[...].Open over UiApi), then targets the guard.
    std::ofstream(data / "data" / "scripts" / "lua" / "watcher" / "init.lua")
        << "local mq = require('mq')\n"
        << "while not (mq.TLO.Me.ID() and mq.TLO.Window('InventoryWindow').Open()) do mq.delay(10) end\n"
        << "mq.cmd('/target Guard_Bob')\n";
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, "watcher");
    rig.box.start();
    REQUIRE(rig.box.ui_api());
    // Its pictures are named, not loaded (ui/texture_names.h); with no game files there is nothing to name.
    REQUIRE(rig.box.ui_host().textures);
    CHECK_FALSE(rig.box.ui_host().textures->item_icon(500));
    CHECK(rig.box.texture_names().size() == 0);
    REQUIRE(rig.until_status(BoxWindowState::InWorld));
    REQUIRE(rig.until([&] { return rig.box.ui_host().in_game; }));
    CHECK(rig.box.ui_host().game_state == 5);
    CHECK(rig.box.ui_host().character != nullptr);
    CHECK_FALSE(rig.box.ui_api()->window_shown("InventoryWindow"));
    // The mock's profile has coins on the cursor (MQ's Cursor reads them); DoOpen as a script's window method does
    // (run_window_act).
    const auto held = app::cursor_hold(rig.box.ui_host());
    REQUIRE(held.has_value());
    CHECK(held->kind == mq::CursorHold::Kind::Money);
    CHECK(held->coins != 0);
    REQUIRE(app::run_window_act(rig.box.ui_host(), rig.box.ui_api(), "InventoryWindow", "", "doopen"));
    CHECK(rig.box.ui_api()->window_shown("InventoryWindow"));
    // A window's name in any case, as MQ's, and Hailstone's short name for this one; no other part of a name.
    app::UiApi& ui = *rig.box.ui_api();
    for (const char* name : {"inventorywindow", "INVENTORYWINDOW", "inventory", "Inventory"}) {
        CAPTURE(name);
        CHECK(ui.window_name(name) == "InventoryWindow");
        CHECK(ui.window_shown(name));
        CHECK(ui.window_child(name, "IW_Money0", false).has_value());
        CHECK(app::run_window_act(rig.box.ui_host(), &ui, name, "", "doclose"));
        CHECK_FALSE(ui.window_shown("InventoryWindow"));
        CHECK_FALSE(ui.window_shown(name));
        CHECK(app::run_window_act(rig.box.ui_host(), &ui, name, "", "doopen"));
        CHECK(ui.window_shown("InventoryWindow"));
    }
    CHECK_FALSE(ui.window_shown("InventoryWnd"));
    CHECK_FALSE(ui.show_window("InventoryWnd", true));
    CHECK_FALSE(ui.window_child("InventoryWnd", "IW_Money0", false).has_value());
    CHECK(rig.until([&] { return rig.box.connection()->world().target_id == 102; }));
}

TEST_CASE("box: its ImGui windows keep their places in the character's hailstone-windows.ini, as a window's") {
    test::ScratchDir scratch("hailstone_box_imgui_places");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, {}, {}, true);
    rig.box.start();
    CHECK(rig.box.imgui_ini().empty()); // (no character yet)
    REQUIRE(rig.until_status(BoxWindowState::InWorld));
    REQUIRE(rig.until([&] { return !rig.box.imgui_ini().empty(); }));
    const std::filesystem::path ini(std::u8string(rig.box.imgui_ini().begin(), rig.box.imgui_ini().end()));
    CHECK(ini.filename() == "hailstone-windows.ini");
    CHECK(ini.parent_path().filename() == "Gennro");
}

TEST_CASE("box: the slash commands a window's app runs, in the box: /bodytint, /facepick, /xtarget, /hotbutton") {
    test::ScratchDir scratch("hailstone_box_app_commands");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data);
    rig.box.start();
    REQUIRE(rig.box.ui_api());
    // The plugins' ImGui context is the box's own, outside its frames too (none is current here): a plugin keeping a
    // copy of ImGui (HSMono) has it before any frame, as E3 asks ImGui for colours at its start.
    REQUIRE(rig.box.automation());
    CHECK(rig.box.automation()->plugin_imgui_context() == rig.box.imgui_context());
    CHECK(rig.box.imgui_context() != nullptr);
    REQUIRE(rig.until_status(BoxWindowState::InWorld));
    REQUIRE(rig.until([&] { return rig.box.connection()->world().player() != nullptr; }));
    auto& ui = *rig.box.ui_api();
    auto& conn = *rig.box.connection();
    // The window's world hooks are the box's too (its zone, doors and boats): the spells' sight line among them.
    REQUIRE(rig.until([&] { return rig.box.body().ready(); }));
    CHECK(conn.has_line_of_sight());
    // Cmd_bodytint toggles the dye window, as in a window (not "not supported by this client").
    CHECK_FALSE(ui.window_shown("BodyTintWnd"));
    conn.send_command("/bodytint");
    CHECK(ui.window_shown("BodyTintWnd"));
    conn.send_command("/bodytint");
    CHECK_FALSE(ui.window_shown("BodyTintWnd"));
    // Cmd_facepick: the mock's profile has Luclin and Planes of Power (0x4 / 0x8), so Set Appearance shows.
    REQUIRE(conn.profile());
    REQUIRE((conn.profile()->expansions & 0xc) != 0);
    conn.send_command("/facepick");
    CHECK(ui.window_shown("PlayerCustomizationWnd"));
    // Without them, nothing.
    ui.show("PlayerCustomizationWnd", false);
    auto none = *conn.profile();
    none.expansions = 0;
    conn.set_profile_for_test(none);
    conn.send_command("/facepick");
    CHECK_FALSE(ui.window_shown("PlayerCustomizationWnd"));

    // Cmd_xtarget (app/window_commands.h, the window's code): "show off" and "show on" on the box's window.
    auto under = none;
    under.expansions = 0x8000; // Underfoot
    conn.set_profile_for_test(under);
    conn.send_command("/xtarget show on");
    CHECK(ui.window_shown("ExtendedTargetWnd"));
    conn.send_command("/xtarget show off");
    CHECK_FALSE(ui.window_shown("ExtendedTargetWnd"));

    // Cmd_hotbutton: a social made in the box's hot buttons and put on its cursor.
    const int serial = rig.box.ui_host().cursor_serial;
    conn.send_command("/hotbutton Pull 1 /say hi");
    CHECK(rig.box.ui_host().cursor_serial == serial + 1);
    REQUIRE(rig.box.ui_host().cursor_button);
    CHECK(rig.box.ui_host().cursor_button->type == game::HotButtonType::Social);
}

TEST_CASE("box: the windows it draws for the display are all but the views of the world, chat and the display's own") {
    CHECK(app::box_window("Inventory", ""));
    CHECK(app::box_window("Bags", ""));
    CHECK(app::box_window("anything", "e3")); // (an add-on folder's: the box's)
    CHECK_FALSE(app::box_window("Map", ""));
    CHECK_FALSE(app::box_window("Chat", ""));
    CHECK(app::box_window("Hotbuttons", "")); // (the HUD is the box's too: decided 2026-12-20)
    CHECK(app::box_window("Target", ""));
    CHECK(app::box_window("Buffs", ""));
    // The windows its windows open: drawn by the box too, not hidden on the display (a chat link's item display).
    for (const char* name : {"Item Display", "Item Display 3", "Spell Display 2", "Quantity"}) {
        CHECK(app::box_also_window(name));
        CHECK_FALSE(app::box_window(name, ""));
    }
    // Every other window is the box's; the display's are its views of the world, chat, its own settings and screens,
    // and a listed name's numbered copies ("Chat 3"), not another window that starts with it ("Group Invite").
    for (const char* name : {"Trade", "Merchant", "Group Invite", "Respawn", "Lua Scripts", "Skills", "Hotbuttons 2",
                             "Group", "Target of Target", "Player", "EQ Menu", "EQ Button", "Options",
                             "Nameplate Manager"})
        CHECK_MESSAGE(app::box_window(name, ""), name);
    for (const char* name : {"Chat 3", "Map", "Minimap", "Compass", "Video Modes", "Box Set"})
        CHECK_MESSAGE((app::display_window(name) && !app::box_window(name, "")), name);
    CHECK_FALSE(app::display_window("Chat x"));
    CHECK_FALSE(app::box_also_window("Item Displays"));
    CHECK_FALSE(app::box_also_window("Item Display "));
    CHECK_FALSE(app::box_also_window("Inventory"));
}

TEST_CASE("box: the display's UI draws the box's windows in the box, on frames asked for while attached") {
    test::ScratchDir scratch("hailstone_box_ui");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, {}, {}, true);
    rig.box.set_stream_sink([](std::vector<std::byte>) {});
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));

    app::BoxUi ui;
    ui.pack_id = "modern";
    ui.pack_dir = std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    ui.settings_file = data / "modern.txt";
    ui.data_root = data / "ui-data";
    ui.width = 1280.0f;
    ui.height = 800.0f;
    rig.box.set_ui(ui);
    REQUIRE(rig.box.lua_ui());

    // Not attached: asked or not, no frame.
    rig.box.request_ui_frame();
    rig.step();
    CHECK(rig.box.ui_frames() == 0);
    CHECK_FALSE(rig.box.ui_draw_data());

    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    REQUIRE(rig.box.attached());
    REQUIRE(rig.box.ui_api());
    rig.box.ui_api()->show("InventoryWindow", true);
    for (int i = 0; i < 3; ++i) {
        rig.box.request_ui_frame();
        rig.step();
    }
    CHECK(rig.box.ui_frames() == 3);
    rig.step(); // (not asked: none)
    CHECK(rig.box.ui_frames() == 3);
    const ImDrawData* d = rig.box.ui_draw_data();
    REQUIRE(d);
    // The inventory drawn, with no script error; its text in ImGui's own (font) texture, which the box made with no
    // GPU; every other texture id a named one (none without game files).
    bool inventory = false, errors = false, font = false, unknown = false;
    for (const ImDrawList* list : d->CmdLists) {
        const std::string_view owner = list->_OwnerName ? list->_OwnerName : "";
        inventory = inventory || owner.find("Inventory") != std::string_view::npos;
        errors = errors || owner.starts_with("UI errors");
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            const ImTextureID id = cmd.TexRef.GetTexID();
            if (ui::TextureNames::font(id)) font = true;
            else if (!ui::TextureNames::named(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(id))))
                unknown = true;
        }
    }
    CHECK(inventory);
    CHECK_FALSE(errors);
    CHECK(font);
    CHECK_FALSE(unknown);
    MESSAGE("box UI frame: ", d->CmdLists.Size, " lists, ", d->TotalVtxCount, " vertices, ", d->TotalIdxCount,
            " indices; the Lua state holds ", lua_gc(rig.box.lua_ui()->state(), LUA_GCCOUNT, 0), " KB");

    // Detached: no more frames.
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::None));
    rig.box.request_ui_frame();
    rig.step();
    CHECK(rig.box.ui_frames() == 3);
}

TEST_CASE("box: a camp detaches it and makes the display's UI again with the stock windows it calls") {
    // A camp to character select makes the UiApi anew. The Lua UI kept its hs functions on the old one, so the next
    // frame for the display used freed memory (a crash report, 2027-01-01); and the old one's end took the new one's
    // handlers off the host, so help and the social editor did not open for the next character. The display draws no
    // character select from a box: the box detaches itself as the camp ends, and the display attaches in the world.
    bool shown = true;
    SUBCASE("shown as it camps") {}
    SUBCASE("detached before it") { shown = false; }
    test::ScratchDir scratch("hailstone_box_camp_ui");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, {}, {}, true);
    int detach_requests = 0;
    rig.box.set_stream_sink([&](std::vector<std::byte> m) {
        if (net::box::message_kind(m) == static_cast<std::uint16_t>(net::box::Kind::DetachRequest)) ++detach_requests;
    });
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));

    app::BoxUi ui;
    ui.pack_id = "modern";
    ui.pack_dir = std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    ui.settings_file = data / "modern.txt";
    ui.data_root = data / "ui-data";
    ui.width = 1280.0f;
    ui.height = 800.0f;
    const auto attach = [&] {
        rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
        rig.box.set_ui(ui); // (the same setup at an attach again: nothing made by it)
        rig.step();
        REQUIRE(rig.box.attached());
        REQUIRE(rig.box.lua_ui());
    };
    // Frames as the display asks for them: each drawn, with no script error; whether the last has the inventory.
    const auto frames = [&] {
        const auto before = rig.box.ui_frames();
        for (int i = 0; i < 3; ++i) {
            rig.box.request_ui_frame();
            rig.step();
        }
        CHECK(rig.box.ui_frames() == before + 3);
        const ImDrawData* d = rig.box.ui_draw_data();
        REQUIRE(d);
        bool inventory = false, errors = false;
        for (const ImDrawList* list : d->CmdLists) {
            const std::string_view owner = list->_OwnerName ? list->_OwnerName : "";
            inventory = inventory || owner.find("Inventory") != std::string_view::npos;
            errors = errors || owner.starts_with("UI errors");
        }
        CHECK_FALSE(errors);
        return inventory;
    };
    attach();
    rig.box.ui_api()->show("InventoryWindow", true);
    CHECK(frames());
    REQUIRE(rig.box.lua_ui()->set_setting("hud.pos.InventoryWindow", "77,88"));
    // Marks this Lua state: one made again has no such global.
    lua_pushboolean(rig.box.lua_ui()->state(), 1);
    lua_setglobal(rig.box.lua_ui()->state(), "before_the_camp");

    const auto has_private_line = [&] {
        return std::ranges::any_of(rig.box.streamer()->chat_ring(), [](const auto& line) {
            return line.event.text == "private before camp";
        });
    };
    rig.box.connection()->show_chat("private before camp", 15);
    rig.step();
    REQUIRE(has_private_line());
    if (!shown) {
        rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::None));
        rig.step();
        REQUIRE_FALSE(rig.box.attached());
        CHECK(has_private_line());
    }
    // The zone logs the character out to character select: the box takes it as a camp's end (camped_out() is 0). Not
    // /camp: without the game's files the empty character sheet stands the camper up (the management test above).
    rig.server.zone.send_reliable(net::AppPacket(net::kOpLogoutPlayer));
    REQUIRE(rig.until_status(BoxWindowState::CharacterSelect));
    CHECK_FALSE(rig.box.attached());
    CHECK_FALSE(has_private_line());
    CHECK(detach_requests == (shown ? 1 : 0)); // (a display that does not show it is asked nothing)

    // A Lua UI of its own for the new UiApi. Required: a frame of the old one would use freed memory.
    REQUIRE(rig.box.lua_ui());
    lua_State* L = rig.box.lua_ui()->state();
    lua_getglobal(L, "before_the_camp");
    const bool made_again = lua_isnil(L, -1);
    lua_pop(L, 1);
    REQUIRE(made_again);
    // The new UiApi's handlers are on the host.
    const app::UiHost& host = rig.box.ui_host();
    CHECK(host.open_help);
    CHECK(host.open_social_editor);
    CHECK(host.layout_sources);
    CHECK(host.copy_layout);
    CHECK(host.show_tip_of_day);
    CHECK(host.activate_tip);
    CHECK(host.window_presented);
    REQUIRE(host.show_window);

    // At character select the display's attached watch (it repeats it until it lets go) attaches nothing: it is asked
    // again to let go, and no frame is drawn for it.
    const int asked = detach_requests;
    const auto drawn = rig.box.ui_frames();
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    CHECK_FALSE(rig.box.attached());
    CHECK(detach_requests == asked + 1);
    rig.box.request_ui_frame();
    rig.step();
    CHECK(rig.box.ui_frames() == drawn);
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Copy)); // (it lets go)
    CHECK(detach_requests == asked + 1);

    // In the world again it attaches as before, over the new windows.
    net::box::Header h;
    h.sequence = 1;
    rig.box.stream_request(net::box::encode_command(h, {net::box::CommandKind::EnterCharacter, "gEnNrO"}));
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    CHECK_FALSE(rig.box.attached()); // (not by itself)
    attach();
    CHECK(detach_requests == asked + 1);
    CHECK(rig.box.lua_ui()->setting("hud.pos.InventoryWindow") == "77,88");
    rig.box.ui_api()->show("InventoryWindow", false);
    CHECK_FALSE(rig.box.ui_api()->shown("InventoryWindow"));
    host.show_window("InventoryWindow");
    CHECK(rig.box.ui_api()->shown("InventoryWindow"));
    CHECK(frames());
}

TEST_CASE("box: the display's window keys open and close the box's windows, in the box") {
    test::ScratchDir scratch("hailstone_box_window_keys");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, {}, {}, true);
    std::vector<std::pair<std::string, std::string>> chat_layout; // (the last the box sent)
    int chat_layouts = 0;
    int settings_whole = 0;
    std::vector<std::pair<std::string, std::string>> settings_changes;
    std::vector<net::box::UiWindow> frame_windows; // (the last frame's)
    std::uint64_t frame_held = 0;                  // (its number: what a display that holds it asks with)
    std::vector<net::box::DisplayRequest> asked;   // (what the box's windows asked of the display)
    rig.box.set_stream_sink([&](std::vector<std::byte> bytes) {
        const auto m = net::box::parse_box_message(bytes);
        if (m && m->display_request) asked.push_back(*m->display_request);
        if (m && m->ui_frame) {
            frame_windows = m->ui_frame->windows;
            frame_held = m->ui_frame->number;
        }
        if (m && m->header.kind == net::box::Kind::ChatLayout) {
            chat_layout = m->chat_layout;
            ++chat_layouts;
        }
        if (m && m->header.kind == net::box::Kind::UiSettings) {
            if (m->ui_settings_whole) ++settings_whole;
            else settings_changes.insert(settings_changes.end(), m->chat_layout.begin(), m->chat_layout.end());
        }
    });
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    net::box::UiSetup setup;
    setup.pack_id = "modern";
    setup.pack_dir = generic_path_utf8(std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern");
    setup.settings_file = generic_path_utf8(data / "modern.txt");
    setup.data_root = generic_path_utf8(data / "ui-data");
    setup.trusted = true; // (the modern pack: one Hailstone ships)
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.box.stream_request(net::box::encode_ui_setup({}, setup));
    rig.step();
    REQUIRE(rig.box.lua_ui());
    auto& ui = *rig.box.ui_api();
    std::uint64_t sequence = 0;
    const auto press = [&](game::KeyCommand k) {
        net::box::Header h;
        h.sequence = ++sequence;
        h.zone_generation = rig.box.connection()->xtargets().zone;
        rig.box.stream_request(
            net::box::encode_command(h, {net::box::CommandKind::Key, {}, {static_cast<std::int32_t>(k), 0, 0}}));
    };
    // What the box's console says (the log's recent lines, as a crash report copies them).
    const auto logged = [](std::string_view text) {
        std::string lines(std::size_t{1} << 16, '\0');
        lines.resize(log::copy_recent_lines(lines.data(), lines.size()));
        return lines.find(text) != std::string::npos;
    };
    const auto frames = [&] {
        for (int i = 0; i < 3; ++i) { // (a new window draws from its second frame)
            rig.box.request_ui_frame();
            rig.step();
        }
    };
    REQUIRE_FALSE(ui.shown("InventoryWindow"));
    press(game::KeyCommand::INVENTORY);
    CHECK(ui.shown("InventoryWindow"));
    frames();
    CHECK(logged("box: window Inventory opened"));
    press(game::KeyCommand::INVENTORY);
    CHECK_FALSE(ui.shown("InventoryWindow"));
    frames();
    CHECK(logged("box: window Inventory closed"));
    press(game::KeyCommand::TOGGLE_ALTADVWIN);
    CHECK(ui.shown("AAWindow"));
    press(game::KeyCommand::CMD_TOGGLETASKWIN);
    CHECK(ui.shown("TaskWnd"));
    // An item inspected in the box (a right button held on it, Alt + left click) opens its item display there.
    REQUIRE(rig.box.ui_host().inspect_item);
    const net::Item* sword = rig.box.connection()->inventory().at(net::ItemSlot::possessions(net::kSlotPrimary));
    REQUIRE(sword);
    rig.box.ui_host().inspect_item(*sword);
    REQUIRE(rig.box.ui_host().item_displays);
    CHECK(rig.box.ui_host().item_displays->size() == 1);
    frames();
    CHECK(logged("box: window Short Sword opened")); // (an item display's window is titled with its item)
    rig.box.ui_host().close_item_display(0);
    CHECK(rig.box.ui_host().item_displays->empty());
    // What the box's windows call on the client is the box's: its hot buttons, its key commands, its lines.
    auto& h = rig.box.ui_host();
    // Its own: the pack's trust as the display's setup said, its Lua UI's settings, the spell book's state and toggle
    // (the connection's rules), its plugins.
    CHECK(h.trusted_ui);
    REQUIRE(h.set_layout_setting);
    h.set_layout_setting("hotbarManager.test", "7");
    CHECK(h.layout_setting("hotbarManager.test") == "7");
    REQUIRE(h.spell_book_open);
    REQUIRE(h.toggle_spell_book);
    REQUIRE_FALSE(h.spell_book_open());
    h.toggle_spell_book(); // (opened, or refused by the book's rules: the connection's answer either way)
    CHECK(h.spell_book_open() == rig.box.connection()->spell_book_open());
    if (h.spell_book_open()) {
        h.toggle_spell_book();
        CHECK_FALSE(h.spell_book_open());
    }
    // The EQ menu's plugin entries are the box's plugins' (UiHost::plugin_ui is the box's Automation's): one chosen
    // runs its command here, as the window runs a menu entry (run_plugin_menu: the box's own line handling).
    REQUIRE(h.plugin_ui != nullptr);
    REQUIRE(rig.box.automation());
    CHECK(h.plugin_ui == &rig.box.automation()->plugin_ui());
    REQUIRE(h.plugin_ui->add_menu({"menutest", "Who's here", "/who", plugin::UiBridge::Kind::Script, 0}));
    {
        // (the line the box's own handling is given; the command runs under its owner's capabilities, which a
        // made-up owner has none of)
        const auto submit = h.submit_chat;
        std::string ran;
        h.submit_chat = [&](const std::string& l) { ran = l; };
        REQUIRE(app::run_plugin_menu(h, h.plugin_ui->menu().size() - 1));
        h.submit_chat = submit;
        CHECK(ran == "/who");
    }
    // Escape from the display: the box's top window closed (UiHost::close_top_window, for one UI frame).
    {
        const bool shown = ui.shown("InventoryWindow");
        if (!shown) press(game::KeyCommand::INVENTORY);
        frames();
        REQUIRE(ui.shown("InventoryWindow"));
        press(game::KeyCommand::CLOSE_TOP_WINDOW);
        CHECK(h.close_top_window);
        frames();
        CHECK_FALSE(h.close_top_window);
        CHECK_FALSE(ui.shown("InventoryWindow"));
    }
    for (const bool set : {static_cast<bool>(h.press_hot_button), static_cast<bool>(h.hot_button_menu),
                           static_cast<bool>(h.hot_button_label), static_cast<bool>(h.set_hot_button),
                           static_cast<bool>(h.button_label), static_cast<bool>(h.run_button),
                           static_cast<bool>(h.skill_name), static_cast<bool>(h.target_in_melee_range),
                           static_cast<bool>(h.submit_chat), static_cast<bool>(h.run_command),
                           static_cast<bool>(h.click_link), static_cast<bool>(h.preview_item),
                           static_cast<bool>(h.walk_to_point), h.game != nullptr})
        CHECK(set);
    game::HotButton social;
    social.type = game::HotButtonType::Skill;
    social.slot = 0; // (1H blunt: a skill's name from the game's strings, or empty without them)
    h.set_hot_button(0, 3, social);
    CHECK(rig.box.body().actions().hot_buttons().current(0, 3).type == game::HotButtonType::Skill);
    // The hot bars are the box's windows: a page key turns its own page, and a hot key from the display presses its
    // own page's button (page -1), the display's copy of the button not taken.
    press(static_cast<game::KeyCommand>(static_cast<int>(game::KeyCommand::HOTPAGE1_1) + 1));
    CHECK(rig.box.body().actions().hot_bar_page(0) == 1);
    {
        net::box::Header hd;
        hd.sequence = ++sequence;
        hd.zone_generation = rig.box.connection()->xtargets().zone;
        rig.box.stream_request(net::box::encode_command(hd, {net::box::CommandKind::HotButton, "not a spec", {0, -1, 3}}));
    }
    CHECK(rig.box.body().actions().hot_bar_page(0) == 1);
    press(game::KeyCommand::HOTPAGE1_1);
    CHECK(rig.box.body().actions().hot_bar_page(0) == 0);
    CHECK(rig.box.body().actions().hot_buttons().current(0, 3).type == game::HotButtonType::Skill);
    (void)h.hot_button_label(0, 3);
    const bool was = ui.shown("InventoryWindow");
    h.run_command(static_cast<int>(game::KeyCommand::INVENTORY)); // (the EQ menu's Inventory, in a box window)
    CHECK(ui.shown("InventoryWindow") != was);
    // The chat settings are the box's: its chat windows' layout went to the display once loaded (whole), and a chat
    // tab's menu the display asks for opens here, where the box's Game Menus window draws it.
    rig.step();
    REQUIRE(chat_layouts >= 1);
    CHECK(std::ranges::any_of(chat_layout, [](const auto& kv) { return kv.first == "ChatWindow0_Name"; }));
    const int sent = chat_layouts;
    rig.step();
    CHECK(chat_layouts == sent); // (unchanged: not again)
    h.menus.clear();
    {
        net::box::Header hd;
        hd.sequence = ++sequence;
        hd.zone_generation = rig.box.connection()->xtargets().zone;
        rig.box.stream_request(net::box::encode_command(hd, {net::box::CommandKind::ChatMenu, "", {1, 30, 40}}));
    }
    REQUIRE(h.menus.size() == 1);
    CHECK(h.menus.front().x == 30.0f);
    // It goes to the display as a window drawn over the display's own (its chat window, under the menu).
    for (int i = 0; i < 3; ++i) {
        rig.box.stream_request(net::box::encode_ui_request({}, {frame_held})); // (0 first: a display holding none)
        rig.step();
    }
    CHECK(std::ranges::any_of(frame_windows, [](const net::box::UiWindow& w) {
        return w.name.starts_with("##gamemenu") && w.top && w.mouse;
    }));
    CHECK(std::ranges::none_of(frame_windows, [](const net::box::UiWindow& w) {
        return w.top && w.name.starts_with("Inventory");
    }));
    // The character's UI settings are the box's: whole to the display once, then what changed; one the display sets
    // (a HUD window it moved) is kept here.
    CHECK(settings_whole == 1);
    REQUIRE(rig.box.lua_ui()->set_setting("hud.pos.InventoryWindow", "77,88"));
    rig.step();
    CHECK(std::ranges::find(settings_changes, std::pair<std::string, std::string>{"hud.pos.InventoryWindow", "77,88"}) !=
          settings_changes.end());
    {
        net::box::Header hd;
        hd.sequence = ++sequence;
        hd.zone_generation = rig.box.connection()->xtargets().zone;
        const app::UiCall set{"SetSetting", {{app::UiCallArg::Kind::String, 0.0, "hud.pos.GroupWindow"},
                                             {app::UiCallArg::Kind::String, 0.0, "12,34"}}};
        rig.box.stream_request(
            net::box::encode_command(hd, {net::box::CommandKind::UiCall, app::encode_ui_call(set), {0, 0, 0}}));
    }
    CHECK(rig.box.lua_ui()->setting("hud.pos.GroupWindow") == "12,34");
    // A display that holds none (a detach and attach again) gets it whole again.
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::None));
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    CHECK(chat_layouts == sent + 1);
    CHECK(settings_whole == 2);
    // A call of the display's own windows that acts on the character runs in the box's, with its arguments (here a
    // spell gem's click, the box's function stood in for to see what it is given).
    {
        lua_State* L = rig.box.lua_ui()->state();
        REQUIRE(luaL_dostring(L, "seen = nil; hs.SpellGemClick = function(...) seen = table.pack(...) end") == LUA_OK);
        net::box::Header hd;
        hd.sequence = ++sequence;
        hd.zone_generation = rig.box.connection()->xtargets().zone;
        const app::UiCall call{"SpellGemClick", {{app::UiCallArg::Kind::String, 0.0, "CSPW_Spell3"},
                                                 {app::UiCallArg::Kind::Bool, 1.0, {}}}};
        rig.box.stream_request(
            net::box::encode_command(hd, {net::box::CommandKind::UiCall, app::encode_ui_call(call), {10, 20, 0}}));
        REQUIRE(luaL_dostring(L, "return seen and seen.n, seen and seen[1], seen and seen[2]") == LUA_OK);
        CHECK(lua_tointeger(L, -3) == 2);
        CHECK(std::string_view(lua_tostring(L, -2) ? lua_tostring(L, -2) : "") == "CSPW_Spell3");
        CHECK(lua_toboolean(L, -1) == 1);
        lua_pop(L, 3);
        // The EQ menu is the box's: its managers open here; the display's own windows (the map, the box set) are
        // counted as drawn, so the menu offers them, and asked of the display, by its key or by name.
        ui.show("ChatWindowManagerWindow", true);
        CHECK(ui.shown("ChatWindowManagerWindow"));
        CHECK(ui.replaces("BoxLaunchWnd"));
        CHECK(ui.replaces("MapViewWnd"));
        asked.clear();
        ui.show("BoxLaunchWnd", true);
        CHECK_FALSE(ui.shown("BoxLaunchWnd")); // (not opened here)
        rig.box.ui_host().run_command(static_cast<int>(game::KeyCommand::TOGGLE_MAPWIN));
        rig.box.ui_host().run_command(static_cast<int>(game::KeyCommand::INVENTORY)); // (the box's own: not asked)
        REQUIRE(asked.size() == 2);
        CHECK(asked[0] == net::box::DisplayRequest{net::box::DisplayRequestKind::ShowWindow, 0, "BoxLaunchWnd"});
        CHECK(asked[1] == net::box::DisplayRequest{net::box::DisplayRequestKind::Key,
                                                   static_cast<int>(game::KeyCommand::TOGGLE_MAPWIN), {}});
        // Set Appearance and Body Tint try a change on the character's model, which only the display loads: /facepick,
        // /bodytint and the inventory's buttons ask the display, and its Accept comes back as a call the box sends.
        asked.clear();
        rig.box.connection()->send_command("/facepick");
        rig.box.connection()->send_command("/bodytint");
        rig.box.ui_host().show_window("BodyTintWnd"); // (the inventory's Tint button)
        REQUIRE(asked.size() == 3);
        CHECK(asked[0] == net::box::DisplayRequest{net::box::DisplayRequestKind::ShowWindow, 0, "PlayerCustomizationWnd"});
        CHECK(asked[1] == net::box::DisplayRequest{net::box::DisplayRequestKind::ShowWindow, 0, "BodyTintWnd"});
        CHECK(asked[2] == asked[1]);
        CHECK_FALSE(ui.shown("PlayerCustomizationWnd"));
        {
            game::FacialFeatures f = rig.box.connection()->player_features();
            f.face = static_cast<std::uint8_t>((f.face + 1) % 8);
            f.hair_style = 2;
            const auto faces = MockEqServer::count(rig.server.zone_log, net::Op::FaceChange);
            net::box::Header hf;
            hf.sequence = ++sequence;
            hf.zone_generation = rig.box.connection()->xtargets().zone;
            rig.box.stream_request(net::box::encode_command(
                hf, {net::box::CommandKind::UiCall, app::encode_ui_call(app::face_change_call(f)), {0, 0, 0}}));
            CHECK(rig.box.connection()->player_features() == f);
            REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::FaceChange) == faces + 1; }));
        }
        // An item preview asked in the box (Alt + right click): the display shows its window, once per request.
        asked.clear();
        rig.box.connection()->preview_item_id(1001);
        rig.step();
        rig.step();
        const net::box::DisplayRequest preview{net::box::DisplayRequestKind::ShowWindow, 0, "ObjectPreviewWnd"};
        CHECK(std::ranges::count(asked, preview) == 1);
        // /report: the box's chat windows' last lines (its view keeps them, routed as the window's), as OP_Report.
        rig.box.connection()->show_chat("a line for the report", 15);
        rig.step();
        const auto reports = MockEqServer::count(rig.server.zone_log, net::Op::Report);
        rig.box.connection()->send_command("/report Guard_Bob");
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::Report) == reports + 1; }));
        const auto sent_report = std::ranges::find_if(rig.server.zone_log | std::views::reverse, [](const net::AppPacket& p) {
            return net::from_wire(p.opcode) == net::Op::Report;
        });
        const std::string report_text(reinterpret_cast<const char*>(sent_report->data.data()), sent_report->data.size());
        CHECK(report_text.starts_with("Guard_Bob|Gennro|"));
        CHECK(report_text.find("a line for the report") != std::string::npos);
        // The machine's options its windows read are the display's: asked once, shown as the display sends them,
        // changed there; the character's are its own, never asked (app/box_options.h).
        auto& host = rig.box.ui_host();
        asked.clear();
        CHECK_FALSE(host.find_option("ui_scale"));
        CHECK_FALSE(host.find_option("ui_scale"));
        CHECK(asked.empty()); // (asked after the box's frame, with the others its windows read)
        rig.step();
        REQUIRE(asked.size() == 1);
        CHECK(asked[0] == net::box::DisplayRequest{net::box::DisplayRequestKind::WatchOption, 0, "ui_scale"});
        const std::vector<net::box::DisplayOption> came = {{"ui_scale", 125, std::nullopt}};
        rig.box.stream_request(net::box::encode_display_options({}, came));
        CHECK(host.find_option("ui_scale") == 125);
        host.set_option("ui_scale", 150);
        CHECK(asked.back() == net::box::DisplayRequest{net::box::DisplayRequestKind::SetOption, 150, "ui_scale"});
        CHECK(host.get_option("ui_scale") == 150);
        // One of the connection's own switches (app/connection_settings.h), as the display sends it once the
        // Options window set it there: the box's connection plays by it, and so would one it makes later this run.
        REQUIRE(rig.box.connection()->emu_stacking());
        const std::vector<net::box::DisplayOption> stacking = {{"emu_stacking", 0, std::nullopt}};
        rig.box.stream_request(net::box::encode_display_options({}, stacking));
        CHECK_FALSE(rig.box.connection()->emu_stacking());
        CHECK_FALSE(rig.box.body().config().get_bool("game.emu_stacking", true));
        asked.clear();
        const std::string_view game_option = game::kClientOptions[0].name;
        CHECK(host.find_option(game_option).has_value());
        CHECK(asked.empty());
        // Every line runs here: a window's command on its windows (/finditem with its search); one of the display's
        // sent back to it, typed (RunLine) or a script's (ClientCommand).
        const auto line = [&](std::string text) {
            net::box::Header lh;
            lh.sequence = ++sequence;
            lh.zone_generation = rig.box.connection()->xtargets().zone;
            rig.box.stream_request(net::box::encode_command(lh, {net::box::CommandKind::Line, std::move(text)}));
        };
        line("/finditem sword");
        CHECK(ui.shown("InventoryManagerWnd"));
        CHECK(host.item_search == std::optional<std::string>("sword"));
        line("/viewport 0 0 800 600");
        REQUIRE_FALSE(asked.empty());
        CHECK(asked.back() == net::box::DisplayRequest{net::box::DisplayRequestKind::RunLine, 0, "/viewport 0 0 800 600"});
        line("/screens"); // a short form goes there whole
        CHECK(asked.back() == net::box::DisplayRequest{net::box::DisplayRequestKind::RunLine, 0, "/screenshot"});
        asked.clear();
        rig.box.connection()->send_command("/fullscreen"); // (as a script's line)
        REQUIRE(asked.size() == 1);
        CHECK(asked[0].kind == net::box::DisplayRequestKind::ClientCommand);
        CHECK(asked[0].text.starts_with("Cmd_fullscreen\n"));
        frames();
        CHECK(logged("box: window Chat Window Manager opened")); // (drawn, not only shown)
        // One the box does not run (not an action on the character): dropped.
        REQUIRE(luaL_dostring(L, "seen = nil") == LUA_OK);
        hd.sequence = ++sequence;
        const app::UiCall other{"ChatSubmit", {{app::UiCallArg::Kind::String, 0.0, "/camp"}}};
        rig.box.stream_request(
            net::box::encode_command(hd, {net::box::CommandKind::UiCall, app::encode_ui_call(other), {0, 0, 0}}));
        REQUIRE(luaL_dostring(L, "return seen == nil") == LUA_OK);
        CHECK(lua_toboolean(L, -1) == 1);
        lua_pop(L, 1);
    }
    // Without the display's UI (no windows of its in the box) a window key does nothing.
    rig.box.set_ui(std::nullopt);
    const bool before = ui.shown("InventoryWindow");
    press(game::KeyCommand::INVENTORY);
    CHECK(ui.shown("InventoryWindow") == before);
}

TEST_CASE("box: remote texture storage counts full display sizes and releases destroyed IDs") {
    app::BoxRemoteUi remote;
    net::box::UiTexture t;
    t.id = 1;
    t.width = t.height = net::box::kMaxUiTextureSide;
    t.format = net::box::UiTextureFormat::Alpha8;
    t.w = t.h = 1;
    t.pixels = {std::byte{1}};
    remote.texture(t);
    CHECK_FALSE(remote.texture(1));

    t.width = t.height = 1;
    for (t.id = 1; t.id <= app::BoxRemoteUi::kMaxTextures + 1; ++t.id) remote.texture(t);
    REQUIRE(remote.textures().size() == app::BoxRemoteUi::kMaxTextures);
    t.id = 1;
    const auto first = remote.texture(t.id)->revision;
    t.op = net::box::UiTextureOp::Destroy;
    remote.texture(t);
    t.op = net::box::UiTextureOp::Create;
    remote.texture(t);
    REQUIRE(remote.texture(1));
    CHECK(remote.texture(1)->revision > first);

    const net::box::UiName n{2, std::string(1024, 'a')};
    std::vector<net::box::UiName> batch(app::BoxRemoteUi::kMaxNameBytes / n.name.size() + 1, n);
    for (std::size_t i = 0; i < batch.size(); ++i) batch[i].id = i;
    remote.names(batch);
    CHECK(remote.name(0));
    CHECK_FALSE(remote.name(batch.back().id));
    remote.reset();
    remote.names(std::span(batch).last(1));
    CHECK(remote.name(batch.back().id));
    CHECK(remote.textures().empty());
}

TEST_CASE("box: a display that asks gets the box's windows: textures, then frames, each a change from the last") {
    test::ScratchDir scratch("hailstone_box_ui_stream");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, {}, {}, true);
    std::vector<std::vector<std::byte>> sent;
    rig.box.set_stream_sink([&](std::vector<std::byte> m) { sent.push_back(std::move(m)); });
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));

    // The display's UI, as its attach sends it.
    net::box::UiSetup setup;
    setup.pack_id = "modern";
    setup.pack_dir = generic_path_utf8(std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern");
    setup.settings_file = generic_path_utf8(data / "modern.txt");
    setup.data_root = generic_path_utf8(data / "ui-data");
    setup.width = 1280.0f;
    setup.height = 800.0f;
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.box.stream_request(net::box::encode_ui_setup({}, setup));
    rig.step();
    REQUIRE(rig.box.attached());
    REQUIRE(rig.box.lua_ui());
    CHECK(rig.box.ui()->width == 1280.0f);
    rig.box.ui_api()->show("InventoryWindow", true);

    app::BoxRemoteUi remote;
    std::size_t textures = 0, frames = 0, frame_bytes = 0;
    const auto take = [&] {
        for (const auto& bytes : sent) {
            const auto m = net::box::parse_box_message(bytes);
            REQUIRE(m);
            if (m->ui_texture) {
                ++textures;
                remote.texture(*m->ui_texture);
            }
            if (!m->ui_names.empty()) remote.names(m->ui_names);
            if (m->ui_frame) {
                ++frames;
                frame_bytes = m->ui_frame->draw.size();
                remote.frame(*m->ui_frame);
            }
        }
        sent.clear();
    };
    const auto ask = [&] {
        rig.box.stream_request(net::box::encode_ui_request({}, remote.request()));
        rig.step();
        take();
    };
    ask();
    // The first: ImGui's font texture whole (its pixels, the atlas the box built), then the frame whole.
    CHECK(frames == 1);
    REQUIRE(textures >= 1);
    REQUIRE(remote.last());
    CHECK(remote.frames() == 1);
    CHECK(remote.request().have == 1);
    REQUIRE_FALSE(remote.textures().empty());
    const auto& font = remote.textures().begin()->second;
    CHECK(font.width > 0);
    bool ink = false;
    for (const std::byte b : font.pixels) ink = ink || b != std::byte{0};
    CHECK(ink);
    // Every draw's texture is one the display was given: the font's by its id, a picture by its name.
    for (const auto& g : remote.last()->groups)
        for (const auto& d : g.draws) CHECK((remote.texture(static_cast<std::uint32_t>(d.texture)) || remote.name(d.texture)));
    bool inventory = false;
    for (const auto& w : remote.last()->windows) inventory = inventory || w.name.find("Inventory") != std::string::npos;
    CHECK(inventory);
    const std::size_t whole = frame_bytes;
    const std::size_t textures_first = textures;

    // The next: no texture again, and the frame a small change from the first.
    ask();
    CHECK(frames == 2);
    CHECK(textures == textures_first);
    CHECK(remote.frames() == 2);
    CHECK(remote.dropped() == 0);
    CHECK(frame_bytes * 4 < whole);
    MESSAGE("box UI over the stream: a whole frame ", whole, " bytes, a change ", frame_bytes, " bytes");

    // Detached and attached again: the display holds nothing, so everything goes whole.
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::None));
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.step();
    sent.clear();
    remote.reset();
    ask();
    CHECK(remote.frames() == 3);
    CHECK(textures > textures_first);
    CHECK(frame_bytes >= whole / 2);
}

TEST_CASE("box: a script's ImGui window is in the box's frames, a window the display's mouse works") {
    // The scripts' and plugins' own windows (mq.imgui, OnUpdateImGui: E3's) are drawn in the box's UI frame, as the
    // window draws them after its pack's, so they come to the display as the box's other windows do.
    test::ScratchDir scratch("hailstone_box_script_window");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data" / "scripts" / "lua");
    std::filesystem::create_directories(data / "install");
    {
        std::ofstream script(data / "data" / "scripts" / "lua" / "boxwin.lua");
        script << R"(
local mq = require('mq')
mq.imgui.init('boxwin', function()
    ImGui.SetNextWindowPos(200, 150)
    ImGui.SetNextWindowSize(240, 120)
    if ImGui.Begin('Box Script Window') then
        ImGui.Text('drawn in the box')
    end
    ImGui.End()
end)
while true do mq.delay(100) end
)";
    }
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, "boxwin", {}, true);
    std::vector<net::box::UiWindow> windows; // (the last frame's)
    std::uint64_t held = 0;
    rig.box.set_stream_sink([&](std::vector<std::byte> bytes) {
        const auto m = net::box::parse_box_message(bytes);
        if (m && m->ui_frame) {
            windows = m->ui_frame->windows;
            held = m->ui_frame->number;
        }
    });
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    REQUIRE(rig.until([&] { return rig.box.automation() && rig.box.automation()->scripts().running("boxwin"); }));
    net::box::UiSetup setup;
    setup.pack_id = "modern";
    setup.pack_dir = generic_path_utf8(std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern");
    setup.settings_file = generic_path_utf8(data / "modern.txt");
    setup.data_root = generic_path_utf8(data / "ui-data");
    setup.trusted = true;
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.box.stream_request(net::box::encode_ui_setup({}, setup));
    rig.step();
    REQUIRE(rig.box.lua_ui());
    const auto script_window = [&]() -> const net::box::UiWindow* {
        for (const auto& w : windows)
            if (w.name.starts_with("Box Script Window")) return &w;
        return nullptr;
    };
    for (int i = 0; i < 20 && !script_window(); ++i) {
        rig.box.stream_request(net::box::encode_ui_request({}, {held}));
        rig.step();
    }
    const net::box::UiWindow* w = script_window();
    REQUIRE(w);
    CHECK(w->mouse); // (the display's mouse goes to it over its rectangle)
    CHECK_FALSE(w->top);
    CHECK(w->x == 200.0f);
    CHECK(w->y == 150.0f);
    CHECK(w->w == 240.0f);
}

TEST_CASE("box: the HUD drawn by the box: a whole frame, then small changes (measured)") {
    // The box owns every window but the display's few (app/box_windows.h): the HUD too. What that costs per frame on
    // the mock: a whole frame's size, each change's, and the box's step with its frame (not a live measure: the box
    // and the display share this thread, and the mock's character changes little).
    test::ScratchDir scratch("hailstone_box_hud_frames");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, {}, {}, true);
    std::vector<std::vector<std::byte>> sent;
    rig.box.set_stream_sink([&](std::vector<std::byte> m) { sent.push_back(std::move(m)); });
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    net::box::UiSetup setup;
    setup.pack_id = "modern";
    setup.pack_dir = generic_path_utf8(std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern");
    setup.settings_file = generic_path_utf8(data / "modern.txt");
    setup.data_root = generic_path_utf8(data / "ui-data");
    setup.width = 1920.0f;
    setup.height = 1080.0f;
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    rig.box.stream_request(net::box::encode_ui_setup({}, setup));
    rig.step();
    REQUIRE(rig.box.lua_ui());
    for (const char* screen : {"PlayerWindow", "TargetWindow", "GroupWindow", "PetInfoWindow", "BuffWindow",
                               "ShortDurationBuffWindow", "CastSpellWnd", "HotButtonWnd", "ExtendedTargetWnd"})
        rig.box.ui_api()->show(screen, true);
    if (rig.box.connection()->world().spawns.count(101)) rig.box.connection()->set_target(101); // (a target to draw)

    app::BoxRemoteUi remote;
    std::size_t whole = 0, changes = 0, change_bytes = 0, change_max = 0;
    double step_ms = 0.0, step_max = 0.0;
    std::set<std::string> windows;
    for (int i = 0; i < 64; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        rig.box.stream_request(net::box::encode_ui_request({}, remote.request()));
        rig.step();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        for (const auto& bytes : sent) {
            const auto m = net::box::parse_box_message(bytes);
            REQUIRE(m);
            if (m->ui_texture) remote.texture(*m->ui_texture);
            if (!m->ui_names.empty()) remote.names(m->ui_names);
            if (!m->ui_frame) continue;
            remote.frame(*m->ui_frame);
            if (m->ui_frame->base == 0) {
                whole = m->ui_frame->draw.size();
            } else if (i >= 4) { // (warmed: every window drawn from its second frame)
                ++changes;
                change_bytes += m->ui_frame->draw.size();
                change_max = std::max(change_max, m->ui_frame->draw.size());
            }
            for (const auto& w : m->ui_frame->windows)
                if (!w.name.starts_with("##")) windows.insert(w.name.substr(0, w.name.find("##")));
        }
        sent.clear();
        if (i >= 4) {
            step_ms += ms;
            step_max = std::max(step_max, ms);
        }
    }
    CHECK(remote.dropped() == 0);
    REQUIRE(changes > 0);
    for (const char* name : {"Player", "Target", "Spell Gems", "Hotbuttons"}) // (buffs and cast bar: none on the mock)
        CHECK_MESSAGE(windows.contains(name), name);
    std::string names;
    for (const auto& n : windows) names += (names.empty() ? "" : ", ") + n;
    MESSAGE("box HUD over the stream (", names, "): a whole frame ", whole, " bytes; a change ", change_bytes / changes,
            " bytes on average, ", change_max, " at most; the box's step with its frame ",
            step_ms / static_cast<double>(changes), " ms on average, ", step_max, " ms at most");
}

TEST_CASE("box: the display draws the shown box's windows: its UI told, frames asked one at a time, drawn") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    test::ScratchDir scratch("hailstone_box_remote_draw");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, {}, {}, true);
    std::string error;
    auto copies = app::BoxCopies::open(rig.game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});
    auto pass = [&] {
        link->update();
        rig.step();
        link->wait(1);
        (void)copies->update(app::BoxCopies::Clock::now());
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    REQUIRE(until([&] { return copies->own_states().contains(epoch); }));

    // The display's UI, given before the copy comes: told to the box once it is the frame's.
    net::box::UiSetup setup;
    setup.pack_id = "modern";
    setup.pack_dir = generic_path_utf8(std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern");
    setup.settings_file = generic_path_utf8(data / "modern.txt");
    setup.data_root = generic_path_utf8(data / "ui-data");
    setup.width = 1280.0f;
    setup.height = 800.0f;
    copies->set_ui_setup(setup);
    copies->attach(epoch);
    REQUIRE(until([&] { return copies->attached() && copies->attached()->valid() && rig.box.lua_ui(); }));
    rig.box.ui_api()->show("InventoryWindow", true);
    REQUIRE(until([&] {
        const app::BoxRemoteUi* r = copies->remote_ui();
        if (!r || !r->last()) return false;
        for (const auto& w : r->last()->windows)
            if (w.name.find("Inventory") != std::string::npos) return true;
        return false;
    }));
    // Frames keep coming, one at a time (each asked once the last came), every one read.
    const std::uint64_t built = rig.box.ui_frames();
    const std::uint64_t got = copies->remote_ui()->frames();
    for (int i = 0; i < 30; ++i) pass();
    CHECK(copies->remote_ui()->frames() > got + 5);
    CHECK(rig.box.ui_frames() - built <= copies->remote_ui()->frames() - got + 2); // (none built unasked)
    CHECK(copies->remote_ui()->dropped() == 0);

    // The display's side: the box's font texture made as a user texture, the frame drawn into one of its lists.
    ImGuiContext* before = ImGui::GetCurrentContext();
    ImGuiContext* display = ImGui::CreateContext();
    ImGui::SetCurrentContext(display);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().DisplaySize = ImVec2(1280, 800);
    {
        app::BoxRemoteDraw draw;
        const app::BoxRemoteUi& remote = *copies->remote_ui();
        CHECK(draw.sync(remote));
        CHECK(draw.textures() == remote.textures().size());
        CHECK_FALSE(draw.sync(remote)); // (nothing changed)
        ImGui::NewFrame();
        ImDrawList& list = *ImGui::GetBackgroundDrawList();
        const int vertices_before = list.VtxBuffer.Size;
        ui::TextureNames names;
        ui::UiTextures pictures(rig.game, names);
        draw.draw(list, remote, &pictures);
        // Without game files the font's texture is all there is; the pack's own pictures named by their content
        // (the inventory's plate and class banner) are now sent as "u:" so the display resolves them through
        // interface_file() rather than leaving them out.
        std::size_t indices = 0;
        for (const auto& g : remote.last()->groups)
            for (const auto& d : g.draws) indices += d.index_count;
        CHECK(draw.draws_left_out() == 0);
        CHECK(list.VtxBuffer.Size > vertices_before);
        CHECK(static_cast<std::size_t>(list.IdxBuffer.Size) >= indices);
        ImGui::Render();
        // The renderer's part, as ImGui's Vulkan backend plays it: a texture asked for is made; one let go of is
        // destroyed once unused for a few frames. A texture made again with no pixels is the crash a box's exit gave.
        bool made_again_without_pixels = false;
        const auto renderer = [&] {
            for (ImTextureData* t : ImGui::GetPlatformIO().Textures) {
                if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) {
                    made_again_without_pixels = made_again_without_pixels || !t->Pixels;
                    t->SetTexID(static_cast<ImTextureID>(1));
                    t->SetStatus(ImTextureStatus_OK);
                } else if (t->Status == ImTextureStatus_WantDestroy && t->UnusedFrames >= 2) {
                    t->SetTexID(ImTextureID_Invalid);
                    t->SetStatus(ImTextureStatus_Destroyed);
                }
            }
        };
        renderer();
        const int registered = GImGui->UserTextures.Size;
        CHECK(registered == static_cast<int>(draw.textures()));
        draw.clear();
        CHECK(draw.textures() == 0);
        // The box hidden: its textures destroyed over the next frames and never made again, though nothing unregisters
        // them yet (a destroyed one stays so); then unregistered.
        for (int i = 0; i < 6; ++i) {
            ImGui::NewFrame();
            ImGui::Render();
            renderer();
        }
        CHECK_FALSE(made_again_without_pixels);
        draw.reap();
        CHECK(GImGui->UserTextures.Size == 0);
    }
    {
        // Step 4: the display's mouse over the box's inventory reaches the box's ImGui (its window hovered there), and
        // a click there focuses it; off its windows the box hears the mouse is nowhere.
        const auto* box_ui = static_cast<const ImGuiContext*>(rig.box.imgui_context());
        REQUIRE(box_ui);
        const auto box_window_named = [](const ImGuiWindow* w, std::string_view part) {
            return w && std::string_view(w->RootWindow->Name).find(part) != std::string_view::npos;
        };
        net::box::UiWindow inventory;
        for (const auto& w : copies->remote_ui()->last()->windows)
            if (w.name.find("Inventory") != std::string::npos) inventory = w;
        REQUIRE(inventory.w > 0.0f);
        app::BoxInputRouter router;
        const auto send = [&] {
            const auto events = router.route(&*copies->remote_ui()->last(), false);
            CHECK(copies->send_ui_input(events));
        };
        ImGui::GetIO().AddMousePosEvent(inventory.x + 6.0f, inventory.y + 6.0f);
        send();
        CHECK(router.mouse());
        CHECK(until([&] { return box_window_named(box_ui->HoveredWindow, "Inventory"); }));
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        send();
        CHECK(until([&] { return box_ui->IO.MouseDown[0]; }));
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        send();
        CHECK(until([&] { return !box_ui->IO.MouseDown[0] && box_window_named(box_ui->NavWindow, "Inventory"); }));
        CHECK_FALSE(router.keyboard()); // (no field typed in)
        ImGui::GetIO().AddMousePosEvent(inventory.x + inventory.w + 200.0f, inventory.y + inventory.h + 200.0f);
        send();
        CHECK_FALSE(router.mouse());
        CHECK(until([&] { return box_ui->HoveredWindow == nullptr; }));
    }
    ImGui::DestroyContext(display);
    ImGui::SetCurrentContext(before);

    // Detached: no more frames asked or built.
    copies->attach(std::nullopt);
    for (int i = 0; i < 5; ++i) pass();
    const std::uint64_t after = rig.box.ui_frames();
    for (int i = 0; i < 10; ++i) pass();
    CHECK(rig.box.ui_frames() == after);
}

TEST_CASE("box: with the game's files the body walks where /moveto sends it") {
    const GameDir* files = test::game_dir();
    if (!files) return; // EQ_GAME_DIR unset
    test::ScratchDir scratch("hailstone_box_nav");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), files, &data);
    rig.box.start();
    // With the game's files the box's UI names an item icon's sheet, the cell's place worked out as a window's.
    REQUIRE(rig.box.ui_host().textures);
    const auto icon = rig.box.ui_host().textures->item_icon(500);
    REQUIRE(icon);
    CHECK(ui::TextureNames::named(icon->id));
    CHECK(rig.box.texture_names().name(icon->id).value_or("").starts_with("f:dragitem"));
    REQUIRE(rig.until([&] { return rig.box.body().ready() && rig.box.body().collision_loaded(); }, 60s));
    (void)rig.until([] { return false; }, 1s); // (standing on the floor)
    // A point 15 ahead, walked straight (/moveto's line, steered through the navigator as the window's).
    const auto& step = rig.box.body().step();
    const glm::vec3 from = step.feet;
    const glm::vec3 to = from + 15.0f * glm::vec3(std::cos(step.yaw), std::sin(step.yaw), 0.0f);
    REQUIRE(rig.box.navigator());
    const std::string why = rig.box.navigator()->go_to_point(to, 3.0f, "the test's point", true);
    REQUIRE_MESSAGE(why.empty(), why);
    CHECK(rig.until([&] { return glm::length(glm::vec2(rig.box.body().step().feet - to)) < 4.0f; }, 20s));
    // Its position went to the server as it walked.
    CHECK_FALSE(rig.server.client_updates.empty());
}

TEST_CASE("box: a packet its zone session queues wakes its loop") {
    BoxRig rig("Gennro", MockConfig::standard());
    rig.box.start();
    REQUIRE(rig.until_status(BoxWindowState::InWorld));
    CHECK(rig.box.wake().notifies() > 0); // the login, world and zone sessions on the way in
    (void)rig.until([] { return false; }, 300ms); // (the zone-in's burst read)
    (void)rig.box.wake().wait_until(core::LoopWake::Clock::now()); // (a notify left from it taken)
    const auto before = rig.box.wake().notifies();
    net::DoorRecord door;
    door.door_id = 38;
    door.name = "DOOR1";
    rig.server.zone.send_reliable(net::encode_spawn_doors({door}));
    // Notified when the packet is queued, before the box reads it.
    REQUIRE(rig.until([&] { return rig.box.wake().notifies() > before; }));
    CHECK(rig.box.wake().wait_until(core::LoopWake::Clock::now() + 10s));
    CHECK(rig.until([&] { return rig.box.connection()->door(38) != nullptr; }));
}

TEST_CASE("box: its stream carries what it forwards and its own state") {
    BoxRig rig("Gennro", MockConfig::standard());
    std::vector<net::box::Message> got;
    rig.box.set_stream_sink([&](std::vector<std::byte> b) {
        auto m = net::box::parse_box_message(b);
        REQUIRE(m);
        got.push_back(std::move(*m));
    });
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Copy)); // a display keeping a copy
    rig.box.start();
    REQUIRE(rig.until_status(BoxWindowState::InWorld));
    REQUIRE(rig.until([&] {
        for (const auto& m : got)
            if (m.own && m.own->character == "Gennro") return true;
        return false;
    }));
    bool world = false, zone = false, local = false;
    // The live messages' sequence, from the catch-up's end. What the box gathered before answering the watch goes
    // ahead of the catch-up, numbered below its end, and a display drops it as old (it is in the log too).
    std::optional<std::uint64_t> next;
    bool catchup = false;
    for (const auto& m : got) {
        CHECK(m.header.epoch == got[0].header.epoch);
        catchup |= m.header.kind == net::box::Kind::CatchupBegin;
        if (m.header.kind == net::box::Kind::CatchupEnd) next = m.live_sequence;
        // (the live kinds: packets, the box's own state, its possessions)
        if (m.header.kind != net::box::Kind::Packets && m.header.kind != net::box::Kind::OwnState &&
            m.header.kind != net::box::Kind::OwnPossessions)
            continue;
        if (!next) continue;
        CHECK(m.header.sequence == *next);
        next = m.header.sequence + 1;
        for (const auto& p : m.packets) {
            world |= p.stream == net::box::Stream::World;
            zone |= p.stream == net::box::Stream::Zone;
            local |= net::from_wire(p.packet.opcode) == net::Op::ZoneServerInfo;
        }
    }
    CHECK(catchup); // the watch's, unasked
    CHECK(next);
    CHECK(world); // the world's state packets
    CHECK(zone);  // the zone-in
    CHECK_FALSE(local); // the box's own hand-off is not the display's
}

TEST_CASE("box: with no watch it sends its own state alone; a watch brings the catch-up and the copy") {
    BoxRig rig("Gennro", MockConfig::standard());
    CopyRig display(rig.game, "Gennro", false);
    rig.box.set_stream_sink([&](std::vector<std::byte> b) { display.receive(b); });
    auto pass = [&] {
        rig.step();
        for (auto& m : std::exchange(display.to_box, {})) rig.box.stream_request(m);
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.body().ready() && display.latest_own && display.latest_own->character == "Gennro"; }));
    CHECK(display.unwanted_messages == 0);
    CHECK(rig.box.catchup_log().size() > 0); // logged with no one watching

    display.want();
    const bool ok = until([&] { return display.receiver.valid() && display.differences(*rig.box.connection()).empty(); });
    INFO(display.report(*rig.box.connection()));
    REQUIRE(ok);
    CHECK(display.builds == 1);
    CHECK(display.receiver.resyncs_asked() == 0); // the watch brought the catch-up unasked
}

TEST_CASE("box: a lost stream message is followed by a resync, and the copy equals the box's world") {
    BoxRig rig("Gennro", MockConfig::standard());
    CopyRig display(rig.game, "Gennro");
    bool drop_next = false;
    rig.box.set_stream_sink([&](std::vector<std::byte> b) {
        if (std::exchange(drop_next, false)) return; // lost on the way
        display.receive(b);
    });
    auto pass = [&] {
        rig.step();
        for (auto& m : std::exchange(display.to_box, {})) rig.box.stream_request(m);
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    auto same = [&] { return display.receiver.valid() && display.differences(*rig.box.connection()).empty(); };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    // A display that came after the box: it asks, and the catch-up builds its copy.
    REQUIRE(until([&] { return display.receiver.valid(); }));
    {
        const bool ok = until(same);
        INFO(display.report(*rig.box.connection()));
        REQUIRE(ok);
    }
    CHECK(display.receiver.resyncs_asked() == 1);
    CHECK(display.builds == 1);

    // A spawn while one stream message is lost: the next one shows the gap, the box answers, the copy is rebuilt.
    drop_next = true;
    rig.server.zone.send_reliable(net::encode_delete_spawn(102));
    REQUIRE(until([&] { return !drop_next; })); // (the message was sent and lost)
    rig.server.zone.send_reliable(net::encode_spawn_doors({}));
    REQUIRE(until([&] { return display.receiver.resyncs_asked() == 2 && display.receiver.valid(); }));
    {
        const bool ok = until(same);
        INFO(display.report(*rig.box.connection()));
        REQUIRE(ok);
    }
    CHECK(display.builds == 2);
    CHECK(display.copy->world().spawns.count(102) == 0);
}

TEST_CASE("box: the copy's model wears what the box wears, as the box's gear moves") {
    BoxRig rig("Gennro", MockConfig::standard());
    CopyRig display(rig.game, "Gennro");
    rig.box.set_stream_sink([&](std::vector<std::byte> b) { display.receive(b); });
    auto pass = [&] {
        rig.step();
        for (auto& m : std::exchange(display.to_box, {})) rig.box.stream_request(m);
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    REQUIRE(until([&] { return display.receiver.valid() && display.copy; }));
    auto& box = *rig.box.connection();
    const auto primary = [](const net::GameConnection& c) {
        const auto it = c.world().spawns.find(c.world().player_id);
        return it == c.world().spawns.end() ? ~0u : it->second.appearance.material[game::kSlotPrimary];
    };
    // The mock's spawn wears the sword it carries (the server fills it from the worn items); the copy shows it.
    const std::uint32_t sword = primary(box);
    CHECK(sword != 0);
    REQUIRE(until([&] { return primary(*display.copy) == sword; }));
    // Picked up: the box's model lets go of it (its own refresh), and the copy's follows from the possessions.
    box.click_slot(net::ItemSlot::possessions(net::kSlotPrimary));
    CHECK(primary(box) == 0);
    CHECK(until([&] { return primary(*display.copy) == 0; }));
    // Put back: both hold it again.
    box.click_slot(net::ItemSlot::possessions(net::kSlotPrimary));
    CHECK(primary(box) == sword);
    CHECK(until([&] { return primary(*display.copy) == sword; }));

    // A dyed slot: the copy keeps the dye while something is worn there, and shows a bare slot undyed.
    net::PlayerProfile dyed = *display.copy->profile();
    dyed.equipment_tint.resize(9);
    dyed.equipment_tint[1] = 0xff123456u; // the chest's material slot
    display.copy->set_profile_for_test(dyed);
    const auto chest = net::ItemSlot::possessions(net::kSlotChest);
    const auto tint = [&] {
        const auto& world = display.copy->world();
        return world.spawns.at(world.player_id).appearance.tint[1] & 0xffffffu;
    };
    const auto* sword_item = box.inventory().at(net::ItemSlot::possessions(net::kSlotPrimary));
    REQUIRE(sword_item);
    auto& items = net::GameConnectionTestAccess::inventory(box);
    REQUIRE(items.put(chest, net::Item(*sword_item)));
    box.click_slot(net::ItemSlot::possessions(net::kSlotPrimary)); // (a move, so the possessions are sent)
    REQUIRE(until([&] { return primary(*display.copy) == 0 && display.copy->inventory().at(chest); }));
    CHECK(tint() == 0x123456u);
    REQUIRE(items.take(chest));
    box.click_slot(net::ItemSlot::possessions(net::kSlotPrimary));
    REQUIRE(until([&] { return primary(*display.copy) == sword && !display.copy->inventory().at(chest); }));
    CHECK(tint() == 0);
}

TEST_CASE("box: over the stream link a watch builds the copy, a lost message is mended, a new epoch is a new copy") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    using Clock = net::box::DisplayLink::Clock;
    BoxRig rig("Gennro", MockConfig::standard());
    std::string error;
    auto display = net::box::DisplayLink::open(nullptr, error);
    REQUIRE_MESSAGE(display, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    // What the box reads from display.stream, and the display from the box's status file.
    link->set_display(display->port());
    display->add_box(link->epoch(), link->port());
    CopyRig copy(rig.game, "Gennro", false);
    bool drop_next = false;
    auto pass = [&] {
        link->update();
        rig.step();
        display->tick(Clock::now());
        display->wait(1);
        for (auto& in : display->receive()) {
            CHECK(in.box == link->epoch());
            if (std::exchange(drop_next, false)) continue; // lost on the way
            copy.receive(in.message);
        }
        for (auto& m : std::exchange(copy.to_box, {})) display->send(link->epoch(), std::move(m));
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    auto same = [&] { return copy.receiver.valid() && copy.differences(*rig.box.connection()).empty(); };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));

    // With no copy kept, the display hears the box's own state: its repeated watch of none is answered with it,
    // whether or not the first got through (a slow joiner).
    REQUIRE(until([&] { return copy.latest_own && copy.latest_own->character == "Gennro"; }));
    CHECK(copy.unwanted_messages == 0);

    // A watch for a copy: the catch-up, and a copy equal to the box's world.
    copy.wanted = true;
    display->set_watch(link->epoch(), net::box::Watch::Copy, Clock::now());
    {
        const bool ok = until(same);
        INFO(copy.report(*rig.box.connection()));
        REQUIRE(ok);
    }
    const int built = copy.builds;
    const auto resyncs = copy.receiver.resyncs_asked();

    // A message lost on the way: the next shows the gap, the resync goes over the link, the copy is built again.
    drop_next = true;
    rig.server.zone.send_reliable(net::encode_delete_spawn(102));
    REQUIRE(until([&] { return !drop_next; }));
    rig.server.zone.send_reliable(net::encode_spawn_doors({}));
    REQUIRE(until([&] { return copy.receiver.resyncs_asked() > resyncs && copy.receiver.valid(); }));
    {
        const bool ok = until(same);
        INFO(copy.report(*rig.box.connection()));
        REQUIRE(ok);
    }
    CHECK(copy.builds == built + 1);
    CHECK(copy.copy->world().spawns.count(102) == 0);

    // The box's stream under a new epoch (a box started again): the display leaves the old one, watches the new
    // one, and the copy is built again from nothing.
    const net::box::Epoch old_epoch = link->epoch();
    link.reset();
    link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    CHECK(link->epoch() != old_epoch);
    link->set_display(display->port());
    display->remove_box(old_epoch);
    CHECK_FALSE(display->has_box(old_epoch));
    display->add_box(link->epoch(), link->port());
    display->set_watch(link->epoch(), net::box::Watch::Copy, Clock::now());
    {
        const bool ok = until([&] { return copy.builds == built + 2 && same(); });
        INFO(copy.report(*rig.box.connection()));
        REQUIRE(ok);
    }

    // The display gone: the box's watch is none again.
    link->set_display(std::nullopt);
    CHECK(rig.box.streamer()->watch() == net::box::Watch::None);
}

TEST_CASE("box: what only a drawn client takes does not pile up in the box") {
    BoxRig rig("Gennro", MockConfig::standard());
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    CHECK_FALSE(rig.box.connection()->presentation());
    // The zone-in's weather (a window has it to take here) went at the update that brought it; the zone to load was
    // the body's all the same.
    CHECK(rig.box.connection()->take_weather().empty());
    CHECK(rig.box.connection()->take_sound_cues().empty());
}

TEST_CASE("box: a copy not drawn bumps no UI revision") {
    BoxRig rig("Gennro", MockConfig::standard());
    std::vector<std::vector<std::byte>> queued;
    rig.box.set_stream_sink([&](std::vector<std::byte> b) { queued.push_back(std::move(b)); });
    app::BoxCopy copy(rig.game, quick_options(), "Gennro");
    auto revisions = [] {
        std::vector<std::uint64_t> r;
        for (std::size_t i = 0; i < static_cast<std::size_t>(core::ui_revision::Source::Count); ++i)
            r.push_back(core::ui_revision::get(static_cast<core::ui_revision::Source>(i)));
        return r;
    };
    int bumped = 0, applied = 0;
    auto pass = [&] {
        rig.step(); // (the box's own connection bumps as a window's would)
        const auto before = revisions();
        for (auto& m : std::exchange(queued, {})) {
            ++applied;
            if (auto r = copy.receive(m, app::BoxCopy::Clock::now())) rig.box.stream_request(*r);
        }
        if (revisions() != before) ++bumped;
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Copy));
    const bool ok = until([&] {
        return copy.valid() && copy.connection() && copy_differences(*rig.box.connection(), *copy.connection()).empty();
    });
    REQUIRE(ok);
    CHECK(copy.builds() == 1);
    CHECK(applied > 3); // (the catch-up's begin, parts and end, and the stream after it)
    CHECK(bumped == 0);
}

TEST_CASE("box: an Options page's worth of watched options reaches the display's copy in one request") {
    // An Options page reads every machine option it shows at once (box_options.h): the Game page about a hundred.
    // They were a request each, and the copy kept 64 between the display's frames: one dropped was never asked again
    // (its row left out of the box's Options window). Now the frame's reads go as one request.
    test::ScratchDir scratch("hailstone_box_watch_many");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data, {}, {}, true);
    std::vector<std::vector<std::byte>> queued;
    rig.box.set_stream_sink([&](std::vector<std::byte> b) { queued.push_back(std::move(b)); });
    app::BoxCopy copy(rig.game, quick_options(), "Gennro");
    const auto pass = [&] {
        rig.step();
        for (auto& m : std::exchange(queued, {}))
            if (auto r = copy.receive(m, app::BoxCopy::Clock::now())) rig.box.stream_request(*r);
    };
    const auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    REQUIRE(until([&] { return copy.valid() && rig.box.attached(); }));
    app::BoxUi ui;
    ui.pack_id = "modern";
    ui.pack_dir = std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    ui.settings_file = data / "modern.txt";
    ui.data_root = data / "ui-data";
    ui.width = 1280.0f;
    ui.height = 800.0f;
    rig.box.set_ui(ui);
    REQUIRE(rig.box.lua_ui());
    (void)copy.take_display_requests();
    // 200 options the box does not answer itself, asked in one frame.
    for (int i = 0; i < 200; ++i) CHECK_FALSE(rig.box.ui_host().find_option("watch_test_" + std::to_string(i)));
    pass();
    const auto requests = copy.take_display_requests();
    std::size_t watches = 0, messages = 0;
    bool attachable = false;
    for (const auto& r : requests) {
        if (r.kind != net::box::DisplayRequestKind::WatchOption) continue;
        // (the display's attachable boxes, watched with their choices from the attach: a request of its own)
        attachable |= r.value == 1 && r.text.find("box_attachable") != std::string::npos;
        if (r.text.find("watch_test_") == std::string::npos) continue;
        ++messages;
        for (std::size_t at = 0; (at = r.text.find("watch_test_", at)) != std::string::npos; ++at) ++watches;
    }
    CHECK(watches == 200);
    CHECK(messages == 1); // (the frame's reads asked together: BoxDisplayOptions::ask)
    CHECK(attachable);
}

TEST_CASE("box: the display's worker keeps every box's own state and one copy; dropping it stops its stream") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    BoxRig rig("Gennro", MockConfig::standard());
    std::string error;
    auto copies = app::BoxCopies::open(rig.game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    // What each reads of the other's files.
    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});
    auto pass = [&] {
        link->update();
        rig.step();
        link->wait(1);
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));

    // With no copy kept, the box's own state alone.
    REQUIRE(until([&] {
        const auto own = copies->own_states();
        const auto it = own.find(epoch);
        return it != own.end() && it->second.character == "Gennro" && it->second.max_hp > 0;
    }));
    CHECK_FALSE(copies->copy_state());
    CHECK(rig.box.streamer()->watch() == net::box::Watch::None);

    // Kept: built on the worker from the catch-up, equal to the box's world, and read between its batches.
    copies->keep(epoch);
    auto same = [&] {
        const auto st = copies->copy_state();
        if (!st || !st->valid) return false;
        std::vector<std::string> diff{"not read"};
        copies->with_copy([&](const net::GameConnection& c) { diff = copy_differences(*rig.box.connection(), c); });
        return diff.empty();
    };
    REQUIRE(until(same));
    CHECK(copies->copy_state()->epoch == epoch);
    CHECK(rig.box.streamer()->watch() == net::box::Watch::Copy);

    // Live: a spawn gone reaches the copy kept.
    rig.server.zone.send_reliable(net::encode_delete_spawn(102));
    REQUIRE(until([&] {
        bool gone = false;
        copies->with_copy([&](const net::GameConnection& c) { gone = c.world().spawns.count(102) == 0; });
        return gone && same();
    }));

    // The copy reads game files loaded once on the worker (none were given), not its own load.
    std::shared_ptr<const net::GameFiles> files;
    copies->with_copy([&](const net::GameConnection& c) { files = c.game_files(); });
    REQUIRE(files);

    // Dropped: no copy, and the box's watch back to none.
    copies->keep(std::nullopt);
    REQUIRE(until([&] { return !copies->copy_state() && rig.box.streamer()->watch() == net::box::Watch::None; }));
    CHECK_FALSE(copies->with_copy([](const net::GameConnection&) {}));

    // Kept again: a new copy, the same game files.
    copies->keep(epoch);
    REQUIRE(until(same));
    std::shared_ptr<const net::GameFiles> again;
    copies->with_copy([&](const net::GameConnection& c) { again = c.game_files(); });
    CHECK(again == files);
    copies->keep(std::nullopt);
    REQUIRE(until([&] { return !copies->copy_state(); }));

    // A box gone: its own state forgotten.
    copies->set_boxes({});
    REQUIRE(until([&] { return copies->own_states().empty(); }));
}

TEST_CASE("box: an attached copy is handed to the frame, applied there and drawn, and back to the worker kept") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    BoxRig rig("Gennro", MockConfig::standard());
    std::string error;
    auto copies = app::BoxCopies::open(rig.game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});
    auto revisions = [] {
        std::vector<std::uint64_t> r;
        for (std::size_t i = 0; i < static_cast<std::size_t>(core::ui_revision::Source::Count); ++i)
            r.push_back(core::ui_revision::get(static_cast<core::ui_revision::Source>(i)));
        return r;
    };
    int handed = 0, rebuilt = 0, bumped = 0;
    auto pass = [&] {
        link->update();
        rig.step(); // (the box's own connection bumps as a window's would: only the frame's update is counted)
        link->wait(1);
        const auto before = revisions();
        const auto u = copies->update(app::BoxCopies::Clock::now());
        if (revisions() != before) ++bumped;
        handed += u.handed_over ? 1 : 0;
        rebuilt += u.rebuilt ? 1 : 0;
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    auto frame_same = [&] {
        const app::BoxCopy* c = copies->attached();
        return c && c->valid() && c->connection() &&
               copy_differences(*rig.box.connection(), *c->connection()).empty();
    };
    auto kept_same = [&] {
        const auto st = copies->copy_state();
        if (!st || !st->valid || st->lent) return false;
        std::vector<std::string> diff{"not read"};
        copies->with_copy([&](const net::GameConnection& c) { diff = copy_differences(*rig.box.connection(), c); });
        return diff.empty();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    REQUIRE(until([&] { return copies->own_states().contains(epoch); })); // (each end hears the other)

    // Attached: the box watched as attached, its copy built on the worker and handed to the frame once valid, drawn.
    copies->attach(epoch);
    CHECK(copies->attached_box() == epoch);
    REQUIRE(until(frame_same));
    CHECK(handed == 1);
    CHECK(rig.box.streamer()->watch() == net::box::Watch::Attached);
    CHECK(copies->attached()->drawn());
    CHECK(copies->attached()->connection()->presentation());
    CHECK(copies->attached()->builds() == 1);
    CHECK_FALSE(copies->with_copy([](const net::GameConnection&) {})); // (the frame's, not the worker's)
    REQUIRE(until([&] { return copies->copy_state() && copies->copy_state()->lent; }));
    CHECK(copies->copy_state()->epoch == epoch);

    // Live, applied on the frame: a spawn gone reaches the frame's copy, and the HUD hears of it.
    bumped = 0;
    rig.server.zone.send_reliable(net::encode_delete_spawn(102));
    REQUIRE(until([&] { return copies->attached()->connection()->world().spawns.count(102) == 0 && frame_same(); }));
    CHECK(bumped > 0);

    // Detached: back to the worker as the kept copy, not drawn, the box's watch a copy's; not built again.
    copies->attach(std::nullopt);
    CHECK_FALSE(copies->attached());
    REQUIRE(until([&] { return kept_same() && rig.box.streamer()->watch() == net::box::Watch::Copy; }));
    CHECK(copies->copy_state()->builds == 1);
    bool presenting = true;
    copies->with_copy([&](const net::GameConnection& c) { presenting = c.presentation(); });
    CHECK_FALSE(presenting);
    // Kept, the stream is applied on the worker again.
    rig.server.zone.send_reliable(net::encode_delete_spawn(101));
    REQUIRE(until([&] {
        bool gone = false;
        copies->with_copy([&](const net::GameConnection& c) { gone = c.world().spawns.count(101) == 0; });
        return gone && kept_same();
    }));

    // Attached again: the same copy handed over again, not built again.
    copies->attach(epoch);
    REQUIRE(until(frame_same));
    CHECK(handed == 2);
    CHECK(copies->attached()->builds() == 1);
    // (the frame may take it before the box has read its watch)
    REQUIRE(until([&] { return rig.box.streamer()->watch() == net::box::Watch::Attached; }));

    // A gap in what reaches the frame's copy (a message from far ahead, as if those between were lost): the frame
    // asks for the resync, and the catch-up builds its connection again, equal to the box's. The forged message comes
    // from a socket the display subscribes to as another box's, under the attached box's epoch.
    {
        const net::box::Epoch stranger = net::box::new_epoch();
        auto other = net::box::LinkSocket::open(net::box::box_topic(stranger), nullptr, error);
        REQUIRE_MESSAGE(other, error);
        copies->set_boxes({{epoch, link->port(), "Gennro"}, {stranger, other->port(), "Nobody"}});
        net::box::Header h;
        h.epoch = epoch;
        h.sequence = copies->attached()->receiver().expected() + 1000;
        h.zone_generation = copies->attached()->receiver().zone_generation();
        const auto resyncs = copies->attached()->receiver().resyncs_asked();
        REQUIRE(until([&] {
            other->publish(std::string(net::box::kStreamTopic), net::box::encode_packets(h, {}));
            return copies->attached()->receiver().resyncs_asked() > resyncs;
        }));
        copies->set_boxes({{epoch, link->port(), "Gennro"}});
    }
    REQUIRE(until([&] { return rebuilt > 0 && frame_same(); }));
    CHECK(copies->attached()->builds() >= 2); // (a forged message still on its way may make another gap)
    CHECK(copies->attached()->connection()->presentation()); // (built again drawn)
    CHECK(handed == 2);

    // The box gone: detached, its copy dropped with it.
    copies->set_boxes({});
    CHECK_FALSE(copies->attached());
    CHECK_FALSE(copies->attached_box());
    REQUIRE(until([&] { return !copies->copy_state() && copies->own_states().empty(); }));
}

TEST_CASE("box: a shown box that camps is let go of at once over the link, and shown again in the world") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    BoxRig rig("Gennro", MockConfig::standard());
    std::string error;
    auto copies = app::BoxCopies::open(rig.game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});
    int camped = 0;
    auto pass = [&] {
        link->update();
        rig.step();
        link->wait(1);
        if (copies->update(app::BoxCopies::Clock::now()).box_camped) {
            ++camped;
            copies->attach(std::nullopt); // (as the window: ClientApp::hide_box)
        }
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    const auto shown = [&] {
        return rig.box.attached() && copies->attached() && copies->attached()->valid();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    REQUIRE(until([&] { return copies->own_states().contains(epoch); })); // (each end hears the other)
    copies->attach(epoch);
    REQUIRE(until(shown));
    CHECK(camped == 0);

    // The camp's end (the zone logs the character out): the display hears it from the box, not from a status file.
    rig.server.zone.send_reliable(net::AppPacket(net::kOpLogoutPlayer));
    REQUIRE(until([&] { return camped > 0; }));
    CHECK_FALSE(copies->attached_box());
    CHECK_FALSE(rig.box.attached());
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::CharacterSelect; }));

    // Shown at character select: let go of again.
    const int before = camped;
    copies->attach(epoch);
    REQUIRE(until([&] { return camped > before; }));
    CHECK_FALSE(rig.box.attached());

    // In the world again: shown, and kept.
    REQUIRE(copies->send_management(epoch, {net::box::CommandKind::EnterCharacter, "Gennro", {}}));
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    const int after = camped;
    copies->attach(epoch);
    REQUIRE(until(shown));
    for (int i = 0; i < 20; ++i) pass();
    CHECK(camped == after);
    CHECK(shown());
}

TEST_CASE("box: the shown connection: its zone to load again, let go of before detaching, else its copy is built anew") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    BoxRig rig("Gennro", MockConfig::standard());
    std::string error;
    auto copies = app::BoxCopies::open(rig.game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});
    int changed = 0, gone = 0;
    auto pass = [&] {
        link->update();
        rig.step();
        link->wait(1);
        const auto u = copies->update(app::BoxCopies::Clock::now());
        changed += u.connection_changed() ? 1 : 0;
        gone += u.box_gone ? 1 : 0;
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    auto kept_same = [&] {
        const auto st = copies->copy_state();
        if (!st || !st->valid || st->lent) return false;
        std::vector<std::string> diff{"not read"};
        copies->with_copy([&](const net::GameConnection& c) { diff = copy_differences(*rig.box.connection(), c); });
        return diff.empty();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));

    // A connection not observing has no zone to load again.
    {
        net::GameConnection plain(rig.game, quick_options());
        plain.observe_show();
        CHECK_FALSE(plain.take_zone_to_load());
    }

    // Shown: the copy's connection, with its zone to load again (its zone-in was applied on the worker).
    CHECK_FALSE(copies->shown());
    copies->attach(epoch);
    REQUIRE(until([&] { return copies->shown() != nullptr; }));
    CHECK(changed == 1);
    auto shown = copies->shown();
    CHECK(shown.get() == copies->attached()->connection());
    CHECK(shown->observing());
    CHECK(shown->take_zone_to_load() == std::optional<std::string>("qeynos2"));
    CHECK_FALSE(shown->take_zone_to_load()); // (once)

    // Let go of, then detached: back to the worker, not built again.
    shown.reset();
    copies->attach(std::nullopt);
    REQUIRE(until(kept_same));
    CHECK(copies->copy_state()->builds == 1);

    // Held while detaching: the copy is dropped, not given back, and the kept one built again from a catch-up; the
    // window's hold keeps the connection it had, fed no more.
    copies->attach(epoch);
    REQUIRE(until([&] { return copies->shown() != nullptr; }));
    auto held = copies->shown();
    copies->attach(std::nullopt);
    CHECK(held.use_count() == 1);
    REQUIRE(until(kept_same));
    CHECK(rig.box.streamer()->watch() == net::box::Watch::Copy);
    std::size_t held_spawns = held->world().spawns.size();
    rig.server.zone.send_reliable(net::encode_delete_spawn(102));
    REQUIRE(until([&] {
        bool deleted = false;
        copies->with_copy([&](const net::GameConnection& c) { deleted = !c.world().spawns.contains(102); });
        return deleted;
    }));
    CHECK(held->world().spawns.size() == held_spawns); // (not fed)
    held.reset();

    // The box gone while shown: said once at the next update, and the copy dropped.
    copies->attach(epoch);
    REQUIRE(until([&] { return copies->shown() != nullptr; }));
    shown = copies->shown();
    changed = 0;
    copies->set_boxes({});
    CHECK_FALSE(copies->shown());
    pass();
    CHECK(gone == 1);
    CHECK(changed == 1);
    pass();
    CHECK(gone == 1);
}

TEST_CASE("box: attaching elsewhere before the copy is taken leaves it with the worker") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    BoxRig rig("Gennro", MockConfig::standard());
    std::string error;
    auto copies = app::BoxCopies::open(rig.game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});
    // The frame does not update: the copy is handed over but never taken.
    auto pass = [&] {
        link->update();
        rig.step();
        link->wait(1);
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    copies->attach(epoch);
    REQUIRE(until([&] { return copies->copy_state() && copies->copy_state()->lent; }));
    // Messages for the frame meanwhile (a spawn gone), which it never takes.
    rig.server.zone.send_reliable(net::encode_delete_spawn(102));
    for (int i = 0; i < 20; ++i) pass();

    // Detached before taking it: the worker takes it back, with what the frame did not apply, as the kept copy.
    copies->attach(std::nullopt);
    REQUIRE(until([&] {
        const auto st = copies->copy_state();
        if (!st || !st->valid || st->lent) return false;
        std::vector<std::string> diff{"not read"};
        copies->with_copy([&](const net::GameConnection& c) { diff = copy_differences(*rig.box.connection(), c); });
        return diff.empty();
    }));
    CHECK(copies->copy_state()->builds == 1);
    // The update after takes nothing.
    CHECK_FALSE(copies->update(app::BoxCopies::Clock::now()).handed_over);
    CHECK_FALSE(copies->attached());
}

TEST_CASE("box: the character's one chat server session is the box's; the display's copy connects nowhere") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    MockConfig config = MockConfig::standard();
    config.send_chat_server = true;
    BoxRig rig("Gennro", std::move(config));
    std::string error;
    auto copies = app::BoxCopies::open(rig.game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});
    auto pass = [&] {
        link->update();
        rig.step();
        link->wait(1);
        (void)copies->update(app::BoxCopies::Clock::now());
    };
    rig.box.start();
    REQUIRE(pump([&] { pass(); }, [&] { return !rig.server.ucs_log.empty(); }, 10s));
    CHECK(rig.server.ucs.sessions() == 1);
    // Shown: the copy has the box's packets (OP_SetChatServer2 among them, in its catch-up) and is in the zone, but
    // logs in to the chat server never (two sessions for one character drop each other on a real server).
    copies->attach(epoch);
    REQUIRE(pump([&] { pass(); }, [&] { return copies->attached() != nullptr && copies->attached()->connection() &&
                                               copies->attached()->connection()->state() == net::ConnectionState::InZone; },
                 10s));
    for (int i = 0; i < 50; ++i) pass();
    CHECK(rig.server.ucs.sessions() == 1);
    CHECK(rig.server.ucs_log.size() == 1);
}

TEST_CASE("box: attached, the display has the box's chat: its ring, then each line, none twice; a script's echo too") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    test::ScratchDir scratch("hailstone_box_chat");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data); // (with its automation, which has /echo)
    std::string error;
    auto copies = app::BoxCopies::open(rig.game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});
    std::vector<std::string> got;
    auto pass = [&] {
        link->update();
        rig.step();
        link->wait(1);
        (void)copies->update(app::BoxCopies::Clock::now());
        for (auto& c : copies->take_chat()) got.push_back(std::move(c.text));
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    auto has = [](std::string_view text) {
        return [text](const std::string& t) { return t.find(text) != std::string::npos; };
    };
    auto times = [&](std::string_view text) { return std::count_if(got.begin(), got.end(), has(text)); };
    auto at = [&](std::string_view text) { return std::find_if(got.begin(), got.end(), has(text)) - got.begin(); };
    const auto type = [&](std::string line) { return rig.box.automation()->hooks().command(line); };
    rig.box.start();
    REQUIRE(rig.box.automation());
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    REQUIRE(until([&] { return copies->own_states().contains(epoch); }));

    // Before the display attaches: kept in the box's ring, and nothing reaches the display.
    REQUIRE(type("/echo before the attach"));
    for (int i = 0; i < 10; ++i) pass();
    CHECK(got.empty());

    // Attached: the ring (the line from before), then a line made now.
    copies->attach(epoch);
    REQUIRE(until([&] { return times("before the attach") == 1; }));
    REQUIRE(type("/echo while attached"));
    REQUIRE(until([&] { return times("while attached") == 1; }));
    CHECK(at("before the attach") < at("while attached"));

    // A line sent from the display (step 4a) runs in the box: its reply is the box's chat line. Not before the copy
    // is the frame's.
    REQUIRE(copies->attached());
    REQUIRE(copies->send_command({net::box::CommandKind::Line, "/echo sent from the display"}));
    REQUIRE(until([&] { return times("sent from the display") == 1; }));

    // Detached, a line meanwhile; attached again, the ring brings it and the lines before it again, once each: the
    // display's chat was emptied when it stopped showing the box (ClientApp::hide_box), so they are not skipped.
    copies->attach(std::nullopt);
    CHECK_FALSE(copies->send_command({net::box::CommandKind::Line, "/echo detached"}));
    for (int i = 0; i < 10; ++i) pass();
    REQUIRE(type("/echo while away"));
    for (int i = 0; i < 10; ++i) pass();
    CHECK(times("while away") == 0);
    copies->attach(epoch);
    REQUIRE(until([&] { return times("while away") == 1; }));
    for (int i = 0; i < 10; ++i) pass();
    CHECK(times("before the attach") == 2);
    CHECK(times("while attached") == 2);
    CHECK(times("while away") == 1);
    CHECK(at("while attached") < at("while away"));

    // The copy's own chat (made from the packets it decodes, forwarded to it attached) is never the display's: a
    // line the server sends makes as many lines on the display as in the box, not twice as many.
    for (int i = 0; i < 10; ++i) pass();
    const std::size_t shown = got.size();
    const std::size_t made = rig.box.streamer()->chat_ring().size();
    net::SimpleMessage gain;
    gain.string_id = 138;
    gain.color = 15;
    rig.server.zone.send_reliable(net::encode(gain));
    REQUIRE(until([&] { return got.size() > shown; }));
    for (int i = 0; i < 10; ++i) pass();
    CHECK(rig.box.streamer()->chat_ring().size() > made);
    CHECK(got.size() - shown == rig.box.streamer()->chat_ring().size() - made);

    // A management command (4b) goes to any box added, attached or not; a line is send_command's alone, and a box not
    // added is sent nothing.
    CHECK_FALSE(copies->send_management(epoch, {net::box::CommandKind::Line, "/echo x"}));
    CHECK_FALSE(copies->send_management(net::box::new_epoch(), {net::box::CommandKind::Quit, {}}));
    CHECK_FALSE(copies->send_command({net::box::CommandKind::Quit, {}}));
    copies->attach(std::nullopt);
    REQUIRE(copies->send_management(epoch, {net::box::CommandKind::Quit, {}}));
    REQUIRE(pump([&] { pass(); }, [&] { return rig.box.done(); }, 10s));
    CHECK(rig.box.exit_code() == 0);
}

TEST_CASE("box: /foreground in a box asks the display to attach; ${EverQuest.Foreground} is whether it is") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    test::IpcDataDir ipc_data;
    test::ScratchDir scratch("hailstone_box_foreground");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), nullptr, &data); // (with its automation, which has the command)
    std::string error;
    auto copies = app::BoxCopies::open(rig.game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    auto pass = [&] {
        link->update();
        rig.step();
        link->wait(1);
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    rig.box.start();
    REQUIRE(rig.box.automation());
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld; }));
    const auto foreground = [&] {
        const auto& ctx = rig.box.automation()->context();
        return ctx.foreground && ctx.foreground();
    };
    const auto type = [&](std::string line) { return rig.box.automation()->hooks().command(line); };

    // No display running: it says so (in the log) and sends nothing.
    REQUIRE(type("/foreground"));
    CHECK_FALSE(foreground());

    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});
    REQUIRE(until([&] { return copies->own_states().contains(epoch); })); // (each end hears the other)

    // A request from a box the display has not added (another run's epoch) is dropped: the display subscribes only to
    // the boxes it added, and drops a message from any other (Box link: "hears only the boxes it added").
    const net::box::Epoch stranger = net::box::new_epoch();
    auto other = net::box::LinkSocket::open(net::box::box_topic(stranger), nullptr, error);
    REQUIRE_MESSAGE(other, error);
    other->connect(copies->port());
    net::box::Header h;
    h.epoch = stranger;
    for (int i = 0; i < 20; ++i) {
        other->publish(std::string(net::box::kStreamTopic), net::box::encode_attach_request(h));
        pass();
    }
    CHECK_FALSE(copies->take_attach_request());

    // From the box: kept (the latest) until the display takes it, once.
    REQUIRE(type("/foreground"));
    std::optional<net::box::Epoch> asked;
    REQUIRE(until([&] { // (until asks its condition again at the end: what was taken is kept)
        if (!asked) asked = copies->take_attach_request();
        return asked.has_value();
    }));
    CHECK(*asked == epoch);
    CHECK_FALSE(copies->take_attach_request());
    CHECK_FALSE(foreground()); // (asking changes nothing in the box: the display's attach does)

    // Attached (the display's watch, as its attach will set it, 3d): the TLO says so; detached, not.
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    CHECK(foreground());
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::None));
    CHECK_FALSE(foreground());
}

TEST_CASE("box: the display's copy follows the box through a zone change") {
    BoxRig rig("Gennro", MockConfig::standard());
    CopyRig display(rig.game, "Gennro");
    rig.box.set_stream_sink([&](std::vector<std::byte> b) { display.receive(b); });
    auto pass = [&] {
        rig.step();
        for (auto& m : std::exchange(display.to_box, {})) rig.box.stream_request(m);
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    auto same = [&] { return display.receiver.valid() && display.differences(*rig.box.connection()).empty(); };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.body().ready(); }));
    {
        const bool ok = until(same);
        INFO(display.report(*rig.box.connection()));
        REQUIRE(ok);
    }
    const std::string first = rig.box.connection()->world().zone_long_name;
    // (the display came before the box's first zone-in, which its copy followed as a zone change too)
    const int changes = display.zone_changes;

    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(until([&] { return rig.box.body().ready() && rig.box.connection()->world().zone_long_name != first; }));
    {
        const bool ok = until(same);
        INFO(display.report(*rig.box.connection()));
        REQUIRE(ok);
    }
    CHECK(display.zone_changes == changes + 1);
    CHECK(display.builds == 1); // followed live, not built again
    // The copy answered the zone-in as a client would, and none of it went anywhere.
    CHECK(display.zone_feed->dropped > 0);
    CHECK(display.copy->own_files().empty());
}

TEST_CASE("box: a copy built after a zone change equals the box's world") {
    BoxRig rig("Gennro", MockConfig::standard());
    CopyRig display(rig.game, "Gennro", false);
    rig.box.set_stream_sink([&](std::vector<std::byte> b) { display.receive(b); });
    auto pass = [&] {
        rig.step();
        for (auto& m : std::exchange(display.to_box, {})) rig.box.stream_request(m);
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.body().ready(); }));
    const std::string first = rig.box.connection()->world().zone_long_name;
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(until([&] { return rig.box.body().ready() && rig.box.connection()->world().zone_long_name != first; }));

    // The display asks for a copy now: it is built from the second zone's catch-up alone.
    display.want();
    const bool ok = until([&] { return display.receiver.valid() && display.differences(*rig.box.connection()).empty(); });
    INFO(display.report(*rig.box.connection()));
    REQUIRE(ok);
    CHECK(display.builds == 1);
    CHECK(display.zone_changes == 0);
    CHECK(display.copy->world().zone_long_name != first);
}

TEST_CASE("box: a catch-up gives a fresh copy the box's timers and its target's and pet's buffs") {
    EmptyGameDir dir;
    GameDir game(dir.path());
    net::GameConnection box(game, quick_options());
    net::GameConnection copy(game, quick_options());
    const net::PlayerProfile profile;
    box.set_profile_for_test(profile);
    copy.set_profile_for_test(profile); // (a catch-up's log brings the profile ahead of these)
    const auto unix_now = static_cast<std::uint32_t>(std::time(nullptr));
    box.receive_zone_packet_for_test(net::encode(net::DisciplineTimer{3, 600}));
    box.receive_zone_packet_for_test(net::encode(net::LinkedReuse{5, unix_now + 300, unix_now}));
    box.receive_zone_packet_for_test(net::encode(net::ItemRecastDelay{120, 7, true}));
    box.receive_zone_packet_for_test(net::encode_tribute_timer(90'000));
    net::BuffIcons target;
    target.entity_id = 900;
    target.all_buffs = 1;
    target.entries.push_back({0, 13, 20, 0, "Bob"});
    box.receive_zone_packet_for_test(net::encode(target, true));
    net::BuffIcons pet = target;
    pet.entity_id = 901;
    pet.entries[0].slot = 1;
    net::AppPacket pet_packet = net::encode(pet, true);
    pet_packet.opcode = net::to_wire(net::Op::PetBuffWindow);
    box.receive_zone_packet_for_test(pet_packet);
    REQUIRE(box.spell_state().target_buffs.size() == 1);
    REQUIRE(box.pet_buffs().size() == 1);

    for (const auto& p : app::live_catchup_packets(box, unix_now, net::GameConnection::now_ms()))
        copy.receive_zone_packet_for_test(p.packet);
    auto near = [](std::uint32_t a, std::uint32_t b) { return a + 1 >= b && b + 1 >= a; }; // (a second may turn)
    CHECK(near(copy.spell_state().discipline_ready[3], box.spell_state().discipline_ready[3]));
    CHECK(near(copy.spell_state().linked_ready[5], box.spell_state().linked_ready[5]));
    CHECK(box.item_recast_type_timer(7) > unix_now);
    CHECK(near(copy.item_recast_type_timer(7), box.item_recast_type_timer(7)));
    CHECK(copy.tribute().time_left(net::GameConnection::now_ms()) == box.tribute().time_left(net::GameConnection::now_ms()));
    CHECK(copy.spell_state().target_buffs_entity == 900);
    REQUIRE(copy.spell_state().target_buffs.size() == 1);
    CHECK(copy.spell_state().target_buffs[0].second.spell == 13);
    CHECK(copy.spell_state().target_buffs[0].second.caster_name == "Bob");
    CHECK(copy.pets().focused == 901);
    REQUIRE(copy.pet_buffs().size() == 1);
    CHECK(copy.pet_buffs()[0].first == 1);
}

TEST_CASE("box: coin the box moves itself reaches a copy kept live") {
    BoxRig rig("Gennro", MockConfig::standard());
    CopyRig display(rig.game, "Gennro");
    rig.box.set_stream_sink([&](std::vector<std::byte> b) { display.receive(b); });
    auto pass = [&] {
        rig.step();
        for (auto& m : std::exchange(display.to_box, {})) rig.box.stream_request(m);
    };
    auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    auto same = [&] { return display.receiver.valid() && display.differences(*rig.box.connection()).empty(); };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.body().ready(); }));
    rig.server.zone.send_reliable(net::encode_money_update({10, 0, 0, 0}));
    REQUIRE(until([&] { return rig.box.connection()->coins().platinum == 10; }));
    {
        const bool ok = until(same);
        INFO(display.report(*rig.box.connection()));
        REQUIRE(ok);
    }
    // The cursor's five platinum into the inventory: the box's own move, which no server packet tells the copy.
    // (The mock's profile holds coin on the cursor, 5 platinum .. 8 copper, so a move onto the cursor is refused,
    // as MoveMoney refuses it while the cursor holds money.)
    const auto platinum = static_cast<std::size_t>(net::kCoinPlatinum);
    REQUIRE(rig.box.connection()->cursor_coins()[platinum] == 5);
    REQUIRE(rig.box.connection()->move_coin(net::kCoinCursor, net::kCoinInventory, net::kCoinPlatinum,
                                            net::kCoinPlatinum, 5));
    const bool ok = until([&] { return display.copy && display.copy->coins().platinum == 15; });
    INFO(display.report(*rig.box.connection()));
    REQUIRE(ok);
    CHECK(display.copy->cursor_coins()[platinum] == 0);
    CHECK(display.copy->cursor_coins()[static_cast<std::size_t>(net::kCoinGold)] == 6);
    CHECK(display.differences(*rig.box.connection()).empty());
    CHECK(display.builds == 1); // followed live, not rebuilt
}

TEST_CASE("box: own state applies only to a copy") {
    BoxRig rig("Gennro", MockConfig::standard());
    net::GameConnection conn(rig.game, quick_options());
    net::box::OwnState own;
    own.character = "Gennro";
    own.target = 7;
    own.hp = 50;
    conn.apply_own_state(own);
    conn.observe_zone_change();
    CHECK(conn.world().target_id == 0);
    CHECK(conn.player_status().hp == 0);
    CHECK(conn.state() == net::ConnectionState::Idle);

    auto feed = std::make_shared<net::MirrorSession::Feed>();
    conn.start_observe(std::make_unique<net::MirrorSession>(feed), std::make_unique<net::MirrorSession>(feed),
                       "Gennro");
    CHECK(conn.observing());
    CHECK(conn.state() == net::ConnectionState::ZoneEntering);
    own.max_hp = 100;
    own.hp_items = 10; // (the box's worn items, from its character sheet)
    own.max_hp_items = 20;
    conn.apply_own_state(own);
    CHECK(conn.world().target_id == 7);
    CHECK(conn.player_status().hp == 50);
    CHECK(conn.own_hp().cur == 60);
    CHECK(conn.own_hp().max == 120);
    CHECK(conn.own_files().empty());
}

TEST_CASE("box: a box's copy opens no item display of its own: the box's item windows show it") {
    // An item link clicked on the display goes to the box, which asks the server; the answer reaches the box and,
    // forwarded, the copy. The box shows it in its item windows (drawn on the display): the copy showing it too
    // opened a second window, and a catch-up replaying it would open one again.
    BoxRig rig("Gennro");
    net::Item item;
    item.id = 1001;
    item.name = "Rusty Short Sword";
    const net::AppPacket answer = net::encode_item_packet(true, {net::kItemPacketViewLink, item});
    net::GameConnection plain(rig.game, quick_options());
    plain.receive_zone_packet_for_test(answer);
    const auto shown = plain.take_item_display();
    REQUIRE(shown);
    CHECK(shown->id == 1001);

    net::GameConnection copy(rig.game, quick_options());
    auto feed = std::make_shared<net::MirrorSession::Feed>();
    copy.start_observe(std::make_unique<net::MirrorSession>(feed), std::make_unique<net::MirrorSession>(feed),
                       "Gennro");
    REQUIRE(copy.observing());
    copy.receive_zone_packet_for_test(answer);
    CHECK_FALSE(copy.take_item_display());
}

TEST_CASE("box: a mirror session gives what was queued, in order, and sends nowhere") {
    auto feed = std::make_shared<net::MirrorSession::Feed>();
    net::MirrorSession s(feed);
    CHECK(s.state() == net::SessionState::Connected);
    CHECK_FALSE(s.receive());
    feed->in.push_back(net::AppPacket(1));
    feed->in.push_back(net::AppPacket(2));
    net::Session& as_session = s; // (as the connection holds it)
    as_session.send(net::AppPacket(3));
    as_session.send(net::AppPacket(4), false);
    CHECK(feed->dropped == 2);
    auto a = s.receive();
    auto b = s.receive();
    REQUIRE(a);
    REQUIRE(b);
    CHECK(a->opcode == 1);
    CHECK(b->opcode == 2);
    CHECK_FALSE(s.receive());
    s.disconnect();
    CHECK(s.state() == net::SessionState::Connected);
}

TEST_CASE("box: a refused login ends the box") {
    MockConfig config = MockConfig::standard();
    config.password = "other";
    BoxRig rig("Gennro", config);
    rig.box.start();
    REQUIRE(pump([&] { rig.step(); }, [&] { return rig.box.done(); }));
    CHECK(rig.box.exit_code() == 1);
    CHECK_FALSE(rig.box.status().note.empty());
}

namespace {

// Step 2f's synthetic busy zone (docs/research/headless-boxes.md): the shape of its traffic, set here, not a claim
// about any real zone. Every tick is the stream's 100 ms; each brings the moving spawns' positions, some spawns'
// health and a few stand-state changes.
struct BusyZone {
    int spawns = 300;
    int moving = 100;            // a position update each tick
    int health_per_tick = 30;    // OP_MobHealth, round the spawns
    int appearance_per_tick = 5; // OP_SpawnAppearance, a stand state
    int ticks = 50;
};
constexpr std::uint32_t kBusyFirstSpawn = 1000;

net::AppPacket mob_health(std::uint32_t spawn, std::uint8_t percent) {
    ByteWriter w; // OP_MobHealth: u16 spawn id, u8 percent
    w.le(static_cast<std::uint16_t>(spawn));
    w.le(percent);
    return net::AppPacket(net::to_wire(net::Op::MobHealth), w.take());
}

// The health of the first spawn a tick ends with: the bench waits for it.
std::uint8_t busy_marker(int tick) { return static_cast<std::uint8_t>(1 + tick % 99); }

std::vector<net::AppPacket> busy_tick(const BusyZone& z, int tick) {
    std::vector<net::AppPacket> out;
    for (int i = 0; i < z.moving; ++i) {
        net::SpawnPositionUpdate u;
        u.spawn_id = static_cast<std::uint16_t>(kBusyFirstSpawn + static_cast<std::uint32_t>(i));
        u.motion.x = 2.0f * static_cast<float>(i);
        u.motion.y = 0.5f * static_cast<float>(tick);
        u.motion.delta_y = 0.5f;
        u.motion.heading = 128.0f;
        out.push_back(net::encode(u));
    }
    for (int k = 0; k < z.health_per_tick; ++k) {
        const int i = (tick * z.health_per_tick + k) % z.spawns;
        out.push_back(mob_health(kBusyFirstSpawn + static_cast<std::uint32_t>(i),
                                 static_cast<std::uint8_t>(1 + (tick + k) % 99)));
    }
    for (int k = 0; k < z.appearance_per_tick; ++k) {
        net::SpawnAppearance a;
        a.spawn_id = static_cast<std::uint16_t>(kBusyFirstSpawn + static_cast<std::uint32_t>((tick * 7 + k) % z.spawns));
        a.type = net::kAppearanceAnimation; // sitting and standing
        a.parameter = (tick + k) % 2 ? net::kStandSitting : net::kStandStanding;
        out.push_back(net::encode(a));
    }
    out.push_back(mob_health(kBusyFirstSpawn, busy_marker(tick)));
    return out;
}

// What one stretch of the bench cost: the box's passes (its own update, not the mock server's) and the copy's.
struct BenchCost {
    std::size_t box_calls = 0, box_bytes = 0, copy_calls = 0, copy_bytes = 0;
    std::size_t sent = 0, messages = 0, message_bytes = 0, forwarded = 0;
    double box_ms = 0.0, copy_ms = 0.0;
};

void print_cost(bool print, const char* phase, const BenchCost& c) {
    if (!print) return;
    const auto per = [](std::size_t n, std::size_t d) { return d ? static_cast<double>(n) / static_cast<double>(d) : 0.0; };
    std::printf("BOX_BENCH,phase=%s,server_packets=%zu,messages=%zu,message_bytes=%zu,forwarded=%zu,"
                "box_ms=%.3f,box_allocs_per_server_packet=%.2f,box_bytes_per_server_packet=%.1f,"
                "copy_ms=%.3f,copy_allocs_per_forwarded=%.2f,copy_bytes_per_forwarded=%.1f\n",
                phase, c.sent, c.messages, c.message_bytes, c.forwarded, c.box_ms, per(c.box_calls, c.sent),
                per(c.box_bytes, c.sent), c.copy_ms, per(c.copy_calls, c.forwarded), per(c.copy_bytes, c.forwarded));
}

// A box in the busy zone and the display's copy of it, on this thread (the link left out: its cost is ZeroMQ's).
// `print`: the full measurement, each tick a real 100 ms (the stream's position and own-state intervals are real
// time: run faster, the positions would be coalesced far more than in play) and the game files of EQ_GAME_DIR when
// it is set (a connection loads its string tables, spells and race data when it is made); otherwise as fast as it
// goes, over an empty folder.
void run_busy_zone(const BusyZone& z, bool print) {
    using Clock = std::chrono::steady_clock;
    const auto ms_since = [](Clock::time_point t0) {
        return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    };
    const GameDir* files = print ? game_dir() : nullptr;
    BoxRig rig("Gennro", MockConfig::standard(), files);
    const GameDir& game = files ? *files : rig.game;
    if (print) {
        // A connection's own cost before any zone: its game files.
        fuzz::start_allocation_count();
        const auto rss_before = platform::resident_memory();
        const auto t0 = Clock::now();
        auto probe = std::make_unique<net::GameConnection>(game, quick_options());
        const double made_ms = ms_since(t0);
        const auto rss_after = platform::resident_memory();
        const auto c = fuzz::stop_allocation_count();
        probe.reset();
        std::printf("BOX_BENCH,game_files=%s,connection_made_ms=%.3f,connection_bytes_requested=%zu,"
                    "connection_rss_delta_bytes=%lld\n",
                    files ? "EQ_GAME_DIR" : "none", made_ms, c.bytes,
                    rss_before && rss_after ? static_cast<long long>(*rss_after) - static_cast<long long>(*rss_before)
                                            : -1LL);
    }
    std::vector<std::vector<std::byte>> queued;
    rig.box.set_stream_sink([&](std::vector<std::byte> b) { queued.push_back(std::move(b)); });
    app::BoxCopy copy(game, quick_options(), "Gennro");
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    for (int i = 0; i < z.spawns; ++i)
        rig.server.zone.send_reliable(net::encode(make_spawn("Orc_pawn" + std::to_string(i),
                                                             kBusyFirstSpawn + static_cast<std::uint32_t>(i), 1, 54,
                                                             2.0f * static_cast<float>(i), 0.0f, 0.0f)));
    REQUIRE(rig.until([&] {
        return rig.box.connection()->world().spawns.count(kBusyFirstSpawn + static_cast<std::uint32_t>(z.spawns) - 1) > 0;
    }));

    BenchCost cost;
    // The box's own pass, counted apart from the mock server's.
    const auto box_pass = [&] {
        fuzz::start_allocation_count();
        const auto t0 = Clock::now();
        rig.box.update();
        cost.box_ms += ms_since(t0);
        const auto c = fuzz::stop_allocation_count();
        cost.box_calls += c.calls;
        cost.box_bytes += c.bytes;
        rig.server.poll();
    };
    // The display's: the copy takes what the box sent (none before a watch: the own state alone is not counted).
    bool copying = false;
    const auto display = [&] {
        for (auto& m : std::exchange(queued, {})) {
            if (!copying) continue;
            ++cost.messages;
            cost.message_bytes += m.size();
            if (const auto parsed = net::box::parse_box_message(m)) cost.forwarded += parsed->packets.size();
            fuzz::start_allocation_count();
            const auto t0 = Clock::now();
            auto r = copy.receive(m, app::BoxCopy::Clock::now());
            cost.copy_ms += ms_since(t0);
            const auto c = fuzz::stop_allocation_count();
            cost.copy_calls += c.calls;
            cost.copy_bytes += c.bytes;
            if (r) rig.box.stream_request(*r);
        }
    };
    const auto pass = [&] {
        box_pass();
        display();
    };
    const auto run_ticks = [&](int first) {
        for (int t = first; t < first + z.ticks; ++t) {
            const auto tick_start = Clock::now();
            for (const auto& p : busy_tick(z, t)) {
                rig.server.zone.send_reliable(p);
                ++cost.sent;
            }
            REQUIRE(pump([&] { pass(); }, [&] {
                const auto& spawns = rig.box.connection()->world().spawns;
                const auto it = spawns.find(kBusyFirstSpawn);
                return rig.box.done() || (it != spawns.end() && it->second.hp_percent == busy_marker(t));
            }, 10s));
            // The rest of the tick waited out, not stepped through: a box's passes between packets are its loop's.
            if (print) std::this_thread::sleep_until(tick_start + std::chrono::milliseconds(100));
        }
    };
    const auto log_bytes = [&] {
        std::size_t n = 0;
        for (const auto& p : rig.box.catchup_log().packets()) n += net::box::kPacketOverhead + p.packet.data.size();
        return n;
    };
    const auto same = [&] {
        return copy.valid() && copy.connection() && copy_differences(*rig.box.connection(), *copy.connection()).empty();
    };

    // 1. No watch: the box alone, its catch-up log kept.
    cost = {};
    run_ticks(0);
    print_cost(print, "box_alone", cost);
    if (print)
        std::printf("BOX_BENCH,log_entries=%zu,log_bytes=%zu,spawns=%zu\n", rig.box.catchup_log().size(), log_bytes(),
                    rig.box.connection()->world().spawns.size());

    // 2. A watch for a copy: the catch-up built at the box and applied at the display, and the memory it took.
    cost = {};
    copying = true;
    const auto commit_before = platform::private_commit_memory();
    const auto rss_before = platform::resident_memory();
    const auto t0 = Clock::now();
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Copy));
    REQUIRE(pump([&] { pass(); }, [&] { return copy.valid() || rig.box.done(); }, 10s));
    const double build_ms = ms_since(t0);
    const auto commit_after = platform::private_commit_memory();
    const auto rss_after = platform::resident_memory();
    print_cost(print, "catchup", cost);
    const auto delta = [](const std::optional<std::uint64_t>& a, const std::optional<std::uint64_t>& b) {
        return a && b ? static_cast<long long>(*b) - static_cast<long long>(*a) : -1LL; // (-1: not read here)
    };
    if (print)
        std::printf("BOX_BENCH,copy_build_wall_ms=%.3f,copy_commit_delta_bytes=%lld,copy_rss_delta_bytes=%lld,"
                    "copy_bytes_requested=%zu\n",
                    build_ms, delta(commit_before, commit_after), delta(rss_before, rss_after), cost.copy_bytes);
    const auto report = [&] {
        if (!copy.connection()) return std::string("no copy");
        std::string out;
        for (const auto& d : copy_differences(*rig.box.connection(), *copy.connection())) out += d + "; ";
        // The player's own points on each side, which its spawn's percent comes from (GameConnection::own_hp).
        const auto points = [](const net::GameConnection& c) {
            return std::to_string(c.player_status().hp) + "/" + std::to_string(c.player_status().max_hp) + " items " +
                   std::to_string(c.own_hp_items().cur) + "/" + std::to_string(c.own_hp_items().max) + " dead " +
                   std::to_string(c.player_status().dead);
        };
        out += "box " + points(*rig.box.connection()) + ", copy " + points(*copy.connection());
        return out;
    };
    {
        const bool ok = rig.until([&] {
            display();
            return same();
        });
        INFO(report());
        REQUIRE(ok);
    }

    // 3. The kept copy followed live: the filtered stream, positions coalesced.
    cost = {};
    run_ticks(z.ticks);
    print_cost(print, "copy_live", cost);

    // 4. Attached: everything forwarded as it comes.
    rig.box.stream_request(net::box::encode_watch({}, net::box::Watch::Attached));
    cost = {};
    run_ticks(2 * z.ticks);
    print_cost(print, "attached_live", cost);

    const bool ok = rig.until([&] {
        display();
        return same();
    });
    INFO(report());
    REQUIRE(ok);
    CHECK(copy.builds() == 1); // followed, never rebuilt
}

} // namespace

TEST_CASE("box: a synthetic busy zone through the box's log and into a copy (small)") {
    BusyZone z;
    z.spawns = 20;
    z.moving = 10;
    z.health_per_tick = 5;
    z.appearance_per_tick = 2;
    z.ticks = 3;
    run_busy_zone(z, false);
}

TEST_CASE("box: step 2f's measurements of a synthetic busy zone (HAILSTONE_BOX_BENCH)") {
    if (!std::getenv("HAILSTONE_BOX_BENCH")) return;
    run_busy_zone(BusyZone{}, true);
}

namespace {

// Step 3e's measurements (docs/research/headless-boxes.md): the busy zone of 2f, through the link to the display's
// BoxCopies, attached. How long Show takes to hand the copy to the frame (none kept yet, and kept), and what applying
// the stream costs the frame: BoxCopies::update timed once a frame. `print`: frames 60 a second and each tick a real
// 100 ms, with EQ_GAME_DIR's game files when set; otherwise a frame each pass, as fast as it goes.
void run_attached_busy_zone(const BusyZone& z, bool print) {
    test::IpcDataDir ipc_data;
    using Clock = std::chrono::steady_clock;
    const auto ms_since = [](Clock::time_point t0) {
        return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    };
    const GameDir* files = print ? game_dir() : nullptr;
    BoxRig rig("Gennro", MockConfig::standard(), files);
    const GameDir& game = files ? *files : rig.game;
    std::string error;
    auto copies = app::BoxCopies::open(game, quick_options(), error);
    REQUIRE_MESSAGE(copies, error);
    auto link = app::BoxStreamLink::open(rig.box, error);
    REQUIRE_MESSAGE(link, error);
    const net::box::Epoch epoch = link->epoch();
    link->set_display(copies->port());
    copies->set_boxes({{epoch, link->port(), "Gennro"}});

    app::BoxFrameCost cost;
    const auto frame_interval = std::chrono::microseconds(print ? 16667 : 0);
    Clock::time_point next_frame{};
    // The window's frame: BoxCopies::update, timed (as ClientApp::update_box_shown times it) while attached.
    const auto frame = [&] {
        const auto now = Clock::now();
        if (now < next_frame) return;
        next_frame = now + frame_interval;
        const auto t0 = Clock::now();
        const auto u = copies->update(t0);
        if (copies->attached_box()) cost.add(ms_since(t0), u.messages);
    };
    const auto pass = [&] {
        link->update();
        rig.step();
        link->wait(1);
        frame();
    };
    const auto until = [&](const std::function<bool()>& done) {
        return pump([&] { pass(); }, [&] { return done() || rig.box.done(); }, 10s) && done();
    };
    const auto frame_same = [&] {
        const app::BoxCopy* c = copies->attached();
        return c && c->valid() && c->connection() &&
               copy_differences(*rig.box.connection(), *c->connection()).empty();
    };
    rig.box.start();
    REQUIRE(until([&] { return rig.box.status().state == BoxWindowState::InWorld && rig.box.body().ready(); }));
    REQUIRE(until([&] { return copies->own_states().contains(epoch); }));
    for (int i = 0; i < z.spawns; ++i)
        rig.server.zone.send_reliable(net::encode(make_spawn("Orc_pawn" + std::to_string(i),
                                                             kBusyFirstSpawn + static_cast<std::uint32_t>(i), 1, 54,
                                                             2.0f * static_cast<float>(i), 0.0f, 0.0f)));
    REQUIRE(until([&] {
        return rig.box.connection()->world().spawns.count(kBusyFirstSpawn + static_cast<std::uint32_t>(z.spawns) - 1) > 0;
    }));

    // 1. Show with no copy kept: the watch, the catch-up built on the worker, the hand-over to the frame.
    auto t0 = Clock::now();
    copies->attach(epoch);
    REQUIRE(until([&] { return copies->attached() != nullptr; }));
    const double cold_ms = ms_since(t0);
    REQUIRE(until(frame_same));

    // 2. Attached in the busy zone: the stream applied on the frame.
    cost = {};
    for (int t = 0; t < z.ticks; ++t) {
        const auto tick_start = Clock::now();
        for (const auto& p : busy_tick(z, t)) rig.server.zone.send_reliable(p);
        REQUIRE(until([&] {
            const app::BoxCopy* c = copies->attached();
            if (!c || !c->connection()) return false;
            const auto& spawns = c->connection()->world().spawns;
            const auto it = spawns.find(kBusyFirstSpawn);
            return it != spawns.end() && it->second.hp_percent == busy_marker(t);
        }));
        if (print)
            while (Clock::now() < tick_start + std::chrono::milliseconds(100)) pass(); // (the frames go on)
    }
    REQUIRE(until(frame_same));
    CHECK(cost.messages > 0);
    CHECK(cost.frames > 0);
    CHECK(cost.max_ms >= cost.busy_average_ms());
    if (print)
        std::printf("BOX_BENCH,phase=attached_frames,frames=%zu,idle_frames=%zu,messages=%zu,"
                    "busy_frame_avg_ms=%.4f,frame_max_ms=%.4f,total_ms=%.3f\n",
                    cost.frames, cost.idle, cost.messages, cost.busy_average_ms(), cost.max_ms, cost.total_ms);

    // 3. Hidden, then shown again: the kept copy handed back to the frame, not built again.
    copies->attach(std::nullopt);
    REQUIRE(until([&] {
        const auto st = copies->copy_state();
        return st && st->valid && !st->lent;
    }));
    t0 = Clock::now();
    copies->attach(epoch);
    REQUIRE(until([&] { return copies->attached() != nullptr; }));
    const double kept_ms = ms_since(t0);
    REQUIRE(until(frame_same));
    CHECK(copies->attached()->builds() == 1);
    if (print)
        std::printf("BOX_BENCH,game_files=%s,attach_to_handover_cold_ms=%.3f,attach_to_handover_kept_ms=%.3f\n",
                    files ? "EQ_GAME_DIR" : "none", cold_ms, kept_ms);
}

} // namespace

TEST_CASE("box: the frame cost of a shown box's stream: busy frames averaged, idle ones counted apart") {
    app::BoxFrameCost c;
    CHECK(c.busy_average_ms() == 0.0);
    c.add(0.5, 3);
    c.add(0.01, 0);
    c.add(1.5, 1);
    CHECK(c.frames == 2);
    CHECK(c.idle == 1);
    CHECK(c.messages == 4);
    CHECK(c.max_ms == 1.5);
    CHECK(c.busy_average_ms() == doctest::Approx(1.0));
    CHECK(c.total_ms == doctest::Approx(2.01));
}

TEST_CASE("box: a synthetic busy zone attached, the stream applied on the frame (small)") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    BusyZone z;
    z.spawns = 20;
    z.moving = 10;
    z.health_per_tick = 5;
    z.appearance_per_tick = 2;
    z.ticks = 3;
    run_attached_busy_zone(z, false);
}

TEST_CASE("box: step 3e's measurements of a synthetic busy zone attached (HAILSTONE_BOX_BENCH)") {
    if (!std::getenv("HAILSTONE_BOX_BENCH") || !platform::ZmqPubSub::available()) return;
    run_attached_busy_zone(BusyZone{}, true);
}

TEST_CASE("box: with the game's files a box's mover sends its walk or run, so others see it animate") {
    // Its SpeedRun goes out as the update's animation field (PackPlayerPositionUpdate); a box sent 0 while /afollow
    // moved it, and other clients drew it sliding from one update to the next.
    const GameDir* files = test::game_dir();
    if (!files) return; // EQ_GAME_DIR unset
    test::ScratchDir scratch("hailstone_box_mover_animation");
    const std::filesystem::path data = scratch.path();
    std::filesystem::create_directories(data / "data");
    std::filesystem::create_directories(data / "install");
    BoxRig rig("Gennro", MockConfig::standard(), files, &data);
    rig.box.start();
    REQUIRE(rig.until([&] { return rig.box.body().ready(); }, 60s));
    (void)rig.until([] { return false; }, 1s); // (standing on the floor)
    auto& conn = *rig.box.connection();
    const glm::vec3 me = game::world_to_server(conn.player_position());
    conn.send_command(std::format("/moveto loc {:.0f} {:.0f}", me.y, me.x + 60.0f));
    // Moving: each update says so, as a window's.
    REQUIRE(rig.until([&] {
        for (const auto& u : rig.server.client_updates)
            if (u.motion.delta_x != 0.0f && u.motion.animation > 0) return true;
        return false;
    }, 5s));
    for (const auto& u : rig.server.client_updates)
        if (std::abs(u.motion.delta_x) > 1.0f) CHECK(u.motion.animation > 0);
    // Arrived: the stop goes out as one.
    CHECK(rig.until([&] {
        return !rig.box.own_state().box_moves && !rig.server.client_updates.empty() &&
               rig.server.client_updates.back().motion.animation == 0;
    }, 10s));
}
