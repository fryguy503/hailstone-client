// Independent UCS application payloads over real loopback SOE sessions. The peer shares transport framing with
// the existing mock, but never uses the client's UCS encoders to make its replies or expected command bytes.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>

#include "app/lua_ui.h"
#include "core/byte_io.h"
#include "manual_clock.h"
#include "mock_server/harness.h"
#include "net/chat_server.h"
#include "plugin/hooks.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;
using namespace std::chrono_literals;

namespace {

AppPacket strings(std::uint16_t opcode, std::initializer_list<std::string_view> fields) {
    ByteWriter writer;
    for (auto field : fields) {
        writer.bytes(std::as_bytes(std::span(field.data(), field.size())));
        writer.le<std::uint8_t>(0);
    }
    return AppPacket(opcode, writer.take());
}

AppPacket mailbox_reply(std::string_view list = "SOE.EQ.test.Hero,SOE.EQ.test.Alt", std::uint32_t count = 2) {
    ByteWriter writer;
    writer.le<std::uint8_t>(1);
    writer.le<std::uint32_t>(count);
    writer.le<std::uint32_t>(0);
    writer.bytes(std::as_bytes(std::span(list.data(), list.size())));
    writer.le<std::uint8_t>(0);
    writer.le<std::uint8_t>(0); // EQEmu's additional trailing byte
    return AppPacket(0x01, writer.take());
}

AppPacket buddy_reply(std::string_view name) {
    auto packet = strings(0x06, {name});
    packet.data.insert(packet.data.begin(), std::byte{1});
    return packet;
}

std::string raw_text(const AppPacket& packet) {
    return std::string(reinterpret_cast<const char*>(packet.data.data()), packet.data.size());
}

ChatServerInfo identity(std::uint16_t port) {
    return {"127.0.0.1", port, "test", "Hero", 'S', "1234ABCD"};
}

ChatServer::Options options(const ManualClock& clock) {
    ChatServer::Options out;
    out.session.clock = clock.source();
    out.session.service_interval = 0ms;
    return out;
}

struct UcsRig {
    ManualClock clock;
    SoeEndpoint peer{SoeEndpoint::default_params(), 1};
    ChatServer chat{options(clock)};
    std::vector<AppPacket> received;

    UcsRig() { clock.hold(); }
    void step() {
        chat.update();
        peer.poll();
        while (auto packet = peer.take()) received.push_back(std::move(*packet));
    }
    bool until(const std::function<bool()>& done) { return pump([&] { step(); }, done); }
    bool start() {
        chat.connect(identity(peer.port()));
        return until([&] { return !received.empty(); });
    }
    bool authenticate() {
        peer.send_reliable(mailbox_reply());
        return until([&] { return chat.connected(); });
    }
    std::vector<ChatServerEvent> events() {
        std::vector<ChatServerEvent> out;
        while (auto event = chat.poll()) out.push_back(std::move(*event));
        return out;
    }
};

} // namespace

TEST_CASE("UCS transport uses the separately observed chat profile") {
    const auto profile = ucs_session_options();
    CHECK(profile.opcode_bytes == 1);
    CHECK(profile.window_slots == 24);
    CHECK(profile.window_bytes == 10000);
    CHECK(profile.reliable_timeout_ms == 120000);
    CHECK(profile.connect_timeout == 30s);
    CHECK(profile.request_interval == 5s);
    CHECK(profile.idle_timeout == 60s); // Hailstone's own: the original sets none
    CHECK(profile.hold_time == 0ms);
    CHECK(profile.stat_interval == 0ms);
    CHECK(profile.keepalive_interval == 44s);
    CHECK(ucs_session_options(true).keepalive_interval == 14800ms);
}

TEST_CASE("UCS login replies require complete counted mailbox lists and expose refusal") {
    auto success = decode_chat_server_packet(mailbox_reply());
    REQUIRE(success);
    CHECK(success->accepted);
    CHECK(success->fields == std::vector<std::string>{"SOE.EQ.test.Hero", "SOE.EQ.test.Alt"});
    auto empty = decode_chat_server_packet(mailbox_reply("", 0));
    REQUIRE(empty);
    CHECK(empty->accepted);
    CHECK(empty->fields.empty());
    CHECK_FALSE(decode_chat_server_packet(mailbox_reply("SOE.EQ.test.Hero", 2)));
    CHECK_FALSE(decode_chat_server_packet(mailbox_reply("SOE.EQ.test.Hero,", 2)));
    auto partial = mailbox_reply();
    partial.data.resize(8);
    CHECK_FALSE(decode_chat_server_packet(partial));
    AppPacket denied(0x01, {std::byte{0}});
    auto refusal = decode_chat_server_packet(denied);
    REQUIRE(refusal);
    CHECK_FALSE(refusal->accepted);
}

TEST_CASE("UCS mail packets keep their stock fields and refuse a flood of empty ones") {
    // EQEmu's header layout: mailbox, two numbers, id, time, status, "SOE.EQ.<short>.<from>", subject.
    auto header = decode_chat_server_packet(
        strings(0x0e, {"0", "0", "3", "17", "1700000000", "1", "SOE.EQ.test.Friend", "hello"}));
    REQUIRE(header);
    CHECK(header->kind == ChatServerEvent::Kind::MailHeader);
    REQUIRE(header->fields.size() == 8);
    CHECK(header->fields[7] == "hello");
    for (int op : {0x0d, 0x0e, 0x0f, 0x10, 0x12, 0x14}) {
        CAPTURE(op);
        CHECK(decode_chat_server_packet(AppPacket(static_cast<std::uint16_t>(op), std::vector<std::byte>(64))));
        CHECK_FALSE(decode_chat_server_packet(AppPacket(static_cast<std::uint16_t>(op), std::vector<std::byte>(65))));
        CHECK_FALSE(decode_chat_server_packet(AppPacket(static_cast<std::uint16_t>(op), std::vector<std::byte>(1u << 20))));
    }
}

TEST_CASE("UCS session requests retry at five seconds and an unanswered connection ends at thirty") {
    ManualClock clock;
    clock.hold();
    platform::UdpSocket peer;
    std::string error;
    auto local = platform::Endpoint::v4(127, 0, 0, 1, 0);
    REQUIRE(peer.open(platform::Endpoint::Family::V4, error, &local));
    auto opt = options(clock);
    opt.reconnect_delay = 0ms;
    ChatServer chat(std::move(opt));
    chat.connect(identity(peer.local_endpoint()->port));
    int requests = 0;
    auto step = [&] {
        chat.update();
        std::array<std::byte, 65536> buffer;
        platform::Endpoint from;
        while (auto length = peer.recv_from(buffer, from)) {
            if (*length >= 14 && buffer[0] == std::byte{0} && buffer[1] == std::byte{1}) ++requests;
        }
    };
    REQUIRE(pump(step, [&] { return requests == 1; }));
    clock.advance(4999ms);
    step();
    CHECK(requests == 1);
    clock.advance(1ms);
    step();
    CHECK(requests == 2);
    clock.advance(25s);
    step();
    CHECK(chat.failed());
    CHECK(chat.error().find("connection timed out") != std::string::npos);
}

TEST_CASE("UCS holds commands and pre-login friends until authentication, then releases each once") {
    UcsRig rig;
    REQUIRE(rig.start());
    REQUIRE(rig.received.size() == 1);
    CHECK(rig.received[0].opcode == 0x01);
    ByteReader login(rig.received[0].data);
    CHECK(login.le<std::uint8_t>() == 0);
    CHECK(login.cstring() == "SOE.EQ.test.Hero");
    CHECK(login.cstring() == "S1234ABCD");
    CHECK_FALSE(rig.chat.connected());
    CHECK(rig.chat.send_command("join general"));
    CHECK(rig.chat.send_mail_command("[getheaders"));
    rig.peer.send_reliable(buddy_reply("Friend")); // stock UCS sends these before SendMailBoxes
    auto ignored = strings(0x15, {"SOE.EQ.test.Ignored"});
    ignored.data.insert(ignored.data.begin(), std::byte{0}); // zero means add ignore
    rig.peer.send_reliable(ignored);
    REQUIRE(rig.until([&] { return rig.peer.unacked() == 0; }));
    CHECK(rig.events().empty());
    CHECK(rig.received.size() == 1);
    REQUIRE(rig.authenticate());
    REQUIRE(rig.until([&] { return rig.received.size() == 3; }));
    CHECK(rig.received[1].opcode == 0x02);
    CHECK(raw_text(rig.received[1]) == std::string("\0join general\0", 14));
    CHECK(raw_text(rig.received[2]) == std::string(";getheaders\0\0", 13));
    auto events = rig.events();
    REQUIRE(events.size() == 3);
    CHECK(events[0].kind == ChatServerEvent::Kind::MailboxList);
    CHECK(events[1].kind == ChatServerEvent::Kind::Buddy);
    CHECK(events[1].text == "Friend");
    CHECK(events[2].kind == ChatServerEvent::Kind::Ignore);
    CHECK(events[2].added);
    CHECK(events[2].text == "SOE.EQ.test.Ignored");
    rig.peer.send_reliable(mailbox_reply()); // repeated application reply, not merely a transport duplicate
    REQUIRE(rig.until([&] { return rig.peer.unacked() == 0; }));
    CHECK(rig.events().empty());
    CHECK(rig.received.size() == 3);
}

