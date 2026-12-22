// The stream link between the headless boxes and the display (net/box_link.h, step 2d): its topics, the box files
// that say where each end listens, and two sockets in one process. The box and the display over it, against the
// mock server, are in box_app_test.cpp ("box: over the stream link ...").

#include <doctest/doctest.h>

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

#include "app/box_copies.h"
#include "core/box_status.h"
#include "net/box_link.h"
#include "net/box_stream.h"
#include "platform/process.h"
#include "platform/zmq_pubsub.h"
#include "scratch_dir.h"

using namespace hailstone;
namespace box = hailstone::net::box;

TEST_CASE("Box link: an epoch's digits, its topic, and the epoch and kind read from a message's header") {
    const auto e = box::epoch_from_uuid("00112233445566778899aabbccddeeff");
    REQUIRE(e);
    CHECK(box::epoch_hex(*e) == "00112233445566778899aabbccddeeff");
    CHECK(box::epoch_from_uuid(box::epoch_hex(*e)) == e);
    CHECK(box::box_topic(*e) == "b00112233445566778899aabbccddeeff");
    CHECK(box::box_topic(*e).substr(0, box::kStreamTopic.size()) != box::kStreamTopic); // (a prefix match)

    box::Header h;
    h.epoch = *e;
    h.sequence = 7;
    const auto m = box::encode_watch(h, box::Watch::Copy);
    CHECK(box::message_epoch(m) == e);
    CHECK_FALSE(box::message_epoch(std::span(m).first(box::kHeaderSize - 1)));
    CHECK(box::message_kind(m) == static_cast<std::uint16_t>(box::Kind::Watch));
    CHECK_FALSE(box::message_kind(std::span(m).first(box::kHeaderSize - 1)));

    const auto a = box::new_epoch(), b = box::new_epoch();
    CHECK(a != b);
}

TEST_CASE("Box link: a box's status says its stream port and epoch; the display's port is read while it runs") {
    BoxStatus s;
    s.state = BoxWindowState::InWorld;
    s.character = "Gennro";
    CHECK(box_status_text(s).find("stream_port") == std::string::npos); // (a box window has none)
    s.stream_port = 51234;
    s.epoch = "00112233445566778899aabbccddeeff";
    s.build = "0.6.1-beta (f6a07d7)";
    s.world = "Mock EQEmu";
    const auto back = parse_box_status(box_status_text(s));
    REQUIRE(back);
    CHECK(back->stream_port == 51234);
    CHECK(back->epoch == s.epoch);
    CHECK(back->build == s.build);
    CHECK(back->world == s.world);
    for (const char* bad : {"0", "65536", "12x", "-1", ""}) {
        auto text = box_status_text(s);
        text.replace(text.find("51234"), 5, bad);
        const auto odd = parse_box_status(text);
        REQUIRE(odd);
        CHECK(odd->stream_port == 0);
        CHECK(odd->epoch.empty());
    }

    test::ScratchDir dir("hailstone_box_link_display");
    CHECK_FALSE(read_display_stream(dir.path())); // no display
    REQUIRE(write_display_stream(dir.path(), 40000));
    CHECK_FALSE(read_display_stream(dir.path())); // written, but no display holds the lock: a display gone
    platform::HeldLock lock;
    std::string why;
    REQUIRE_MESSAGE(lock.take(display_lock_file(dir.path()), why), why);
    CHECK(read_display_stream(dir.path()) == std::uint16_t{40000});
    remove_display_stream(dir.path());
    CHECK_FALSE(read_display_stream(dir.path()));
}

TEST_CASE("Box link: the display reaches a box on its topic, and hears only the boxes it added") {
    if (!platform::ZmqPubSub::available()) {
        MESSAGE("built without ZeroMQ: the stream link is not tested");
        return;
    }
    using Clock = box::DisplayLink::Clock;
    std::string error;
    auto display = box::DisplayLink::open(nullptr, error);
    REQUIRE_MESSAGE(display, error);
    const box::Epoch mine = box::new_epoch(), other = box::new_epoch();
    auto socket = box::LinkSocket::open(box::box_topic(mine), nullptr, error);
    REQUIRE_MESSAGE(socket, error);
    socket->connect(display->port());
    display->add_box(mine, socket->port());

    // The watch, repeated until the subscription is made (a slow joiner); each names the box's epoch.
    std::vector<box::Message> watches;
    for (int i = 0; i < 200 && watches.empty(); ++i) {
        display->tick(Clock::now() + box::DisplayLink::kWatchRepeat * (i + 1));
        socket->wait(10);
        for (const auto& m : socket->receive()) {
            CHECK(m.topic == box::box_topic(mine));
            if (auto parsed = box::parse_box_message(m.body)) watches.push_back(*parsed);
        }
    }
    REQUIRE_FALSE(watches.empty());
    CHECK(watches.front().header.kind == box::Kind::Watch);
    CHECK(watches.front().header.epoch == mine);
    CHECK(watches.front().watch == box::Watch::None);

    // The box's stream: heard from the box added, and dropped from an epoch the display does not know.
    box::Header h;
    h.epoch = other;
    const auto stranger = box::encode_own_state(h, {});
    h.epoch = mine;
    const auto own = box::encode_own_state(h, {});
    std::vector<box::DisplayLink::Incoming> got;
    for (int i = 0; i < 200 && got.empty(); ++i) {
        socket->publish(std::string(box::kStreamTopic), stranger);
        socket->publish(std::string(box::kStreamTopic), own);
        display->wait(10);
        got = display->receive();
    }
    REQUIRE_FALSE(got.empty());
    for (const auto& in : got) {
        CHECK(in.box == mine);
        CHECK(in.message == own);
    }

    // A box removed is heard no more.
    display->remove_box(mine);
    CHECK_FALSE(display->has_box(mine));
    socket->publish(std::string(box::kStreamTopic), own);
    display->wait(50);
    CHECK(display->receive().empty());
}

TEST_CASE("Box link: the display reaches a box whose status names its link and runs the display's build") {
    BoxStatus s;
    s.state = BoxWindowState::InWorld;
    s.character = "Gennro";
    s.stream_port = 51234;
    s.epoch = "00112233445566778899aabbccddeeff";
    s.build = "0.6.1-beta (f6a07d7)";
    std::string why;
    const auto box = app::BoxCopies::box_from_status(s, "0.6.1-beta (f6a07d7)", &why);
    REQUIRE(box);
    CHECK(box->port == 51234);
    CHECK(box->character == "Gennro");
    CHECK(box->epoch == *box::epoch_from_uuid(s.epoch));
    CHECK(why.empty());
    // Another build (or one too old to say): refused, and why.
    CHECK_FALSE(app::BoxCopies::box_from_status(s, "0.6.1-beta (0000000)", &why));
    CHECK(why.find("0.6.1-beta (f6a07d7)") != std::string::npos);
    auto old = s;
    old.build.clear();
    why.clear();
    CHECK_FALSE(app::BoxCopies::box_from_status(old, "0.6.1-beta (f6a07d7)", &why));
    CHECK(why.find("older build") != std::string::npos);
    // No link (a box window, or a box without one) or no epoch: not a box the display reaches, and no reason given.
    auto window = s;
    window.stream_port = 0;
    why.clear();
    CHECK_FALSE(app::BoxCopies::box_from_status(window, "0.6.1-beta (f6a07d7)", &why));
    CHECK(why.empty());
    auto no_epoch = s;
    no_epoch.epoch = "not hex";
    CHECK_FALSE(app::BoxCopies::box_from_status(no_epoch, "0.6.1-beta (f6a07d7)", &why));
}
