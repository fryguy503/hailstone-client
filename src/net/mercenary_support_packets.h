#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpMercNotice = 0x29ec, kOpMercOffer = 0x5df8, kOpMercOfferReply = 0x4333;
inline constexpr std::uint16_t kOpMercUpgradePrompt = 0x69ca, kOpMercUpgradeReply = 0x6e9f;

struct MercNotice {
    bool plural = false;
    std::uint32_t currency_id = 0;
    std::string text;
};

struct MercOffer {
    std::uint32_t sender = 0, recipient = 0;
    std::int32_t gold = 0, alternate = 0;
    std::uint32_t result = 0;
};

struct MercUpgradePrompt {
    std::int32_t gold = 0, alternate = 0;
    std::uint32_t current_level = 0, new_level = 0;
};

std::optional<MercNotice> decode_merc_notice(const AppPacket& p);
std::optional<MercOffer> decode_merc_offer(const AppPacket& p);
std::optional<MercUpgradePrompt> decode_merc_upgrade(const AppPacket& p);
std::optional<AppPacket> encode_merc_offer_reply(const AppPacket& offer, bool accepted);
std::optional<AppPacket> encode_merc_upgrade_reply(const AppPacket& offer, bool dismiss);

} // namespace hailstone::net