TEST_CASE("UCS denial drops queued work and requires fresh credentials before another attempt") {
    UcsRig rig;
    REQUIRE(rig.start());
    CHECK(rig.chat.send_command("join stale"));
    rig.peer.send_reliable(buddy_reply("Stale"));
    rig.peer.send_reliable(AppPacket(0x01, {std::byte{0}}));
    REQUIRE(rig.until([&] { return rig.chat.failed(); }));
    CHECK_FALSE(rig.chat.connected());
    CHECK(rig.chat.error().find("refused") != std::string::npos);
    auto events = rig.events();
    REQUIRE(events.size() == 1);
    CHECK(events.front().kind == ChatServerEvent::Kind::Disconnected);
    rig.clock.advance(1min);
    rig.step();
    CHECK(rig.peer.sessions() == 1);
    CHECK(rig.received.size() == 1);
    rig.chat.connect(identity(rig.peer.port()));
    REQUIRE(rig.until([&] { return rig.peer.sessions() == 2 && rig.received.size() == 2; }));
    REQUIRE(rig.authenticate());
    CHECK(rig.received.size() == 2); // the refused attempt's command is gone
    CHECK(rig.chat.error().empty());
}

TEST_CASE("UCS link closed before any login reply is a refusal, as stock UCS sends no refusal packet") {
    // EQEmu's UCS answers a bad key by closing the stream (ucs/clientlist.cpp: KeyValid = false, Close()).
    UcsRig rig;
    REQUIRE(rig.start());
    CHECK(rig.chat.send_command("join stale"));
    rig.peer.send_disconnect();
    REQUIRE(rig.until([&] { return rig.chat.failed(); }));
    CHECK(rig.chat.error().find("before answering the login") != std::string::npos);
    auto events = rig.events();
    REQUIRE(events.size() == 1);
    CHECK(events.front().kind == ChatServerEvent::Kind::Disconnected);
    for (int i = 0; i < 20; ++i) {
        rig.clock.advance(1min);
        rig.step();
    }
    CHECK(rig.peer.sessions() == 1);
    CHECK(rig.received.size() == 1);
    rig.chat.connect(identity(rig.peer.port())); // the next OP_SetChatServer2
    REQUIRE(rig.until([&] { return rig.peer.sessions() == 2 && rig.received.size() == 2; }));
    REQUIRE(rig.authenticate());
    CHECK(rig.received.size() == 2);
}

TEST_CASE("UCS automatic retries back off, stop after the limit and restart their count on a login") {
    ManualClock clock;
    clock.hold();
    SoeEndpoint peer(SoeEndpoint::default_params(), 1);
    auto opt = options(clock);
    opt.reconnect_delay = 5s;
    opt.max_reconnect_delay = 15s;
    opt.max_reconnect_attempts = 3;
    ChatServer chat(std::move(opt));
    std::size_t logins = 0;
    auto step = [&] {
        chat.update();
        peer.poll();
        while (auto packet = peer.take())
            if (packet->opcode == 0x01) ++logins;
    };
    chat.connect(identity(peer.port()));
    REQUIRE(pump(step, [&] { return logins == 1; }));
    // Each attempt is acknowledged and never answered: the login timeout fails it with a retry.
    auto expire_and_wait = [&](std::chrono::milliseconds delay) {
        clock.advance(30s);
        step();
        REQUIRE(chat.failed());
        const auto before = peer.sessions();
        clock.advance(delay - 1ms);
        step();
        CHECK(peer.sessions() == before);
        clock.advance(1ms);
        return pump(step, [&] { return peer.sessions() == before + 1 && logins == static_cast<std::size_t>(before + 1); });
    };
    REQUIRE(expire_and_wait(5s));
    REQUIRE(expire_and_wait(10s));
    REQUIRE(expire_and_wait(15s)); // 20 s capped at 15 s
    clock.advance(30s);
    step();
    REQUIRE(chat.failed());
    for (int i = 0; i < 10; ++i) {
        clock.advance(1min);
        step();
    }
    CHECK(peer.sessions() == 4); // three retries, then it waits for new credentials
    chat.connect(identity(peer.port()));
    REQUIRE(pump(step, [&] { return peer.sessions() == 5 && logins == 5; }));
    REQUIRE(expire_and_wait(5s));
    peer.send_reliable(mailbox_reply());
    REQUIRE(pump(step, [&] { return chat.connected(); }));
    peer.send_disconnect(); // after an accepted login: a lost link, retried from the first delay again
    REQUIRE(pump(step, [&] { return chat.failed(); }));
    clock.advance(4999ms);
    step();
    CHECK(peer.sessions() == 6);
    clock.advance(1ms);
    REQUIRE(pump(step, [&] { return peer.sessions() == 7; }));
}

TEST_CASE("UCS failure keeps authenticated events not yet polled and their channel numbers") {
    UcsRig rig;
    REQUIRE(rig.start());
    REQUIRE(rig.authenticate());
    rig.events();
    rig.peer.send_reliable(strings(0x02, {"general"}));
    REQUIRE(rig.until([&] { return rig.chat.channels() == std::vector<std::string>{"general"}; }));
    rig.peer.drop_next_acks(1000);
    CHECK(rig.chat.send_command("join slow"));
    REQUIRE(rig.until([&] { return rig.received.size() == 2; }));
    rig.peer.send_reliable(strings(0x03, {"$SOE.EQ.test.Hero", "SOE.EQ.test.Friend", "a tell", "SPAM:0:"}));
    rig.peer.send_reliable(strings(0x03, {"general", "SOE.EQ.test.Friend", "channel text", "SPAM:0:"}));
    REQUIRE(rig.until([&] { return rig.peer.unacked() == 0; }));
    rig.clock.advance(35001ms);
    rig.peer.send_keepalive();
    rig.step(); // the unacknowledged-command check fails the link in the same update
    REQUIRE(rig.chat.failed());
    auto first = rig.chat.poll();
    REQUIRE(first);
    CHECK(first->kind == ChatServerEvent::Kind::Channels);
    auto tell = rig.chat.poll();
    REQUIRE(tell);
    CHECK(tell->kind == ChatServerEvent::Kind::Message);
    CHECK(tell->text == "a tell");
    auto text = rig.chat.poll();
    REQUIRE(text);
    CHECK(text->text == "channel text");
    CHECK(rig.chat.channels() == std::vector<std::string>{"general"}); // still numbered as /1
    auto gone = rig.chat.poll();
    REQUIRE(gone);
    CHECK(gone->kind == ChatServerEvent::Kind::Disconnected);
    CHECK(rig.chat.channels().empty());
    CHECK_FALSE(rig.chat.poll());
}

TEST_CASE("UCS acknowledged login without a reply expires and retries without stale commands") {
    UcsRig rig;
    REQUIRE(rig.start());
    CHECK(rig.chat.send_mail_command("[mailto old message"));
    rig.clock.advance(29999ms);
    rig.step();
    CHECK_FALSE(rig.chat.failed());
    rig.clock.advance(1ms);
    rig.step();
    CHECK(rig.chat.failed());
    CHECK(rig.chat.error().find("answer the login") != std::string::npos);
    rig.clock.advance(4999ms);
    rig.step();
    CHECK(rig.peer.sessions() == 1);
    rig.clock.advance(1ms);
    REQUIRE(rig.until([&] { return rig.peer.sessions() == 2 && rig.received.size() == 2; }));
    REQUIRE(rig.authenticate());
    CHECK(rig.received.size() == 2);
}

TEST_CASE("UCS unacknowledged commands time out despite incoming keepalives") {
    UcsRig rig;
    REQUIRE(rig.start());
    REQUIRE(rig.authenticate());
    rig.events();
    rig.peer.drop_next_acks(1000);
    CHECK(rig.chat.send_command("join slow"));
    REQUIRE(rig.until([&] { return rig.received.size() == 2; }));
    rig.clock.advance(30s);
    rig.peer.send_keepalive();
    rig.step();
    CHECK_FALSE(rig.chat.failed()); // original's check is strictly greater than 30000
    rig.clock.advance(5001ms);
    rig.peer.send_keepalive();
    rig.step();
    CHECK(rig.chat.failed());
    CHECK(rig.chat.error().find("acknowledge reliable") != std::string::npos);
    CHECK(rig.chat.channels().empty());
}

