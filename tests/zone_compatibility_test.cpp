#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "mock_server/harness.h"
#include "net/packet_io.h"
#include "net/zone_compatibility_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

AppPacket spell_requirements() {
    ByteWriter w;
    w.le<std::uint32_t>(0x31415926);
    w.le<std::uint32_t>(1);
    w.le<std::uint32_t>(7);
    w.le<std::uint32_t>(2);
    w.le<std::uint32_t>(12);
    w.le<std::uint32_t>(2);
    w.le<std::uint32_t>(0);
    w.le<std::uint32_t>(19);
    w.le<std::uint32_t>(20);
    w.le<std::uint32_t>(0);
    return {kOpZoneSpellRequirements, w.take()};
}

std::size_t sent_count(const Rig& rig, std::uint16_t opcode) {
    return static_cast<std::size_t>(std::count_if(rig.server.zone_log.begin(), rig.server.zone_log.end(),
                                                  [opcode](const AppPacket& p) { return p.opcode == opcode; }));
}

const AppPacket& last_sent(const Rig& rig, std::uint16_t opcode) {
    const auto& log = rig.server.zone_log;
    const auto it = std::find_if(log.rbegin(), log.rend(), [opcode](const AppPacket& p) { return p.opcode == opcode; });
    REQUIRE(it != log.rend());
    return *it;
}

} // namespace

TEST_CASE("zone compatibility: sends actual local audio options once at zone readiness") {
    auto options = quick_options();
    options.zone_audio_settings = [] { return ZoneAudioSettings{false, true, 7u, 39u, 94u}; };
    Rig rig(MockConfig::standard(), std::move(options));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return sent_count(rig, kOpZoneAudioSettings) == 1; }));
    const auto& packet = last_sent(rig, kOpZoneAudioSettings);
    REQUIRE(packet.data.size() == 16);
    ByteReader r(packet.data);
    CHECK(r.le<std::uint32_t>() == 0x00000100);
    CHECK(r.le<std::uint32_t>() == 7);
    CHECK(r.le<std::uint32_t>() == 39);
    CHECK(r.le<std::uint32_t>() == 94);
    rig.conn.receive_zone_packet_for_test(make_empty(Op::WorldObjectsSent));
    rig.step();
    CHECK(sent_count(rig, kOpZoneAudioSettings) == 1);
}

TEST_CASE("zone compatibility: bounds spell requirement associations and preserves valid state") {
    const auto valid = spell_requirements();
    REQUIRE(decode_zone_spell_requirements(valid));
    const auto req = *decode_zone_spell_requirements(valid);
    CHECK(req.expected_association_crc == 0x31415926);
    REQUIRE(req.associations.size() == 2);
    CHECK(req.associations[0].group == 7);
    CHECK(req.associations[0].entry == 12);
    CHECK(req.associations[0].values == std::vector<std::uint32_t>{0, 19});
    CHECK(req.associations[1].entry == 20);
    CHECK(req.associations[1].values.empty());

    Rig rig;
    rig.conn.receive_zone_packet_for_test(valid);
    CHECK_FALSE(rig.conn.zone_spell_requirements());
    REQUIRE(rig.to_zone());
    rig.conn.receive_zone_packet_for_test(valid);
    CHECK(rig.conn.zone_spell_requirements() == req);
    AppPacket bad = valid;
    bad.data[20] = std::byte{0xff};
    CHECK_FALSE(decode_zone_spell_requirements(bad));
    rig.conn.receive_zone_packet_for_test(bad);
    CHECK(rig.conn.zone_spell_requirements() == req);
    bad = valid;
    bad.data.push_back(std::byte{0});
    CHECK_FALSE(decode_zone_spell_requirements(bad));
    rig.conn.disconnect();
    CHECK_FALSE(rig.conn.zone_spell_requirements());
}

TEST_CASE("zone compatibility: reports draw distances in zone with reserved bytes cleared") {
    Rig rig;
    rig.conn.report_zone_view_distances({550, 2000});
    REQUIRE(rig.to_zone());
    CHECK(sent_count(rig, kOpZoneViewDistances) == 0);
    rig.conn.report_zone_view_distances({550, 2000, true});
    REQUIRE(rig.until([&] { return sent_count(rig, kOpZoneViewDistances) == 1; }));
    const auto& packet = last_sent(rig, kOpZoneViewDistances);
    REQUIRE(packet.data.size() == 12);
    ByteReader r(packet.data);
    CHECK(r.le<std::uint32_t>() == 550);
    CHECK(r.le<std::uint32_t>() == 2000);
    CHECK(r.le<std::uint32_t>() == 1);
}

TEST_CASE("zone compatibility: compares the descending spell checksum table and reports only differences") {
    Rig rig;
    REQUIRE(rig.to_zone());
    CHECK(sent_count(rig, kOpZoneAudioSettings) == 0);

    ByteWriter checksums;
    for (std::uint32_t i = 45001; i > 0; --i) {
        const auto id = i - 1;
        const auto crc = rig.conn.spell_table().spell_crc(id);
        checksums.le(id == 64 || id == 1 ? crc ^ 1u : crc);
    }
    AppPacket request{kOpZoneSpellChecksums, checksums.take()};
    AppPacket bad = request;
    bad.data.pop_back();
    CHECK_FALSE(decode_zone_spell_checksums(bad));
    rig.conn.receive_zone_packet_for_test(bad);
    rig.conn.receive_zone_packet_for_test(request);
    REQUIRE(rig.until([&] { return sent_count(rig, kOpZoneSpellChecksums) == 1; }));
    const auto& response = last_sent(rig, kOpZoneSpellChecksums);
    REQUIRE(response.data.size() == 24);
    ByteReader r(response.data);
    CHECK(r.le<std::uint32_t>() == 65);
    CHECK(r.le<std::uint32_t>() == 2);
    CHECK(r.le<std::uint64_t>() == 2);
    CHECK(r.le<std::uint64_t>() == 1);
}
