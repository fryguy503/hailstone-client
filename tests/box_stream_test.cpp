// The box-to-display stream (net/box_stream.h, app/box_streamer.h): the messages round trip and refuse what is
// short, long or mangled; the box's batches follow the forwarding table, coalesce positions while unattached, and
// number every message in one sequence.
#include <doctest/doctest.h>

#include <cfloat>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "app/box_streamer.h"
#include "net/actor_bus.h"
#include "net/box_stream.h"
#include "net/opcodes.h"
#include "net/zone_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace std::chrono_literals;

namespace {

box::Header header(std::uint64_t sequence = 7) {
    box::Header h;
    h.epoch = *box::epoch_from_uuid(actors::new_uuid());
    h.sequence = sequence;
    h.zone_generation = 3;
    return h;
}

box::OwnState own() {
    box::OwnState o;
    o.character = "Gennro";
    o.x = 1.5f;
    o.y = -2.0f;
    o.z = 3.25f;
    o.heading = 128.0f;
    o.velocity_x = 0.5f;
    o.moving = true;
    o.target = 102;
    o.stand_state = 110;
    o.dead = false;
    o.auto_attack = true;
    o.running = false;
    o.hp = 5'000'000'000;
    o.max_hp = 6'000'000'000;
    o.hp_items = 120;
    o.max_hp_items = 150;
    o.mana = 10;
    o.max_mana = 20;
    o.endurance = 30;
    o.max_endurance = 40;
    o.box_moves = true;
    o.body_resets = 3;
    o.speed_run = 0.7f;
    o.speed_heading = -1.5f;
    o.feet_wet = 2;
    o.body_wet = 1;
    o.colliding_type = 6;
    return o;
}

AppPacket position(std::uint16_t spawn, float x) {
    SpawnPositionUpdate u;
    u.spawn_id = spawn;
    u.motion.x = x;
    return encode(u);
}

AppPacket op(Op o, std::vector<std::byte> body = {std::byte{1}, std::byte{2}}) { return AppPacket(to_wire(o), body); }

struct Sink {
    std::vector<box::Message> got;
    std::function<void(std::vector<std::byte>)> fn() {
        return [this](std::vector<std::byte> b) {
            auto m = box::parse_box_message(b);
            REQUIRE(m);
            got.push_back(std::move(*m));
        };
    }
    std::vector<std::uint16_t> opcodes() const {
        std::vector<std::uint16_t> out;
        for (const auto& m : got)
            for (const auto& p : m.packets) out.push_back(p.packet.opcode);
        return out;
    }
};

// A streamer the display watches for a kept copy, unless `watch` says otherwise.
app::BoxStreamer streamer(Sink& sink, box::Watch watch = box::Watch::Copy) {
    app::BoxStreamer::Options o;
    o.epoch = *box::epoch_from_uuid(actors::new_uuid());
    o.send = sink.fn();
    app::BoxStreamer s(std::move(o));
    s.set_watch(watch);
    return s;
}

} // namespace

TEST_CASE("Box stream: an epoch is a uuid's 16 bytes, dashed or not") {
    const auto e = box::epoch_from_uuid("00112233445566778899aabbccddeeff");
    REQUIRE(e);
    CHECK((*e)[0] == 0x00);
    CHECK((*e)[15] == 0xff);
    CHECK(box::epoch_from_uuid("00112233-4455-6677-8899-AABBCCDDEEFF") == e);
    CHECK_FALSE(box::epoch_from_uuid("0011223344556677889aabbccddeeff"));    // 31 digits
    CHECK_FALSE(box::epoch_from_uuid("00112233445566778899aabbccddeefg"));   // not hex
    CHECK_FALSE(box::epoch_from_uuid("00112233+4455-6677-8899-aabbccddeeff")); // a dash missing
    CHECK(box::epoch_from_uuid(actors::new_uuid()));
}

TEST_CASE("Box stream: a batch of packets and the own state round trip") {
    const box::Header h = header();
    std::vector<box::StreamPacket> packets{{box::Stream::World, op(Op::GuildsList)},
                                           {box::Stream::Zone, position(5, 1.0f)},
                                           {box::Stream::Zone, AppPacket(0x1234)}}; // an empty body
    const auto bytes = box::encode_packets(h, packets);
    CHECK(bytes.size() == box::packets_size(packets));
    const auto m = box::parse_box_message(bytes);
    REQUIRE(m);
    CHECK(m->header.kind == box::Kind::Packets);
    CHECK(m->header.epoch == h.epoch);
    CHECK(m->header.sequence == 7);
    CHECK(m->header.zone_generation == 3);
    REQUIRE(m->packets.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(m->packets[i].stream == packets[i].stream);
        CHECK(m->packets[i].packet.opcode == packets[i].packet.opcode);
        CHECK(m->packets[i].packet.data == packets[i].packet.data);
    }
    const auto o = box::parse_box_message(box::encode_own_state(h, own()));
    REQUIRE(o);
    CHECK(o->header.kind == box::Kind::OwnState);
    REQUIRE(o->own);
    CHECK(*o->own == own());

    // The cast and the spell timers go as what is left of each and come back on the receiver's clock (a millisecond
    // may pass between the two); a timer run out, or none, comes back 0.
    box::OwnState casting = own();
    const std::int64_t now = box::clock_ms();
    const auto now32 = static_cast<std::uint32_t>(now);
    casting.cast_spell = 200;
    casting.cast_slot = 0;
    casting.cast_target = 5;
    casting.cast_time = 1500;
    casting.cast_eta_ms = now + 1200;
    casting.gem_ready[0] = now32 + 10'000;
    casting.gem_ready[3] = now32 - 2'000; // (run out)
    casting.recovery_ready = now32 + 2'250;
    const auto c = box::parse_box_message(box::encode_own_state(h, casting));
    REQUIRE(c);
    REQUIRE(c->own);
    CHECK(c->own->cast_spell == 200);
    CHECK(c->own->cast_slot == 0);
    CHECK(c->own->cast_target == 5);
    CHECK(c->own->cast_time == 1500);
    CHECK(std::abs(c->own->cast_eta_ms - casting.cast_eta_ms) <= 5);
    CHECK(std::abs(static_cast<std::int32_t>(c->own->gem_ready[0] - casting.gem_ready[0])) <= 5);
    CHECK(c->own->gem_ready[3] == 0);
    CHECK(c->own->gem_ready[1] == 0);
    CHECK(std::abs(static_cast<std::int32_t>(c->own->recovery_ready - casting.recovery_ready)) <= 5);
    // A cast waiting for the server's answer past its bar's end keeps its bar (ended, not gone).
    casting.cast_eta_ms = now - 300;
    const auto late = box::parse_box_message(box::encode_own_state(h, casting));
    REQUIRE(late);
    CHECK(late->own->cast_eta_ms != 0);
    CHECK(late->own->cast_eta_ms <= box::clock_ms());
}