TEST_CASE("UCS link that goes silent ends after 60 s and is retried, with nothing reliable in flight") {
    UcsRig rig;
    REQUIRE(rig.start());
    REQUIRE(rig.authenticate());
    rig.events();
    // A server that keeps sending its keepalives keeps an idle chat link up.
    for (int i = 0; i < 3; ++i) {
        rig.clock.advance(50s);
        rig.peer.send_keepalive();
        rig.step();
        REQUIRE(rig.chat.connected());
    }
    // Then nothing more comes (the server dropped the session, or the way back is gone). The client sends only its
    // unreliable keepalives, so no unacknowledged data ever ages.
    rig.clock.advance(59999ms);
    rig.step();
    CHECK(rig.chat.connected());
    CHECK(rig.peer.unacked() == 0);
    rig.clock.advance(1ms);
    rig.step();
    REQUIRE(rig.chat.failed());
    CHECK(rig.chat.error().find("nothing received") != std::string::npos);
    bool disconnected = false;
    for (auto& e : rig.events()) disconnected |= e.kind == ChatServerEvent::Kind::Disconnected;
    CHECK(disconnected);
    rig.clock.advance(4999ms);
    rig.step();
    CHECK(rig.peer.sessions() == 1);
    rig.clock.advance(1ms);
    REQUIRE(rig.until([&] { return rig.peer.sessions() == 2 && rig.received.size() == 2; }));
    CHECK(rig.received.back().opcode == 0x01); // a fresh login
    REQUIRE(rig.authenticate());
}

TEST_CASE("UCS link deaf both ways is retried on a new socket") {
    UcsRig rig;
    REQUIRE(rig.start());
    REQUIRE(rig.authenticate());
    rig.events();
    rig.chat.simulate_link_loss();
    rig.peer.send_keepalive(); // never heard
    rig.clock.advance(60s);
    rig.step();
    REQUIRE(rig.chat.failed());
    rig.clock.advance(5s);
    REQUIRE(rig.until([&] { return rig.peer.sessions() == 2 && rig.received.size() == 2; }));
    REQUIRE(rig.authenticate());
    CHECK(rig.chat.send_command("join back"));
    REQUIRE(rig.until([&] { return rig.received.size() == 3; }));
    CHECK(raw_text(rig.received.back()).find("join back") != std::string::npos);
}

TEST_CASE("UCS socket closed under the link fails at once and is retried") {
    UcsRig rig;
    REQUIRE(rig.start());
    REQUIRE(rig.authenticate());
    rig.events();
    rig.chat.simulate_socket_loss();
    CHECK(rig.chat.send_command("join lost")); // queued on the session, whose sends now fail
    rig.step();
    REQUIRE(rig.chat.failed());
    CHECK(rig.chat.error().find("socket was closed") != std::string::npos);
    rig.clock.advance(5s);
    REQUIRE(rig.until([&] { return rig.peer.sessions() == 2 && rig.received.size() == 2; }));
    REQUIRE(rig.authenticate());
    CHECK(rig.received.size() == 2); // the command sent on the lost link is not replayed
}

TEST_CASE("UCS queues are bounded and disconnect discards pending data even during DNS") {
    UcsRig rig;
    rig.chat.connect(identity(rig.peer.port()));
    int accepted = 0;
    for (int i = 0; i < 200; ++i)
        if (rig.chat.send_command("join test")) ++accepted;
    CHECK(accepted == 128);
    rig.chat.disconnect();
    CHECK(rig.chat.failed());
    CHECK_FALSE(rig.chat.resolving());
    CHECK_FALSE(rig.chat.send_command("join closed"));
    rig.chat.connect(identity(rig.peer.port()));
    CHECK(rig.chat.send_mail_command(std::string(200000, 'a')));
    CHECK_FALSE(rig.chat.send_mail_command(std::string(200000, 'b')));
    CHECK_FALSE(rig.chat.send_command(std::string("bad\0tail", 8)));
    rig.chat.disconnect();
    REQUIRE(rig.start());
    REQUIRE(rig.authenticate());
    CHECK(rig.received.size() == 1);
}

TEST_CASE("UCS excessive events before login fail without exposing untrusted friend state") {
    UcsRig rig;
    REQUIRE(rig.start());
    for (int i = 0; i < 257; ++i) rig.peer.send_reliable(buddy_reply("Friend"));
    REQUIRE(rig.until([&] { return rig.chat.failed(); }));
    auto events = rig.events();
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == ChatServerEvent::Kind::Disconnected);
    CHECK(rig.chat.error().find("before the login") != std::string::npos);
}

TEST_CASE("UCS pre-login byte limit rejects one large event independently of its count limit") {
    ManualClock clock;
    clock.hold();
    SoeEndpoint peer(SoeEndpoint::default_params(), 1);
    auto opt = options(clock);
    opt.max_before_login_bytes = 256;
    ChatServer chat(std::move(opt));
    chat.connect(identity(peer.port()));
    auto step = [&] { chat.update(); peer.poll(); };
    REQUIRE(pump(step, [&] { return !peer.inbox.empty(); }));
    peer.send_reliable(buddy_reply(std::string(256, 'x')));
    REQUIRE(pump(step, [&] { return chat.failed(); }));
    CHECK(chat.error().find("before the login") != std::string::npos);
    REQUIRE(chat.poll());
    CHECK_FALSE(chat.poll());
}

TEST_CASE("UCS events after the login wait in the session while the event queue is full, and none is lost") {
    for (bool by_bytes : {false, true}) {
        CAPTURE(by_bytes);
        ManualClock clock;
        clock.hold();
        SoeEndpoint peer(SoeEndpoint::default_params(), 1);
        auto opt = options(clock);
        if (by_bytes) opt.max_event_bytes = 1; // one event at a time: the limit is checked before each packet
        else opt.max_events = 3;
        const std::size_t per_update = by_bytes ? 1 : 3;
        ChatServer chat(std::move(opt));
        chat.connect(identity(peer.port()));
        auto step = [&] { chat.update(); peer.poll(); };
        REQUIRE(pump(step, [&] { return !peer.inbox.empty(); }));
        peer.send_reliable(mailbox_reply());
        REQUIRE(pump(step, [&] { return chat.connected(); }));
        while (chat.poll()) {}
        for (int i = 0; i < 7; ++i)
            peer.send_reliable(strings(0x03, {"$SOE.EQ.test.Hero", "SOE.EQ.test.Friend", std::to_string(i), "SPAM:0:"}));
        REQUIRE(pump(step, [&] { return peer.unacked() == 0; }));
        for (int i = 0; i < 5; ++i) step(); // nothing polled: the queue stays at its limit
        std::vector<std::string> texts;
        while (true) {
            std::size_t got = 0;
            while (auto e = chat.poll()) {
                REQUIRE(e->kind == ChatServerEvent::Kind::Message);
                texts.push_back(e->text);
                ++got;
            }
            CHECK(got <= per_update);
            if (texts.size() == got) CHECK(got == per_update); // the first round fills the queue to its limit
            if (texts.size() >= 7 || got == 0) break;
            step();
        }
        CHECK(texts == std::vector<std::string>{"0", "1", "2", "3", "4", "5", "6"});
        CHECK(chat.connected());
    }
}

TEST_CASE("UCS late replies from an abandoned endpoint cannot authenticate its replacement") {
    UcsRig rig;
    REQUIRE(rig.start());
    CHECK(rig.chat.send_command("join abandoned"));
    SoeEndpoint next(SoeEndpoint::default_params(), 1);
    rig.chat.connect(identity(next.port()));
    rig.peer.send_reliable(mailbox_reply());
    std::vector<AppPacket> next_received;
    auto step = [&] {
        rig.chat.update();
        rig.peer.poll();
        next.poll();
        while (auto packet = next.take()) next_received.push_back(std::move(*packet));
    };
    REQUIRE(pump(step, [&] { return !next_received.empty(); }));
    CHECK_FALSE(rig.chat.connected());
    next.send_reliable(mailbox_reply("SOE.EQ.test.Hero", 1));
    REQUIRE(pump(step, [&] { return rig.chat.connected(); }));
    CHECK(next_received.size() == 1);
    auto events = rig.events();
    REQUIRE(events.size() == 1);
    CHECK(events.front().fields == std::vector<std::string>{"SOE.EQ.test.Hero"});
}

