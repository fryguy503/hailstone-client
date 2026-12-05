#include "net/commerce_compat_packets.h"

#include <stdexcept>

#include "core/byte_io.h"

namespace hailstone::net {

std::optional<ItemCommerceTextUpdate> decode_item_commerce_text(const AppPacket& p) {
    constexpr std::size_t kMaxLore = 4096;
    constexpr std::size_t kMaxMaker = 255;
    if (p.data.size() > 68 + kMaxLore + 1) return std::nullopt;
    try {
        ByteReader r(p.data);
        ItemCommerceTextUpdate update;
        update.item_id = r.le<std::uint32_t>();
        if (update.item_id == 0) return std::nullopt;
        if (p.opcode == kOpItemAdvancedLore) {
            r.skip(64);
            update.text = r.cstring();
            if (update.text.size() > kMaxLore) return std::nullopt;
        } else if (p.opcode == kOpItemMaker) {
            const auto length = r.le<std::uint32_t>();
            if (length > kMaxMaker || length != r.remaining()) return std::nullopt;
            update.text = r.fixed_string(length);
        } else {
            return std::nullopt;
        }
        return update;
    } catch (const std::out_of_range&) {
        return std::nullopt;
    }
}

std::optional<std::uint32_t> decode_parcel_limit_notice(const AppPacket& p) {
    if (p.data.size() != 4) return std::nullopt;
    const auto count = ByteReader(p.data).le<std::int32_t>();
    if (count < 0) return std::nullopt;
    return static_cast<std::uint32_t>(count);
}

std::optional<PointPurchaseNotice> decode_point_purchase_notice(const AppPacket& p) {
    if (p.data.size() > 8 + 256) return std::nullopt;
    try {
        ByteReader r(p.data);
        PointPurchaseNotice notice;
        notice.cost = r.le<std::uint32_t>();
        notice.quantity = r.le<std::uint32_t>();
        notice.item_name = r.cstring();
        if (notice.quantity == 0 || notice.item_name.empty()) return std::nullopt;
        return notice;
    } catch (const std::out_of_range&) {
        return std::nullopt;
    }
}

std::optional<MerchantListingChange> decode_merchant_listing_change(const AppPacket& p) {
    if (p.data.size() < 36) return std::nullopt;
    ByteReader r(p.data);
    r.skip(8);
    auto serial = r.fixed_string(16);
    if (serial.size() != 16 || serial == "0000000000000000") return std::nullopt;
    r.skip(4);
    const auto count = r.le<std::int32_t>();
    const auto price = r.le<std::int32_t>();
    if (count < 0 || price < 0) return std::nullopt;
    return MerchantListingChange{std::move(serial), static_cast<std::uint32_t>(count),
                                 static_cast<std::uint32_t>(price)};
}

std::optional<CharityPointCounts> decode_charity_points(const AppPacket& p) {
    if (p.data.size() != 8) return std::nullopt;
    ByteReader r(p.data);
    return CharityPointCounts{r.le<std::uint32_t>(), r.le<std::uint32_t>()};
}

std::optional<PurchasePricePreview> decode_purchase_price_preview(const AppPacket& p) {
    if (p.data.size() < 92) return std::nullopt;
    ByteReader r(p.data);
    r.skip(72);
    const auto accepted = r.le<std::uint8_t>();
    r.skip(3);
    return PurchasePricePreview{accepted != 0, r.le<std::uint32_t>(), r.le<std::uint32_t>(),
                                r.le<std::uint32_t>(), r.le<std::uint32_t>()};
}

std::optional<CommercePreviewForm> decode_commerce_preview_form(const AppPacket& p) {
    if (p.data.size() < 0x150) return std::nullopt;
    ByteReader r(p.data);
    r.skip(0x44);
    CommercePreviewForm v;
    v.race = r.le<std::uint32_t>();
    v.gender = r.le<std::uint8_t>();
    if ((v.race > 0xffff && v.race != 0xffffffffu) || (v.gender > 2 && v.gender != 0xff)) return std::nullopt;
    v.texture = r.le<std::uint8_t>();
    v.eye_color2 = r.le<std::uint8_t>();
    v.eye_color1 = r.le<std::uint8_t>();
    v.helm = r.le<std::uint8_t>();
    r.skip(3);
    v.face = r.le<std::uint32_t>();
    v.hair_style = r.le<std::uint8_t>();
    v.hair_color = r.le<std::uint8_t>();
    v.beard = r.le<std::uint8_t>();
    v.beard_color = r.le<std::uint8_t>();
    r.skip(4);
    v.npc_tint = r.le<std::uint32_t>();
    r.skip(4);
    for (auto& slot : v.equipment)
        for (auto& field : slot) field = r.le<std::uint32_t>();
    for (auto& tint : v.tints) tint = r.le<std::uint32_t>();
    r.skip(8);
    v.heritage = r.le<std::uint32_t>();
    v.tattoo = r.le<std::uint32_t>();
    v.details = r.le<std::uint32_t>();
    return v;
}

std::optional<std::uint32_t> decode_commerce_preview_effect(const AppPacket& p) {
    if (p.data.size() != 4) return std::nullopt;
    const auto index = ByteReader(p.data).le<std::int32_t>();
    if (index < 0) return std::nullopt;
    return static_cast<std::uint32_t>(index);
}

} // namespace hailstone::net
