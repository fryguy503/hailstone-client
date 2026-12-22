#include "net/game_connection.h"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

#include "core/ascii_case.h"
#include "net/inventory_reconcile_packets.h"
#include "net/trade_packets.h"

namespace hailstone::net {

namespace {

constexpr std::size_t kMaxObservedCoinPiles = 4096;

bool is_owned_inventory_location(const ItemSlot& at) {
    return at.type == kInvPossessions || at.type == kInvBank || at.type == kInvSharedBank || at.type == kInvLimbo;
}

bool is_cursor_location(const ItemSlot& at) {
    return at.type == kInvPossessions && at.slot == kSlotCursor;
}

bool is_bank_location(const ItemSlot& at) {
    return at.type == kInvBank || at.type == kInvSharedBank;
}

std::uint32_t adjust_coin(std::uint32_t balance, std::int64_t amount) {
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(balance + amount, 0,
        std::numeric_limits<std::int32_t>::max()));
}

} // namespace

void GameConnection::reset_inventory_reconcile() {
    loose_coin_balances_.clear();
}

bool GameConnection::handle_inventory_reconcile(const AppPacket& p) {
    // The scene also handles these packets. The ledger tracks coin pickups independently of rendering.
    if (p.opcode == kOpObservedCoinPile) {
        if (auto pile = decode_coin_pile_balance(p);
            pile && (loose_coin_balances_.size() < kMaxObservedCoinPiles || loose_coin_balances_.contains(pile->id)))
            loose_coin_balances_.insert_or_assign(pile->id, pile->value);
        return false;
    }
    if (p.opcode == kOpCoinPilePickup) {
        if (auto pickup = decode_coin_pile_pickup(p)) {
            auto pile = loose_coin_balances_.extract(pickup->pile_id);
            if (!pile.empty() && profile_ && in_zone_before_exit() && pickup->receiver &&
                pickup->receiver == world_.player_id && !held_coin()) {
                const auto& value = pile.mapped();
                const std::array amounts{value.copper, value.silver, value.gold, value.platinum};
                for (int type = kCoinPlatinum; type >= kCoinCopper; --type) {
                    if (const auto amount = amounts[static_cast<std::size_t>(type)]; amount > 0) {
                        cursor_coins_[static_cast<std::size_t>(type)] = amount;
                        break;
                    }
                }
            }
        }
        return false;
    }

    const auto remove = [&](const ItemSlot& at) {
        if (!inventory_.take(at)) return;
        if (is_cursor_location(at)) mark_cursor_origin(CursorOrigin::Unknown);
        if (at.type == kInvPossessions && at.sub < 0 && at.slot < kEquipmentSlots) refresh_worn_slot(at.slot);
        if (is_bank_location(at) && bank_live_) capture_bank();
    };
    const auto replace = [&](const ItemSlot& at, Item item, CursorOrigin origin) {
        if (!inventory_.put(at, std::move(item))) return;
        item_refreshes_.push_back(*inventory_.at(at));
        if (item_refreshes_.size() > 16) item_refreshes_.pop_front();
        if (is_cursor_location(at)) mark_cursor_origin(origin);
        if (at.type == kInvPossessions && at.sub < 0 && at.slot < kEquipmentSlots) refresh_worn_slot(at.slot);
        if (is_bank_location(at)) set_bank_live(true);
    };
    const auto adjust_stack = [&](const ItemSlot& at, const Item& item, std::int32_t amount) {
        if (!amount || !item.stackable()) return;
        const auto left = static_cast<std::int64_t>(item.stack_count) - amount;
        if (left <= 0) {
            remove(at);
        } else if (left <= std::numeric_limits<std::int32_t>::max()) {
            Item copy = item;
            copy.stack_count = static_cast<std::uint32_t>(left);
            replace(at, std::move(copy), static_cast<CursorOrigin>(cursor_origin()));
        }
    };
    const auto addressed_here = [&](std::string_view name) {
        return profile_ && in_zone_before_exit() && !character_.empty() && iequals(name, character_);
    };

    switch (p.opcode) {
    case kOpInventoryRemoval: {
        auto request = decode_inventory_removal(p);
        if (!request || !profile_) return true;
        const auto consume_one = [&](const ItemSlot& at, const Item& item) {
            if (item.stackable()) adjust_stack(at, item, 1);
            else remove(at);
        };
        const bool by_type = request->definition == -1;
        const auto matches = [&](const Item& item) {
            if (!by_type) return item.id == static_cast<std::uint32_t>(request->definition);
            return item.item_class == 0 && item.item_type == request->item_type;
        };
        // A type search starts at equipment. A definition search starts at the cursor.
        for (std::int16_t i = 0; i <= kSlotCursor; ++i) {
            const auto slot = by_type ? i : static_cast<std::int16_t>(kSlotCursor - i);
            auto at = ItemSlot::possessions(slot);
            const auto* item = inventory_.at(at);
            if (!item) continue;
            if (matches(*item)) {
                consume_one(at, *item);
                return true;
            }
            if (!item->is_bag()) continue;
            for (std::int16_t sub = 0; sub < item->bag_slots; ++sub) {
                const auto* child = item->content(static_cast<std::uint32_t>(sub));
                if (!child || !matches(*child)) continue;
                at.sub = sub;
                consume_one(at, *child);
                return true;
            }
        }
        return true;
    }
    case kOpInventoryQuantity:
        if (auto update = decode_inventory_quantity(p); update && profile_) {
            if (const auto* item = inventory_.at(update->location)) {
                if (item->stackable()) adjust_stack(update->location, *item, update->amount);
                else if (update->amount > 0) remove(update->location);
            }
        }
        return true;
    case kOpInventoryBatch:
        if (auto items = decode_char_inventory(p); items && profile_) {
            for (auto& item : *items) {
                auto at = item.slot;
                at.aug = -1;
                if (!is_owned_inventory_location(at) || at.slot < 0 || at.sub < -1 ||
                    (at.type == kInvPossessions && at.slot > kSlotCursor) ||
                    item.id < 1 || item.item_type == 13 || (item.stackable() && !item.stack_count))
                    continue;
                replace(at, std::move(item), inventory_.cursor() ? CursorOrigin::Unknown : CursorOrigin::Server);
            }
        }
        return true;
    case kOpNamedItemRemoval:
        if (auto request = decode_named_item_removal(p); request && addressed_here(request->character))
            remove(request->location);
        return true;
    case kOpCoinBalanceDelta:
        if (auto delta = decode_coin_balance_delta(p); delta && profile_) {
            coins_.platinum = adjust_coin(coins_.platinum, (*delta)[0]);
            coins_.gold = adjust_coin(coins_.gold, (*delta)[1]);
            coins_.silver = adjust_coin(coins_.silver, (*delta)[2]);
            coins_.copper = adjust_coin(coins_.copper, (*delta)[3]);
        }
        return true;
    case kOpCoinGain:
        if (auto gain = decode_coin_gain(p); gain && profile_) {
            coins_.platinum = adjust_coin(coins_.platinum, gain->platinum);
            coins_.gold = adjust_coin(coins_.gold, gain->gold);
            coins_.silver = adjust_coin(coins_.silver, gain->silver);
            coins_.copper = adjust_coin(coins_.copper, gain->copper);
            if (gain->platinum || gain->gold || gain->silver || gain->copper) {
                SoundCue cue;
                cue.kind = SoundCue::Kind::Wave;
                cue.spell = 0x8a;
                presentation_.sound_cues.push_back(cue);
                const std::array args{game::coin_amounts_text(gain->platinum, gain->gold, gain->silver, gain->copper)};
                chat(ChatEvent::Kind::System, files_->strings.format(0x1735, args), 0, 0x11d);
            }
        }
        return true;
    case kOpBankDebit:
    case kOpPurseDebit:
    case kOpSharedBankDebit:
    case kOpCrystalDebit: {
        auto request = decode_coin_debit_request(p);
        if (!request || !addressed_here(request->character)) return true;
        const auto balance = [&]() -> std::uint32_t* {
            const auto type = static_cast<int>(request->denomination);
            switch (request->balance) {
            case DebitBalance::Bank: return coin_pile(kCoinBank, 4 - type);
            case DebitBalance::Purse: return coin_pile(kCoinInventory, 4 - type);
            case DebitBalance::SharedBank: return coin_pile(kCoinSharedBank, 3 - type);
            case DebitBalance::Crystal:
                if (crystals_) return type == 0 ? &crystals_->radiant : &crystals_->ebon;
                return nullptr;
            }
            return nullptr;
        };
        const auto current_amount = [&] {
            const auto* amount = balance();
            return amount ? *amount : 0u;
        };
        const auto starting_amount = current_amount();
        const auto actual = std::min(starting_amount, request->amount);
        const auto* session = zone_session_.get();
        const auto current = [&] {
            return zone_session_.get() == session && addressed_here(request->character) &&
                   current_amount() == starting_amount;
        };
        if (send_zone(encode_coin_debit_result(*request, actual), true, current) && actual > 0) {
            if (auto* amount = balance()) *amount -= actual;
        }
        return true;
    }
    case kOpInventoryReset: {
        auto name = decode_inventory_reset(p);
        if (!name || !addressed_here(*name)) return true;
        quantity_.reset();
        for (std::int16_t slot = 0; slot < kSlotCursor; ++slot) remove(ItemSlot::possessions(slot));
        update_target(0);
        const auto* session = zone_session_.get();
        send_zone(AppPacket(kOpInventoryResetAck), true, [&] {
            return zone_session_.get() == session && addressed_here(*name);
        });
        return true;
    }
    default:
        return false;
    }
}

} // namespace hailstone::net
