#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "core/byte_io.h"
#include "mock_server/harness.h"
#include "net/petition_packets.h"
#include "net/soulmark_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

constexpr std::uint32_t kTimeSent = 1'725'000'000;
constexpr std::uint32_t kPetitionId = 39;

AppPacket queue_row(std::int32_t status, std::uint32_t timestamp, std::string_view assignee = "Gennro",
                    std::uint32_t id = kPetitionId, std::uint32_t total = 1) {
    ByteWriter writer;
    writer.le(id);
    writer.le<std::uint32_t>(1);
    writer.le(status);
    writer.le(timestamp);
    writer.fixed_string(status == -1 ? "" : "player_login", 32);
    writer.fixed_string(assignee, 64);
    writer.le(total);
    writer.fixed_string(status == -1 ? "" : "Player", 64);
    writer.le(timestamp);
    return AppPacket(kOpPetitionQueueUpdate, writer.take());
}

AppPacket checkout_reply(std::string_view character = "Player", std::uint32_t timestamp = kTimeSent) {
    ByteWriter writer;
    writer.le(kPetitionId);
    writer.le<std::uint32_t>(1);
    writer.fixed_string("player_login", 32);
    writer.fixed_string("Gennro", 32);
    writer.le<std::uint32_t>(2);
    writer.fixed_string(character, 64);
    writer.zeros(20);
    writer.le<std::uint32_t>(4);
    writer.le(timestamp);
    writer.zeros(4);
    writer.fixed_string("A quest item is missing.", 1024);
    writer.fixed_string("Asked about the last step.", 1024);
    return AppPacket(kOpPetitionCheckout, writer.take());
}

AppPacket checkout_refusal() {
    ByteWriter writer;
    writer.le<std::uint32_t>(0xffffffffu);
    return AppPacket(kOpPetitionCheckout, writer.take());
}

} // namespace

TEST_CASE("petition packet: validate reminder and checkout encodings") {
    ByteWriter writer;
    writer.fixed_string("A quest item is missing.", 25);
    const AppPacket reminder(kOpPetitionReminder, writer.take());
    CHECK(decode_petition_reminder(reminder) == "A quest item is missing.");
    AppPacket truncated = reminder;
    truncated.data.pop_back();
    CHECK_FALSE(decode_petition_reminder(truncated));

    auto reply = checkout_reply();
    REQUIRE(reply.data.size() == 2220);
    auto decoded = decode_petition_checkout(reply);
    REQUIRE(decoded);
    REQUIRE(decoded->detail);
    CHECK(decoded->detail->number == kPetitionId);
    CHECK(decoded->detail->account == "player_login");
    CHECK(decoded->detail->guide == "Gennro");
    CHECK(decoded->detail->character == "Player");
    CHECK(decoded->detail->sent_at == kTimeSent);
    CHECK(decoded->detail->urgency == 1);
    CHECK(decoded->detail->unavailable == 4);
    CHECK(decoded->detail->guide_note == "Asked about the last step.");
    reply.data.resize(4);
    CHECK_FALSE(decode_petition_checkout(reply));
    const auto refused = decode_petition_checkout(checkout_refusal());
    REQUIRE(refused);
    CHECK_FALSE(refused->detail);

    const std::array commands{
        std::pair{PetitionAction::Checkout, kOpPetitionCheckout},
        std::pair{PetitionAction::Uncheckout, kOpPetitionUncheckout},
        std::pair{PetitionAction::Resolve, kOpPetitionResolve},
        std::pair{PetitionAction::Delete, kOpPetitionDelete},
    };
    for (const auto& [action, opcode] : commands) {
        const auto command = encode_petition_action(action, kPetitionId);
        REQUIRE(command);
        CHECK(command->opcode == opcode);
        REQUIRE(command->data.size() == 4);
        ByteReader reader(command->data);
        CHECK(reader.le<std::uint32_t>() == kPetitionId);
    }
    CHECK_FALSE(encode_petition_action(PetitionAction::Checkout, 0));
    CHECK_FALSE(encode_petition_action(PetitionAction::CheckIn, kPetitionId, 3));
    CHECK_FALSE(encode_petition_action(PetitionAction::CheckIn, kPetitionId, 1, 0, std::string(1024, 'a')));
    CHECK_FALSE(encode_petition_action(PetitionAction::CheckIn, kPetitionId, 1, 0, std::string_view("A\0B", 3)));
}

