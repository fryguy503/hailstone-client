#pragma once

#include <cstdint>
#include <optional>

#include "net/item_packets.h"

namespace hailstone::net {

enum class CrystalKind : std::uint32_t { Radiant = 4, Ebon = 5 };

struct BankerBalances {
    Coins purse;
    Coins bank;
};

inline constexpr std::uint16_t kOpContainerOpened = 0x06c8;
inline constexpr std::uint16_t kOpResetItemRecastTimers = 0x73ac;
inline constexpr std::uint16_t kOpItemPower = 0x4c89;
inline constexpr std::uint16_t kOpPowerSourceDrain = 0x1a9e;
inline constexpr std::uint16_t kOpItemScriptIndex = 0x006a;

struct ItemInstanceValue {
    std::uint32_t instance_id = 0;
    std::uint32_t instance_hi = 0;
    std::uint32_t value = 0;
};

AppPacket encode_crystal_create(CrystalKind kind, std::uint32_t count);
AppPacket encode_banker_change();
std::optional<BankerBalances> decode_banker_balances(const AppPacket& p);
AppPacket encode_container_opened(const ItemSlot& slot);
std::optional<ItemInstanceValue> decode_item_instance_value(const AppPacket& p);
std::optional<std::uint32_t> decode_power_source_drain(const AppPacket& p);

} // namespace hailstone::net