TEST_CASE("UCS can refresh a key only after login and for the same endpoint and identity") {
    UcsRig rig;
    REQUIRE(rig.start());
    auto info = identity(rig.peer.port());
    CHECK(rig.chat.keep_connection(info)); // duplicate while waiting for the login reply
    info.mail_key = "87654321";
    CHECK_FALSE(rig.chat.keep_connection(info));
    REQUIRE(rig.authenticate());
    SUBCASE("different host") { info.host = "localhost"; }
    SUBCASE("different port") { info.port = info.port == 1 ? 2 : 1; }
    SUBCASE("different world") { info.server_short_name = "other"; }
    SUBCASE("different character") { info.character = "Alt"; }
    SUBCASE("different connection type") { info.connection_type = 'C'; }
    CHECK_FALSE(rig.chat.keep_connection(info));
}

TEST_CASE("UCS zoning keeps manual and saved channels when world rotates the chat key") {
    ManualClock clock;
    clock.hold();
    plugin::Hooks hooks;
    auto options = quick_options();
    options.session.clock = clock.source();
    options.hooks = &hooks;
    auto config = MockConfig::standard();
    config.send_chat_server = true;
    Rig rig(std::move(config), options);
    rig.conn.set_ui_ini([](std::string_view section, std::string_view key) -> std::optional<std::string> {
        if (section == "ChatManager" && key == "ChannelAutoJoin") return "General";
        return std::nullopt;
    }, {});
    auto& peer = rig.server.ucs;
    auto& sent = rig.server.ucs_log;
    const auto login = [&](std::string_view key) {
        REQUIRE(rig.until([&] { return !sent.empty(); }));
        REQUIRE(sent.front().opcode == 0x01);
        CHECK(sent.front().data == strings(0x01, {"", "SOE.EQ.mock.Gennro", key}).data);
        peer.send_reliable(mailbox_reply("SOE.EQ.mock.Gennro", 1));
        REQUIRE(rig.until([&] { return sent.size() >= 3; })); // login, mail forwarding, autojoin
        CHECK(sent[2].data == strings(0x02, {"", "join General"}).data);
        peer.send_reliable(strings(0x02, {"General"}));
        REQUIRE(rig.until([&] { return rig.conn.chat_channels() == std::vector<std::string>{"General"}; }));
    };
    const auto check_no_more_joins = [&] {
        rig.conn.send_command("/list"); // reliable marker after any extra join
        REQUIRE(rig.until([&] { return sent.size() >= 4; }));
        CHECK(sent[3].data == strings(0x02, {";list", ""}).data);
    };
    REQUIRE(rig.to_zone());
    login("U12345678");
    rig.conn.send_command("/join Trade");
    REQUIRE(rig.until([&] {
        return std::any_of(rig.server.zone_log.begin(), rig.server.zone_log.end(), [](const AppPacket& p) {
            if (p.opcode != to_wire(Op::ChannelMessage)) return false;
            const auto message = decode_channel_message(p);
            return message && message->channel == 20 && message->message == "[join Trade";
        });
    }));
    peer.send_reliable(strings(0x02, {"General,Trade"}));
    const std::vector<std::string> joined{"General", "Trade"};
    REQUIRE(rig.until([&] { return rig.conn.chat_channels() == joined; }));

    // The mock normally repeats the original key on every world entry.
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::World, plugin::Direction::In, to_wire(Op::SetChatServer2),
                    [&](AppPacket& p) {
                        p = strings(p.opcode, {"127.0.0.1," + std::to_string(peer.port()) + ",mock.Gennro,U87654321"});
                        return plugin::Flow::Continue;
                    });
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(rig.until([&] { return rig.server.zone_entries == 2 && rig.conn.state() == ConnectionState::InZone; }));
    REQUIRE(rig.conn.chat_server_connected());
    CHECK(rig.conn.chat_channels() == joined);
    check_no_more_joins();
    CHECK(peer.sessions() == 1);

    // A real link loss still needs the latest key and only the saved autojoin.
    peer.send_disconnect();
    REQUIRE(rig.until([&] { return !rig.conn.chat_server_connected() && rig.conn.chat_channels().empty(); }));
    sent.clear();
    clock.advance(5s);
    login("U87654321");
    check_no_more_joins();
    CHECK(peer.sessions() == 2);
}

TEST_CASE("UCS add-ons: two stock UCS sessions exchange a request and reply across zones without hailstone.cfg") {
    // Each rig has its own UDP session. The mock UCS forwards the actual message bytes from one
    // session to the other and supplies the sending character, just as it does for ordinary chat.
    struct Player {
        ManualClock clock;
        plugin::Hooks hooks;
        std::unique_ptr<Rig> rig;
        std::string name;
        std::vector<std::string> inbox;

        void connect(const std::string& character, std::uint16_t zone) {
            name = character;
            auto options = quick_options();
            clock.hold();
            options.session.clock = clock.source();
            options.hooks = &hooks;
            auto config = MockConfig::standard();
            config.send_chat_server = true;
            config.characters.front().name = character;
            config.characters.front().zone_id = zone;
            rig = std::make_unique<Rig>(std::move(config), options);
            hooks.on_ucs(hooks.new_owner("peer"), [this](auto from, auto topic, auto payload) {
                inbox.push_back(std::string(from) + "/" + std::string(topic) + "/" + std::string(payload));
            }, "Raid42");
            REQUIRE(rig->to_zone(name));
            const auto& rules = rig->conn.server_rules();
            CHECK_FALSE((rules && rules->configured));
            REQUIRE(rig->until([&] { return !rig->server.ucs_log.empty(); }));
            rig->server.ucs.send_reliable(mailbox_reply("SOE.EQ.mock." + name, 1));
            REQUIRE(rig->until([&] { return rig->server.ucs_log.size() >= 3; }));
            CHECK(rig->server.ucs_log[2].data == strings(0x02, {"", "join Raid42"}).data);
            rig->server.ucs.send_reliable(strings(0x02, {"Raid42"}));
            REQUIRE(rig->until([&] { return rig->conn.ucs_status("Raid42") == "ready"; }));
            rig->chat();
        }

        void send_to(Player& other, std::string_view payload) {
            auto& sent = rig->server.ucs_log;
            const auto index = sent.size();
            REQUIRE(rig->conn.ucs_send("demo", payload, "Raid42").empty());
            REQUIRE(rig->until([&] { return sent.size() > index; }));
            REQUIRE(sent[index].opcode == 0x02);
            ByteReader command(sent[index].data);
            REQUIRE(command.le<std::uint8_t>() == 0);
            const auto text = command.cstring();
            const std::string target = "#Raid42 ";
            REQUIRE(text.starts_with(target));
            const auto before = other.inbox.size();
            other.rig->server.ucs.send_reliable(strings(0x03,
                {"Raid42", "mock." + name, text.substr(target.size()), "SPAM:0:"}));
            REQUIRE(other.rig->until([&] { return other.inbox.size() == before + 1; }));
            CHECK(other.inbox.back() == name + "/demo/" + std::string(payload));
        }
    };
    Player first, second;
    first.connect("Aldren", 2);
    second.connect("Mira", 1);
    SUBCASE("ordinary request and reply") {
        first.send_to(second, "ready?");
        second.send_to(first, "ready");
    }
    SUBCASE("a four-part share fits a player limit of four") {
        first.rig->conn.set_addon_ucs_settings({4});
        for (int i = 1; i <= 4; ++i) first.send_to(second, "part " + std::to_string(i));
        CHECK(first.rig->conn.ucs_send("other", "over", "Raid42") == "rate limited");
    }
    SUBCASE("a coordinator checks in every five seconds for 75 seconds on a higher allowance") {
        first.rig->conn.set_addon_ucs_settings({120});
        first.send_to(second, "plan");
        first.send_to(second, "permissions");
        for (int i = 1; i <= 15; ++i) {
            first.clock.advance(5s);
            second.clock.advance(5s);
            first.send_to(second, "check in " + std::to_string(i));
        }
    }
    CHECK(first.rig->chat().empty());
    CHECK(second.rig->chat().empty());
}

