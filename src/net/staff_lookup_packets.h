#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "net/packet.h"

namespace hailstone::net {

struct StaffLookupReply {
    std::string target;
    std::string requester;
    bool found = false;
    std::uint32_t zone = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct StaffCorpseResult {
    std::string character;
    std::uint32_t zone = 0;
};

std::optional<AppPacket> encode_staff_player_lookup(std::string_view target, std::string_view requester);
std::optional<StaffLookupReply> decode_staff_lookup_reply(const AppPacket& packet);
AppPacket encode_staff_servers(std::uint32_t requester);
std::optional<AppPacket> encode_staff_corpse_search(std::string_view name);
std::optional<StaffCorpseResult> decode_staff_corpse_result(const AppPacket& packet);
std::optional<AppPacket> encode_staff_zone_emote(std::string_view message);
std::optional<AppPacket> encode_staff_world_emote(std::string_view message);
std::optional<std::string> staff_world_emote_command(std::string_view message);
AppPacket encode_staff_tell_toggle(bool receive);

} // namespace hailstone::net
