#include "net/game_connection.h"

#include <algorithm>

#include "net/item_transaction_packets.h"
#include "net/packet_io.h"

namespace hailstone::net {

namespace {
constexpr std::uint32_t kCrystalStackLimit = 1000;
constexpr std::int64_t kCrystalReplyMs = 3000;

const Item* find_owned_instance(const Item& item, const ItemInstanceValue& update) {
    if (item.instance_id == update.instance_id && item.parcel_item_id == update.instance_hi) return &item;
    for (const auto& child : item.contents)
        if (const auto* found = find_owned_instance(child.item, update)) return found;
    return nullptr;
}
}

void GameConnection::reset_item_transactions() {
    crystal_reply_deadline_ms_ = 0;
    banker_change_deadline_ms_ = 0;
    if (auto* active = inventory_.at(ItemSlot::possessions(kSlotPowerSource))) active->power_drain_rate.reset();
}

bool GameConnection::can_reclaim_crystals() const {
    return in_zone_before_exit() && !zone_change_pending_ && !player_down() &&
           session_now_ms() >= crystal_reply_deadline_ms_;
}

std::uint32_t GameConnection::crystal_create_limit(CrystalKind kind) const {
    if (!crystals_ || !can_reclaim_crystals()) return 0;
    switch (kind) {
    case CrystalKind::Radiant: return std::min(crystals_->radiant, kCrystalStackLimit);
    case CrystalKind::Ebon: return std::min(crystals_->ebon, kCrystalStackLimit);
    }
    return 0;
}

bool GameConnection::create_crystals(CrystalKind kind, std::uint32_t count) {
    const auto current = [this, kind, count] { return count > 0 && count <= crystal_create_limit(kind); };
    if (!current() || !send_zone(encode_crystal_create(kind, count), true, current)) return false;
    crystal_reply_deadline_ms_ = session_now_ms() + kCrystalReplyMs;
    return true;
}

bool GameConnection::reclaim_crystals() {
    if (!can_reclaim_crystals() ||
        !send_zone(make_empty(Op::CrystalReclaim), true, [this] { return can_reclaim_crystals(); })) return false;
    crystal_reply_deadline_ms_ = session_now_ms() + kCrystalReplyMs;
    return true;
}

bool GameConnection::handle_item_transactions(const AppPacket& p) {
    if (p.opcode == kOpPowerSourceDrain) {
        if (const auto drain = decode_power_source_drain(p); drain && in_zone_before_exit()) {
            if (auto* active = inventory_.at(ItemSlot::possessions(kSlotPowerSource))) active->power_drain_rate = *drain;
        }
        return true;
    }
    if (p.opcode == kOpItemPower || p.opcode == kOpItemScriptIndex) {
        const auto update = decode_item_instance_value(p);
        if (!update || !in_zone_before_exit()) return true;
        for (const auto& [key, top] : inventory_.items()) {
            if (key.first != kInvPossessions) continue;
            const auto* found = find_owned_instance(top, *update);
            if (!found) continue;
            auto* item = inventory_.at(found->slot);
            if (item != found) return true;
            if (p.opcode == kOpItemPower) {
                const auto power = std::min(item->power, update->value);
                if (item->current_power == power) return true;
                item->current_power = power;
                item_refreshes_.push_back(*item);
                if (item_refreshes_.size() > 16) item_refreshes_.pop_front();
            } else {
                if (item->instance_script_index == update->value) return true;
                item->instance_script_index = update->value;
                invalidate_character();
            }
            inventory_.mark_item_changed();
            return true;
        }
        return true;
    }
    if (is_op(p, Op::BankerChange)) {
        if (auto update = decode_banker_balances(p); update && in_zone_before_exit() &&
            banker_change_deadline_ms_ > session_now_ms()) {
            banker_change_deadline_ms_ = 0;
            coins_ = update->purse;
            bank_coins_.platinum = update->bank.platinum;
            bank_coins_.gold = update->bank.gold;
            bank_coins_.silver = update->bank.silver;
            bank_coins_.copper = update->bank.copper;
        }
        return true;
    }
    if (p.opcode == kOpResetItemRecastTimers) {
        if (p.data.empty() && profile_ && in_zone_before_exit())
            reset_all_item_recast_timers();
        return true;
    }
    return false;
}

std::optional<std::uint32_t> GameConnection::power_source_drain(const Item& inspected) const {
    const auto* active = inventory_.at(ItemSlot::possessions(kSlotPowerSource));
    return active && active->same_instance(inspected) ? active->power_drain_rate : std::nullopt;
}

void GameConnection::notify_container_opened(const ItemSlot& slot) {
    if (!in_zone_before_exit() || zone_change_pending_) return;
    const auto* item = inventory_.at(slot);
    if (item && item->is_bag()) send_zone(encode_container_opened(slot));
}

} // namespace hailstone::net