TEST_CASE("UCS add-ons: the player's setting controls automatic membership, delivery and the shared send limit") {
    ManualClock clock;
    clock.hold();
    plugin::Hooks hooks;
    auto options = quick_options();
    options.session.clock = clock.source();
    options.hooks = &hooks;
    auto config = MockConfig::standard();
    config.send_chat_server = true;
    struct Provider final : game::ServerExtension {
        std::uint32_t requested = 1000;
        std::uint32_t addon_ucs_per_minute(const GameConnection&) const override { return requested; }
    };
    const auto provider = std::make_shared<Provider>();
    options.plugins = provider;
    Rig rig(std::move(config), options);
    auto& conn = rig.conn;
    auto& peer = rig.server.ucs;
    auto& sent = rig.server.ucs_log;
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app) << "6723 Channel %1 %2: %3\n";
    conn.reload_game_files();
    int received = 0;
    const auto listen = [&](auto, auto, auto) { ++received; };
    hooks.on_ucs(hooks.new_owner("auto"), listen, "Raid42");
    hooks.on_ucs(hooks.new_owner("manual"), listen, "General", true);
    conn.set_addon_ucs_settings({0});
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return !sent.empty(); }));
    const auto login = [&] {
        peer.send_reliable(mailbox_reply("SOE.EQ.mock.Gennro", 1));
        peer.send_reliable(strings(0x02, {"General"}));
        REQUIRE(rig.until([&] { return conn.chat_server_connected() && conn.chat_channels().size() == 1; }));
    };
    login();
    CHECK(conn.ucs_status("Raid42") == "disabled");
    CHECK(conn.ucs_send("demo", "hello", "General", true) == "disabled");
    conn.send_command("/list");
    REQUIRE(rig.until([&] { return sent.size() >= 3; }));
    CHECK(sent[2].data == strings(0x02, {";list", ""}).data); // no automatic join before the list
    rig.chat();
    peer.send_reliable(strings(0x03, {"General", "mock.Mira", "[HS1:demo] hidden", "SPAM:0:"}));
    peer.send_reliable(strings(0x03, {"General", "mock.Mira", "ordinary", "SPAM:0:"}));
    std::vector<ChatEvent> lines;
    REQUIRE(rig.until([&] {
        for (auto& line : rig.chat()) lines.push_back(std::move(line));
        return has_line(lines, "Channel Mira General:1: ordinary");
    }));
    CHECK(lines.size() == 1);
    CHECK(received == 0);
    conn.set_addon_ucs_settings({1});
    REQUIRE(rig.until([&] { return sent.size() >= 4; }));
    CHECK(sent[3].data == strings(0x02, {"", "join Raid42"}).data);
    peer.send_reliable(strings(0x02, {"General,Raid42"}));
    REQUIRE(rig.until([&] { return conn.ucs_status("Raid42") == "ready"; }));
    REQUIRE(conn.ucs_send("demo", "first", "Raid42").empty());
    REQUIRE(rig.until([&] { return sent.size() == 5; }));
    CHECK(conn.ucs_send("other", "second", "General", true) == "rate limited");
    SUBCASE("disabling releases only client-owned rooms, and player chat always gets through") {
        conn.set_addon_ucs_settings({0});
        REQUIRE(rig.until([&] { return sent.size() >= 6; }));
        CHECK(sent[5].data == strings(0x02, {"", "leave Raid42"}).data);
        peer.send_reliable(strings(0x02, {"General"}));
        REQUIRE(rig.until([&] { return conn.chat_channels().size() == 1; }));
        conn.send_command("/1 still here");
        REQUIRE(rig.until([&] {
            return std::any_of(rig.server.zone_log.begin(), rig.server.zone_log.end(), [](const AppPacket& p) {
                if (from_wire(p.opcode) != Op::ChannelMessage) return false;
                const auto chat = decode_channel_message(p);
                return chat && chat->channel == 20 && chat->message == ";1 still here";
            });
        }));
        CHECK(sent.size() == 6);
        conn.set_addon_ucs_settings({2});
        CHECK(conn.ucs_send("demo", "again", "General", true) == "rate limited");
    }
    SUBCASE("a UCS reconnect cannot refill an exhausted limit") {
        peer.send_disconnect();
        REQUIRE(rig.until([&] { return !conn.chat_server_connected() && conn.chat_channels().empty(); }));
        clock.advance(5s);
        REQUIRE(rig.until([&] { return sent.size() >= 6; }));
        login();
        CHECK(conn.ucs_send("demo", "retry", "General", true) == "rate limited");
    }
    SUBCASE("only an unlocked default can follow the active server's request") {
        conn.set_addon_ucs_settings({std::nullopt, true});
        REQUIRE(conn.ucs_send("demo", "second", "Raid42").empty());
        REQUIRE(conn.ucs_send("demo", "third", "Raid42").empty());
        CHECK(conn.ucs_send("demo", "locked", "Raid42") == "rate limited");
        conn.set_addon_ucs_settings({3});
        CHECK(conn.ucs_send("demo", "explicit", "Raid42") == "rate limited");
        conn.set_addon_ucs_settings({});
        REQUIRE(conn.ucs_send("demo", "fourth", "Raid42").empty());
        provider->requested = 0;
        CHECK(conn.ucs_send("demo", "withdrawn", "Raid42") == "rate limited");
        provider->requested = 1001;
        CHECK(conn.ucs_send("demo", "invalid", "Raid42") == "rate limited");
        provider->requested = 1;
        conn.set_addon_ucs_settings({5});
        REQUIRE(conn.ucs_send("demo", "fifth", "Raid42").empty());
        provider->requested = 1000;
        CHECK(conn.ucs_send("demo", "fixed", "Raid42") == "rate limited");
    }
    SUBCASE("malformed values pin the stock allowance and an automatic limit wraps at 1000") {
        conn.set_addon_ucs_settings({-1});
        CHECK(conn.ucs_send("demo", "second", "Raid42").empty());
        CHECK(conn.ucs_send("demo", "third", "Raid42").empty());
        CHECK(conn.ucs_send("demo", "fourth", "Raid42") == "rate limited");
        conn.set_addon_ucs_settings({1001});
        CHECK(conn.ucs_send("demo", "fourth", "Raid42") == "rate limited");
        conn.set_addon_ucs_settings({});
        rig.server.zone.send_reliable(strings(net::kOpChatBlockOn, {"Gennro"}));
        REQUIRE(rig.until([&] { return conn.chat_blocked(); }));
        CHECK(conn.ucs_send("demo", "muted", "Raid42") == "chat blocked");
        rig.server.zone.send_reliable(strings(net::kOpChatBlockOff, {"Gennro"}));
        REQUIRE(rig.until([&] { return !conn.chat_blocked(); }));
        clock.advance(1s);
        // Keep the transport alive while crossing the first three messages' expiry.
        peer.send_reliable(strings(0x02, {"General,Raid42,Trade"}));
        REQUIRE(rig.until([&] { return conn.chat_channels().size() == 3; }));
        for (int i = 3; i < 1000; ++i) {
            REQUIRE(conn.ucs_send("demo", "more", "Raid42").empty());
            if ((i + 1) % 50 == 0)
                REQUIRE(rig.until([&] { return sent.size() >= static_cast<std::size_t>(i + 5); }));
        }
        CHECK(conn.ucs_send("other", "over", "Raid42") == "rate limited");
        clock.advance(58999ms);
        CHECK(conn.ucs_send("other", "early", "Raid42") == "rate limited");
        clock.advance(1ms);
        for (int i = 0; i < 3; ++i) REQUIRE(conn.ucs_send("demo", "expired", "Raid42").empty());
        CHECK(conn.ucs_send("demo", "fourth", "Raid42") == "rate limited");
        conn.set_addon_ucs_settings({1});
        CHECK(conn.ucs_send("demo", "lower", "Raid42") == "rate limited");
    }
}