TEST_CASE("Box stream: the display's motion round trips with its events; a bad event kind is refused") {
    box::Motion m;
    m.drives = true;
    m.player_moved = true;
    m.x = 10.5f;
    m.y = -20.25f;
    m.z = 3.0f;
    m.heading = 128.0f;
    m.velocity_x = 0.5f;
    m.velocity_z = -1.0f;
    m.moving = true;
    m.speed_run = 0.7f;
    m.speed_heading = -2.0f;
    m.body_wet = 1;
    m.feet_wet = 2;
    m.head_wet = 5;
    m.fly_mode = 2;
    m.colliding_type = 6;
    m.standing_on = 77;
    m.touching_switch = 12;
    m.air_supply = 30;
    m.body_resets = 9; // (the box's take-backs the display had seen)
    m.events = {{box::MotionEventKind::Jump, 15},
                {box::MotionEventKind::EnvDamage, 120, 252},
                {box::MotionEventKind::PositionSample, 3, 0, 1.0f, 2.0f, 3.0f},
                {box::MotionEventKind::Attack, 13}};
    const auto bytes = box::encode_motion(header(), m);
    const auto p = box::parse_box_message(bytes);
    REQUIRE(p);
    CHECK(p->header.kind == box::Kind::Motion);
    CHECK(box::from_display(box::Kind::Motion));
    REQUIRE(p->motion);
    CHECK(*p->motion == m);
    // Given back: the flag alone.
    box::Motion back;
    back.drives = false;
    const auto b = box::parse_box_message(box::encode_motion(header(), back));
    REQUIRE(b);
    CHECK_FALSE(b->motion->drives);
    CHECK(b->motion->events.empty());
    // An event of no such kind, a cut message: refused.
    auto bad = bytes;
    bad[bad.size() - 4 * 5 - 1] = std::byte{99}; // (the last event's kind)
    CHECK_FALSE(box::parse_box_message(bad));
    for (std::size_t n = box::kHeaderSize; n < bytes.size(); n += 7)
        CHECK_FALSE(box::parse_box_message(std::span(bytes).first(n)));
}

TEST_CASE("Box stream: the remote windows' messages round trip; a texture rectangle off its texture is refused") {
    box::UiSetup u;
    u.pack_id = "modern";
    u.pack_dir = "/install/ui/modern";
    u.settings_file = "/data/ui/settings/modern.txt";
    u.data_root = "/data/ui-data";
    u.base_dirs = {"/install/ui/base"};
    u.base_ids = {"base"};
    u.game_art = true;
    u.font_size = 16.0f;
    u.scale = 1.25f;
    u.face = "/fonts/Arial.ttf";
    u.chat_faces = {{"Mono", "/fonts/mono.ttf", ""}};
    u.plate_bold = true;
    u.min_text_points = 9.0f;
    u.text_scale = 1.5f;
    u.width = 2560.0f;
    u.height = 1440.0f;
    auto p = box::parse_box_message(box::encode_ui_setup(header(), u));
    REQUIRE(p);
    CHECK(p->header.kind == box::Kind::UiSetup);
    CHECK(box::from_display(box::Kind::UiSetup));
    REQUIRE(p->ui_setup);
    CHECK(*p->ui_setup == u);

    p = box::parse_box_message(box::encode_ui_request(header(), {41}));
    REQUIRE(p);
    CHECK(box::from_display(box::Kind::UiFrameRequest));
    REQUIRE(p->ui_request);
    CHECK(p->ui_request->have == 41);

    box::UiFrame f;
    f.number = 42;
    f.base = 41;
    f.keyboard = true;
    f.cursor = box::UiCursor{box::UiCursorKind::HotButton, box::UiCursorIcon::Gem, 1234, "Pull"};
    f.windows = {{0x1234, "Inventory##modern", 10.0f, 20.0f, 300.0f, 400.0f, true},
                 {0x5678, "##Tooltip_00", 40.0f, 50.0f, 80.0f, 20.0f, false, true},
                 {0x9abc, "##gamemenu1", 60.0f, 70.0f, 90.0f, 120.0f, true, true}}; // (top: over the display's)
    f.draw = {std::byte{1}, std::byte{2}, std::byte{3}};
    p = box::parse_box_message(box::encode_ui_frame(header(), f));
    REQUIRE(p);
    CHECK_FALSE(box::from_display(box::Kind::UiFrame));
    REQUIRE(p->ui_frame);
    CHECK(*p->ui_frame == f);

    const std::vector<box::UiName> names = {{0x7e00000000000001ull, "f:dragitem1.dds"}, {0x7e00000000000002ull, "p:/a.png"}};
    p = box::parse_box_message(box::encode_ui_names(header(), names));
    REQUIRE(p);
    CHECK(p->ui_names == names);

    box::UiTexture t;
    t.id = 3;
    t.op = box::UiTextureOp::Update;
    t.format = box::UiTextureFormat::Rgba32;
    t.width = 64;
    t.height = 32;
    t.x = 60;
    t.y = 30;
    t.w = 4;
    t.h = 2;
    t.pixels.assign(4 * 2 * 4, std::byte{7});
    const auto bytes = box::encode_ui_texture(header(), t);
    p = box::parse_box_message(bytes);
    REQUIRE(p);
    REQUIRE(p->ui_texture);
    CHECK(*p->ui_texture == t);
    // Past its texture's edge, pixels not the rectangle's, pixels on a let-go: refused.
    auto off = t;
    off.x = 61;
    CHECK_FALSE(box::parse_box_message(box::encode_ui_texture(header(), off)));
    auto short_pixels = t;
    short_pixels.pixels.pop_back();
    CHECK_FALSE(box::parse_box_message(box::encode_ui_texture(header(), short_pixels)));
    auto gone = t;
    gone.op = box::UiTextureOp::Destroy;
    CHECK_FALSE(box::parse_box_message(box::encode_ui_texture(header(), gone)));
    gone.pixels.clear();
    CHECK(box::parse_box_message(box::encode_ui_texture(header(), gone)));
    for (std::size_t n = box::kHeaderSize; n < bytes.size(); n += 5)
        CHECK_FALSE(box::parse_box_message(std::span(bytes).first(n)));
}

