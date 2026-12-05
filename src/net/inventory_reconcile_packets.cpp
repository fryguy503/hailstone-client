#include "net/inventory_reconcile_packets.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "net/packet_io.h"

namespace hailstone::net {

namespace {
constexpr std::size_t kCharacterNameSize = 64;
constexpr auto kMaxAmount = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());

bool valid_name(std::string_view name) {
    return !name.empty() && name.size() < kCharacterNameSize &&
           std::ranges::all_of(name, [](unsigned char c) { return c > ' ' && c <= '~'; });
}

bool valid_location(const ItemSlot& slot) {
    return (slot.type == kInvPossessions || slot.type == kInvBank || slot.type == kInvSharedBank ||
            slot.type == kInvLimbo) && slot.unknown02 == 0 && slot.slot >= 0 && slot.sub >= -1 &&
           slot.aug == -1 && (slot.type != kInvPossessions || slot.slot <= kSlotCursor);
}
} // namespace

std::optional<InventoryRemoval> decode_inventory_removal(const AppPacket& p) {
    if (p.opcode != kOpInventoryRemoval || p.data.size() != 8) return std::nullopt;
    auto result = detail::decode_with(p, [](ByteReader& r) {
        return InventoryRemoval{r.le<std::int32_t>(), r.le<std::int32_t>()};
    });
    if (!result || (result->definition == -1
                        ? result->item_type < 0 || result->item_type > std::numeric_limits<std::uint8_t>::max()
                        : result->definition <= 0))
        return std::nullopt;
    return result;
}

std::optional<InventoryQuantity> decode_inventory_quantity(const AppPacket& p) {
    if (p.opcode != kOpInventoryQuantity || p.data.size() != 12) return std::nullopt;
    auto result = detail::decode_with(p, [](ByteReader& r) {
        InventoryQuantity v;
        v.location.type = kInvPossessions;
        v.location.slot = r.le<std::int16_t>();
        v.location.sub = r.le<std::int16_t>();
        v.location.aug = r.le<std::int16_t>();
        r.skip(2);
        v.amount = r.le<std::int32_t>();
        return v;
    });
    if (!result || !valid_location(result->location) || result->amount == std::numeric_limits<std::int32_t>::min())
        return std::nullopt;
    return result;
}

std::optional<NamedItemRemoval> decode_named_item_removal(const AppPacket& p) {
    if (p.opcode != kOpNamedItemRemoval || p.data.size() != kCharacterNameSize + kItemSlotSize) return std::nullopt;
    auto result = detail::decode_with(p, [](ByteReader& r) {
        return NamedItemRemoval{r.fixed_string(kCharacterNameSize), read_slot(r)};
    });
    if (!result || !valid_name(result->character) || !valid_location(result->location)) return std::nullopt;
    return result;
}