TEST_CASE("UCS add-ons: shared channel delivery, chat isolation and teardown") {
    ManualClock clock;
    clock.hold();
    plugin::Hooks hooks;
    auto options = quick_options();
    options.session.clock = clock.source();
    options.hooks = &hooks;
    auto config = MockConfig::standard();
    config.send_chat_server = true;
    Rig rig(std::move(config), options);
    bool autojoin = false;
    bool expired = false, manual = false, player_chat = false;
    SUBCASE("ordinary delivery") {}
    SUBCASE("a late list cannot grant ownership") { expired = true; }
    SUBCASE("a manual join wins while an automatic join is pending") { manual = true; }
    SUBCASE("player chat counts against add-on sends") { player_chat = true; }
    SUBCASE("a player's autojoin takes priority and survives unloading") {
        autojoin = true;
        rig.conn.set_ui_ini([](std::string_view section, std::string_view key) -> std::optional<std::string> {
            if (section == "ChatManager" && key == "ChannelAutoJoin") return "General,HSAddons";
            return std::nullopt;
        }, {});
    }
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app) << "6723 Channel %1 %2: %3\n";
    rig.conn.reload_game_files();
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return !rig.server.ucs_log.empty(); }));
    const auto owner = hooks.new_owner("healers");
    std::vector<std::string> messages;
    const auto listen = [&] {
        hooks.on_ucs(owner, [&](std::string_view sender, std::string_view topic, std::string_view body) {
            messages.push_back(std::string(sender) + "/" + std::string(topic) + "/" + std::string(body));
        });
    };
    listen();
    CHECK(rig.conn.ucs_status() == "offline");
    CHECK(rig.conn.ucs_status("A,B") == "invalid channel");
    CHECK(rig.conn.ucs_send("test", "hello", "A:pass") == "invalid channel");
    auto& peer = rig.server.ucs;
    peer.send_reliable(mailbox_reply("SOE.EQ.mock.Gennro", 1));
    auto& sent = rig.server.ucs_log;
    // Login, the normal mailbox forwarding preference, then the channel join.
    REQUIRE(rig.until([&] { return sent.size() >= 3; }));
    if (autojoin) {
        CHECK(sent[2].data == strings(0x02, {"", "join General,HSAddons"}).data);
        peer.send_reliable(strings(0x02, {"General,HSAddons"}));
        REQUIRE(rig.until([&] { return rig.conn.ucs_status() == "ready"; }));
        hooks.remove_ucs(owner);
        rig.step();
        rig.conn.send_command("/list");
        REQUIRE(rig.until([&] { return sent.size() >= 4; }));
        CHECK(sent[3].data == strings(0x02, {";list", ""}).data);
        return;
    }
    CHECK(sent.back().data == strings(0x02, {"", "join HSAddons"}).data);
    CHECK(rig.conn.ucs_send("test", "hello") == "joining");
    if (expired) {
        clock.advance(std::chrono::seconds(10));
        CHECK(rig.conn.ucs_status() == "unavailable");
    }
    if (manual) rig.conn.send_command("/join General,hsaddons:example");
    const auto channels = [&](const std::string& list) {
        peer.send_reliable(strings(0x02, {list}));
    };
    if (expired || manual) {
        channels("General,HSAddons");
        REQUIRE(rig.until([&] { return rig.conn.ucs_status() == "ready"; }));
        rig.chat();
        peer.send_reliable(strings(0x04, {"HSAddons", "mock.Mira"}));
        peer.send_reliable(strings(0x05, {"HSAddons", "mock.Mira"}));
        std::vector<net::ChatEvent> notices;
        REQUIRE(rig.until([&] {
            for (auto& line : rig.chat()) notices.push_back(std::move(line));
            return notices.size() >= 2;
        }));
        CHECK(has_line(notices, "Mira has entered channel HSAddons."));
        CHECK(has_line(notices, "Mira has left channel HSAddons."));
        hooks.remove_ucs(owner);
        rig.step();
        rig.conn.send_command("/list");
        REQUIRE(rig.until([&] { return sent.size() >= 4; }));
        CHECK(sent[3].data == strings(0x02, {";list", ""}).data);
        return;
    }
    channels("One,Two,Three,Four,Five,Six,Seven,Eight,Nine,Ten");
    REQUIRE(rig.until([&] { return rig.conn.ucs_status() == "full"; }));
    CHECK(sent.size() == 3);
    channels("General,HSADDONS");
    REQUIRE(rig.until([&] { return rig.conn.ucs_status() == "ready"; }));
    if (player_chat) {
        rig.conn.send_command("/1 first");
        rig.conn.send_command("/chat #General second");
        CHECK(rig.conn.ucs_send("a", "third").empty());
        CHECK(rig.conn.ucs_send("a", "reserved") == "rate limited");
        return;
    }
    rig.server.zone.send_reliable(strings(net::kOpChatBlockOn, {"Gennro"}));
    REQUIRE(rig.until([&] { return rig.conn.chat_blocked(); }));
    CHECK(rig.conn.ucs_send("test", "muted") == "chat blocked");
    rig.server.zone.send_reliable(strings(net::kOpChatBlockOff, {"Gennro"}));
    REQUIRE(rig.until([&] { return !rig.conn.chat_blocked(); }));
    CHECK(rig.conn.ucs_send("BAD", "a") == "invalid topic");
    CHECK(rig.conn.ucs_send("a", "x\ny") == "invalid payload");
    CHECK_FALSE(net::ucs_topic_ok(std::string(33, 'a')));
    CHECK_FALSE(net::ucs_topic_ok("x] y"));
    CHECK_FALSE(net::ucs_payload_ok(std::string(181, 'x')));
    CHECK_FALSE(net::ucs_payload_ok(std::string("a\0b", 3)));
    CHECK(rig.conn.ucs_send("heals.v1", "50% %T").empty());
    REQUIRE(rig.until([&] { return sent.size() == 4; }));
    CHECK(sent.back().data == strings(0x02, {"", "#HSAddons [HS1:heals.v1] 50% %T"}).data);
    CHECK(rig.conn.ucs_send("a", "one").empty());
    CHECK(rig.conn.ucs_send("b", "two").empty());
    CHECK(rig.conn.ucs_send("c", "three") == "rate limited");
    for (int second = 1; second < 60; ++second) {
        clock.advance(std::chrono::seconds(1));
        CHECK(rig.conn.ucs_send("c", "still blocked") == "rate limited");
        if (second == 30) {
            // Keep the mock link alive past the UCS idle timeout.
            channels("General,HSAddons,Trade");
            REQUIRE(rig.until([&] { return rig.conn.chat_channels().size() == 3; }));
        }
    }
    clock.advance(std::chrono::seconds(1));
    CHECK(rig.conn.ucs_send("c", std::string(180, 'x')).empty());
    std::vector<std::string> visible;
    hooks.on_chat(owner, [&](plugin::ChatLine& line) {
        visible.push_back(line.text);
        return plugin::Flow::Continue;
    });
    rig.chat();
    const auto message = [&](std::string channel, std::string from, std::string body) {
        peer.send_reliable(strings(0x03, {channel, from, body, "SPAM:0:"}));
    };
    message("HSAddons", "mock.Gennro", "[HS1:heals.v1] own echo");
    message("HSAddons", "other.Healer", "[HS1:heals.v1] wrong world");
    message("HSAddons", "mock.Healer", "[HS1:BAD] broken");
    message("HSAddons", "mock.Healer", "[HS1:heals.v1] invalid\nbody");
    message("hsaddons", "mock.Healer", "[HS1:heals.v1] 50% %T");
    message("HSAddons", "mock.Healer", "ordinary speech");
    message("General", "mock.Healer", "[HS1:heals.v1] other channel");
    REQUIRE(rig.until([&] { return visible.size() >= 2; }));
    REQUIRE(messages.size() == 1);
    CHECK(messages[0] == "Healer/heals.v1/50% %T");
    CHECK(visible[0].find("ordinary speech") != std::string::npos);
    CHECK(visible[1].find("other channel") != std::string::npos);
    CHECK(rig.chat().size() == 2);
    hooks.remove_ucs(owner);
    REQUIRE(rig.until([&] { return sent.size() == 8; }));
    CHECK(sent.back().data == strings(0x02, {"", "leave HSAddons"}).data);
    CHECK(rig.conn.ucs_status() == "idle");
    channels("General");
    REQUIRE(rig.until([&] { return rig.conn.chat_channels().size() == 1; }));
    channels("HSAddons,General");
    REQUIRE(rig.until([&] { return rig.conn.chat_channels().size() == 2; }));
    listen();
    CHECK(rig.conn.ucs_status() == "ready");
    rig.step();
    hooks.remove_ucs(owner);
    rig.step();
    CHECK(sent.size() == 8);
    // The player owns this membership now. No subscription means no chat filtering.
    message("HSAddons", "mock.Healer", "[HS1:heals.v1] unselected");
    REQUIRE(rig.until([&] { return visible.size() >= 3; }));
    CHECK(visible.back().find("unselected") != std::string::npos);
    CHECK(messages.size() == 1);
}