TEST_CASE("Box stream: the display's input for a box's windows round trips; a bad event type or flag is refused") {
    const std::vector<box::UiInputEvent> events = {
        {box::UiInputType::MousePos, 0, false, 120.5f, 80.0f},
        {box::UiInputType::MousePos, 0, false, -FLT_MAX, -FLT_MAX},
        {box::UiInputType::MouseButton, 1, true, 0.0f, 0.0f},
        {box::UiInputType::MouseWheel, 0, false, 0.0f, -1.0f},
        {box::UiInputType::Key, 0x1000, true, 0.0f, 0.0f},
        {box::UiInputType::Text, 0x00e9, false, 0.0f, 0.0f},
        {box::UiInputType::Focus, 0, true, 0.0f, 0.0f},
    };
    const auto bytes = box::encode_ui_input(header(), events);
    const auto p = box::parse_box_message(bytes);
    REQUIRE(p);
    CHECK(p->header.kind == box::Kind::UiInput);
    CHECK(box::from_display(box::Kind::UiInput));
    CHECK(p->ui_input == events);
    // An event of no such type, a press neither up nor down, a cut message: refused.
    constexpr std::size_t kEvent = 1 + 4 + 1 + 4 + 4;
    auto bad = bytes;
    bad[bad.size() - kEvent] = std::byte{9};
    CHECK_FALSE(box::parse_box_message(bad));
    bad = bytes;
    bad[bad.size() - kEvent + 5] = std::byte{2};
    CHECK_FALSE(box::parse_box_message(bad));
    for (std::size_t n = box::kHeaderSize; n < bytes.size(); n += 3)
        CHECK_FALSE(box::parse_box_message(std::span(bytes).first(n)));
    // Past the limit, left out.
    const std::vector<box::UiInputEvent> many(box::kMaxUiInputEvents + 5);
    const auto cut = box::parse_box_message(box::encode_ui_input(header(), many));
    REQUIRE(cut);
    CHECK(cut->ui_input.size() == box::kMaxUiInputEvents);
}

TEST_CASE("Box stream: a box's chat layout and the display's chat commands round trip") {
    const std::vector<std::pair<std::string, std::string>> layout = {
        {"NumWindows", "2"}, {"ChatWindow1_Name", "Loot"}, {"ChannelMap13", "1"}, {"Empty", ""}};
    const auto bytes = box::encode_chat_layout(header(), layout);
    const auto p = box::parse_box_message(bytes);
    REQUIRE(p);
    CHECK(p->header.kind == box::Kind::ChatLayout);
    CHECK_FALSE(box::from_display(box::Kind::ChatLayout));
    CHECK(p->chat_layout == layout);
    for (std::size_t n = box::kHeaderSize; n < bytes.size(); n += 3)
        CHECK_FALSE(box::parse_box_message(std::span(bytes).first(n)));
    const auto settings = box::parse_box_message(box::encode_ui_settings(header(), true, layout));
    REQUIRE(settings);
    CHECK(settings->header.kind == box::Kind::UiSettings);
    CHECK(settings->ui_settings_whole);
    CHECK(settings->chat_layout == layout);
    const auto changes = box::parse_box_message(box::encode_ui_settings(header(), false, layout));
    REQUIRE(changes);
    CHECK_FALSE(changes->ui_settings_whole);
    for (const box::Command& c : {box::Command{box::CommandKind::ChatMenu, "modern", {3, 120, 400}},
                                  box::Command{box::CommandKind::ChatLink, "0012345...", {27, 0, 0}},
                                  box::Command{box::CommandKind::WorldClick, {}, {box::kWorldClickSpawn, 101, 0}}}) {
        const auto m = box::parse_box_message(box::encode_command(header(), c));
        REQUIRE(m);
        REQUIRE(m->command);
        CHECK(*m->command == c);
    }
}