std::optional<std::array<std::int32_t, 4>> decode_coin_balance_delta(const AppPacket& p) {
    if (p.opcode != kOpCoinBalanceDelta || p.data.size() != 16) return std::nullopt;
    auto result = detail::decode_with(p, [](ByteReader& r) {
        return std::array{r.le<std::int32_t>(), r.le<std::int32_t>(), r.le<std::int32_t>(), r.le<std::int32_t>()};
    });
    // The alternate control record has no monetary effect.
    if (!result || ((*result)[0] == 1'000'000'000 && (*result)[3] == -9'876'543)) return std::nullopt;
    return result;
}

std::optional<Coins> decode_coin_gain(const AppPacket& p) {
    if (p.opcode != kOpCoinGain || p.data.size() != 16) return std::nullopt;
    auto result = decode_money_update(p);
    if (!result || std::max({result->platinum, result->gold, result->silver, result->copper}) > kMaxAmount)
        return std::nullopt;
    return result;
}

std::optional<CoinPileBalance> decode_coin_pile_balance(const AppPacket& p) {
    if (p.opcode != kOpObservedCoinPile || p.data.size() != 112) return std::nullopt;
    auto result = detail::decode_with(p, [](ByteReader& r) {
        r.skip(8);
        CoinPileBalance v;
        v.value.platinum = r.le<std::uint32_t>();
        v.value.gold = r.le<std::uint32_t>();
        v.value.silver = r.le<std::uint32_t>();
        v.value.copper = r.le<std::uint32_t>();
        v.id = r.le<std::uint32_t>();
        r.skip(28);
        for (int i = 0; i < 4; ++i) {
            const auto coordinate = r.f32();
            if (!std::isfinite(coordinate) || std::abs(coordinate) > 1.0e6f)
                throw std::out_of_range("invalid coin pile position");
        }
        r.skip(8);
        const auto model = r.fixed_string(32);
        if (model.empty() || model.size() >= 32 ||
            !std::ranges::all_of(model, [](unsigned char c) {
                return c >= ' ' && c <= '~' && c != '/' && c != '\\' && c != ':';
            }))
            throw std::out_of_range("invalid coin pile model");
        return v;
    });
    if (!result || !result->id ||
        std::max({result->value.platinum, result->value.gold, result->value.silver, result->value.copper}) > kMaxAmount)
        return std::nullopt;
    return result;
}

std::optional<CoinPilePickup> decode_coin_pile_pickup(const AppPacket& p) {
    if (p.opcode != kOpCoinPilePickup || p.data.size() != 8) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        return CoinPilePickup{r.le<std::uint32_t>(), r.le<std::uint32_t>()};
    });
}

std::optional<CoinDebitRequest> decode_coin_debit_request(const AppPacket& p) {
    if (p.data.size() != kCharacterNameSize + 8) return std::nullopt;
    DebitBalance balance;
    switch (p.opcode) {
    case kOpBankDebit: balance = DebitBalance::Bank; break;
    case kOpPurseDebit: balance = DebitBalance::Purse; break;
    case kOpSharedBankDebit: balance = DebitBalance::SharedBank; break;
    case kOpCrystalDebit: balance = DebitBalance::Crystal; break;
    default: return std::nullopt;
    }
    auto result = detail::decode_with(p, [&](ByteReader& r) {
        return CoinDebitRequest{balance, r.fixed_string(kCharacterNameSize), r.le<std::uint32_t>(),
                                r.le<std::uint32_t>()};
    });
    if (!result || !valid_name(result->character) || result->amount > kMaxAmount) return std::nullopt;
    const auto type = result->denomination;
    switch (balance) {
    case DebitBalance::Purse:
    case DebitBalance::Bank:
        if (type == 0 || type > 4) return std::nullopt;
        break;
    case DebitBalance::SharedBank:
        if (type > 3) return std::nullopt;
        break;
    case DebitBalance::Crystal:
        if (type > 1) return std::nullopt;
        break;
    }
    return result;
}

std::optional<std::string> decode_inventory_reset(const AppPacket& p) {
    if (p.opcode != kOpInventoryReset || p.data.empty() || p.data.size() > kCharacterNameSize) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        auto name = r.cstring();
        if (!valid_name(name) || !std::ranges::all_of(r.bytes(r.remaining()), [](std::byte b) { return b == std::byte{}; }))
            throw std::out_of_range("invalid inventory reset identity");
        return name;
    });
}

AppPacket encode_coin_debit_result(const CoinDebitRequest& request, std::uint32_t actual) {
    std::uint16_t opcode = 0;
    switch (request.balance) {
    case DebitBalance::Bank: opcode = 0x5067; break;
    case DebitBalance::Purse: opcode = 0x3cba; break;
    case DebitBalance::SharedBank: opcode = 0x4e25; break;
    case DebitBalance::Crystal: opcode = 0x1888; break;
    }
    ByteWriter w;
    w.fixed_string(request.character, kCharacterNameSize);
    w.le(request.denomination);
    w.le(actual);
    return AppPacket(opcode, w.take());
}

} // namespace hailstone::net
