#pragma once

// An OP_FellowshipRoster as the server sends it (net/fellowship_packets.h's decoder reads it), and a roster of
// `count` members, for the fellowship window's tests.

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "core/byte_io.h"
#include "mock_server/mock_eqemu.h"
#include "net/fellowship_packets.h"

namespace hailstone::test {

inline net::AppPacket roster(const std::vector<net::FellowshipMember>& members, std::uint32_t id = 71,
                             const std::string& motd = "Received message", bool camp = false,
                             std::uint32_t expiry = 2000000000) {
    const auto slots = std::max(net::kNativeFellowshipMembers, members.size());
    ByteWriter w;
    w.le<std::uint32_t>(5);
    w.le(id);
    w.fixed_string("Fixture fellowship", 64);
    w.fixed_string(motd, 1024);
    w.le(static_cast<std::uint32_t>(members.size()));
    for (const auto& member : members) {
        w.le(member.character_id);
        w.fixed_string(member.name, 64);
        w.le(member.zone_id);
        w.le(member.level);
        w.le(member.class_);
        w.le(member.last_seen);
    }
    w.zeros((slots - members.size()) * 84);
    w.le<std::uint32_t>(1);
    w.zeros(slots * 32);
    for (const auto& member : members) w.le<std::uint8_t>(member.sharing ? 1 : 0);
    w.zeros(slots - members.size());
    for (const auto& member : members) w.le<std::uint8_t>(member.capped ? 1 : 0);
    w.zeros(slots - members.size());
    for (const auto& member : members) w.le<std::uint8_t>(member.offline ? 1 : 0);
    w.zeros(slots - members.size());
    w.f32(20);
    w.f32(10);
    w.f32(30);
    w.le<std::uint32_t>(camp ? 2 : 0);
    w.le(expiry);
    w.zeros(8);
    w.le<std::uint32_t>(camp ? 1 : 0);
    return net::AppPacket(net::kOpFellowshipRoster, w.take());
}

inline std::vector<net::FellowshipMember> members(std::size_t count) {
    std::vector<net::FellowshipMember> list;
    for (std::size_t i = 0; i < count; ++i) {
        net::FellowshipMember m;
        m.character_id = 1001 + static_cast<std::uint32_t>(i);
        m.name = i ? "Member" + std::to_string(i) : MockCharacter{}.name;
        m.zone_id = i % 2 ? 0 : 2;
        m.level = static_cast<std::uint32_t>(60 + i % 10);
        m.class_ = 2;
        list.push_back(std::move(m));
    }
    return list;
}

} // namespace hailstone::test
