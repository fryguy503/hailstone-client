#include "net/mercenary_support_packets.h"

#include "net/packet_io.h"

namespace hailstone::net {

std::optional<MercNotice> decode_merc_notice(const AppPacket& p) {
    if (p.opcode != kOpMercNotice || p.data.size() < 9 || p.data.size() > 4096) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        MercNotice v;
        v.plural = r.le<std::uint8_t>() != 0;
        r.skip(3);
        v.currency_id = r.le<std::uint32_t>();
        v.text = r.cstring();
        return v;
    });
}

std::optional<MercOffer> decode_merc_offer(const AppPacket& p) {
    if ((p.opcode != kOpMercOffer && p.opcode != kOpMercOfferReply) || p.data.size() != 28) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        MercOffer v;
        v.sender = r.le<std::uint32_t>();
        v.recipient = r.le<std::uint32_t>();
        v.gold = r.le<std::int32_t>();
        v.alternate = r.le<std::int32_t>();
        r.skip(8);
        v.result = r.le<std::uint32_t>();
        return v;
    });
}

std::optional<MercUpgradePrompt> decode_merc_upgrade(const AppPacket& p) {
    if (p.opcode != kOpMercUpgradePrompt || p.data.size() != 120) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        MercUpgradePrompt v;
        v.gold = r.le<std::int32_t>();
        v.alternate = r.le<std::int32_t>();
        v.current_level = r.le<std::uint32_t>();
        v.new_level = r.le<std::uint32_t>();
        return v;
    });
}

std::optional<AppPacket> encode_merc_offer_reply(const AppPacket& offer, bool accepted) {
    if (offer.opcode != kOpMercOffer || offer.data.size() != 28) return std::nullopt;
    auto reply = offer;
    reply.opcode = kOpMercOfferReply;
    reply.data[24] = std::byte{static_cast<unsigned char>(accepted ? 0 : 1)};
    reply.data[25] = reply.data[26] = reply.data[27] = std::byte{0};
    return reply;
}

std::optional<AppPacket> encode_merc_upgrade_reply(const AppPacket& offer, bool dismiss) {
    if (offer.opcode != kOpMercUpgradePrompt || offer.data.size() != 120) return std::nullopt;
    auto reply = offer;
    reply.opcode = kOpMercUpgradeReply;
    reply.data[16] = std::byte{static_cast<unsigned char>(dismiss ? 1 : 0)};
    reply.data[17] = reply.data[18] = reply.data[19] = std::byte{0};
    return reply;
}

} // namespace hailstone::net
