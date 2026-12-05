#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/byte_io.h"
#include "manual_clock.h"
#include "mock_server/harness.h"
#include "net/soulmark_packets.h"
#include "net/soulmarks.h"

namespace {

using namespace hailstone;
using namespace hailstone::net;
using namespace std::chrono_literals;

AppPacket wire_history(std::span<const SoulmarkRecord> notes) {
    ByteWriter w;
    w.zeros(64);
    for (const auto& note : notes) {
        w.fixed_string(note.character, 64);
        w.fixed_string(note.account, 32);
        w.fixed_string(note.author, 64);
        w.fixed_string(note.author_account, 32);
        w.le(note.timestamp);
        w.le(static_cast<std::uint32_t>(note.category));
        w.fixed_string(note.text, 256);
    }
    w.zeros(5536 - w.size());
    return AppPacket(0x1256, w.take());
}

int packet_count(const test::Rig& rig, std::uint16_t opcode) {
    return static_cast<int>(std::ranges::count(rig.server.zone_log, opcode, &AppPacket::opcode));
}

const AppPacket& last_packet(const test::Rig& rig, std::uint16_t opcode) {
    return *std::find_if(rig.server.zone_log.rbegin(), rig.server.zone_log.rend(),
                         [opcode](const AppPacket& p) { return p.opcode == opcode; });
}

void mark_player_as_gm(test::Rig& rig) {
    rig.conn.world_for_test().spawns.at(rig.conn.world().player_id).gm = true;
}

const std::array notes = {
    SoulmarkRecord{"Bard", "PlayerAccount", "Guide", "GuideAccount", "Good advice.", 1600000000,
                   SoulmarkCategory::Praise},
    SoulmarkRecord{"Knight", "PlayerAccount", "Guide", "GuideAccount", "Petition warning.", 1599999990,
                   SoulmarkCategory::Warning},
};

} // namespace

TEST_CASE("Soulmark codecs preserve fixed fields, account history and explicit deletion") {
    const auto inquiry = encode_soulmark_inquiry("Guide", "Knight", "PlayerAccount");
    CHECK(inquiry.opcode == 0x1256);
    REQUIRE(inquiry.data.size() == 192);
    ByteReader request(inquiry.data);
    CHECK(request.fixed_string(64) == "Guide");
    const auto unknown = request.bytes(32);
    CHECK(std::ranges::all_of(unknown, [](std::byte b) { return b == std::byte{0}; }));
    CHECK(request.fixed_string(64) == "Knight");
    CHECK(request.fixed_string(32) == "PlayerAccount");

    const auto add = encode_soulmark_add("Guide", "Knight", "PlayerAccount", SoulmarkCategory::Praise, "Good advice.");
    CHECK(add.opcode == 0x50f5);
    REQUIRE(add.data.size() == 456);
    ByteReader wire_add(add.data);
    CHECK(wire_add.fixed_string(64) == "Knight");
    CHECK(wire_add.fixed_string(32) == "PlayerAccount");
    CHECK(wire_add.fixed_string(64) == "Guide");
    CHECK(wire_add.fixed_string(32).empty());
    CHECK(wire_add.le<std::uint32_t>() == 0);
    CHECK(wire_add.le<std::uint32_t>() == 1);
    CHECK(wire_add.fixed_string(256) == "Good advice.");

    auto removal = notes;
    removal[0].category = SoulmarkCategory::None;
    const auto update = encode_soulmark_update("Guide", removal);
    CHECK(update.opcode == 0x4d38);
    REQUIRE(update.data.size() == 5536);
    ByteReader wire_update(update.data);
    wire_update.seek(64);
    CHECK(wire_update.fixed_string(64) == "Bard");
    CHECK(wire_update.fixed_string(32) == "PlayerAccount");
    CHECK(wire_update.fixed_string(64) == "Guide");
    CHECK(wire_update.fixed_string(32) == "GuideAccount");
    CHECK(wire_update.le<std::uint32_t>() == 1600000000u);
    CHECK(wire_update.le<std::uint32_t>() == 0);
    CHECK(wire_update.fixed_string(256) == "Good advice.");
    wire_update.seek(64 + 456 + 196);
    CHECK(wire_update.le<std::uint32_t>() == 2);

    auto packet = wire_history(notes);
    const auto result = decode_soulmark_list(packet);
    REQUIRE(result);
    REQUIRE(result->size() == 2);
    CHECK((*result)[0].same_identity(notes[0]));
    CHECK((*result)[1].text == notes[1].text);
    CHECK((*result)[1].category == SoulmarkCategory::Warning);
    const auto empty = decode_soulmark_list(wire_history({}));
    REQUIRE(empty);
    CHECK(empty->empty());

    packet.data.pop_back();
    CHECK_FALSE(decode_soulmark_list(packet));
    packet = wire_history(notes);
    std::fill_n(packet.data.begin() + 64, 64, std::byte{0x41});
    CHECK_FALSE(decode_soulmark_list(packet));
    packet = wire_history(notes);
    packet.data[64 + 196] = std::byte{3};
    CHECK_FALSE(decode_soulmark_list(packet));
    CHECK(valid_soulmark_text("Officer's comment."));
    CHECK_FALSE(valid_soulmark_text(" A & B "));
    CHECK_FALSE(valid_soulmark_text("   "));
    CHECK_FALSE(valid_soulmark_text(std::string(251, 'a')));
    CHECK_FALSE(valid_soulmark_text(std::string_view("A\x00" "B", 3)));
}