TEST_CASE("UCS add-ons: quiet membership is shared by name and independent across channels") {
    ManualClock clock;
    clock.hold();
    plugin::Hooks hooks;
    auto options = quick_options();
    options.session.clock = clock.source();
    options.hooks = &hooks;
    auto config = MockConfig::standard();
    config.send_chat_server = true;
    Rig rig(std::move(config), options);
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return !rig.server.ucs_log.empty(); }));
    auto& peer = rig.server.ucs;
    const auto audio = hooks.new_owner("notifications"), raid = hooks.new_owner("chain");
    const auto other = hooks.new_owner("another"), manual = hooks.new_owner("manual");
    std::vector<std::string> inbox;
    const auto listen = [&](plugin::Hooks::Owner id, const char* channel, bool joined_only = false) {
        hooks.on_ucs(id, [&, id](auto, auto, auto payload) {
            inbox.emplace_back(hooks.owner_name(id) + "/" + std::string(payload));
        }, channel, joined_only);
    };
    listen(raid, "Raid42");
    listen(audio, "RAID42");
    listen(other, "Guild7");
    listen(manual, "Friends", true);
    const auto command = [&](std::size_t index, const char* expected) {
        REQUIRE(rig.until([&] { return rig.server.ucs_log.size() > index; }));
        CHECK(rig.server.ucs_log[index].data == strings(0x02, {"", expected}).data);
    };
    const auto list = [&](std::string names, std::string summary) {
        peer.send_reliable(strings(0x02, {names}));
        peer.send_reliable(strings(0x03, {"", "", summary}));
    };
    const auto send = [&](std::string channel, std::string body) {
        peer.send_reliable(strings(0x03, {channel, "mock.Healer", body}));
    };
    peer.send_reliable(mailbox_reply("SOE.EQ.mock.Gennro", 1));
    command(2, "join Raid42");
    rig.chat();
    CHECK(rig.conn.ucs_status() == "idle");
    CHECK(rig.conn.ucs_status("Friends", true) == "not joined");
    CHECK(rig.conn.ucs_send("demo", "no", "Friends", true) == "not joined");
    list("Raid42", "Channels: 1=Raid42(1)");
    REQUIRE(rig.until([&] { return rig.conn.ucs_status("raid42") == "ready"; }));
    clock.advance(std::chrono::seconds(1));
    command(3, "join Guild7");
    list("Raid42,Guild7", "Channels: 1=Raid42(1),2=Guild7(1)");
    peer.send_reliable(strings(0x04, {"Raid42", "mock.Mira"}));
    peer.send_reliable(strings(0x05, {"Raid42", "mock.Mira"}));
    send("Raid42", "[HS1:demo] first");
    send("Guild7", "[HS1:demo] second");
    REQUIRE(rig.until([&] { return inbox.size() == 3; }));
    CHECK(inbox[0] == "chain/first");
    CHECK(inbox[1] == "notifications/first");
    CHECK(inbox[2] == "another/second");
    CHECK(rig.chat().empty());
    hooks.remove(raid);
    rig.step();
    REQUIRE(rig.conn.ucs_send("demo", "still here", "RAID42").empty());
    command(4, "#RAID42 [HS1:demo] still here");
    hooks.remove(audio);
    command(5, "leave Raid42");
    send("Raid42", "[HS1:demo] delayed echo");
    list("Guild7", "Channels: 1=Guild7(1)");
    send("Guild7", "[HS1:demo] still listening");
    REQUIRE(rig.until([&] { return inbox.size() == 4; }));
    CHECK(inbox.back() == "another/still listening");
    CHECK(rig.chat().empty());
    hooks.remove(other);
    command(6, "leave Guild7");
    list("", "You are not on any channels.");
    // A player-managed membership and an explicit list response remain visible.
    list("Friends", "Channels: 1=Friends(2)");
    send("Friends", "[HS1:demo] hello");
    REQUIRE(rig.until([&] { return inbox.size() == 5; }));
    CHECK(inbox.back() == "manual/hello");
    CHECK(rig.conn.ucs_status("Friends", true) == "ready");
    const auto chat = rig.chat();
    REQUIRE(chat.size() == 1);
    CHECK(chat[0].text == "Channels: 1=Friends(2)");
    hooks.remove(manual);
    clock.advance(std::chrono::seconds(2));
    rig.step();
    rig.conn.send_command("/list");
    REQUIRE(rig.until([&] { return rig.server.ucs_log.size() >= 8; }));
    CHECK(rig.server.ucs_log[7].data == strings(0x02, {";list", ""}).data);
}

TEST_CASE("UCS chat displays literal percents and escapes them in replies") {
    auto config = MockConfig::standard();
    config.send_chat_server = true;
    Rig rig(std::move(config));
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app) << "6721 UCS TELL %1: %2\n"
                                                               << "6723 UCS CHANNEL %1 %2: %3\n"
                                                               << "13974 /tell\n";
    rig.conn.reload_game_files();
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return !rig.server.ucs_log.empty(); }));
    rig.server.ucs.send_reliable(mailbox_reply("SOE.EQ.mock.Gennro", 1));
    rig.server.ucs.send_reliable(strings(0x02, {"general"}));
    REQUIRE(rig.until([&] {
        return rig.conn.chat_server_connected() && rig.conn.chat_channels() == std::vector<std::string>{"general"};
    }));
    rig.conn.set_target(101); // a_rat001
    rig.chat();

    rig.server.ucs.send_reliable(strings(0x03, {"general", "SOE.EQ.mock.Friend", "Use &PCT;T here", "SPAM:0:"}));
    rig.server.ucs.send_reliable(strings(0x03, {"$SOE.EQ.mock.Gennro", "SOE.EQ.mock.Friend", "At 80&PCT;", "SPAM:0:"}));
    REQUIRE(rig.until([&] { return rig.conn.social().last_tell_from == "[Friend"; }));
    const auto lines = rig.chat();
    CHECK(has_line(lines, "UCS CHANNEL Friend general:1: Use %T here"));
    CHECK(has_line(lines, "UCS TELL Friend: At 80%"));

    const auto sent = rig.server.ucs_log.size();
    rig.conn.send_command("/reply %T reached 75%");
    REQUIRE(rig.until([&] { return rig.server.ucs_log.size() > sent; }));
    const auto& reply = rig.server.ucs_log[sent];
    CHECK(reply.opcode == 0x02);
    CHECK(reply.data == strings(0x02, {";tell Friend a rat reached 75&PCT;", ""}).data);
}

TEST_CASE("UCS mail: Empty Trash confirms the mailbox and the exact message set, including hidden rows") {
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> imgui{ImGui::CreateContext(), ImGui::DestroyContext};
    auto config = MockConfig::standard();
    config.send_chat_server = true;
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return !rig.server.ucs_log.empty(); }));
    rig.server.ucs.send_reliable(mailbox_reply());
    REQUIRE(rig.until([&] { return rig.conn.mail().mailboxes.size() == 2; }));
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &rig.conn;
    host.game = &rig.game;
    app::UiApi api(host);
    rig.conn.mail_open();
    auto& peer = rig.server.ucs;
    peer.send_reliable(strings(0x0d, {"0", "0", "1", "3"}));
    peer.send_reliable(strings(0x0e, {"0", "0", "0", "41", "1700000000", "4", "Friend", "Visible"}));
    peer.send_reliable(strings(0x0e, {"0", "0", "1", "42", "1700000000", "4", "Friend", "Hidden"}));
    peer.send_reliable(strings(0x0e, {"0", "0", "2", "43", "1700000000", "3", "Friend", "Inbox"}));
    REQUIRE(rig.until([&] { return rig.conn.mail().headers.size() == 3; }));
    REQUIRE(api.click_child("MailWindow", "ButtonTrashEmpty"));
    REQUIRE(host.client_confirm);
    CHECK(host.client_confirm->text.find("Hero") != std::string::npos);
    CHECK(host.client_confirm->text.find("2 messages") != std::string::npos);
    CHECK(host.client_confirm->focus_cancel);
    app::answer_client_confirm(host, false);
    CHECK(rig.conn.mail().trash().size() == 2);

    REQUIRE(api.click_child("MailWindow", "ButtonTrashEmpty"));
    // Replace a message with another one without changing the count.
    rig.conn.mail_undelete({41});
    rig.conn.mail_delete({43});
    app::answer_client_confirm(host, true);
    REQUIRE(host.client_confirm);
    CHECK(host.client_confirm->text.find("changed") != std::string::npos);
    CHECK(rig.conn.mail().trash().size() == 2);
    app::answer_client_confirm(host, true);
    CHECK_FALSE(host.client_confirm);
    REQUIRE(rig.conn.mail().headers.size() == 1);
    CHECK(rig.conn.mail().headers.contains(41));
}