TEST_CASE("Box stream: a box's request of its display, and the display's options, round trip; others are refused") {
    for (const box::DisplayRequest& d : {box::DisplayRequest{box::DisplayRequestKind::Key, 254, {}},
                                         box::DisplayRequest{box::DisplayRequestKind::ShowWindow, 0, "MapViewWnd"},
                                         box::DisplayRequest{box::DisplayRequestKind::SetOption, -3, "ui_scale"},
                                         box::DisplayRequest{box::DisplayRequestKind::WatchOption, 1, "font_face"},
                                         box::DisplayRequest{box::DisplayRequestKind::SoundTest, 0, "thunder"},
                                         box::DisplayRequest{box::DisplayRequestKind::ChatFaces, 0, "Arial\nVerdana\n"},
                                         box::DisplayRequest{box::DisplayRequestKind::RunLine, 0, "/viewport"},
                                         box::DisplayRequest{box::DisplayRequestKind::ClientCommand, 0, "Cmd_x\n1"},
                                         box::DisplayRequest{box::DisplayRequestKind::SetPackSetting, 0, "aa.cols\n3"}}) {
        const auto bytes = box::encode_display_request(header(), d);
        const auto m = box::parse_box_message(bytes);
        REQUIRE(m);
        CHECK(m->header.kind == box::Kind::DisplayRequest);
        CHECK_FALSE(box::from_display(box::Kind::DisplayRequest));
        REQUIRE(m->display_request);
        CHECK(*m->display_request == d);
        for (std::size_t n = box::kHeaderSize; n < bytes.size(); ++n)
            CHECK_FALSE(box::parse_box_message(std::span(bytes).first(n)));
        auto bad = bytes;
        bad[box::kHeaderSize] = std::byte{10}; // (no such kind of request)
        CHECK_FALSE(box::parse_box_message(bad));
    }
    // The display's options for the box's windows: values, none, choices.
    const std::vector<box::DisplayOption> options = {{"ui_scale", 125, std::nullopt},
                                                     {"nonsense", std::nullopt, std::nullopt},
                                                     {"font_face", 0, std::vector<std::string>{"Default", "Arial"}},
                                                     {"texture_pack", 1, std::vector<std::string>{}}};
    const auto bytes = box::encode_display_options(header(), options);
    const auto m = box::parse_box_message(bytes);
    REQUIRE(m);
    CHECK(m->header.kind == box::Kind::DisplayOptions);
    CHECK(box::from_display(box::Kind::DisplayOptions));
    CHECK(m->display_options == options);
    for (std::size_t n = box::kHeaderSize; n < bytes.size(); ++n)
        CHECK_FALSE(box::parse_box_message(std::span(bytes).first(n)));
}