TEST_CASE("mock server: soulmark history and editing use the current authoritative account snapshot") {
    test::ManualClock clock;
    auto options = test::quick_options();
    options.session.clock = clock.source();
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;

    CHECK_FALSE(conn.open_soulmarks("Knight", "PlayerAccount"));
    conn.receive_zone_packet_for_test(wire_history(notes));
    CHECK_FALSE(conn.soulmarks().open);
    CHECK(conn.soulmarks().records.empty());
    CHECK(packet_count(rig, 0x1256) == 0);

    mark_player_as_gm(rig);
    conn.send_command("/praise Knight playeraccount");
    REQUIRE(rig.until([&] { return packet_count(rig, 0x1256) == 1; }));
    REQUIRE(conn.soulmarks().open);
    CHECK(conn.soulmarks().compose == SoulmarkCategory::Praise);
    CHECK_FALSE(conn.open_soulmarks("Someone", "AnotherAccount"));
    CHECK_FALSE(conn.add_soulmark(SoulmarkCategory::Praise, "Not yet."));

    auto different_account = notes[0];
    different_account.account = "AnotherAccount";
    conn.receive_zone_packet_for_test(wire_history(std::span(&different_account, 1)));
    CHECK(conn.soulmarks().phase == SoulmarkPhase::Waiting);
    rig.server.zone.send_reliable(wire_history(notes));
    REQUIRE(rig.until([&] { return conn.soulmarks().phase == SoulmarkPhase::Ready; }));
    REQUIRE(conn.soulmarks().records.size() == 2);
    CHECK(conn.soulmarks().records.front().character == "Bard");
    const auto revision = conn.soulmarks().revision;

    CHECK_FALSE(conn.change_soulmark(1, revision - 1, false, "Stale edit."));
    CHECK_FALSE(conn.change_soulmark(1, revision, false, "Bad <markup>."));
    REQUIRE(conn.change_soulmark(1, revision, false, "Corrected details."));
    CHECK(conn.soulmarks().records.back().text == "Petition warning.");
    REQUIRE(rig.until([&] { return packet_count(rig, 0x4d38) == 1; }));
    ByteReader edited(last_packet(rig, 0x4d38).data);
    edited.seek(64 + 456 + 200);
    CHECK(edited.fixed_string(256) == "Corrected details.");

    // The old zone can acknowledge an edit while a transfer is pending.
    rig.server.zone_change_answers = {-2};
    REQUIRE(conn.request_zone_change(1, 0, {10.0f, 20.0f, 3.0f}));
    REQUIRE(conn.zone_change_pending());
    conn.receive_zone_packet_for_test(wire_history(notes));
    REQUIRE(conn.soulmarks().phase == SoulmarkPhase::Ready);
    CHECK_FALSE(conn.add_soulmark(SoulmarkCategory::Praise, "Blocked during transfer."));
    REQUIRE(rig.until([&] { return !conn.zone_change_pending(); }));
    CHECK(conn.soulmarks().open);
    CHECK(conn.soulmarks().records.back().text == "Petition warning.");
    CHECK_FALSE(conn.change_soulmark(0, revision, true, {}));
    clock.hold();
    clock.advance(1100ms);
    REQUIRE(conn.change_soulmark(1, conn.soulmarks().revision, true, {}));
    REQUIRE(rig.until([&] { return packet_count(rig, 0x4d38) == 2; }));
    ByteReader removed(last_packet(rig, 0x4d38).data);
    removed.seek(64 + 456 + 196);
    CHECK(removed.le<std::uint32_t>() == 0);
    CHECK(removed.fixed_string(256) == "Petition warning.");

    conn.receive_zone_packet_for_test(wire_history(std::span(notes).first(1)));
    CHECK(conn.soulmarks().records.size() == 1);
    REQUIRE(conn.add_soulmark(SoulmarkCategory::Praise, "Helped the group."));
    REQUIRE(rig.until([&] { return packet_count(rig, 0x50f5) == 1; }));
    CHECK_FALSE(conn.add_soulmark(SoulmarkCategory::Praise, "Duplicate."));
    ByteReader added(last_packet(rig, 0x50f5).data);
    CHECK(added.fixed_string(64) == "Knight");
    CHECK(added.fixed_string(32) == "playeraccount");

    conn.disconnect();
    conn.receive_zone_packet_for_test(wire_history(notes));
    CHECK_FALSE(conn.soulmarks().open);
    CHECK(conn.soulmarks().records.empty());
}

TEST_CASE("mock server: a timed-out soulmark inquiry cannot replace another account's history") {
    test::ManualClock clock;
    auto options = test::quick_options();
    options.session.clock = clock.source();
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    mark_player_as_gm(rig);
    auto& conn = rig.conn;

    REQUIRE(conn.open_soulmarks("Other", "OtherAccount"));
    REQUIRE(rig.until([&] { return packet_count(rig, 0x1256) == 1; }));
    clock.hold();
    clock.advance(12100ms);
    rig.step();
    CHECK(conn.soulmarks().phase == SoulmarkPhase::Unavailable);

    REQUIRE(conn.open_soulmarks("Knight", "PlayerAccount"));
    conn.receive_zone_packet_for_test(wire_history({}));
    CHECK(conn.soulmarks().phase == SoulmarkPhase::Waiting);
    CHECK_FALSE(conn.add_soulmark(SoulmarkCategory::Warning, "Not synchronized."));
    auto other = notes[0];
    other.account = "OtherAccount";
    conn.receive_zone_packet_for_test(wire_history(std::span(&other, 1)));
    CHECK(conn.soulmarks().phase == SoulmarkPhase::Waiting);

    conn.receive_zone_packet_for_test(wire_history(notes));
    CHECK(conn.soulmarks().phase == SoulmarkPhase::Ready);
    REQUIRE(conn.soulmarks().records.size() == 2);
    CHECK(conn.soulmarks().records.back().account == "PlayerAccount");
}