TEST_CASE("UCS mail integration authenticates, switches boxes, reads and deletes mail, and retires on loss") {
    auto config = MockConfig::standard();
    config.send_chat_server = true;
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return !rig.server.ucs_log.empty(); }));
    CHECK_FALSE(rig.conn.chat_server_connected());
    CHECK_FALSE(rig.conn.mail_send("Other", "Waiting", "Body"));
    rig.server.ucs.send_reliable(buddy_reply("Friend"));
    auto ignored = strings(0x15, {"SOE.EQ.test.Pest"});
    ignored.data.insert(ignored.data.begin(), std::byte{0});
    rig.server.ucs.send_reliable(ignored);
    rig.server.ucs.send_reliable(mailbox_reply());
    REQUIRE(rig.until([&] { return rig.conn.chat_server_connected() && rig.conn.mail().mailboxes.size() == 2; }));
    CHECK(rig.conn.social().friends == std::vector<std::string>{"Friend"});
    CHECK(rig.conn.social().ignored == std::vector<std::string>{"SOE.EQ.test.Pest"});
    rig.conn.mail_select_mailbox(1);
    rig.server.ucs.send_reliable(strings(0x14, {"1"}));
    REQUIRE(rig.until([&] { return rig.conn.mail().current == 1; }));
    rig.server.ucs.send_reliable(strings(0x0d, {"1", "0", "1", "1"}));
    rig.server.ucs.send_reliable(strings(0x0e, {"1", "0", "0", "42", "1700000000", "2", "SOE.EQ.test.Friend", "Hello"}));
    REQUIRE(rig.until([&] { return rig.conn.mail().headers.contains(42); }));
    CHECK(rig.conn.mail().expected == 1);
    CHECK(rig.conn.mail_request_body(42));
    rig.server.ucs.send_reliable(strings(0x0f, {"1", "42", "Contents", "1", "", "\nTO:SOE.EQ.test.Hero\n"}));
    REQUIRE(rig.until([&] { return rig.conn.mail().headers.at(42).body.has_value(); }));
    CHECK(*rig.conn.mail().headers.at(42).body == "Contents");
    CHECK(rig.conn.mail().headers.at(42).to == "SOE.EQ.test.Hero");
    // A long run of blanks before TO: is cut in one go (it used to be erased a character at a time).
    std::string padded;
    for (int i = 0; i < 100000; ++i) padded += " \n";
    auto& peer = rig.server.ucs;
    REQUIRE(rig.until([&] { return peer.unacked() == 0; }));
    bool drop = false;
    SUBCASE("ordinary loopback delivery") {}
    SUBCASE("a missing fragment is resent") {
        peer.script_outgoing({Fate::Deliver, Fate::Drop});
        drop = true;
    }
    peer.send_reliable(strings(0x0f, {"1", "42", "Again", "1", "", padded + "TO:SOE.EQ.test.Other\n"}));
    // This burst can exceed the loopback receive queue. The mock has no retransmit timer. When the
    // client acknowledges progress, give the remaining pieces another turn, as the server would.
    auto pending = peer.unacked();
    const auto initial = pending;
    REQUIRE(rig.until([&] {
        if (rig.conn.mail().headers.at(42).body == "Again") return true;
        const auto remaining = peer.unacked();
        if (remaining && remaining < pending) {
            pending = remaining;
            peer.resend_unacked();
        }
        return false;
    }));
    if (drop) CHECK(pending < initial);
    CHECK(rig.conn.mail().headers.at(42).body == "Again");
    CHECK(rig.conn.mail().headers.at(42).to == "SOE.EQ.test.Other");
    rig.server.ucs.send_reliable(strings(0x0e, {"oops", "0", "0", "7", "1", "2", "Bad", "Wrong box"}));
    rig.server.ucs.send_reliable(strings(0x0e, {"1", "0", "0", "7oops", "1", "2", "Bad", "Wrong id"}));
    rig.server.ucs.send_reliable(strings(0x02, {"general"})); // marker after the rejected inputs
    REQUIRE(rig.until([&] { return rig.conn.chat_channels() == std::vector<std::string>{"general"}; }));
    CHECK(rig.conn.mail().headers.size() == 1);
    rig.conn.mail_delete({42});
    CHECK(rig.conn.mail().headers.at(42).status == game::MailStatus::Trash);
    rig.conn.mail_delete({42});
    CHECK(rig.conn.mail().headers.empty());
    CHECK(rig.conn.mail_send("Other", "Subject", "Body"));
    rig.server.ucs.send_reliable(strings(0x12, {"1", "", "Subject", "1"}));
    REQUIRE(rig.until([&] { return rig.conn.mail().delivery.size() == 1; }));
    rig.server.ucs.send_disconnect();
    REQUIRE(rig.until([&] { return !rig.conn.chat_server_connected() && rig.conn.mail().mailboxes.empty(); }));
    CHECK(rig.conn.state() == ConnectionState::InZone);
    CHECK(rig.conn.mail().headers.empty());
    CHECK(rig.conn.mail().expected == -1);
    CHECK_FALSE(rig.conn.mail_send("Other", "Offline", "Body"));
    // The original's lists belong to the proxy, which ChatServerGiveTime deletes when its link is down.
    CHECK(rig.conn.social().friends.empty());
    CHECK(rig.conn.social().ignored.empty());
}

TEST_CASE("UCS mail count chat acknowledges an explicit check once and stays quiet for background replies") {
    ManualClock clock;
    clock.hold();
    auto options = quick_options();
    options.session.clock = clock.source();
    auto config = MockConfig::standard();
    config.send_chat_server = true;
    Rig rig(std::move(config), options);
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app) << "4538 Empty mailbox %1.\n"
                                                               << "4539 One message in mailbox %1.\n"
                                                               << "4547 Incoming mail from %1: %2\n";
    rig.conn.reload_game_files();
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return !rig.server.ucs_log.empty(); }));
    rig.server.ucs.send_reliable(mailbox_reply());
    REQUIRE(rig.until([&] { return rig.conn.chat_server_connected() && rig.conn.mail().mailboxes.size() == 2; }));

    const auto send_count = [&](std::string_view box, std::string_view count) {
        rig.server.ucs.send_reliable(strings(0x0d, {box, "25015275", "1", count}));
    };
    const auto flush_ucs = [&](std::string_view marker) {
        rig.server.ucs.send_reliable(strings(0x02, {marker}));
        return rig.until([&] {
            const auto channels = rig.conn.chat_channels();
            return channels.size() == 1 && channels.front() == marker;
        });
    };
    const auto empty_lines = [](const std::vector<ChatEvent>& lines) {
        return std::count_if(lines.begin(), lines.end(),
                             [](const ChatEvent& event) { return event.text == "Empty mailbox Hero."; });
    };

    rig.conn.mail_open();
    rig.server.ucs.send_reliable(strings(0x14, {"0"}));
    const auto native_request = strings(0x02, {";getheaders", ""});
    REQUIRE(rig.until([&] {
        return std::any_of(rig.server.ucs_log.begin(), rig.server.ucs_log.end(), [&](const AppPacket& packet) {
            return packet.opcode == native_request.opcode && packet.data == native_request.data;
        });
    }));
    rig.chat();
    send_count("1", "0");
    send_count("0", "0");
    send_count("0", "0");
    REQUIRE(flush_ucs("after_open"));
    CHECK(empty_lines(rig.chat()) == 1);

    REQUIRE(rig.conn.mail().window_open);
    send_count("0", "0");
    send_count("0", "0");
    send_count("0", "1");
    rig.server.ucs.send_reliable(
        strings(0x0e, {"0", "25015275", "0", "42", "1700000000", "3", "SOE.EQ.test.Friend", "Stored"}));
    REQUIRE(flush_ucs("after_background"));
    const auto background = rig.chat();
    CHECK(empty_lines(background) == 0);
    CHECK_FALSE(has_line(background, "One message in mailbox Hero."));
    CHECK(rig.conn.mail().expected == 1);
    CHECK(rig.conn.mail().headers.contains(42));

    rig.conn.set_client_option_for_session(game::ClientOption::NewMailNotify, 1);
    rig.server.ucs.send_reliable(strings(0x10, {"0", "43", "1700000001", "1", "SOE.EQ.test.Friend", "Fresh"}));
    REQUIRE(flush_ucs("after_new_mail"));
    CHECK(has_line(rig.chat(), "Incoming mail from Friend: Fresh"));
    CHECK(rig.conn.mail().unread);

    const auto raw_requests = [&] {
        return std::count_if(rig.server.zone_log.begin(), rig.server.zone_log.end(), [](const AppPacket& packet) {
            if (from_wire(packet.opcode) != Op::ChannelMessage) return false;
            const auto command = decode_channel_message(packet);
            return command && command->channel == 20 && command->message == "[GeThEaDeRs";
        });
    };
    rig.conn.mail_close();
    rig.conn.send_command("/chat GeThEaDeRs");
    REQUIRE(rig.until([&] { return raw_requests() == 1; }));
    send_count("0", "0");
    send_count("0", "0");
    REQUIRE(flush_ucs("after_raw"));
    CHECK(empty_lines(rig.chat()) == 1);

    rig.conn.send_command("/chat GeThEaDeRs");
    REQUIRE(rig.until([&] { return raw_requests() == 2; }));
    clock.advance(30s + 1ms);
    send_count("0", "0");
    REQUIRE(flush_ucs("after_timeout"));
    CHECK(empty_lines(rig.chat()) == 0);
}
