#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

#include "net/item_packets.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpInventoryRemoval = 0x084e, kOpInventoryQuantity = 0x0d25,
                               kOpInventoryBatch = 0x2710, kOpNamedItemRemoval = 0x1c53,
                               kOpCoinBalanceDelta = 0x2651, kOpCoinGain = 0x2818,
                               kOpObservedCoinPile = 0x0c2f, kOpCoinPilePickup = 0x3db3,
                               kOpBankDebit = 0x190c, kOpPurseDebit = 0x3541,
                               kOpSharedBankDebit = 0x50c2, kOpCrystalDebit = 0x172b,
                               kOpInventoryReset = 0x3e57, kOpInventoryResetAck = 0x2022;

struct InventoryRemoval {
    std::int32_t item_type = 0;
    std::int32_t definition = -1;
};

struct InventoryQuantity {
    ItemSlot location;
    std::int32_t amount = 0;
};

struct NamedItemRemoval {
    std::string character;
    ItemSlot location;
};

struct CoinPileBalance {
    std::uint32_t id = 0;
    Coins value;
};

struct CoinPilePickup {
    std::uint32_t pile_id = 0;
    std::uint32_t receiver = 0;
};

enum class DebitBalance { Bank, Purse, SharedBank, Crystal };

struct CoinDebitRequest {
    DebitBalance balance;
    std::string character;
    std::uint32_t denomination = 0;
    std::uint32_t amount = 0;
};

std::optional<InventoryRemoval> decode_inventory_removal(const AppPacket& p);
std::optional<InventoryQuantity> decode_inventory_quantity(const AppPacket& p);
std::optional<NamedItemRemoval> decode_named_item_removal(const AppPacket& p);
std::optional<std::array<std::int32_t, 4>> decode_coin_balance_delta(const AppPacket& p);
std::optional<Coins> decode_coin_gain(const AppPacket& p);
std::optional<CoinPileBalance> decode_coin_pile_balance(const AppPacket& p);
std::optional<CoinPilePickup> decode_coin_pile_pickup(const AppPacket& p);
std::optional<CoinDebitRequest> decode_coin_debit_request(const AppPacket& p);
std::optional<std::string> decode_inventory_reset(const AppPacket& p);
AppPacket encode_coin_debit_result(const CoinDebitRequest& request, std::uint32_t actual);

} // namespace hailstone::net
