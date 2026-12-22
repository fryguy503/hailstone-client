#include <format>

#include "net/commerce_compat_packets.h"
#include "net/game_connection.h"
#include "net/merchant_packets.h"
#include "net/opcodes.h"

namespace hailstone::net {

namespace {

constexpr std::uint32_t kCommerceNoticeColor = 15;
constexpr std::uint32_t kPointMerchantNoticeColor = 0x113;
constexpr std::uint32_t kParcelLimit = 50;
constexpr std::size_t kMaxItemTextRecords = 512;

} // namespace

std::string GameConnection::item_commerce_description(std::uint32_t item_id) const {
    const auto it = item_commerce_text_.find(item_id);
    if (it == item_commerce_text_.end()) return {};
    std::string result = it->second.lore;
    if (!it->second.maker.empty()) {
        if (!result.empty()) result += '\n';
        result += "Made by " + it->second.maker;
    }
    return result;
}

bool GameConnection::handle_commerce_compat(const AppPacket& p) {
    switch (p.opcode) {
    case kOpItemAdvancedLore:
    case kOpItemMaker: {
        auto v = decode_item_commerce_text(p);
        if (!v) return true;
        auto it = item_commerce_text_.find(v->item_id);
        if (it == item_commerce_text_.end()) {
            if (v->text.empty() || item_commerce_text_.size() >= kMaxItemTextRecords) return true;
            it = item_commerce_text_.try_emplace(v->item_id).first;
        }
        auto& text = p.opcode == kOpItemAdvancedLore ? it->second.lore : it->second.maker;
        if (text == v->text) return true;
        text = std::move(v->text);
        if (it->second.lore.empty() && it->second.maker.empty()) item_commerce_text_.erase(it);
        ++item_commerce_revision_;
        return true;
    }
    case kOpNoSealerNotice: {
        Confirmation notice;
        notice.id = kConfirmNotice;
        notice.ok_only = true;
        notice.text = files_->strings.has(5472) ? files_->strings.format(5472, {})
            : "Adding and removing augments no longer requires an Augmentation Sealer.";
        ask(std::move(notice));
        return true;
    }
    case kOpNoRentExpiryNotice:
        if (files_->strings.has(8881)) system(8881, {}, kCommerceNoticeColor);
        else chat(ChatEvent::Kind::System, "Temporary items have expired.", 0, kCommerceNoticeColor);
        return true;
    case kOpParcelLimitNotice: {
        const auto count = decode_parcel_limit_notice(p);
        if (!count || *count <= kParcelLimit) return true;
        const auto excess = *count - kParcelLimit;
        const std::uint32_t message_id = excess == 1 ? 5434 : 5433;
        std::vector<std::string> args{std::to_string(*count)};
        if (excess != 1) args.push_back(std::to_string(excess));
        args.push_back(std::to_string(kParcelLimit));
        Confirmation notice;
        notice.id = kConfirmNotice;
        notice.ok_only = true;
        notice.text = files_->strings.has(message_id) ? files_->strings.format(message_id, args)
            : std::format("You have {} parcels. Retrieve {} to return to the limit of {}.", *count, excess, kParcelLimit);
        ask(std::move(notice));
        return true;
    }
    case kOpPointPurchaseNotice:
    case kOpPointPurchaseNoticeAlt: {
        const auto v = decode_point_purchase_notice(p);
        if (!v || !point_merchant_.npc || point_merchant_.list.currency == 0) return true;
        const auto currency_id = point_merchant_.list.currency;
        auto currency = files_->strings.db_string(currency_id, v->cost == 1 ? 0x11 : 0x12);
        if (currency.empty()) currency = std::format("currency {}", currency_id);
        chat(ChatEvent::Kind::System, std::format("Purchased {} × {} for {} {}.", v->quantity, v->item_name, v->cost,
                                                 currency), 0, kPointMerchantNoticeColor);
        return true;
    }
    case kOpPointMerchantListAlt:
        handle_commerce(Op::AltCurrencyMerchantReply, p);
        return true;
    case kOpPointMerchantQuoteAlt:
        if (auto quote = decode_alt_currency_quote(p); quote && point_merchant_.npc) {
            auto& m = point_merchant_;
            const Item* item = inventory_.at(m.quoted);
            if (item && m.quoted_item_id && item->id == m.quoted_item_id && item->serial == m.quoted_serial &&
                quote->cost <= 0x7fffffffu &&
                !quote->item_name.empty() && item->name == quote->item_name)
                m.quote = std::move(quote);
        }
        return true;
    case kOpMerchantListingUpdate: {
        const auto v = decode_merchant_listing_change(p);
        if (!v || !merchant_ || !merchant_->open || merchant_->trader) return true;
        auto match = merchant_->items.end();
        for (auto it = merchant_->items.begin(); it != merchant_->items.end(); ++it) {
            if (it->second.serial != v->item_serial) continue;
            if (match != merchant_->items.end()) return true;
            match = it;
        }
        if (match != merchant_->items.end()) {
            match->second.merchant_slot = v->count;
            match->second.price = v->price;
        }
        return true;
    }
    case kOpCharityPointCounts:
        if (const auto counts = decode_charity_points(p)) charity_points_ = counts;
        return true;
    case kOpPurchasePricePreview:
        if (const auto v = decode_purchase_price_preview(p); v && marketplace_.open) {
            chat(ChatEvent::Kind::System,
                 std::format("Purchase preview {}. Tax {}, VAT {}, discount {}, total {}.",
                             v->accepted ? "accepted" : "declined", v->tax, v->vat, v->discount, v->total),
                 0, kCommerceNoticeColor);
        }
        return true;
    case kOpObjectPreviewItem:
    case kOpMarketplaceCharacterPreview: {
        const bool market = p.opcode == kOpMarketplaceCharacterPreview;
        auto& preview = market ? marketplace_.preview : item_preview_;
        if (!preview.open || (market && (!marketplace_.preview_pending || !preview.requested))) return true;
        const auto form = decode_commerce_preview_form(p);
        const auto* me = world_.player();
        if (!form || !me) return true;
        preview.actor = world_.make_preview_actor(*me, *form);
        preview.item.reset();
        preview.effect = 0;
        preview.show = preview.on_player = true;
        ++preview.serial;
        if (market) marketplace_.window.preview_tab = true;
        return true;
    }
    case kOpObjectPreviewActivate: {
        const auto effect = decode_commerce_preview_effect(p);
        const auto* me = world_.player();
        if (!effect || !me || !item_preview_.open) return true;
        if (!item_preview_.actor) {
            item_preview_.actor = *me;
            item_preview_.item.reset();
        }
        item_preview_.effect = *effect;
        item_preview_.show = item_preview_.on_player = true;
        ++item_preview_.serial;
        return true;
    }
    default:
        return false;
    }
}

} // namespace hailstone::net