TEST_CASE("Box stream: a large texture goes in parts of whole rows, the first making it") {
    box::UiTexture t;
    t.id = 1;
    t.op = box::UiTextureOp::Create;
    t.width = 1024;
    t.height = 1024;
    t.w = 1024;
    t.h = 1024;
    std::vector<std::byte> pixels(std::size_t{1024} * 1024 * 4);
    for (std::size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<std::byte>(i / 4096); // (the row)
    const auto parts = box::ui_texture_parts(t, pixels, 1024 * 4);
    REQUIRE(parts.size() == 4); // (256 rows of 4 KiB each in 1 MiB)
    CHECK(parts[0].op == box::UiTextureOp::Create);
    CHECK(parts[1].op == box::UiTextureOp::Update);
    std::uint32_t rows = 0;
    for (const auto& part : parts) {
        CHECK(part.y == rows);
        CHECK(part.pixels.size() <= box::kMaxUiTexturePart);
        CHECK(part.pixels.front() == static_cast<std::byte>(part.y));
        CHECK(box::parse_box_message(box::encode_ui_texture(header(), part)));
        rows += part.h;
    }
    CHECK(rows == 1024);
}

TEST_CASE("Box stream: a short, long, foreign or mangled message is refused, never misread") {
    const auto good = box::encode_packets(header(), std::vector<box::StreamPacket>{{box::Stream::Zone, op(Op::HPUpdate)}});
    const auto state = box::encode_own_state(header(), own());
    for (const auto* msg : {&good, &state}) {
        for (std::size_t n = 0; n < msg->size(); ++n)
            CHECK_FALSE(box::parse_box_message(std::span(*msg).first(n)));
        auto longer = *msg;
        longer.push_back(std::byte{0});
        CHECK_FALSE(box::parse_box_message(longer));
    }
    auto version = good;
    version[0] = std::byte{2};
    CHECK_FALSE(box::parse_box_message(version));
    auto kind = good;
    kind[2] = std::byte{99};
    CHECK_FALSE(box::parse_box_message(kind));
    auto count = good; // a count no bytes could hold
    count[box::kHeaderSize + 3] = std::byte{0x7f};
    CHECK_FALSE(box::parse_box_message(count));
    auto stream = good;
    stream[box::kHeaderSize + 4] = std::byte{2};
    CHECK_FALSE(box::parse_box_message(stream));
    auto name = state;
    name[box::kHeaderSize] = std::byte{box::kMaxCharacterName + 1};
    CHECK_FALSE(box::parse_box_message(name));
    CHECK_FALSE(box::parse_box_message(std::vector<std::byte>(box::kMaxMessage + 1)));

    // Mangled: random bytes and flipped bits over good messages; parsing may refuse or accept, never fault.
    std::mt19937 rng(1234);
    for (int i = 0; i < 4000; ++i) {
        auto b = i % 2 ? good : state;
        for (int flips = 1 + static_cast<int>(rng() % 4); flips > 0; --flips)
            b[rng() % b.size()] ^= static_cast<std::byte>(1u << (rng() % 8));
        (void)box::parse_box_message(b);
        std::vector<std::byte> noise(rng() % 96);
        for (auto& x : noise) x = static_cast<std::byte>(rng());
        (void)box::parse_box_message(noise);
    }
}

TEST_CASE("Box streamer: what is forwarded follows the table, attached and not") {
    Sink sink;
    auto s = streamer(sink);
    const auto now = app::BoxStreamer::Clock::now();
    s.packet(box::Stream::Zone, op(Op::HPUpdate), 1);           // state
    s.packet(box::Stream::Zone, op(Op::ChannelMessage), 1);     // presentation
    s.packet(box::Stream::World, op(Op::ZoneServerInfo), 1);    // local
    std::uint16_t free_value = 0xfffe; // a value the table does not know (a server extension's)
    while (from_wire(free_value) != Op::Unknown) --free_value;
    s.packet(box::Stream::Zone, AppPacket(free_value, {}), 1);
    s.flush(now, {});
    CHECK(sink.opcodes() == std::vector<std::uint16_t>{to_wire(Op::HPUpdate), free_value});
    sink.got.clear();
    s.set_watch(box::Watch::Attached);
    s.packet(box::Stream::Zone, op(Op::ChannelMessage), 1);
    s.packet(box::Stream::World, op(Op::ZoneServerInfo), 1);
    s.flush(now, {});
    CHECK(sink.opcodes() == std::vector<std::uint16_t>{to_wire(Op::ChannelMessage)});
}

TEST_CASE("Box streamer: unattached, positions are the latest per spawn, at most every interval") {
    Sink sink;
    auto s = streamer(sink);
    auto now = app::BoxStreamer::Clock::now();
    s.packet(box::Stream::Zone, position(5, 1.0f), 1);
    s.packet(box::Stream::Zone, position(6, 1.0f), 1);
    s.packet(box::Stream::Zone, position(5, 2.0f), 1);
    s.flush(now, {});
    REQUIRE(sink.opcodes().size() == 2); // one per spawn, the newest
    REQUIRE(sink.got.front().header.kind == box::Kind::Packets); // (the own state follows it)
    REQUIRE_FALSE(sink.got.front().packets.empty());
    const auto first = decode_spawn_position_update(sink.got.front().packets[0].packet);
    REQUIRE(first);
    CHECK(first->spawn_id == 5);
    CHECK(first->motion.x == doctest::Approx(2.0f));
    sink.got.clear();
    // Within the interval they wait; a state packet does not.
    s.packet(box::Stream::Zone, position(5, 3.0f), 1);
    s.packet(box::Stream::Zone, op(Op::HPUpdate), 1);
    s.flush(now + 50ms, {});
    CHECK(sink.opcodes() == std::vector<std::uint16_t>{to_wire(Op::HPUpdate)});
    sink.got.clear();
    s.flush(now + 100ms, {});
    CHECK(sink.opcodes() == std::vector<std::uint16_t>{to_wire(Op::ClientUpdate)});
    sink.got.clear();
    // A spawn gone takes its held position with it.
    s.packet(box::Stream::Zone, position(7, 1.0f), 1);
    s.packet(box::Stream::Zone, encode_delete_spawn(7), 1);
    s.flush(now + 300ms, {});
    CHECK(sink.opcodes() == std::vector<std::uint16_t>{to_wire(Op::DeleteSpawn)});
    sink.got.clear();
    // Attached, every update goes as it came.
    s.set_watch(box::Watch::Attached);
    s.packet(box::Stream::Zone, position(5, 4.0f), 1);
    s.packet(box::Stream::Zone, position(5, 5.0f), 1);
    s.flush(now + 310ms, {});
    CHECK(sink.opcodes().size() == 2);
}

TEST_CASE("Box streamer: one sequence for every message; the own state only when it changes; zones apart") {
    Sink sink;
    auto s = streamer(sink);
    const auto now = app::BoxStreamer::Clock::now();
    s.packet(box::Stream::Zone, op(Op::HPUpdate), 1);
    s.flush(now, own());
    s.flush(now + 200ms, own()); // nothing new
    box::OwnState moved = own();
    moved.x += 1.0f;
    s.flush(now + 200ms, moved);
    REQUIRE(sink.got.size() == 3);
    CHECK(sink.got[0].header.kind == box::Kind::Packets);
    CHECK(sink.got[1].header.kind == box::Kind::OwnState);
    CHECK(sink.got[2].own->x == doctest::Approx(moved.x));
    for (std::size_t i = 0; i < sink.got.size(); ++i) CHECK(sink.got[i].header.sequence == i);
    sink.got.clear();
    // A packet of the next zone sends the last zone's first, in its own generation.
    s.packet(box::Stream::Zone, op(Op::HPUpdate), 1);
    s.packet(box::Stream::Zone, op(Op::ManaChange), 2);
    s.flush(now, moved);
    REQUIRE(sink.got.size() == 2);
    CHECK(sink.got[0].header.zone_generation == 1);
    CHECK(sink.got[1].header.zone_generation == 2);
    CHECK(sink.got[1].header.sequence == sink.got[0].header.sequence + 1);
}

TEST_CASE("Box stream: the display's watch round trips; a level past attached is refused") {
    for (const auto w : {box::Watch::None, box::Watch::Copy, box::Watch::Attached}) {
        const auto m = box::parse_box_message(box::encode_watch(header(), w));
        REQUIRE(m);
        CHECK(m->header.kind == box::Kind::Watch);
        CHECK(m->watch == w);
    }
    auto bad = box::encode_watch(header(), box::Watch::Attached);
    bad.back() = std::byte{3};
    CHECK_FALSE(box::parse_box_message(bad));
    bad.pop_back();
    CHECK_FALSE(box::parse_box_message(bad));
}

TEST_CASE("Box stream: a display's command round trips, cut at its limit; another kind or a long text is refused") {
    const box::Command line{box::CommandKind::Line, "/say hello there"};
    auto h = header();
    h.sequence = 7;
    const auto m = box::parse_box_message(box::encode_command(h, line));
    REQUIRE(m);
    CHECK(m->header.kind == box::Kind::Command);
    CHECK(m->header.sequence == 7);
    REQUIRE(m->command);
    CHECK(*m->command == line);
    CHECK(box::from_display(box::Kind::Command));

    const auto cut = box::parse_box_message(box::encode_command(header(), {box::CommandKind::Line,
                                                                           std::string(box::kMaxCommandText + 10, 'x')}));
    REQUIRE(cut);
    CHECK(cut->command->text.size() == box::kMaxCommandText);

    // The management kinds (4b) round trip; a line is the one gameplay kind.
    for (const auto k : {box::CommandKind::Quit, box::CommandKind::Camp, box::CommandKind::EnterCharacter}) {
        const auto mm = box::parse_box_message(box::encode_command(header(), {k, "Gennro"}));
        REQUIRE(mm);
        CHECK(mm->command->kind == k);
        CHECK(box::management_command(k));
    }
    CHECK_FALSE(box::management_command(box::CommandKind::Line));
    // The keys (4c) carry their values; they are gameplay commands, as a line.
    for (const box::Command& k : {box::Command{box::CommandKind::Key, {}, {257, 0, 0}},
                                 box::Command{box::CommandKind::Target, {}, {1001, 0, 0}},
                                 box::Command{box::CommandKind::HotButton, {}, {2, 9, -11}}}) {
        const auto mm = box::parse_box_message(box::encode_command(header(), k));
        REQUIRE(mm);
        CHECK(*mm->command == k);
        CHECK_FALSE(box::management_command(k.kind));
    }

    auto bad = box::encode_command(header(), line);
    bad[box::kHeaderSize] = std::byte{99}; // (no such command)
    CHECK_FALSE(box::parse_box_message(bad));
    bad = box::encode_command(header(), line);
    bad.pop_back();
    CHECK_FALSE(box::parse_box_message(bad));
    bad = box::encode_command(header(), line);
    bad[box::kHeaderSize + 1 + 12] = std::byte{0x01}; // its length past the limit (after the kind and three values)
    bad[box::kHeaderSize + 2 + 12] = std::byte{0x10};
    CHECK_FALSE(box::parse_box_message(bad));
}

TEST_CASE("Box streamer: with no watch, the own state alone, at most every interval, in its zone generation") {
    Sink sink;
    auto s = streamer(sink, box::Watch::None);
    const auto now = app::BoxStreamer::Clock::now();
    s.packet(box::Stream::Zone, op(Op::HPUpdate), 1);
    s.packet(box::Stream::Zone, position(5, 1.0f), 1);
    s.flush(now, own());
    REQUIRE(sink.got.size() == 1);
    CHECK(sink.got[0].header.kind == box::Kind::OwnState);
    CHECK(sink.got[0].header.zone_generation == 1);
    box::OwnState moved = own();
    moved.x += 1.0f;
    s.flush(now + 50ms, moved); // within the interval: waits
    CHECK(sink.got.size() == 1);
    s.packet(box::Stream::Zone, op(Op::HPUpdate), 2);
    s.flush(now + 100ms, moved);
    REQUIRE(sink.got.size() == 2);
    CHECK(sink.got[1].own->x == doctest::Approx(moved.x));
    CHECK(sink.got[1].header.zone_generation == 2);
    CHECK(sink.got[1].header.sequence == 1);
}

TEST_CASE("Box streamer: attached, the own state goes at once; back to no watch, what was gathered is dropped") {
    Sink sink;
    auto s = streamer(sink, box::Watch::Attached);
    const auto now = app::BoxStreamer::Clock::now();
    s.flush(now, own());
    box::OwnState moved = own();
    moved.x += 1.0f;
    s.flush(now + 1ms, moved);
    CHECK(sink.got.size() == 2);
    sink.got.clear();
    s.set_watch(box::Watch::Copy);
    s.packet(box::Stream::Zone, position(5, 1.0f), 1); // held for the interval
    s.packet(box::Stream::Zone, op(Op::HPUpdate), 1);
    s.set_watch(box::Watch::None);
    s.flush(now + 1s, moved);
    CHECK(sink.got.empty());
}

namespace {
box::Possessions possessions(std::uint8_t mark) {
    box::Possessions p;
    p.inventory = {std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{mark}};
    p.carried = {1, 2, 3, 4};
    p.cursor = {5, 6, 7, 8};
    p.bank = {9, 10, 11, 12};
    p.shared_platinum = 13;
    return p;
}
std::size_t count_kind(const Sink& sink, box::Kind k) {
    std::size_t n = 0;
    for (const auto& m : sink.got) n += m.header.kind == k;
    return n;
}
} // namespace

TEST_CASE("Box stream: the possessions round trip; a short one or an inventory past its bytes is refused") {
    const auto bytes = box::encode_possessions(header(), possessions(7));
    const auto m = box::parse_box_message(bytes);
    REQUIRE(m);
    CHECK(m->header.kind == box::Kind::OwnPossessions);
    REQUIRE(m->possessions);
    CHECK(*m->possessions == possessions(7));
    for (std::size_t n = 0; n < bytes.size(); ++n) CHECK_FALSE(box::parse_box_message(std::span(bytes).first(n)));
    auto longer = bytes;
    longer[box::kHeaderSize] = std::byte{0xff}; // the inventory's length, past what follows
    CHECK_FALSE(box::parse_box_message(longer));
}

TEST_CASE("Box streamer: possessions go to a kept copy when they change, at most every interval, and after a catch-up") {
    Sink sink;
    auto s = streamer(sink, box::Watch::None);
    const auto now = app::BoxStreamer::Clock::now();
    s.set_possessions(possessions(1));
    s.flush(now, own());
    CHECK(count_kind(sink, box::Kind::OwnPossessions) == 0); // no copy kept: the own state alone
    s.set_watch(box::Watch::Copy);
    s.flush(now + 200ms, own());
    CHECK(count_kind(sink, box::Kind::OwnPossessions) == 1);
    s.set_possessions(possessions(1)); // the same: nothing new
    s.flush(now + 210ms, own());
    CHECK(count_kind(sink, box::Kind::OwnPossessions) == 1);
    s.set_possessions(possessions(2));
    s.flush(now + 250ms, own()); // within the 100 ms interval of the last (+200 ms)
    CHECK(count_kind(sink, box::Kind::OwnPossessions) == 1);
    s.flush(now + 300ms, own());
    REQUIRE(count_kind(sink, box::Kind::OwnPossessions) == 2);
    CHECK(sink.got.back().possessions == possessions(2));
    // A catch-up: a copy built from nothing has them again, after the catch-up's end.
    sink.got.clear();
    s.send_catchup(now + 510ms, own(), {}, 1);
    REQUIRE_FALSE(sink.got.empty());
    CHECK(sink.got.back().header.kind == box::Kind::OwnPossessions);
    // Attached, a change goes at once.
    s.set_watch(box::Watch::Attached);
    s.set_possessions(possessions(3));
    s.flush(now + 511ms, own());
    CHECK(sink.got.back().possessions == possessions(3));
}

TEST_CASE("Box streamer: an attach request spends no sequence of the stream and changes no watch") {
    Sink sink;
    auto s = streamer(sink, box::Watch::None);
    const auto before = s.next_sequence();
    s.request_attach();
    REQUIRE(sink.got.size() == 1);
    CHECK(sink.got.front().header.kind == box::Kind::AttachRequest);
    CHECK(s.next_sequence() == before);
    CHECK(s.watch() == box::Watch::None); // (what it forwards follows the display's watch)
    CHECK_FALSE(s.attached());
}

namespace {
ChatEvent chat_line(ChatEvent::Kind kind, std::string text) {
    ChatEvent e;
    e.kind = kind;
    e.text = std::move(text);
    return e;
}
std::vector<std::string> chat_texts(const Sink& sink) {
    std::vector<std::string> out;
    for (const auto& m : sink.got)
        for (const auto& l : m.chat) out.push_back(l.event.text);
    return out;
}
} // namespace

TEST_CASE("Box stream: chat lines round trip, every field; a short or mangled one is refused") {
    box::ChatLine a;
    a.number = 41;
    ChatEvent& e = a.event;
    e.kind = ChatEvent::Kind::Tell;
    e.text = "Gennro tells you, 'hi'";
    e.rgb = 0x102030;
    e.color = 257;
    e.peer = "Gennro";
    e.from_code = true;
    e.unfiltered = true;
    e.string_id = 554;
    e.presentation.channel = 20;
    e.presentation.channel_number = 2;
    e.presentation.channel_name = "raid";
    e.presentation.speaker = "Gennro";
    e.presentation.body = "hi";
    e.presentation.class_id = 3;
    e.presentation.level = 60;
    e.presentation.mention = "Bob";
    e.presentation.who_class = WhoClassSpan{3, 5, 7};
    e.speech.speaker = 99;
    e.speech.channel = ChatEvent::Kind::Say;
    e.speech.body = "hi";
    e.speech.use_line = true;
    e.speech.incarnation = 12345678901ull;
    box::ChatLine g;
    g.number = 42;
    g.event.text = "Group";
    g.event.group = {"row one", "row two"};
    const std::vector<box::ChatLine> lines{a, g};
    const auto bytes = box::encode_chat_lines(header(9), lines);
    const auto m = box::parse_box_message(bytes);
    REQUIRE(m);
    CHECK(m->header.kind == box::Kind::ChatLines);
    CHECK(m->header.sequence == 9);
    REQUIRE(m->chat.size() == 2);
    const auto& r = m->chat[0];
    CHECK(r.number == 41);
    CHECK(r.event.kind == e.kind);
    CHECK(r.event.text == e.text);
    CHECK(r.event.rgb == e.rgb);
    CHECK(r.event.color == e.color);
    CHECK(r.event.peer == e.peer);
    CHECK(r.event.from_code);
    CHECK(r.event.unfiltered);
    CHECK(r.event.string_id == 554);
    CHECK(r.event.presentation.channel == 20);
    CHECK(r.event.presentation.channel_number == 2);
    CHECK(r.event.presentation.channel_name == "raid");
    CHECK(r.event.presentation.speaker == "Gennro");
    CHECK(r.event.presentation.body == "hi");
    CHECK(r.event.presentation.class_id == 3);
    CHECK(r.event.presentation.level == 60);
    CHECK(r.event.presentation.mention == "Bob");
    REQUIRE(r.event.presentation.who_class);
    CHECK(r.event.presentation.who_class->class_id == 3);
    CHECK(r.event.presentation.who_class->offset == 5);
    CHECK(r.event.presentation.who_class->length == 7);
    CHECK(r.event.speech.speaker == 99);
    CHECK(r.event.speech.channel == ChatEvent::Kind::Say);
    CHECK(r.event.speech.body == "hi");
    CHECK(r.event.speech.use_line);
    CHECK(r.event.speech.incarnation == 12345678901ull);
    CHECK(m->chat[1].number == 42);
    CHECK(m->chat[1].event.group == std::vector<std::string>{"row one", "row two"});
    CHECK_FALSE(m->chat[1].event.presentation.who_class);
    std::size_t sizes = box::kHeaderSize + 4;
    for (const auto& l : lines) sizes += box::chat_line_size(l);
    CHECK(bytes.size() <= sizes);

    for (std::size_t n = 0; n < bytes.size(); ++n) CHECK_FALSE(box::parse_box_message(std::span(bytes).first(n)));
    auto longer = bytes;
    longer.push_back(std::byte{0});
    CHECK_FALSE(box::parse_box_message(longer));
    // A kind past the last is refused (the first line's kind, after the count and its number).
    auto bad = bytes;
    bad[box::kHeaderSize + 4 + 8] = std::byte{200};
    CHECK_FALSE(box::parse_box_message(bad));
    // A count past what the bytes hold is refused before anything is reserved.
    auto many = box::encode_chat_lines(header(), {});
    many[box::kHeaderSize] = std::byte{0xff};
    many[box::kHeaderSize + 1] = std::byte{0xff};
    CHECK_FALSE(box::parse_box_message(many));

    // A text past kMaxChatText is cut there.
    box::ChatLine huge;
    huge.event.text.assign(box::kMaxChatText + 10, 'x');
    const auto cut = box::parse_box_message(box::encode_chat_lines(header(), std::span(&huge, 1)));
    REQUIRE(cut);
    CHECK(cut->chat.at(0).event.text.size() == box::kMaxChatText);
}

TEST_CASE("Box streamer: the chat ring keeps the last lines of each kind, numbered, without their speech") {
    Sink sink;
    auto s = streamer(sink, box::Watch::None);
    const auto n = app::BoxStreamer::kChatRingPerKind;
    for (std::size_t i = 0; i < n + 10; ++i) s.chat(chat_line(ChatEvent::Kind::Combat, "hit " + std::to_string(i)));
    auto said = chat_line(ChatEvent::Kind::Say, "hello");
    said.speech.speaker = 5;
    said.speech.body = "hello";
    s.chat(said);
    const auto ring = s.chat_ring();
    REQUIRE(ring.size() == n + 1);
    CHECK(ring.front().event.text == "hit 10"); // (the first ten went)
    CHECK(ring.front().number == 11);
    CHECK(ring.back().event.text == "hello");
    CHECK(ring.back().number == n + 11);
    CHECK(ring.back().event.speech.speaker == 0);
    for (std::size_t i = 1; i < ring.size(); ++i) CHECK(ring[i - 1].number < ring[i].number);
    // Kept whatever the watch: nothing of it goes unattached.
    s.flush(app::BoxStreamer::Clock::now(), own());
    s.set_watch(box::Watch::Copy);
    s.chat(chat_line(ChatEvent::Kind::Say, "kept"));
    s.flush(app::BoxStreamer::Clock::now(), own());
    CHECK(count_kind(sink, box::Kind::ChatLines) == 0);
}

TEST_CASE("Box streamer: attached, the ring goes first, then each new line after its pass's packets, in order") {
    Sink sink;
    auto s = streamer(sink, box::Watch::Copy);
    auto now = app::BoxStreamer::Clock::now();
    s.chat(chat_line(ChatEvent::Kind::Say, "one"));
    s.chat(chat_line(ChatEvent::Kind::Combat, "two"));
    s.set_watch(box::Watch::Attached);
    s.chat(chat_line(ChatEvent::Kind::Say, "three")); // (made on the pass it attached: in the ring)
    s.flush(now, own());
    CHECK(chat_texts(sink) == std::vector<std::string>{"one", "two", "three"});
    s.packet(box::Stream::Zone, op(Op::HPUpdate), 0);
    auto said = chat_line(ChatEvent::Kind::Say, "four");
    said.speech.speaker = 5;
    s.chat(said);
    s.flush(now, own());
    CHECK(chat_texts(sink) == std::vector<std::string>{"one", "two", "three", "four"});
    // The live line keeps its speech; it goes after that pass's packets.
    std::optional<std::size_t> packets_at, line_at;
    for (std::size_t i = 0; i < sink.got.size(); ++i) {
        if (!sink.got[i].packets.empty()) packets_at = i;
        for (const auto& l : sink.got[i].chat)
            if (l.event.text == "four") {
                line_at = i;
                CHECK(l.event.speech.speaker == 5);
            }
    }
    REQUIRE(packets_at);
    REQUIRE(line_at);
    CHECK(*packets_at < *line_at);
    // Every message numbered in the one sequence.
    for (std::size_t i = 1; i < sink.got.size(); ++i)
        if (sink.got[i].header.kind != box::Kind::CatchupBegin)
            CHECK(sink.got[i].header.sequence > sink.got[i - 1].header.sequence);

    // A catch-up while attached: the ring again, after the catch-up's end (the display shows each line once).
    sink.got.clear();
    s.chat(chat_line(ChatEvent::Kind::Say, "five")); // (not flushed yet: in the ring the catch-up sends)
    s.send_catchup(now, own(), {}, 0);
    std::optional<std::size_t> end_at, ring_at;
    for (std::size_t i = 0; i < sink.got.size(); ++i) {
        if (sink.got[i].header.kind == box::Kind::CatchupEnd) end_at = i;
        if (sink.got[i].header.kind == box::Kind::ChatLines) {
            CHECK_FALSE(ring_at); // (once)
            ring_at = i;
        }
    }
    REQUIRE(end_at);
    REQUIRE(ring_at);
    CHECK(*end_at < *ring_at);
    CHECK(chat_texts(sink) == std::vector<std::string>{"one", "two", "three", "four", "five"});

    // Detached: no chat goes.
    sink.got.clear();
    s.set_watch(box::Watch::Copy);
    s.chat(chat_line(ChatEvent::Kind::Say, "six"));
    s.flush(now, own());
    CHECK(count_kind(sink, box::Kind::ChatLines) == 0);
    // Attached again: the ring, the line made meanwhile in it.
    s.set_watch(box::Watch::Attached);
    s.flush(now, own());
    CHECK(chat_texts(sink) == std::vector<std::string>{"one", "two", "three", "four", "five", "six"});
}