TEST_CASE("petition queue: guide access and server-confirmed checkout and check-in") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    CHECK_FALSE(conn.player_is_gm());
    CHECK_FALSE(conn.can_use_petitions());
    CHECK_FALSE(conn.checkout_petition(kPetitionId));
    REQUIRE(conn.refresh_petitions());
    CHECK_FALSE(conn.refresh_petitions());
    CHECK_FALSE(conn.can_use_petitions());
    CHECK_FALSE(conn.checkout_petition(kPetitionId));

    conn.receive_world_packet_for_test(queue_row(kTimeSent, kTimeSent));
    CHECK_FALSE(conn.can_use_petitions());
    conn.receive_zone_packet_for_test(queue_row(kTimeSent, kTimeSent, "OtherGuide"));
    CHECK_FALSE(conn.can_use_petitions());

    server.zone.send_reliable(queue_row(kTimeSent, kTimeSent));
    REQUIRE(rig.until([&] { return conn.can_use_petitions(); }));
    CHECK_FALSE(conn.player_is_gm());
    REQUIRE(conn.petitions().available.contains(kPetitionId));
    CHECK_FALSE(conn.refresh_petitions());
    const auto count = [&](std::uint16_t opcode) {
        return std::count_if(server.zone_log.begin(), server.zone_log.end(),
                             [=](const AppPacket& packet) { return packet.opcode == opcode; });
    };
    REQUIRE(rig.until([&] { return count(kOpPetitionRefresh) == 1; }));
    conn.send_command("/inquire Player player_login");
    REQUIRE(rig.until([&] { return count(kOpSoulmarkInquiry) == 1; }));
    CHECK(conn.soulmarks().open);

    REQUIRE(conn.checkout_petition(kPetitionId));
    CHECK_FALSE(conn.checkout_petition(kPetitionId));
    REQUIRE(rig.until([&] { return count(kOpPetitionCheckout) == 1; }));
    conn.receive_zone_packet_for_test(checkout_reply("WrongCharacter"));
    CHECK_FALSE(conn.petitions().checkout);
    conn.receive_zone_packet_for_test(checkout_reply("Player", kTimeSent - 1));
    CHECK_FALSE(conn.petitions().checkout);
    server.zone.send_reliable(checkout_reply());
    REQUIRE(rig.until([&] { return conn.petitions().checkout.has_value(); }));
    CHECK_FALSE(conn.petitions().available.contains(kPetitionId));
    conn.receive_zone_packet_for_test(queue_row(-1, kTimeSent, ""));
    REQUIRE(conn.petitions().checkout);
    CHECK_FALSE(conn.submit_petition_action(PetitionAction::Delete, 40, 0, {}));
    REQUIRE(conn.submit_petition_action(PetitionAction::LogFeedback, kPetitionId, 2, "Investigating."));
    REQUIRE(rig.until([&] { return count(kOpPetitionFeedback) == 1; }));
    CHECK(conn.petitions().checkout.has_value());
    CHECK_FALSE(conn.petitions().finishing);

    REQUIRE(conn.submit_petition_action(PetitionAction::CheckIn, kPetitionId, 2, "Referred to support.", true));
    REQUIRE(rig.until([&] { return count(kOpPetitionCheckIn) == 1; }));
    const auto request = std::find_if(server.zone_log.begin(), server.zone_log.end(), [](const AppPacket& p) {
        return p.opcode == kOpPetitionCheckIn;
    });
    REQUIRE(request != server.zone_log.end());
    REQUIRE(request->data.size() == 2220);
    ByteReader reader(request->data);
    CHECK(reader.le<std::uint32_t>() == kPetitionId);
    CHECK(reader.le<std::uint32_t>() == 2);
    reader.seek(160);
    CHECK(reader.le<std::uint32_t>() == 5);
    reader.seek(1196);
    CHECK(reader.cstring() == "Referred to support.");
    CHECK(conn.petitions().checkout.has_value());
    CHECK_FALSE(conn.submit_petition_action(PetitionAction::Delete, kPetitionId, 0, {}));

    server.zone.send_reliable(queue_row(kTimeSent, kTimeSent));
    REQUIRE(rig.until([&] { return !conn.petitions().checkout; }));
    REQUIRE(conn.petitions().available.contains(kPetitionId));
    REQUIRE(conn.checkout_petition(kPetitionId));
    server.zone.send_reliable(checkout_refusal());
    REQUIRE(rig.until([&] { return !conn.petitions().requested; }));
    CHECK_FALSE(conn.petitions().checkout);
    CHECK(has_line(rig.chat(), "The petition was already checked out or has been deleted."));

    conn.receive_zone_packet_for_test(queue_row(-1, 0, "", kPetitionId, 0));
    CHECK(conn.petitions().available.empty());
    CHECK_FALSE(conn.checkout_petition(kPetitionId));
    conn.disconnect();
    CHECK_FALSE(conn.can_use_petitions());
    CHECK_FALSE(conn.petitions().server_queue_seen);
    CHECK(conn.petitions().available.empty());
}

