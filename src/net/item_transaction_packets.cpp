#include "net/item_transaction_packets.h"

#include <limits>

#include "net/packet_io.h"

namespace hailstone::net {

AppPacket encode_crystal_create(CrystalKind kind, std::uint32_t count) {
    ByteWriter w;
    w.le(static_cast<std::uint32_t>(kind));
    w.le(count);
    return make_packet(Op::CrystalCreate, std::move(w));
}

AppPacket encode_banker_change() {
    ByteWriter w;
    w.zeros(4);
    return make_packet(Op::BankerChange, std::move(w));
}

std::optional<BankerBalances> decode_banker_balances(const AppPacket& p) {
    if (!is_op(p, Op::BankerChange) || p.data.size() != 32) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        auto count = [&] {
            const auto value = r.le<std::uint32_t>();
            if (value > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
                throw std::out_of_range("invalid coin balance");
            return value;
        };
        return BankerBalances{{count(), count(), count(), count()}, {count(), count(), count(), count()}};
    });
}

AppPacket encode_container_opened(const ItemSlot& slot) {
    ByteWriter w;
    write_slot(w, slot);
    return AppPacket(kOpContainerOpened, w.take());
}

std::optional<ItemInstanceValue> decode_item_instance_value(const AppPacket& p) {
    const bool power = p.opcode == kOpItemPower && p.data.size() == 12;
    const bool script = p.opcode == kOpItemScriptIndex && p.data.size() == 28;
    if (!power && !script) return std::nullopt;
    ByteReader r(p.data);
    if (script) r.skip(16);
    ItemInstanceValue value{r.le<std::uint32_t>(), r.le<std::uint32_t>(), r.le<std::uint32_t>()};
    if ((value.instance_id == 0 && value.instance_hi == 0) ||
        (power && value.value > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())))
        return std::nullopt;
    return value;
}

std::optional<std::uint32_t> decode_power_source_drain(const AppPacket& p) {
    if (p.opcode != kOpPowerSourceDrain || p.data.size() != 4) return std::nullopt;
    ByteReader r(p.data);
    const auto value = r.le<std::int32_t>();
    if (value < 0) return std::nullopt;
    return static_cast<std::uint32_t>(value);
}

} // namespace hailstone::net
