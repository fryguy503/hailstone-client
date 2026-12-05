#pragma once

#include <array>
#include <optional>
#include <string>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpItemAdvancedLore = 0x023b;
inline constexpr std::uint16_t kOpItemMaker = 0x4223;
inline constexpr std::uint16_t kOpNoSealerNotice = 0x5f68;
inline constexpr std::uint16_t kOpNoRentExpiryNotice = 0x7485;
inline constexpr std::uint16_t kOpParcelLimitNotice = 0x11f5;
inline constexpr std::uint16_t kOpPointPurchaseNotice = 0x3899;
inline constexpr std::uint16_t kOpPointPurchaseNoticeAlt = 0x6d10;
inline constexpr std::uint16_t kOpObjectPreviewItem = 0x6b5c;
inline constexpr std::uint16_t kOpMarketplaceCharacterPreview = 0x02b4;
inline constexpr std::uint16_t kOpObjectPreviewActivate = 0x3bd3;
inline constexpr std::uint16_t kOpPointMerchantListAlt = 0x62d6;
inline constexpr std::uint16_t kOpPointMerchantQuoteAlt = 0x0d68;
inline constexpr std::uint16_t kOpMerchantListingUpdate = 0x1ce1;
inline constexpr std::uint16_t kOpCharityPointCounts = 0x6858;
inline constexpr std::uint16_t kOpPurchasePricePreview = 0x1eba;

struct ItemCommerceText {
    std::string lore;
    std::string maker;
};

struct ItemCommerceTextUpdate {
    std::uint32_t item_id = 0;
    std::string text;
};
std::optional<ItemCommerceTextUpdate> decode_item_commerce_text(const AppPacket& p);

std::optional<std::uint32_t> decode_parcel_limit_notice(const AppPacket& p);

struct PointPurchaseNotice {
    std::uint32_t quantity = 0;
    std::uint32_t cost = 0;
    std::string item_name;
};
std::optional<PointPurchaseNotice> decode_point_purchase_notice(const AppPacket& p);

struct MerchantListingChange {
    std::string item_serial;
    std::uint32_t count = 0;
    std::uint32_t price = 0;
};
std::optional<MerchantListingChange> decode_merchant_listing_change(const AppPacket& p);

struct CharityPointCounts {
    std::uint32_t available = 0;
    std::uint32_t earned = 0;
};
std::optional<CharityPointCounts> decode_charity_points(const AppPacket& p);

struct PurchasePricePreview {
    bool accepted = false;
    std::uint32_t tax = 0;
    std::uint32_t vat = 0;
    std::uint32_t discount = 0;
    std::uint32_t total = 0;
};
std::optional<PurchasePricePreview> decode_purchase_price_preview(const AppPacket& p);

struct CommercePreviewForm {
    std::uint32_t race = 0;
    std::uint8_t gender = 0, texture = 0, eye_color2 = 0, eye_color1 = 0, helm = 0;
    std::uint32_t face = 0;
    std::uint8_t hair_style = 0, hair_color = 0, beard = 0, beard_color = 0;
    std::uint32_t npc_tint = 0;
    std::array<std::array<std::uint32_t, 5>, 9> equipment{};
    std::array<std::uint32_t, 9> tints{};
    std::uint32_t heritage = 0, tattoo = 0, details = 0;
};
std::optional<CommercePreviewForm> decode_commerce_preview_form(const AppPacket& p);
std::optional<std::uint32_t> decode_commerce_preview_effect(const AppPacket& p);

} // namespace hailstone::net