TEST_CASE("petition reminder: regular players receive the server's own petition text") {
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.chat();
    CHECK_FALSE(rig.conn.can_use_petitions());
    ByteWriter writer;
    writer.fixed_string("A quest item is missing.", 25);
    rig.server.zone.send_reliable(AppPacket(kOpPetitionReminder, writer.take()));
    REQUIRE(rig.until([&] { return has_line(rig.chat(), "Your petition text is: A quest item is missing."); }));
    CHECK_FALSE(rig.conn.can_use_petitions());
}

TEST_CASE("petition queue: checkout timeout retains the request until the server reconciles it") {
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    options.session.reliable_timeout_ms = 60'000;
    Rig rig(MockConfig::standard(), options);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.receive_zone_packet_for_test(queue_row(kTimeSent, kTimeSent));
    REQUIRE(conn.checkout_petition(kPetitionId));
    clock.hold();
    clock.advance(12100ms);
    rig.step();
    REQUIRE(conn.petitions().requested);
    CHECK(conn.petitions().reply_deadline_ms == 0);
    conn.receive_zone_packet_for_test(queue_row(-1, kTimeSent, ""));
    CHECK_FALSE(conn.checkout_petition(kPetitionId));

    SUBCASE("a matched reply during a refused transfer is retained") {
        rig.server.zone_change_answers = {-2};
        REQUIRE(conn.request_zone_change(1, 0, {10.0f, 20.0f, 3.0f}));
        REQUIRE(conn.zone_change_pending());
        conn.receive_zone_packet_for_test(queue_row(kTimeSent, kTimeSent, "Gennro", kPetitionId + 1, 2));
        CHECK(conn.petitions().available.contains(kPetitionId + 1));
        conn.receive_zone_packet_for_test(checkout_reply());
        REQUIRE(conn.petitions().checkout);
        CHECK_FALSE(conn.petitions().requested);
        CHECK_FALSE(conn.submit_petition_action(PetitionAction::Uncheckout, kPetitionId, 1, {}));
        REQUIRE(rig.until([&] { return !conn.zone_change_pending(); }));
        CHECK(conn.state() == ConnectionState::InZone);
        REQUIRE(conn.petitions().checkout);
        CHECK(conn.submit_petition_action(PetitionAction::Uncheckout, kPetitionId, 1, {}));
    }

    SUBCASE("an available entry clears the unmatched request") {
        conn.receive_zone_packet_for_test(queue_row(kTimeSent, kTimeSent));
        CHECK_FALSE(conn.petitions().requested);
        CHECK(conn.checkout_petition(kPetitionId));
    }

    SUBCASE("removal clears the unmatched request") {
        conn.receive_zone_packet_for_test(queue_row(-1, 0, "", kPetitionId, 0));
        CHECK_FALSE(conn.petitions().requested);
        CHECK_FALSE(conn.checkout_petition(kPetitionId));
    }
}
