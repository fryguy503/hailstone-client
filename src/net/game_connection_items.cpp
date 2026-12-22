// GameConnection: items, inventory moves, looting and item links. The client
// rules follow the original's inventory functions (named
// below); the packets from net/item_packets.h.

#include <algorithm>
#include <cstdlib>
#include <format>
#include <functional>
#include <fstream>
#include <sstream>

#include "core/atomic_file.h"
#include "core/file_writer.h"
#include "core/ui_revision.h"
#include "core/log.h"
#include "core/sha256.h"
#include "core/process_serial.h"
#include "game/server_ext.h"
#include "game/appearance.h"
#include "game/augments.h"
#include "game/bag_move.h"
#include "game/distance.h"
#include "game/exchange.h"
#include "game/inventory.h"
#include "game/item_display.h"
#include "game/item_options.h"
#include "game/merchant.h"
#include "game/quantity_dialog.h"
#include "game/sound_rules.h"
#include "game/trade_rules.h"
#include "net/game_connection.h"
#include "net/opcodes.h"
#include "net/player_packets.h"
#include "net/trade_packets.h"
#include "net/zone_packets.h"

namespace hailstone::net {

namespace {

ItemSlot cursor_slot() { return ItemSlot::possessions(kSlotCursor); }

std::string item_identity(const Item& item) {
    // Include the serialized instance and its entire tree, not just the root ID: replacing an augment, a bag's
    // contents or a stack while a question is open must require a new decision.
    ItemPacket packet;
    packet.item = item;
    return to_hex(sha256(encode_item_packet(false, packet).data));
}

std::vector<std::uint32_t> loot_descendants(const Item& root, bool& complete) {
    constexpr std::size_t maximum = 4096;
    constexpr unsigned maximum_depth = 8;
    std::vector<std::uint32_t> ids;
    complete = true;
    const auto visit = [&](const auto& self, const Item& parent, unsigned depth) -> void {
        for (const auto& child : parent.contents) {
            if (ids.size() == maximum || depth > maximum_depth) {
                complete = false;
                return;
            }
            ids.push_back(child.item.id);
            self(self, child.item, depth + 1);
            if (!complete) return;
        }
    };
    visit(visit, root, 1);
    return ids;
}


// merge_stacks' results: all of the stack moved, some of it, none of it.
constexpr int kMergeAll = 0, kMergeNothing = 2;

bool is_worn(const ItemSlot& s) { return s.type == kInvPossessions && s.sub < 0 && s.slot >= 0 && s.slot < kEquipmentSlots; }
// ItemGlobalIndex_IsWeaponSlot @0x694020: possessions slot 11 (range), 13 (primary) or 14 (secondary), not in a bag.
bool is_weapon_slot(const ItemSlot& s) {
    return s.type == kInvPossessions && s.sub < 0 &&
           (s.slot == kSlotRange || s.slot == kSlotPrimary || s.slot == kSlotSecondary);
}

} // namespace

// ---------------------------------------------------------------- the cursor queue

// CEverQuest_ProcessCursorQueue @0x5321a0 (from the
// disassembly; OP_MoveItem carries two unset
// padding bytes of ItemGlobalIndex_Make, sent as 0 here). With no request
// pending (IsItemPending < 1):
//  - coin from opcode 0x3ed4 goes to the purse (the copper total credited),
//    the same four values go back as 0x3ed4, sound 0x8a plays and eqstr 12071
//    (0x2f27) "You receive %1 as your split." is printed;
//  - with the cursor empty and no coin or hot button held, the first item of
//    the limbo container (slots 0..35) moves onto the cursor with OP_MoveItem
//    {from its slot, to Possessions 33, count 0}; one item a frame.
void GameConnection::process_cursor_queue() {
    if (spells_.pending > 0 || !profile_) return;
    Coins& split = pending_split_;
    if (static_cast<std::int32_t>(split.copper) > 0 || static_cast<std::int32_t>(split.silver) > 0 ||
        static_cast<std::int32_t>(split.gold) > 0 || static_cast<std::int32_t>(split.platinum) > 0) {
        std::int64_t total = static_cast<std::int64_t>(static_cast<std::int32_t>(split.platinum)) * 1000 +
                             static_cast<std::int64_t>(static_cast<std::int32_t>(split.gold)) * 100 +
                             static_cast<std::int64_t>(static_cast<std::int32_t>(split.silver)) * 10 +
                             static_cast<std::int64_t>(static_cast<std::int32_t>(split.copper));
        game::credit_copper(coins_, total);
        send_zone(encode_split_coin(split));
        SoundCue cue;
        cue.kind = SoundCue::Kind::Wave;
        cue.spell = 0x8a;
        presentation_.sound_cues.push_back(cue);
        std::vector<std::string> args{game::coin_amounts_text(split.platinum, split.gold, split.silver, split.copper)};
        chat(ChatEvent::Kind::System, files_->strings.format(0x2f27, args), 0, 285); // the Money Splits filter
        split = {};
    }
    if (inventory_.at(cursor_slot())) return;
    for (std::uint32_t c : cursor_coins_)
        if (c != 0) return; // CDisplay DragMoney
    for (std::int16_t i = 0; i < 0x24; ++i) {
        ItemSlot from;
        from.type = kInvLimbo;
        from.slot = i;
        if (!inventory_.at(from)) continue;
        std::optional<Item> item = inventory_.take(from);
        ItemSlot origin = item->slot; // the item's own global index (+0x38..+0x40)
        inventory_.put(cursor_slot(), std::move(*item));
        mark_cursor_origin(CursorOrigin::Server); // the server's cursor queue, not an inventory click
        MoveItem m;
        m.from = origin;
        m.to = cursor_slot();
        m.count = 0;
        send_zone(encode(m));
        return;
    }
}

// ---------------------------------------------------------------- packets

void GameConnection::handle_item(Op op, const AppPacket& p) {
    auto say = [&](std::uint32_t id, std::vector<std::string> args = {}) {
        chat(ChatEvent::Kind::System, files_->strings.format(id, args));
    };
    switch (op) {
    case Op::EvolveItem: {
        // Native receive @0x461120: action 0 changes the received instance's progress/activation only. Crossing
        // 100% never grants a level or replaces a template locally: the server sends it through OP_ItemPacket.
        // The transfer window's actions (1 open, 2 details) go to game_connection_evolving.cpp.
        const auto update = decode_evolving_item_update(p);
        if (!update) {
            handle_evolving_item(p);
            break;
        }
        const auto matches = [&](const Item& it) {
            const auto unique_id = static_cast<std::uint64_t>(it.instance_id) |
                                   (static_cast<std::uint64_t>(it.parcel_item_id) << 32);
            return it.is_evolving && unique_id == update->unique_id &&
                   (it.evolving.progress != update->percentage || it.evolving.activated != update->activated);
        };
        const auto contains = [&](auto&& self, const Item& it) -> bool {
            if (matches(it)) return true;
            return std::any_of(it.contents.begin(), it.contents.end(),
                               [&](const BagItem& child) { return self(self, child.item); });
        };
        std::vector<Item> changed;
        for (const auto& [key, stored] : inventory_.items()) {
            (void)key;
            if (!contains(contains, stored)) continue;
            Item copy = stored;
            auto apply = [&](auto&& self, Item& it) -> bool {
                bool touched = false;
                if (matches(it)) {
                    it.evolving.progress = update->percentage;
                    it.evolving.activated = static_cast<std::uint8_t>(update->activated);
                    item_refreshes_.push_back(it);
                    if (item_refreshes_.size() > 16) item_refreshes_.pop_front();
                    touched = true;
                }
                for (auto& child : it.contents) touched = self(self, child.item) || touched;
                return touched;
            };
            if (apply(apply, copy)) changed.push_back(std::move(copy));
        }
        for (auto& it : changed) {
            const auto at = it.slot;
            inventory_.put(at, std::move(it));
        }
        break;
    }
    case Op::CharInventory:
        if (auto items = decode_char_inventory(p)) {
            log::info("inventory: {} items ({} bytes)", items->size(), p.data.size());
            // Hailstone: with EQEmu's Inventory:LazyLoadBank (on by default) the bank is not in it and comes later,
            // near a banker: the bank as it was goes into the copy listed until then (game/bank_snapshot.h).
            capture_bank();
            const bool with_bank = std::any_of(items->begin(), items->end(), [](const Item& it) {
                return it.slot.type == kInvBank || it.slot.type == kInvSharedBank;
            });
            // Source sends personal tribute item packets before its bulk possessions/bank inventory at zone-in.
            // That bulk packet does not replace tribute containers. Keep this zone's received bonus items;
            // state changes and zone/session reset retire them, and an explicit replacement here wins.
            auto retain_tributes = [&](std::int16_t type, int count) {
                for (std::int16_t slot = 0; slot < count; ++slot) {
                    const ItemSlot at{type, slot, -1, -1};
                    if (const Item* item = inventory_.at(at);
                        item && std::none_of(items->begin(), items->end(), [&](const Item& received) {
                            return received.slot.same(at);
                        }))
                        items->push_back(*item);
                }
            };
            retain_tributes(kInvTribute, kTributeSlots);
            retain_tributes(kInvTrophyTribute, static_cast<int>(kPersonalTrophySlots));
            retain_tributes(kInvGuildTribute, kGuildTributeSlots);
            retain_tributes(kInvGuildTrophyTribute, static_cast<int>(kGuildTrophySlots));
            inventory_.load(std::move(*items));
            settle_kept_item_recast_timers();
            mark_cursor_origin(CursorOrigin::Unknown); // zone-in contents are not new arrivals
            set_bank_live(with_bank);
            refresh_instrument_state();
        } else {
            log::warn("could not decode OP_CharInventory ({} bytes)", p.data.size());
        }
        break;
    case Op::ItemPacket:
    case Op::ItemLinkResponse: {
        auto ip = decode_item_packet(p);
        if (!ip) {
            log::warn("could not decode {} ({} bytes)", op_name(op), p.data.size());
            break;
        }
        Item& item = ip->item;
        if (op == Op::ItemLinkResponse || ip->type == kItemPacketViewLink) {
            queue_item_display(std::move(item));
            break;
        }
        // CEverQuest_HandleItemPacket @004c2570.
        if (item.item_type == 13 || item.id < 1) {
            say(1366); // Got a bogus item, deleting it
            break;
        }
        if (item.stackable() && item.stack_count < 1) {
            say(1368);
            break;
        }
        switch (ip->type) {
        case kItemPacketLoot:
            if (loot_) loot_->items[item.slot.slot] = std::move(item);
            break;
        case kItemPacketParcel:
            // a parcel waiting at the merchant (its header slot is the parcel slot)
            if (merchant_) {
                const auto slot = static_cast<std::uint32_t>(item.slot.slot);
                merchant_->parcels[slot] = {std::move(item), ip->parcel_sent_time, ip->parcel_from, ip->parcel_note};
            }
            break;
        case kItemPacketMerchant:
        case kItemPacketTradeView:
            commerce_item(ip->type, std::move(item)); // game_connection_commerce.cpp
            break;
        case kItemPacketLimbo: {
            // ItemPacket_PlaceItemIfSlotEmpty @0x4b9b90: the server's cursor queue sends the next item when the
            // cursor is free; one for an occupied slot is dropped without a word.
            // Hailstone: an item it places on the cursor came from the server (EQEmu's PushItemOnCursor: summoned items,
            // tradeskill results, quest rewards).
            ItemSlot at = item.slot;
            const bool to_cursor = at.type == kInvPossessions && at.slot == kSlotCursor && at.sub < 0;
            if (!inventory_.at(at) && inventory_.put(at, std::move(item)) && to_cursor)
                mark_cursor_origin(CursorOrigin::Server);
            break;
        }
        default: {
            log::debug("item packet {:#x}: {} at {}/{}/{}", ip->type, item.name, item.slot.type, item.slot.slot, item.slot.sub);
            ItemSlot at = item.slot;
            at.aug = -1;
            if (const auto* previous = inventory_.at(at); previous && previous->same_instance(item)) {
                item.current_power = previous->current_power;
                item.power_drain_rate = previous->power_drain_rate;
                item.instance_script_index = previous->instance_script_index;
            }
            // Type 0x67 (Trade): 0x6ae710(item, 0) re-runs SetItem on every display showing this serial (the
            // server keeps the host's serial when it rebuilds it after an augment change, so it refreshes in place).
            if (ip->type == kItemPacketTrade) {
                item_refreshes_.push_back(item);
                if (item_refreshes_.size() > 16) item_refreshes_.pop_front();
            }
            const bool banked = at.type == kInvBank || at.type == kInvSharedBank;
            const bool to_cursor = at.type == kInvPossessions && at.slot == kSlotCursor && at.sub < 0;
            const bool cursor_was_empty = inventory_.cursor() == nullptr;
            if (!inventory_.put(at, std::move(item))) log::debug("item packet for unusable slot {}/{}", at.type, at.slot);
            // Hailstone: an item for the empty cursor came from the server (EQEmu sends a ground item picked up and an
            // item looted onto the cursor this way, as type 0x67); one replacing a cursor item is not known.
            else if (to_cursor) mark_cursor_origin(cursor_was_empty ? CursorOrigin::Server : CursorOrigin::Unknown);
            // Hailstone: an item for a bank slot is the server's bank now (EQEmu's lazy load sends the bank this
            // way, then the shared bank, all in one pass): the copy as last seen is no longer listed.
            else if (banked) set_bank_live(true);
            if (is_worn(at)) refresh_worn_slot(at.slot);
            break;
        }
        }
        break;
    }
    case Op::ItemVerifyReply:
        if (auto r = decode_item_verify_reply(p)) handle_item_verify_reply(*r);
        break;
    case Op::ApplyPoison:
        if (auto r = decode_apply_poison(p)) handle_apply_poison(*r);
        break;
    case Op::MoveItem:
        if (auto m = decode_move_item(p)) {
            log::debug("server {}: {}/{}/{} -> {}/{}/{} count {}", op_name(op), m->from.type, m->from.slot, m->from.sub,
                       m->to.type, m->to.slot, m->to.sub, m->count);
            apply_server_move(*m);
        }
        break;
    case Op::DeleteCharge:
        // EQEmu sends one notification per charge spent on a retained non-stackable item. Only a separate
        // OP_MoveItem removes an expended item. A rechargeable item can stay in inventory at zero charges.
        if (auto m = decode_move_item(p)) {
            if (Item* item = inventory_.at(m->from);
                item && !item->stackable() && item->charges > 0 && item->charges != 0xffffffffu) {
                --item->charges;
                item_refreshes_.push_back(*item);
                if (item_refreshes_.size() > 16) item_refreshes_.pop_front();
            }
        }
        break;
    case Op::DeleteItem:
        // Handle_OP_DeleteItem @0x4b9900: a negative count comes off the stack;
        // an emptied stack is removed.
        if (auto m = decode_move_item(p)) {
            auto count = static_cast<std::int32_t>(m->count);
            Item* it = inventory_.at(m->from);
            if (count > -1 || !it) break;
            std::int64_t left = static_cast<std::int64_t>(it->stack_count) + count;
            if (left > 0) it->stack_count = static_cast<std::uint32_t>(left);
            else inventory_.take(m->from);
            if (is_worn(m->from)) refresh_worn_slot(m->from.slot);
        }
        break;
    case Op::MoneyOnCorpse:
        // Handle_OP_MoneyOnCorpse @0x6be950 (only while a corpse is being looted).
        if (auto m = decode_money_on_corpse(p); m && loot_) {
            switch (m->response) {
            case 6: // every item has been sent: a Loot All asked for before this runs now
                loot_->complete = true;
                if (loot_all_deferred_) {
                    loot_all_deferred_ = false;
                    loot_all_now();
                }
                break;
            case 1:
            case 3: {
                loot_->open = true;
                loot_->money = {m->platinum, m->gold, m->silver, m->copper};
                coins_.platinum += m->platinum;
                coins_.gold += m->gold;
                coins_.silver += m->silver;
                coins_.copper += m->copper;
                if (static_cast<std::int64_t>(static_cast<std::int32_t>(m->platinum)) + static_cast<std::int32_t>(m->gold) +
                        static_cast<std::int32_t>(m->silver) + static_cast<std::int32_t>(m->copper) > 0) {
                    SoundCue cue;
                    cue.kind = SoundCue::Kind::Wave;
                    cue.spell = 0x8a;
                    presentation_.sound_cues.push_back(cue);
                    // With /autosplit on (the profile's +0x46c) "You receive %1 as your split.", else
                    // "You receive %1 from the corpse." (colour 0x11d).
                    system(autosplit_ ? 12071 : 12072,
                           {game::coin_amounts_text(m->platinum, m->gold, m->silver, m->copper)}, 0x11d);
                }
                loot_->complete = false;
                loot_->items.clear();
                // unk_SetStandState(0x69): the player kneels to loot.
                set_stand_state(kStandLooting);
                break;
            }
            case 0: loot_failed(12073); break; // Someone is already looting that corpse.
            case 2: loot_failed(12070); break; // You may not loot this corpse at this time.
            case 4: loot_failed(5154); break;  // You cannot loot while a hostile creature is aware of your presence.
            case 5: loot_failed(12390); break; // You are too far away to loot that corpse.
            case 7: loot_failed(0); break;     // closes without a word
            default: loot_->open = true; break; // the window shows
            }
        }
        break;
    case Op::LootRequest:
        // The server echoes the request after the items (the original has no handler for it).
        break;
    case Op::LootItem:
        if (auto l = decode_loot_item(p)) {
            if (!loot_) break;
            if (loot_->pending_requests != 0) --loot_->pending_requests;
            // Handle_OP_LootItem @0x6bd210: a negative auto loot or slot is a refusal ("You may not loot that item
            // from this corpse.", 0x111); otherwise the looted item leaves the window, or with a count below its
            // stack only that many; then the loot-all queue sends its next request.
            auto slot = static_cast<std::int32_t>(static_cast<std::uint32_t>(l->slot) | (static_cast<std::uint32_t>(l->unknown10) << 16));
            if (l->auto_loot < 0 || slot < 0) {
                loot_close_on_complete_ = false;
                system(1370, {}, 0x111);
            } else if (auto it = loot_->items.find(static_cast<std::int16_t>(slot)); it != loot_->items.end()) {
                auto count = static_cast<std::int32_t>(l->unknown16);
                auto stack = static_cast<std::int32_t>(it->second.stack_count);
                if (stack > 1 && count > 0 && count < stack) it->second.stack_count = static_cast<std::uint32_t>(stack - count);
                else loot_->items.erase(it);
            }
            if (extension_loot_all_) { continue_extension_loot_all(); break; }
            if (!loot_all_queue_.empty()) {
                std::int16_t next = loot_all_queue_.front();
                loot_all_queue_.pop_front();
                send_loot_item(next, true);
                break;
            }
            // The last answer of a Loot All closes the window (bCloseOnComplete, unless a no-drop question is open).
            // Every reply advances the queue, an individual loot's too, as in the original; Hailstone also waits
            // for every outstanding reply before closing (the original's timing is untraced, docs/unknowns.md),
            // and the Loot All counts as active until then, so a repeated Loot All cannot rescan meanwhile.
            const bool closing = loot_close_on_complete_ && !loot_popup_pending_;
            loot_all_active_ = loot_all_active_ && closing && loot_->pending_requests != 0;
            if (closing && loot_->pending_requests == 0) end_loot();
        }
        break;
    case Op::LootComplete:
        // unk_CLootWnd_ResetLootSession @0x6bd0b0: the target goes, a looting player stands up, the window hides.
        reset_loot_session();
        break;
    case Op::MoneyUpdate:
        if (auto c = decode_money_update(p)) coins_ = *c;
        break;
    case Op::Sound:
    case Op::CashReward: {
        // EQEmu's QuestReward / CashReward add the coin (AddMoneyToPP, per denomination) without a coin update.
        // EQEmu's standalone chime uses OP_Sound without a recipient.
        auto r = op == Op::Sound ? decode_quest_reward(p) : decode_cash_reward(p);
        if (!r || (r->target_id && *r->target_id != world_.player_id)) break;
        coins_.platinum += r->coins.platinum;
        coins_.gold += r->coins.gold;
        coins_.silver += r->coins.silver;
        coins_.copper += r->coins.copper;
        // Only OP_Sound reaches the coin-received wave at 0x4c7ff6, after the four amounts: the case at 0x4c7d39
        // ends in EqSoundManager::WavePlay(0x8d, 0). OP_CashReward (`0x4c636d` -> `0x4bcef0`) credits the coins
        // and never plays (docs/formats/audio.md).
        if (op == Op::Sound) {
            SoundCue cue;
            cue.kind = SoundCue::Kind::Wave;
            cue.spell = game::kSoundEndQuest;
            if (!r->target_id) cue.context = SoundCue::Context::AAGain;
            presentation_.sound_cues.push_back(cue);
        }
        break;
    }
    default:
        break;
    }
}

// ---------------------------------------------------------------- moves

void GameConnection::refresh_worn_slot(int slot) {
    // PcClient_RefreshWornSlotVisual: our own model shows what we wear, its
    // ornament included (game::worn_look). The server sends OP_WearChange to
    // everyone else, not to us. The held models are DoItemSlot's (do_item_slot).
    int ms = game::material_slot(slot);
    if (ms < 0) return;
    auto it = world_.spawns.find(world_.player_id);
    if (it == world_.spawns.end()) return;
    const Item* item = inventory_.at(ItemSlot::possessions(static_cast<std::int16_t>(slot)));
    game::WornLook look;
    if (item) look = game::worn_look(*item, ms);
    game::apply_wear_change(it->second.appearance, static_cast<std::uint8_t>(ms), look.material, look.hero_forge,
                            look.tint, look.variation, look.elite_material, look.new_armor_type);
    refresh_instrument_state();
}

void GameConnection::do_item_slot(int slot) {
    // PlayerClient::DoItemSlot @0x593680, which CInvSlot calls after a move through a weapon slot
    // (ItemGlobalIndex_IsWeaponSlot @0x694020: possessions 11, 13 or 14). Each SetHeldModel tells the zone.
    // - 13 or 14: both hands show the primary and the secondary ("0" for an empty one); with both empty, hand 8
    //   then shows the range item.
    // - 11: with a range item, hand 7 is "0" and hand 8 the range item; without one, the primary and secondary.
    // It returns first for 13 or 14 while the player's Animation (+0x10c0) is 9, which is not modelled
    // (docs/unknowns.md).
    const auto holds = [this](std::int16_t s) { return inventory_.at(ItemSlot::possessions(s)) != nullptr; };
    if (slot == kSlotRange) {
        const bool range = holds(kSlotRange);
        set_held_model(game::kSlotPrimary, range ? -1 : kSlotPrimary);
        set_held_model(game::kSlotSecondary, range ? kSlotRange : kSlotSecondary);
        return;
    }
    if (slot != kSlotPrimary && slot != kSlotSecondary) return;
    set_held_model(game::kSlotPrimary, kSlotPrimary);
    set_held_model(game::kSlotSecondary, kSlotSecondary);
    if (!holds(kSlotPrimary) && !holds(kSlotSecondary) && holds(kSlotRange))
        set_held_model(game::kSlotSecondary, kSlotRange);
}

void GameConnection::set_held_model(int held, int item_slot) {
    if (held != game::kSlotPrimary && held != game::kSlotSecondary) return;
    auto it = world_.spawns.find(world_.player_id);
    if (it == world_.spawns.end()) return;
    const Item* item =
        item_slot >= 0 ? inventory_.at(ItemSlot::possessions(static_cast<std::int16_t>(item_slot))) : nullptr;
    // ItemBase_GetIDFile(0x22) @0x7b3e70 reads the model for the slot the item is in: the secondary's (14) prefers
    // its own ornament string; the primary's and the range item's (11) take the main one (game::worn_look 7).
    game::WornLook look;
    if (item) look = game::worn_look(*item, item_slot == kSlotSecondary ? game::kSlotSecondary : game::kSlotPrimary);
    game::Appearance& a = it->second.appearance;
    const auto slot = static_cast<std::uint8_t>(held);
    game::apply_wear_change(a, slot, look.material, 0, look.tint);
    refresh_held_types();
    // SetHeldModel's last step (quiet 0, online): {spawn id, the model number, tint, slot}. Stock EQEmu relays it to
    // the other clients in the zone (Client::Handle_OP_WearChange) and keeps no state of it, so a later zone-in shows
    // the worn primary and secondary again. The model is the IT number (0 for "0"); the four dwords after it stay 0
    // as SetHeldModel leaves them. The tint is ItemBase_GetPaletteTintIndex of the primary (slot 7) or secondary
    // (slot 8) item, a definition field (+0x570) the item serialisation is not known to carry: 0 (docs/unknowns.md).
    if (!zone_ready_) return;
    WearChange w;
    w.spawn_id = static_cast<std::uint16_t>(world_.player_id);
    w.armor.material = look.material;
    w.slot = slot;
    send_zone(encode(w));
}

void GameConnection::refresh_held_types() {
    auto it = world_.spawns.find(world_.player_id);
    if (it == world_.spawns.end()) return;
    game::Spawn& me = it->second;
    for (std::size_t hand = 0; hand < 2; ++hand) {
        const int held = hand == 0 ? game::kSlotPrimary : game::kSlotSecondary;
        const std::uint32_t model = me.appearance.material[held];
        std::uint8_t type = game::kHeldUnknown;
        // The items that hand shows (do_item_slot): the primary's, or the secondary's or the range item's.
        const std::int16_t slots[2] = {hand == 0 ? kSlotPrimary : kSlotSecondary,
                                       hand == 0 ? static_cast<std::int16_t>(-1) : kSlotRange};
        for (const std::int16_t slot : slots) {
            const Item* item = model && slot >= 0 ? inventory_.at(ItemSlot::possessions(slot)) : nullptr;
            if (item && game::worn_look(*item, slot == kSlotSecondary ? game::kSlotSecondary : game::kSlotPrimary)
                                .material == model) {
                type = item->item_type;
                break;
            }
        }
        me.hand_item_type[hand] = type;
        me.hand_item_model[hand] = model;
    }
}

void GameConnection::refresh_instrument_state() {
    refresh_held_types(); // the same moments: the hands' items or the own spawn record changed
    // PcClient_RefreshWornSlotVisual's instrument bit (0x5923f0): the local player's PlayerState bit 0x10 is set
    // when the primary or secondary hand holds an instrument (item types 23..26), and the transition is sent as
    // OP_PlayerStateAdd / OP_PlayerStateRemove. The server relays it for other players; it does not echo our own
    // packet back to us. Stock EQEmu registers those handlers only once the client is connected, so a bit set during
    // the zone-in waits for OP_ClientReady; `instrument_published_` is what the zone has been told.
    auto it = world_.spawns.find(world_.player_id);
    if (it == world_.spawns.end()) return;
    bool holds = false;
    for (std::int16_t slot : {kSlotPrimary, kSlotSecondary}) {
        const Item* item = inventory_.at(ItemSlot::possessions(slot));
        if (item && is_instrument_item_type(item->item_type)) {
            holds = true;
            break;
        }
    }
    if (holds) it->second.player_state |= kPlayerStateInstrument;
    else it->second.player_state &= ~kPlayerStateInstrument;
    if (!zone_ready_ || holds == instrument_published_) return;
    // Only a packet queued for this zone session counts as published; a dropped hook or a closed session leaves the
    // state unpublished, so the next refresh tries again.
    if (send_zone(encode_player_state(holds, PlayerState{world_.player_id, kPlayerStateInstrument})))
        instrument_published_ = holds;
}

bool GameConnection::move_item(const ItemSlot& from, const ItemSlot& to, std::uint32_t count) {
    // CInvSlotMgr::MoveItem @00698d80: swap locally, then tell the server. MoveItem itself plays nothing; the
    // item-moved wave belongs to its callers (item_moved_sound).
    if (move_blocked_by_cast(from, to)) return false;
    // A zone resume's gap refuses the move before the swap, so the client's view stays the zone's (client-resume.md 12).
    if (resume_gap_refuses(Op::MoveItem)) return false;
    if (!inventory_.swap(from, to)) return false;
    // Hailstone: an item this swap leaves on the cursor is the player's own pickup.
    if ((from.same(cursor_slot()) || to.same(cursor_slot())) && inventory_.cursor())
        mark_cursor_origin(CursorOrigin::Inventory);
    log::debug("move item {}/{}/{} -> {}/{}/{} count {}", from.type, from.slot, from.sub, to.type, to.slot, to.sub, count);
    MoveItem m;
    m.from = from;
    m.to = to;
    m.count = count;
    const bool sent = send_zone(encode(m));
    if (is_worn(from)) refresh_worn_slot(from.slot);
    if (is_worn(to)) refresh_worn_slot(to.slot);
    // CInvSlot calls DoItemSlot with the slot clicked (the one that is not the cursor) when it is a weapon slot. A
    // move the zone was not told of is shown to no one else.
    if (sent && is_weapon_slot(to)) do_item_slot(to.slot);
    else if (sent && is_weapon_slot(from)) do_item_slot(from.slot);
    // CTradeWnd_OnTradeItemMoved (game/trade_rules.h): a move into or out of a trade slot clears both ready flags.
    if (trade_) {
        game::TradeFlags f{trade_->their_ready, trade_->my_ready};
        if (game::trade_item_moved(f, from.type == kInvTrade ? 3 : 0, to.type == kInvTrade ? 3 : 0)) {
            trade_->their_ready = f.his_ready != 0;
            trade_->my_ready = f.my_ready != 0;
        }
    }
    return true;
}

bool GameConnection::move_blocked_by_cast(const ItemSlot& from, const ItemSlot& to) const {
    // Hailstone: EQEmu's Client::Handle_OP_MoveItem kicks the player ("Inventory desync") for an OP_MoveItem whose
    // source is not the cursor (server slots 0..32, or above 39: bags, bank, world) while a spell that is not a bard
    // song is being cast. Its OP_MoveMultipleItems has no such test. The client never sends one: the safe side of the
    // server's test (any cast that is not our own bard song counts). This guards the moves made for the player too
    // (merges, splits, sorts, scripts), which the original has no counterpart for.
    // Hailstone: a deliberate difference from RoF2 for the slot click (click_slot). CInvSlot::HandleLButtonUp
    // @0x695670 and HandleRButtonUp @0x697250 ignore every click on an inventory slot, silently, while CastingData
    // holds a valid spell that CharacterZoneClient::BardCastBard @0x432960 does not exempt (tested after the Ctrl /
    // Shift shortcuts, the Inspect and bank-limit checks, the bazaar route and the item-pending check): a put-down or
    // swap from the cursor does nothing either. Hailstone refuses only a pickup, with a line of its own, and lets a
    // put-down or swap from the cursor through, which the server takes.
    if (!spells_.casting.casting() || from.same(to) || from.same(cursor_slot())) return false;
    const game::SpellData* s = spell_table_ ? spell_table_->get(spells_.casting.spell) : nullptr;
    return !(s && bard_song(*s));
}

void GameConnection::item_moved_sound(SoundCue::Context context) {
    SoundCue cue;
    cue.kind = SoundCue::Kind::Wave;
    cue.spell = game::kSoundItemMoved;
    cue.context = context;
    presentation_.sound_cues.push_back(cue);
}

SoundCue::Context GameConnection::worn_context(const ItemSlot& from, const ItemSlot& to) const {
    return is_worn(from) || is_worn(to) ? SoundCue::Context::ItemWorn : SoundCue::Context::None;
}

void GameConnection::click_slot(const ItemSlot& slot, bool shift, bool ctrl) {
    if (!in_zone_before_exit() || pstatus_.dead) return;
    // With option cast_put_down off (set_cast_put_down), RoF2's test: CInvSlot::HandleLButtonUp @0x695670 does
    // nothing, silently, while CastingData holds a valid spell CharacterZoneClient::BardCastBard @0x432960 does not
    // let through (on the player's class), for every slot it handles: a pickup, a put-down or swap, a trade or a
    // corpse slot. Its earlier steps (the Ctrl+Shift and Alt shortcuts, the Inspect and bank-limit checks, the bazaar
    // route) take no action here or none that this click makes; the merchant, trade and corpse steps come after it.
    if (!cast_put_down_ && spells_.casting.casting()) {
        // A spell id the table lacks fails IsValidSpellID, which skips the test (as right_click_item_original does).
        const game::SpellData* s = spell_table_ ? spell_table_->get(spells_.casting.spell) : nullptr;
        if (s && !bard_cast_bard(*s, visible_class())) return;
    }
    if (slot.type == kInvCorpse) {
        loot_item(slot.slot, false, shift, ctrl);
        return;
    }
    if (slot.type == kInvTrade) {
        // A click on an own trade slot offers the cursor item (items never leave the trade). A drop that moved
        // something plays the item-moved wave (CInvSlot::HandleLButtonUp @0x69633a).
        if (const Item* held = inventory_.cursor()) {
            const std::uint32_t count = held->stack_count;
            trade_drop_cursor(slot.slot);
            const Item* after = inventory_.cursor();
            if (!after || after->stack_count != count) item_moved_sound();
        }
        return;
    }
    // CInvSlot::HandleLButtonUp. Every move it makes that succeeds, a pick-up or a put-down in any window, ends in
    // the item-moved wave 0x92 (2D, @0x697148 after MoveItem; a stack split through the quantity dialog,
    // CInvSlot::SliderComplete, plays nothing). Bank slots exist only in the
    // open bank window; one beyond CBankWnd::GetNumBankSlots is ignored
    // (InvSlot_IsBankSlotBeyondLimit @00694140), as are shared bank slots
    // beyond the window's two.
    if (slot.type == kInvBank || slot.type == kInvSharedBank) {
        if (!bank_ || slot.slot < 0) return;
        if (slot.type == kInvBank && slot.slot >= bank_->slots) return;
        if (slot.type == kInvSharedBank && slot.slot >= game::kSharedBankSlots) return;
    } else if (slot.type == kInvWorld) {
        // An open tradeskill container's slots (OP_ClickObjectAction; EQEmu's world containers hold 10).
        if (!world_container_ || slot.slot < 0 || slot.slot >= game::kWorldContainerSlots || slot.sub >= 0) return;
    } else if (slot.type != kInvPossessions || slot.slot < 0 || slot.slot > kSlotCursor) {
        return;
    }
    const ItemSlot cursor = cursor_slot();
    if (slot.same(cursor)) return;
    if (quantity_) return; // the quantity dialog is open
    // While a merchant window is open a click selects the item for it and
    // nothing moves (step 3).
    if (merchant_ && merchant_->open) {
        if (slot.type == kInvPossessions) merchant_select(slot);
        return;
    }
    Item* held = inventory_.at(cursor);
    Item* there = inventory_.at(slot);
    auto say = [&](std::uint32_t id, std::vector<std::string> args) {
        chat(ChatEvent::Kind::System, files_->strings.format(id, args));
    };
    if (!held) {
        // Pick up (step 4).
        if (!there) return;
        if (move_blocked_by_cast(slot, cursor)) {
            // Hailstone: a deliberate difference from RoF2, whose slot click does nothing at all here, silently
            // (move_blocked_by_cast). This line is Hailstone's own.
            chat(ChatEvent::Kind::System, "You can't pick up items while casting.");
            return;
        }
        if (there->stackable()) {
            // CQuantityWnd::Open(max = min(StackCount, MaxStackSize), start max, min 0, useKeys)
            // (game/quantity_dialog.h): Shift takes all, Ctrl one, a stack of one goes at once;
            // otherwise the dialog opens at the maximum.
            game::QuantityOpen q;
            q.max = static_cast<std::int32_t>(std::min(there->stack_count, there->max_stack));
            q.start = q.max;
            q.shift = shift;
            q.ctrl = ctrl;
            game::QuantityResult r = game::quantity_dialog_open(q);
            if (r.closed) return;
            quantity_ = QuantityRequest{slot, static_cast<std::uint32_t>(q.max), static_cast<std::uint32_t>(r.slider)};
            if (r.accepted) finish_quantity(static_cast<std::uint32_t>(r.quantity));
            else quantity_->selection = item_identity(*there);
            return;
        }
        if (slot.type == kInvSharedBank) {
            if (auto r = game::lore_pickup_refusal(*there, inventory_)) {
                say(r.eqstr, {there->name});
                return;
            }
        }
        if (move_item(slot, cursor, 0)) item_moved_sound(worn_context(slot, cursor));
        return;
    }
    // Put down (step 5).
    if (slot.type == kInvPossessions && slot.sub < 0 && slot.slot < kEquipmentSlots) {
        const Item* primary = inventory_.at(ItemSlot::possessions(kSlotPrimary));
        const Item* secondary = inventory_.at(ItemSlot::possessions(kSlotSecondary));
        bool dual_wield = profile_ && profile_->skills.size() > 22 && profile_->skills[22] > 0;
        // CInvSlot::HandleLButtonUp: CanItemGoInEquipSlot false does nothing, without
        // a word; then CanUseItem(cursor, 0, 0), the class check only, else eqstr 6611 (colour 0xd).
        if (!game::can_go_in_equip_slot(*held, slot.slot, primary, secondary, dual_wield, inv_slot_available(slot.slot)))
            return;
        // A server's client may answer CanUseItem true for everything (the NMS patch's detour; only the server checks).
        if (!server_ext().can_use_all_items(*this) && !game::can_use_class(*held, player_class_mask())) {
            say(game::kEqstrCannotEquipClass, {held->name}); // Your class, deity, and/or race may not equip %1
            return;
        }
        // A worn slot and an Attuneable item whose NoDrop flag is clear: ConfirmationDialog type 0x7a with eqstr
        // 5912 "Are you sure you wish to Attune your %1 to your character?"; nothing moves until the answer.
        if (held->attuneable && held->attuned == 0) {
            ask(Confirmation{kConfirmAttune, files_->strings.format(5912, std::vector<std::string>{held->name}),
                             cursor_selection(slot), slot});
            return;
        }
    }
    if (slot.type == kInvBank) {
        if (auto r = game::bank_refusal(*held)) {
            say(r.eqstr, {held->name});
            return;
        }
    } else if (slot.type == kInvSharedBank) {
        // The item coming out (a swap) must pass the lore test first.
        if (there) {
            if (auto r = game::lore_pickup_refusal(*there, inventory_)) {
                say(r.eqstr, {there->name});
                return;
            }
        }
        if (auto r = game::shared_bank_refusal(*held, inventory_)) {
            say(r.eqstr, {held->name, r.arg});
            return;
        }
    }
    // MoveItem with bMoveBagContents (Ctrl held, bForceBag 0): a bag at a top-level slot outside a world container
    // takes the cursor item, or the cursor bag's contents, through OP_MoveMultipleItems.
    if (ctrl && there && there->is_bag() && slot.sub < 0 && slot.type != kInvWorld) {
        if (move_into_bag(slot)) item_moved_sound();
        return;
    }
    if (slot.sub >= 0) {
        const Item* bag = inventory_.at(slot.parent());
        if (!bag || !bag->is_bag() || slot.sub >= bag->bag_slots) return;
        int fit = game::bag_fit(*bag, *held);
        if (fit != 1) {
            if (auto id = game::bag_fit_message(fit)) say(id, {held->name, bag->name});
            return;
        }
    }
    // Send_OP_MoveItem / ItemContainer_MergeStacks: as much as fits. A full
    // stack of the same item does not swap (MoveItem fails on CanStackWith).
    if (there && game::can_stack_with(*held, *there)) {
        if (merge_stacks(cursor, slot) != kMergeNothing) item_moved_sound(worn_context(cursor, slot));
        return;
    }
    if (move_item(cursor, slot, 0)) item_moved_sound(worn_context(cursor, slot));
}

void GameConnection::finish_quantity(std::uint32_t quantity) {
    // CInvSlot::SliderComplete @00695270: 0 does nothing; less than the
    // stack clones the item with that count onto the cursor, takes it off
    // the source and sends OP_MoveItem {slot, cursor, quantity}; the whole
    // stack is an ordinary move (count 0).
    if (!quantity_) return;
    QuantityRequest q = std::move(*quantity_);
    quantity_.reset();
    if (q.op == QuantityOp::Loot || q.op == QuantityOp::ExtensionLoot) {
        // CLootWnd::WndNotification @0x6be180 message 0x24: the kept request with the quantity, sent as it is (0
        // included).
        if (!current_loot_selection(q.slot.slot, q.selection)) return;
        if (q.op == QuantityOp::ExtensionLoot) confirm_extension_loot_quantity(q.slot.slot, q.auto_loot, quantity);
        else send_loot_item(q.slot.slot, q.auto_loot, quantity);
        return;
    }
    if (!in_zone_before_exit() || zone_change_pending_ || quantity == 0 || inventory_.cursor()) return;
    Item* item = inventory_.at(q.slot);
    // Shift and Ctrl complete synchronously. Only a displayed slider needs a snapshot.
    if (!item || (!q.selection.empty() && q.selection != item_identity(*item))) return;
    const ItemSlot cursor = cursor_slot();
    if (move_blocked_by_cast(q.slot, cursor)) return; // a cast begun while the dialog was open
    if (quantity < item->stack_count) {
        Item part = *item;
        part.stack_count = quantity;
        item->stack_count -= quantity;
        inventory_.put(cursor, std::move(part));
        mark_cursor_origin(CursorOrigin::Inventory); // Hailstone: part of a stack the player picked up
        MoveItem m;
        m.from = q.slot;
        m.to = cursor;
        m.count = quantity;
        send_zone(encode(m));
        return;
    }
    move_item(q.slot, cursor, 0);
}

std::string GameConnection::cursor_selection(const ItemSlot& destination) const {
    // Hailstone: distinguish even another copy placed on the cursor, and in-place changes to a stack or bag.
    const auto* held = inventory_.cursor();
    const auto* worn = is_worn(destination) ? inventory_.at(destination) : nullptr;
    return std::format("{}:{}:{}:{}:{}:{}:{}", inventory_.cursor_placement(), cursor_coins_[0], cursor_coins_[1],
                       cursor_coins_[2], cursor_coins_[3], held ? item_identity(*held) : std::string{},
                       worn ? item_identity(*worn) : std::string{});
}

bool GameConnection::refuse_destroy_cursor() {
    const auto* held = inventory_.cursor();
    if (held && held->no_destroy()) {
        chat(ChatEvent::Kind::System, "This item may not be destroyed.");
        return true;
    }
    return refuse_kept(held, "destroy");
}

void GameConnection::destroy_cursor() {
    if (!in_zone_before_exit()) return;
    if (!inventory_.cursor()) {
        // DestroyHeldItemOrMoney's coin part: OP_MoveCoin {cursor, -1, the highest coin held twice, its amount}, then
        // the cursor's coin is gone.
        std::uint32_t coins[4] = {cursor_coins_[0], cursor_coins_[1], cursor_coins_[2], cursor_coins_[3]};
        if (auto d = game::destroy_cursor_coin(coins)) {
            const auto current = [this, before = cursor_coins_] { return !inventory_.cursor() && cursor_coins_ == before; };
            if (send_zone(encode(MoveCoin{kCoinCursor, -1, d->type, d->type, d->amount}), true, current))
                cursor_coins_ = {};
        }
        return;
    }
    if (refuse_destroy_cursor()) return;
    // DestroyHeldItemOrMoney @005862f0: OP_MoveItem {cursor, nowhere, 0}.
    MoveItem m;
    m.from = cursor_slot();
    m.to = ItemSlot::invalid();
    // A packet hook can drop the request or replace the cursor before the send returns.
    const auto current = [this, selection = cursor_selection({})] { return selection == cursor_selection({}); };
    if (send_zone(encode(m), true, current)) inventory_.take(cursor_slot());
}

void GameConnection::destroy_held(bool always_ask) {
    // CInventoryWnd::DestroyHeld @0x692340 (game/item_options.h).
    if (!in_zone_before_exit() || !profile_) return;
    const Item* held = inventory_.cursor();
    if (refuse_destroy_cursor()) return;
    game::DestroyInput in;
    in.item = held != nullptr;
    in.money = std::any_of(cursor_coins_.begin(), cursor_coins_.end(), [](std::uint32_t c) { return c != 0; });
    in.satchel_in_trader = held && held->is_bag() && held->bag_type == 0x33 && trader_.window_open && trader_.trader;
    in.real_estate = held && game::is_or_contains_real_estate(*held);
    in.fast_destroy = !always_ask && client_option(game::ClientOption::FastItemDestroy);
    game::DestroyResult r = game::destroy_held_decision(in);
    switch (r.decision) {
    case game::DestroyDecision::Nothing:
        return;
    case game::DestroyDecision::SatchelRefused: {
        Confirmation c;
        c.id = kConfirmNotice;
        c.text = game::kDestroySatchelText;
        c.timeout_ms = game::kDestroyConfirmMs;
        c.ok_only = true;
        ask(std::move(c));
        return;
    }
    case game::DestroyDecision::DestroyNow:
        destroy_cursor();
        return;
    case game::DestroyDecision::Confirm: {
        Confirmation c;
        c.id = kConfirmDestroy;
        c.value = cursor_selection(c.slot);
        c.text = r.eqstr == game::kStrDestroyMoney ? files_->strings.format(r.eqstr, std::vector<std::string>{})
                                                   : files_->strings.format(r.eqstr, std::vector<std::string>{held->name});
        c.timeout_ms = game::kDestroyConfirmMs;
        ask(std::move(c));
        return;
    }
    }
}

bool GameConnection::auto_inventory(bool* equipped) {
    // AutoInventoryCursorItem @004fe090: a stack first merges into the worn slots (0..22) holding the same item that
    // CanItemGoInEquipSlot takes, when CharacterZoneClient::CanUseItem(item, 0, 0) (the class check) passes
    // (Send_OP_MoveItem; done when all of it went); Hailstone then tops up the stacks in the packs (top_up_pack_stacks,
    // a deliberate difference in order, see there); then a common item that is not an unattuned Attuneable goes into
    // the first empty worn slot taking it with the same class check; else the first free general slot, else the
    // first bag with room (PcZoneClient_AutoInventoryOrDropItem).
    if (equipped) *equipped = false;
    if (!in_zone_before_exit()) return false;
    const Item* held = inventory_.cursor();
    if (!held) return false;
    const ItemSlot cursor = cursor_slot();
    const Item* primary = inventory_.at(ItemSlot::possessions(kSlotPrimary));
    const Item* secondary = inventory_.at(ItemSlot::possessions(kSlotSecondary));
    bool dual_wield = profile_ && profile_->skills.size() > 22 && profile_->skills[22] > 0;
    if (held->stackable() && can_use_item_class(*held)) {
        for (std::int16_t s = 0; s < kEquipmentSlots && held; ++s) {
            const Item* there = inventory_.at(ItemSlot::possessions(s));
            if (!there || there->id != held->id ||
                !game::can_go_in_equip_slot(*held, s, primary, secondary, dual_wield, inv_slot_available(s)))
                continue;
            const int merged = merge_stacks(cursor, ItemSlot::possessions(s));
            // Some of the stack went into a worn slot, even when the rest is stowed elsewhere below.
            if (merged != kMergeNothing && equipped) *equipped = true;
            if (merged == kMergeAll) return true;
            held = inventory_.cursor();
        }
    }
    // Hailstone (option pack_stacks_first, set_pack_stacks_first): the pack stacks before the empty worn slot. Off,
    // RoF2's order: AutoInventoryCursorItem @0x4fe090 tries the empty worn slot first and tops up the pack stacks in
    // PcZoneClient_AutoInventoryOrDropItem @0x586710, after it.
    if (pack_stacks_first_ && held->stackable() && top_up_pack_stacks()) return true;
    held = inventory_.cursor();
    if (held->item_class == 0 && !(held->attuneable && !held->attuned)) {
        for (std::int16_t s = 0; s < kEquipmentSlots; ++s) {
            ItemSlot to = ItemSlot::possessions(s);
            if (inventory_.at(to) ||
                !game::can_go_in_equip_slot(*held, s, primary, secondary, dual_wield, inv_slot_available(s)) ||
                !can_use_item_class(*held))
                continue;
            // AutoInventoryCursorItem plays the item-moved wave itself for an empty worn slot (@0x4fe388).
            if (move_item(cursor, to, 0)) item_moved_sound(SoundCue::Context::ItemWorn);
            if (equipped) *equipped = true;
            return true;
        }
    }
    if (!pack_stacks_first_ && held->stackable() && top_up_pack_stacks()) return true;
    return stow_cursor_in_packs();
}

bool GameConnection::top_up_pack_stacks() {
    // RoF2 tops up the pack stacks too, in this order: PcZoneClient_AutoInventoryOrDropItem @0x586710 repeats
    // @0x7e5ee0 -> @0x7e58a0 while a merge was partial, which for a stackable item runs ItemContainer_MergeStacks over
    // general slots 23..last in slot order, then (merging only) into each bag that takes the item, and only then
    // looks for a free general slot, then a free bag slot. The stacks in the general slots in slot order, then those
    // in each bag (one the item may go in, game::bag_fit) in slot order; a full stack is skipped.
    // Hailstone: a deliberate difference from RoF2 in when this runs. AutoInventoryCursorItem @0x4fe090 fills the
    // worn stacks, then puts a common item in the first empty worn slot, and calls @0x586710 only after that; Hailstone
    // tops up the pack stacks before the empty worn slot (arrows with an empty ammo slot and a part stack in a quiver
    // go to the quiver, where RoF2 fills the ammo slot). Each merge is the same
    // OP_MoveItem {cursor, slot, count moved} as the worn slots' (EQEmu's SwapItem merges a partial count into a stack
    // of the same item).
    if (state_ != ConnectionState::InZone) return false;
    const ItemSlot cursor = cursor_slot();
    const Item* held = inventory_.cursor();
    if (!held || !held->stackable()) return false;
    auto merge_into = [&](const ItemSlot& to) {
        const Item* there = inventory_.at(to);
        if (!there || !game::can_stack_with(*held, *there) || there->stack_count >= there->max_stack) return false;
        if (merge_stacks(cursor, to) == kMergeAll) return true;
        held = inventory_.cursor();
        return false;
    };
    for (std::int16_t s = kSlotGeneral1; s <= kSlotGeneral10; ++s)
        if (merge_into(ItemSlot::possessions(s))) return true;
    for (std::int16_t s = kSlotGeneral1; s <= kSlotGeneral10; ++s) {
        const Item* bag = inventory_.at(ItemSlot::possessions(s));
        if (!bag || !bag->is_bag() || game::bag_fit(*bag, *held) != 1) continue;
        for (std::int16_t i = 0; i < bag->bag_slots; ++i)
            if (merge_into(ItemSlot::possessions(s, i))) return true;
    }
    return false;
}

bool GameConnection::stow_cursor_in_packs() {
    if (state_ != ConnectionState::InZone) return false;
    const Item* held = inventory_.cursor();
    if (!held) return false;
    const ItemSlot cursor = cursor_slot();
    for (std::int16_t s = kSlotGeneral1; s <= kSlotGeneral10; ++s) {
        if (!inventory_.at(ItemSlot::possessions(s))) {
            move_item(cursor, ItemSlot::possessions(s), 0);
            return true;
        }
    }
    for (std::int16_t s = kSlotGeneral1; s <= kSlotGeneral10; ++s) {
        const Item* bag = inventory_.at(ItemSlot::possessions(s));
        if (!bag || !bag->is_bag() || game::bag_fit(*bag, *held) != 1) continue;
        for (std::int16_t i = 0; i < bag->bag_slots; ++i) {
            ItemSlot to = ItemSlot::possessions(s, i);
            if (!inventory_.at(to)) {
                move_item(cursor, to, 0);
                return true;
            }
        }
    }
    return false;
}

void GameConnection::drop_on_doll() {
    if (!in_zone_before_exit()) return;
    if (inventory_.cursor()) {
        // CInventoryWnd::HandleLButtonUp @0x692ec0: the item-moved wave when the cursor ends up empty.
        bool equipped = false;
        auto_inventory(&equipped);
        if (!inventory_.cursor()) item_moved_sound(equipped ? SoundCue::Context::ItemWorn : SoundCue::Context::None);
        if (const Item* still = inventory_.cursor(); still && still->id != kKronoItemId) system(5290, {}, 0xd);
        return;
    }
    // CDisplay +0x11: 1 + the first cursor coin counter above zero, platinum first (cursor_coins_ is copper first).
    for (int c = 0; c < 4; ++c)
        if (cursor_coins_[static_cast<std::size_t>(3 - c)] > 0) {
            inventory_money_button(c, -1, nullptr);
            return;
        }
}

bool GameConnection::inv_slot_available(int slot) const {
    // CharacterBase_IsInvSlotAvailable: the profile's slot mask (+0x341c, PcBase_SetInventorySlotBitmask, from the
    // player profile); the power source needs expansion flag 0x1000; the general slots go up to 32
    // (GetLastUsableInvSlot with the full inventory).
    return game::inv_slot_available(slot, profile_ ? profile_->inventory_slot_mask : 0xffffffffu,
                                    profile_ ? profile_->expansions : 0, 32);
}

bool GameConnection::can_use_item_full(const Item& item) const {
    // CharacterZoneClient::CanUseItem(item, 1, 0): class, then deity, level, race (not for scrolls) and prestige
    // (taken as allowed: the free-to-play restriction does not apply on this server). A server's client may answer
    // true for everything (the NMS patch's detour).
    if (server_ext().can_use_all_items(*this)) return true;
    const game::Spawn* me = world_.player();
    std::int32_t level = static_cast<std::int32_t>(pstatus_.level);
    std::int32_t race = profile_ ? static_cast<std::int32_t>(profile_->race) : (me ? static_cast<std::int32_t>(me->race) : 0);
    std::int32_t deity = profile_ ? static_cast<std::int32_t>(profile_->deity) : 0;
    return game::can_use_item(
        item.item_class, item.classes, player_class_mask(), true, item.item_type,
        [&] { return game::can_use_item_deity(true, deity, item.deity, false, true, nullptr); },
        [&] { return game::can_use_item_level(level, static_cast<std::int32_t>(item.req_level), false, true, nullptr); },
        [&] { return game::can_use_item_race(race, item.races, false, true, nullptr); }, [] { return true; });
}

void GameConnection::equip_attuned(const ItemSlot& slot) {
    // ConfirmationDialog_HandleResponse case 0x7a (yes, with a local PC): MoveItem(cursor 33, slot, 1, 1, 0, 0),
    // which sets NoDropFlag 1 for an attuneable item landing in a worn slot and sends the usual OP_MoveItem
    // {from 33, to slot, count 0}; then the item-moved wave 0x92, whether or not the move went through. A no leaves
    // the item on the cursor.
    if (!in_zone_before_exit()) return;
    Item* held = inventory_.at(cursor_slot());
    if (!held || !held->attuneable || held->attuned || !is_worn(slot) || move_blocked_by_cast(cursor_slot(), slot)) return;
    held->attuned = 1;
    move_item(cursor_slot(), slot, 0);
    item_moved_sound(SoundCue::Context::ItemWorn); // `slot` is worn (checked above)
}

void GameConnection::container_sound(std::uint32_t bag_type, bool open, bool in_bank) {
    // CContainerMgr::OpenContainer @0x65cae0 / CloseContainer @0x65d2f0 (through 0x65d180) play it with
    // EqSoundManager::WavePlay(sound, 0): a 2D wave.
    SoundCue cue;
    cue.kind = SoundCue::Kind::Wave;
    cue.spell = static_cast<std::uint32_t>(game::container_sound(bag_type, open));
    cue.context = in_bank ? SoundCue::Context::BankBag : SoundCue::Context::Bag;
    presentation_.sound_cues.push_back(cue);
}

bool GameConnection::move_into_bag(const ItemSlot& to, bool force_bag) {
    // CInvSlotMgr::MoveItem's bag path: a placeable target or cursor bag prints eqstr
    // 5311 and fails. Then the list (the cursor item, or each item of a non-empty cursor bag, which stays on the
    // cursor; with bForceBag the target bag's items into the cursor bag too) is resolved as ProcessMove resolves it
    // (game/bag_move.h: stacks first, then the first free slot) and sent as OP_MoveMultipleItems only when every
    // entry found a place; else 12934 / 5215 / 5214.
    const ItemSlot cursor = cursor_slot();
    const Item* held = inventory_.at(cursor);
    const Item* bag = inventory_.at(to);
    if (!held || !bag || !bag->is_bag()) return false;
    auto say = [&](std::uint32_t id, std::vector<std::string> args) {
        chat(ChatEvent::Kind::System, files_->strings.format(id, args));
    };
    if (bag->placeable_flags() != 0 || (held->is_bag() && held->placeable_flags() != 0)) {
        say(5311, {bag->placeable ? bag->name : held->name});
        return false;
    }
    game::BagMovePlan plan = game::plan_bag_move(*held, *bag, force_bag);
    if (plan.eqstr) {
        say(plan.eqstr, plan.args);
        return false;
    }
    if (plan.moves.empty()) return false;
    auto source = [&](const game::BagMove& m) {
        switch (m.from) {
        case game::BagMove::Where::Cursor: return cursor;
        case game::BagMove::Where::CursorBag: return ItemSlot::possessions(kSlotCursor, static_cast<std::int16_t>(m.from_sub));
        default: return ItemSlot{to.type, to.slot, static_cast<std::int16_t>(m.from_sub), -1, 0, 0};
        }
    };
    auto destination = [&](const game::BagMove& m) {
        return m.to_cursor_bag ? ItemSlot::possessions(kSlotCursor, static_cast<std::int16_t>(m.to_sub))
                               : ItemSlot{to.type, to.slot, static_cast<std::int16_t>(m.to_sub), -1, 0, 0};
    };
    std::vector<MultiMoveEntry> moves;
    for (const game::BagMove& m : plan.moves) {
        MultiMoveEntry e;
        e.from = source(m);
        e.to = destination(m);
        e.count = m.count;
        moves.push_back(e);
    }
    auto packet = encode_move_multiple(moves);
    if (!packet) return false;
    log::debug("move {} item(s) into the bag at {}/{}", moves.size(), to.type, to.slot);
    send_zone(*packet);
    // Placed as PlaceItems does: every source out first, then each part onto its slot (merged onto a stack there).
    std::vector<std::pair<ItemSlot, Item>> out;
    for (const MultiMoveEntry& e : moves) {
        bool have = std::any_of(out.begin(), out.end(), [&](const auto& o) { return o.first.same(e.from); });
        if (have) continue;
        if (auto item = inventory_.take(e.from)) out.emplace_back(e.from, std::move(*item));
    }
    for (const MultiMoveEntry& e : moves) {
        auto it = std::find_if(out.begin(), out.end(), [&](const auto& o) { return o.first.same(e.from); });
        if (it == out.end()) continue;
        Item part = it->second;
        part.stack_count = e.count;
        if (Item* there = inventory_.at(e.to); there && game::can_stack_with(part, *there)) there->stack_count += e.count;
        else inventory_.put(e.to, std::move(part));
    }
    return true;
}

void GameConnection::apply_server_move(const MoveItem& m) {
    auto index = [](const ItemSlot& s) {
        game::GlobalIndex g;
        g.location = static_cast<std::int32_t>(static_cast<std::uint16_t>(s.type) |
                                               (static_cast<std::uint32_t>(static_cast<std::uint16_t>(s.unknown02)) << 16));
        g.slot = s.slot;
        g.sub = s.sub;
        g.aug = s.aug;
        return g;
    };
    game::GlobalIndex from = index(m.from), to = index(m.to);
    // CEverQuest::HandleWorldMessage @0x4c88cb: an invalid `to` with `from` in the trade or a world container is
    // Handle_OP_MoveItem_RemoveFromTradeOrWorld @0x4b9a30: `count` comes off the stack, or the item goes.
    if (!game::global_index_valid(to) && (from.location == kInvTrade || from.location == kInvWorld)) {
        Item* it = inventory_.at(m.from);
        if (it && it->stackable() && m.count > 0 && m.count < it->stack_count) it->stack_count -= m.count;
        else inventory_.take(m.from);
        return;
    }
    // Handle_OP_MoveItem_Apply @0x4c1ba0: only possessions to possessions moves; an invalid
    // `to` deletes a possessions, bank or limbo item; any false result prints eqstr 1389.
    Item* src = inventory_.at(m.from);
    Item* dst = inventory_.at(m.to);
    game::MoveApply plan = game::plan_move_item_apply(
        from, to, src != nullptr, dst != nullptr, [&] { return game::can_stack_with(*src, *dst); },
        [&] { return src->stackable(); });
    bool ok = false;
    auto count = static_cast<std::int32_t>(m.count);
    switch (plan) {
    case game::MoveApply::NoItem:
    case game::MoveApply::Refused:
    case game::MoveApply::WrongLocation:
        break;
    case game::MoveApply::Delete:
        // An open bag closes with it (the bag windows follow the inventory).
        inventory_.take(m.from);
        ok = true;
        break;
    case game::MoveApply::MergeCount:
        if (auto n = game::move_item_count(count, src->stackable(), static_cast<std::int32_t>(src->stack_count),
                                           static_cast<std::int32_t>(dst->stack_count),
                                           static_cast<std::int32_t>(dst->max_stack))) {
            dst->stack_count += static_cast<std::uint32_t>(*n);
            src->stack_count -= static_cast<std::uint32_t>(*n);
            if (src->stack_count == 0) inventory_.take(m.from);
            ok = true;
        }
        break;
    case game::MoveApply::AdjustCount: {
        game::StackAdjust a = game::adjust_item_stack_count(src->stackable(), src->is_lore(),
                                                            static_cast<std::int32_t>(src->stack_count), count);
        if (a.applied) {
            if (a.remove) inventory_.take(m.from);
            else src->stack_count = static_cast<std::uint32_t>(a.new_count);
        }
        ok = !a.applied; // the original's true result counts as failure
        break;
    }
    case game::MoveApply::Swap:
        inventory_.swap(m.from, m.to);
        ok = true;
        break;
    }
    if (ok && m.to.same(cursor_slot()) && inventory_.cursor()) {
        // Hailstone: the server's cursor queue moving its next item up is the server's; any other server move onto
        // the cursor (a merge, a swap) is not known.
        mark_cursor_origin(m.from.type == kInvLimbo ? CursorOrigin::Server : CursorOrigin::Unknown);
    }
    if (!ok) chat(ChatEvent::Kind::System, files_->strings.format(game::kEqstrMoveItemFailed, std::vector<std::string>{}));
    if (from.location == kInvPossessions && is_worn(m.from)) refresh_worn_slot(m.from.slot);
    if (to.location == kInvPossessions && game::global_index_valid(to) && is_worn(m.to)) refresh_worn_slot(m.to.slot);
}

// ---------------------------------------------------------------- loot

bool GameConnection::loot(std::uint32_t corpse_id) {
    // CEverQuest::LootCorpse @0x536720 (__do_loot, a right click on a corpse): a corpse (type above 1), not while
    // dead, an item request is pending or another corpse is open; beyond its AvatarHeight * 1.6 + 14 (PlayerDistance
    // with z scale 1.2) "You are too far away to loot that corpse." (colour 0xd); else OP_LootRequest.
    if (state_ != ConnectionState::InZone || pstatus_.dead || loot_) return false;
    auto it = world_.spawns.find(corpse_id);
    if (it == world_.spawns.end() || !it->second.is_corpse) return false;
    const game::Spawn* me = world_.player();
    if (!me) return false;
    glm::vec3 at = motion_known_ ? position_ : me->position;
    if (game::player_distance(&it->second.position, &at, 1.2f) > it->second.heights.avatar_height * 1.6f + 14.0f) {
        system(12390, {}, 0xd);
        return false;
    }
    loot_session_generation_ = core::next_process_identity();
    extension_loot_all_ = false;
    loot_ = LootSession{};
    loot_->corpse_id = corpse_id;
    loot_->corpse_name = game::display_name(it->second.name);
    loot_all_queue_.clear();
    loot_all_active_ = false;
    loot_all_deferred_ = false;
    loot_close_on_complete_ = false;
    send_zone(encode_loot_request(corpse_id));
    return true;
}

void GameConnection::discard_loot_questions() {
    // Hailstone: the next corpse can reuse the same slots. Retire only this window's questions (docs/unknowns.md).
    extension_loot_all_ = false;
    if (quantity_ && quantity_->op != QuantityOp::Inventory) quantity_.reset();
    discard_questions([](const Confirmation& c) { return c.id == kConfirmLootNoDrop || c.id == kConfirmLootAll; });
    loot_popup_pending_ = false;
}

void GameConnection::loot_failed(std::uint32_t eqstr) {
    discard_loot_questions();
    // Handle_OP_MoneyOnCorpse's refusals: the line (0x111), and the corpse is let go without showing the window.
    if (eqstr) system(eqstr, {}, 0x111);
    loot_.reset();
    loot_all_queue_.clear();
    loot_all_active_ = false;
}

void GameConnection::reset_loot_session(bool clear_target) {
    discard_loot_questions();
    // unk_CLootWnd_ResetLootSession @0x6bd0b0 (OP_LootComplete): no target, no corpse, a looting player stands
    // (100), the window hides. The target is cleared without telling the server (pinstTarget = 0). A takeover's close
    // (CR6) keeps it: no OP_LootComplete came, and the zone kept the target the resume hello named.
    if (loot_ && clear_target) world_.target_id = 0;
    loot_.reset();
    loot_all_queue_.clear();
    loot_all_active_ = false;
    loot_all_deferred_ = false;
    loot_close_on_complete_ = false;
    if (pstatus_.stand_state == kStandLooting) set_stand_state(kStandStanding);
}

void GameConnection::update_loot() {
    // CLootWnd::OnProcessFrame @0x6bc910: every 500 ms, the corpse beyond its AvatarHeight * 1.5 + 20 (PlayerDistance
    // without z) closes the window.
    if (!loot_ || !loot_->open) return;
    std::int64_t now = now_ms();
    if (now < loot_check_ms_) return;
    loot_check_ms_ = now + 500;
    auto it = world_.spawns.find(loot_->corpse_id);
    const game::Spawn* me = world_.player();
    if (it == world_.spawns.end() || !me) return;
    glm::vec3 at = motion_known_ ? position_ : me->position;
    if (game::player_distance(&it->second.position, &at, 0.0f) > it->second.heights.avatar_height * 1.5f + 20.0f)
        end_loot();
}

bool GameConnection::loot_asks_no_drop(const Item& item) const {
    // LootAll / RequestLootSlot (game::loot_no_drop_asks): CanDrop, LootNoDrop, CanUseItem(item, 0, 0).
    return game::loot_no_drop_asks(looting_own_corpse(), game::is_droppable(item),
                                   client_options_.get(game::ClientOption::LootNoDrop),
                                   [&] { return can_use_item_class(item); });
}

bool GameConnection::can_use_item_class(const Item& item) const {
    // CharacterZoneClient::CanUseItem(item, 0, 0): the class check alone (a bag or book always).
    if (server_ext().can_use_all_items(*this)) return true;
    return game::can_use_item(item.item_class, item.classes, player_class_mask(), false, item.item_type, {}, {}, {}, {});
}

std::optional<std::string> GameConnection::loot_warning(const Item& item, bool& plain) const {
    plain = false;
    if (looting_own_corpse()) return {};
    bool complete = false;
    const auto descendants = loot_descendants(item, complete);
    auto extra = server_ext().loot_confirmation(*this, item, descendants, complete);
    const bool stock = loot_asks_no_drop(item);
    if (extra && !extra->empty()) {
        plain = true;
        if (stock) *extra += "\n" + game::loot_no_drop_question(item.name);
        return extra;
    }
    return stock ? std::optional(game::loot_no_drop_question(item.name)) : std::nullopt;
}

std::string GameConnection::loot_selection(const Item& item) const {
    return std::format("{}:{}:{}", loot_session_generation_, loot_->corpse_id, item_identity(item));
}

bool GameConnection::current_loot_selection(std::int16_t slot, const std::string& selection) const {
    if (!in_zone_before_exit() || zone_change_pending_ || !loot_ || !loot_->open || loot_->close_pending) return false;
    const auto it = loot_->items.find(slot);
    return it != loot_->items.end() && selection == loot_selection(it->second);
}

void GameConnection::answer_loot_question(const Confirmation& question, bool yes) {
    loot_popup_pending_ = false;
    const auto slot = static_cast<std::int16_t>(question.data);
    const bool extension = (question.data2 & 0x80000000u) != 0;
    if (yes && (!extension || state_ == ConnectionState::InZone) && current_loot_selection(slot, question.value)) {
        if (question.data2 & 0x10000000u) {
            if (question.offer.data.size() == sizeof(std::uint32_t)) {
                ByteReader amount(question.offer.data);
                send_loot_item(slot, (question.data2 & 1u) != 0, amount.le<std::uint32_t>());
            }
        } else send_loot_item(slot, (question.data2 & 1u) != 0);
    } else if (extension) loot_close_on_complete_ = false;
    if (extension) continue_extension_loot_all();
}

void GameConnection::continue_extension_loot_all() {
    if (!extension_loot_all_ || !loot_ || !loot_->open || loot_->pending_requests || loot_popup_pending_ || quantity_) return;
    while (!loot_all_queue_.empty()) {
        const auto slot = loot_all_queue_.front(); loot_all_queue_.pop_front();
        if (!loot_->items.contains(slot)) continue;
        extension_loot_dispatch_ = true;
        loot_item(slot, true);
        extension_loot_dispatch_ = false;
        if (!loot_ || loot_->pending_requests || loot_popup_pending_ || quantity_) return;
    }
    extension_loot_all_ = false; loot_all_active_ = false;
    if (loot_close_on_complete_) end_loot();
}

void GameConnection::loot_item(std::int16_t corpse_slot, bool auto_loot, bool shift, bool ctrl) {
    // CLootWnd::RequestLootSlot(slot, auto loot) @0x6be3a0: nothing while coin is held, or an item without auto loot;
    // a no-drop item may ask first ("%s is a NO DROP item, ...", 20 s; the window's popup flag set until answered).
    // Then, on someone else's corpse, a stack (StackCount +0x98 above 1) keeps the request (+0x39c) and opens
    // CQuantityWnd::Open(owner the loot window, max = start = the stack, x = y = -1, use keys, min 0); the answer
    // (WndNotification 0x24) puts the quantity in the request's last dword and sends it. The player's own corpse,
    // and a single item, send at once with quantity 0.
    if (!loot_ || !loot_->open) return;
    if (extension_loot_all_ && !extension_loot_dispatch_) return;
    if (loot_->close_pending || quantity_) return;
    const auto extra_question = [](const Confirmation& question) {
        return question.id == kConfirmLootNoDrop && (question.data2 & 0x80000000u);
    };
    if ((confirmation_ && extra_question(*confirmation_)) ||
        std::any_of(confirm_queue_.begin(), confirm_queue_.end(), extra_question)) return;
    if (!extension_loot_all_) loot_close_on_complete_ = false;
    if (std::any_of(cursor_coins_.begin(), cursor_coins_.end(), [](std::uint32_t c) { return c != 0; })) return;
    if (inventory_.cursor() && !auto_loot) return;
    auto it = loot_->items.find(corpse_slot);
    if (it == loot_->items.end()) return;
    const auto generation = loot_session_generation_;
    const auto corpse = loot_->corpse_id;
    const Item item = it->second;
    bool plain = false;
    const auto warning = loot_warning(item, plain);
    // An extension may retire or replace the received corpse synchronously.
    if (!loot_ || !loot_->open || loot_session_generation_ != generation || loot_->corpse_id != corpse || !loot_->items.contains(corpse_slot) ||
        item_identity(loot_->items.at(corpse_slot)) != item_identity(item)) return;
    if (plain && loot_->pending_requests) return;
    if (plain && !extension_loot_all_ && !loot_asks_no_drop(item) &&
        game::loot_asks_quantity(looting_own_corpse(), static_cast<std::int32_t>(item.stack_count))) {
        loot_item_after_warning(corpse_slot, auto_loot, shift, ctrl, false, true);
        return;
    }
    if (warning) {
        loot_popup_pending_ = true;
        Confirmation c;
        c.id = kConfirmLootNoDrop;
        c.text = *warning;
        c.plain_text = plain;
        c.timeout_ms = game::kLootConfirmMs;
        c.data = static_cast<std::uint16_t>(corpse_slot);
        c.data2 = auto_loot ? 1u : 0u;
        if (plain || extension_loot_all_) c.data2 |= 0x80000000u;
        c.value = loot_selection(item);
        ask(std::move(c));
        return;
    }
    loot_item_after_warning(corpse_slot, auto_loot, shift, ctrl, extension_loot_dispatch_);
}

void GameConnection::confirm_extension_loot_quantity(std::int16_t corpse_slot, bool automatic, std::uint32_t quantity) {
    if (!quantity || state_ != ConnectionState::InZone || zone_change_pending_ || !loot_ || !loot_->open) return;
    const auto found = loot_->items.find(corpse_slot);
    if (found == loot_->items.end() || quantity > found->second.stack_count) return;
    const auto generation = loot_session_generation_;
    const auto corpse = loot_->corpse_id;
    const Item item = found->second;
    bool plain = false;
    const auto warning = loot_warning(item, plain);
    if (!loot_ || !loot_->open || generation != loot_session_generation_ || corpse != loot_->corpse_id ||
        !loot_->items.contains(corpse_slot) || item_identity(loot_->items.at(corpse_slot)) != item_identity(item)) return;
    if (!warning) { send_loot_item(corpse_slot, automatic, quantity); return; }
    Confirmation question;
    question.id = kConfirmLootNoDrop;
    question.text = *warning + "\nQuantity: " + std::to_string(quantity);
    question.plain_text = plain;
    question.timeout_ms = game::kLootConfirmMs;
    question.data = static_cast<std::uint16_t>(corpse_slot);
    question.data2 = 0x90000000u | (automatic ? 1u : 0u);
    question.value = loot_selection(item);
    ByteWriter amount; amount.le(quantity); question.offer.data = std::move(amount).take();
    loot_popup_pending_ = true;
    ask(std::move(question));
}

void GameConnection::loot_item_after_warning(std::int16_t corpse_slot, bool auto_loot, bool shift, bool ctrl,
                                            bool whole, bool warning_after_quantity) {
    if (!loot_ || !loot_->open) return;
    const auto it = loot_->items.find(corpse_slot);
    if (it == loot_->items.end()) return;
    if (whole) { send_loot_item(corpse_slot, auto_loot); return; }
    if (game::loot_asks_quantity(looting_own_corpse(), static_cast<std::int32_t>(it->second.stack_count))) {
        game::QuantityOpen q;
        q.max = static_cast<std::int32_t>(it->second.stack_count);
        q.start = q.max;
        q.shift = shift;
        q.ctrl = ctrl;
        game::QuantityResult r = game::quantity_dialog_open(q);
        if (r.closed) return;
        if (r.accepted) {
            if (warning_after_quantity) confirm_extension_loot_quantity(corpse_slot, auto_loot, static_cast<std::uint32_t>(r.quantity));
            else send_loot_item(corpse_slot, auto_loot, static_cast<std::uint32_t>(r.quantity));
            return;
        }
        QuantityRequest req;
        req.slot = ItemSlot::corpse(corpse_slot);
        req.max = static_cast<std::uint32_t>(q.max);
        req.start = static_cast<std::uint32_t>(r.slider);
        req.op = warning_after_quantity ? QuantityOp::ExtensionLoot : QuantityOp::Loot;
        req.auto_loot = auto_loot;
        req.centred = true;
        req.selection = loot_selection(it->second);
        quantity_ = std::move(req);
        return;
    }
    send_loot_item(corpse_slot, auto_loot);
}

void GameConnection::send_loot_item(std::int16_t corpse_slot, bool auto_loot, std::uint32_t quantity) {
    if (!in_zone_before_exit() || !loot_ || !loot_->open) return;
    LootItem l;
    l.lootee = loot_->corpse_id;
    l.looter = world_.player_id;
    l.slot = static_cast<std::uint16_t>(corpse_slot);
    l.auto_loot = auto_loot ? 1 : 0;
    l.unknown16 = quantity; // the quantity asked (EQEmu loots the whole stack whatever it says)
    ++loot_->pending_requests;
    if (!send_zone(encode(l)) && loot_ && loot_->corpse_id == l.lootee) {
        // A dropped request has no reply to release the guard or advance the automatic queue. Whichever request
        // was dropped (a Loot All one, an individual loot or a NO DROP answer), any Loot All is cancelled too, so
        // the player can start it again.
        if (loot_->pending_requests != 0) --loot_->pending_requests;
        loot_all_queue_.clear();
        extension_loot_all_ = false;
        loot_all_active_ = false;
        loot_close_on_complete_ = false;
    }
}

void GameConnection::loot_all() {
    // CLootWnd::WndNotification @0x6be180, Loot All: at once from the player's own corpse or without LootAllConfirm,
    // else "Loot all, are you sure?" (11018, 20 s) first.
    if (!loot_ || !loot_->open) return;
    if (loot_->close_pending || quantity_) return;
    // Hailstone's own: the original opens the question even while a Loot All runs, and its yes is then ignored by
    // LootAll's guard (loot_all_now); skip the question that would do nothing.
    if (loot_all_active_) return;
    if (!game::loot_all_asks(looting_own_corpse(), client_options_.get(game::ClientOption::LootAllConfirm))) {
        loot_all_now();
        return;
    }
    // Hailstone's own too: a "Loot all, are you sure?" already up or waiting its turn is not asked again, so two
    // quick clicks need one yes (the second yes would only meet LootAll's guard). Whether the original's
    // ConfirmationDialog (CPopupWndManager_AcquireDialog) shows a second one is not traced.
    auto loot_all_question = [](const Confirmation& q) { return q.id == kConfirmLootAll; };
    if ((confirmation_ && loot_all_question(*confirmation_)) ||
        std::any_of(confirm_queue_.begin(), confirm_queue_.end(), loot_all_question))
        return;
    Confirmation c;
    c.id = kConfirmLootAll;
    c.text = files_->strings.format(game::kStrLootAllConfirm, std::vector<std::string>{});
    c.timeout_ms = game::kLootConfirmMs;
    ask(std::move(c));
}

void GameConnection::loot_all_now() {
    // CLootWnd::LootAll(1) @0x6bdba0 (game::plan_loot_all): nothing while coin is held; bags first, a no-drop item
    // asked about (a second one drops the whole list); one OP_LootItem at a time, the next on each answer; with
    // nothing to loot and no question the window closes.
    if (!loot_ || !loot_->open) return;
    // LootAll's guard @0x6bdbf5: nothing while its list (+0x3a0) exists. It does not look at an individual loot
    // request still awaiting its reply, and neither does the button (WndNotification @0x6be180).
    if (loot_all_active_) return;
    if (std::any_of(cursor_coins_.begin(), cursor_coins_.end(), [](std::uint32_t c) { return c != 0; })) return;
    if (!loot_->complete) { // before the server's "every item sent" (6): runs when that arrives
        loot_all_deferred_ = true;
        return;
    }
    // Extra binding questions require a serial workflow so every consequential
    // item can be approved independently. Keep the native scan unchanged when
    // the extension supplies no warning for this corpse.
    const auto generation = loot_session_generation_;
    const auto snapshot = loot_->items;
    bool custom = false;
    for (const auto& [slot, item] : snapshot) {
        (void)slot; bool plain = false; loot_warning(item, plain);
        custom = custom || plain;
    }
    if (!loot_ || !loot_->open || loot_session_generation_ != generation) return;
    loot_close_on_complete_ = true; // LootAll(1): the window closes once the last answer is in
    if (custom) {
        extension_loot_all_ = loot_all_active_ = true;
        for (const bool bags : {true, false}) for (const auto& [slot, item] : snapshot)
            if (item.is_bag() == bags) loot_all_queue_.push_back(slot);
        continue_extension_loot_all();
        return;
    }
    std::vector<game::LootAllItem> items;
    for (const auto& [slot, item] : loot_->items) items.push_back({slot, item.is_bag(), loot_asks_no_drop(item)});
    game::LootAllPlan plan = game::plan_loot_all(items, loot_popup_pending_);
    if (plan.ask) {
        Confirmation c;
        c.id = kConfirmLootNoDrop;
        c.text = game::loot_no_drop_question(loot_->items.at(*plan.ask).name);
        c.value = loot_selection(loot_->items.at(*plan.ask));
        c.timeout_ms = game::kLootConfirmMs;
        c.data = static_cast<std::uint16_t>(*plan.ask);
        c.data2 = 1;
        ask(std::move(c));
    }
    loot_popup_pending_ = plan.popup_pending;
    if (plan.aborted) return;
    if (plan.close) {
        end_loot();
        return;
    }
    if (plan.queue.empty()) return;
    loot_all_queue_.assign(plan.queue.begin() + 1, plan.queue.end());
    loot_all_active_ = true;
    send_loot_item(plan.queue.front(), true);
}

void GameConnection::end_loot() {
    if (!in_zone_before_exit() || !loot_ || loot_->close_pending) return;
    discard_loot_questions();
    const auto generation = core::next_process_identity();
    loot_session_generation_ = generation;
    const auto still_current = [this, generation] { return loot_ && loot_session_generation_ == generation; };
    // CLootWnd::AboutToHide @0x6bcd40 guards a close until OP_LootComplete.
    // Set the guard before send_zone, which can call back through a packet hook.
    loot_->close_pending = true;
    const bool sent = send_zone(encode_end_loot_request(loot_->corpse_id), true, still_current);
    if (!still_current()) return;
    if (!sent) {
        loot_->close_pending = false;
        return;
    }
    hide_looted_corpse(); // /hidecorpses looted (net/game_connection_game_commands.cpp)
}

// ---------------------------------------------------------------- links

bool GameConnection::request_evolving_final_result(const Item& item, bool shift) {
    if (!in_zone_before_exit()) return false;
    auto request = game::evolving_final_result(item);
    if (request) request->display_flags = shift ? 0u : 1u;
    return request && send_zone(encode(*request));
}

void GameConnection::request_item(const game::ItemLink& link) {
    // The chat window is still usable during the countdown, until OP_Logout starts the zone exit.
    if (!in_zone() || zone_exit_ != ZoneExit::None) return;
    send_zone(encode(link.click_request()));
}

void GameConnection::request_item_link(std::uint32_t item_id, const std::string& name, std::uint32_t flags, bool shift) {
    if (!in_zone_before_exit()) return;
    send_zone(encode(ItemLinkRequest{item_id, shift ? flags | 2 : flags, name}));
}

void GameConnection::inspect_received_item(const Item& item) {
    if (in_zone_before_exit() && item.id) queue_item_display(item);
}

void GameConnection::queue_item_display(Item item) {
    // A box's copy shows none: the box shows it in its own item windows, which the display draws (the display's
    // own would have opened a second window), and a catch-up's replayed answer opens nothing again.
    if (observing_) return;
    item_displays_.push_back(std::move(item));
    if (item_displays_.size() > 16) item_displays_.pop_front();
}

std::optional<Item> GameConnection::take_item_display() {
    if (item_displays_.empty()) return std::nullopt;
    Item it = std::move(item_displays_.front());
    item_displays_.pop_front();
    return it;
}

bool GameConnection::item_command(const std::string& command, const std::string& args) {
    if (command == "/loot") {
        // A server's client may take it first (the NMS patch: its Personal Loot window's /loot).
        if (server_ext().handler_command(*this, "__do_loot", args)) return true;
        // __do_loot @0x4e7880: without a target "You must first target a corpse to loot!" (0x111).
        if (!world_.target_id || !world_.spawns.count(world_.target_id)) system(13201, {}, 0x111);
        else loot(world_.target_id);
        return true;
    }
    if (command == "/stowcursor") {
        // Like /autoinventory, but never equip into a worn slot. The ID guard lets plugins
        // act only on the cursor item they read, not one put there in the meantime.
        auto id = game::destroy_cursor_item_id(args);
        const Item* held = inventory_.cursor();
        if (id && held && held->id == *id && !stow_cursor_in_packs()) system(5290, {}, 0xd);
        return true;
    }
    if (command == "/destroycursor") {
        // Hailstone: /destroy without its question, for a plugin: only when the item on the cursor has the id the
        // plugin read, never coin, never a bag (it may hold other items), never a real-estate item (CInventoryWnd::
        // DestroyHeld @0x692340 always asks about one, eqstr 5222, even with Fast Item Destroy on).
        auto id = game::destroy_cursor_item_id(args);
        const Item* held = inventory_.cursor();
        if (!id || !held || held->id != *id || held->is_bag() || game::is_or_contains_real_estate(*held)) return true;
        destroy_cursor(); // also checks InZone and the user's kept-item protection
        return true;
    }
    if (command == "/destroy") { // this client's own command: the inventory's Destroy button
        destroy_held();
        return true;
    }
    if (command == "/exchange") {
        exchange_command(args);
        return true;
    }
    if (command == "/unequip") {
        unequip_command(args);
        return true;
    }
    if (command == "/autoinventory" || command == "/autoinv") {
        // cmd_autoinventory @0x4fe8c0: an item still held afterwards (not a Krono, 88888) says "There are no open
        // slots for the held item in your inventory." (0xd); the windows' auto-inventory says nothing.
        // The item-moved wave when the cursor ends up empty (@0x4fe987).
        const Item* held = inventory_.cursor();
        if (!held) return true;
        bool equipped = false;
        auto_inventory(&equipped);
        if (const Item* still = inventory_.cursor(); !still)
            item_moved_sound(equipped ? SoundCue::Context::ItemWorn : SoundCue::Context::None);
        else if (still->id != kKronoItemId) system(5290, {}, 0xd);
        return true;
    }
    return false;
}

namespace {

void exchange_help(const std::function<void(std::string)>& say) {
    say("Exchange commands:");
    say(" /exchange \"<item name|id>\" <slot> - puts the item in that worn slot, the item there into the item's place");
    say(" /unequip <slot> - takes the item off that worn slot into the inventory");
    say(" /exchange help - this list; /exchange help list (or /exchange list) - the slot names");
}

void exchange_slot_list(const std::function<void(std::string)>& say) {
    say("Exchange slots:");
    for (std::size_t i = 0; i < game::kExchangeSlotNames.size(); ++i)
        say(std::format(" {} | {}", game::kExchangeSlotNames[i], i));
}

} // namespace

void GameConnection::exchange_command(const std::string& args) {
    // MQ2Exchange's ExchangeCmd: the item (by exact name, any case, or by id) is picked up, put in the worn slot, and
    // what the slot held goes into the item's old place, as MQ2Exchange's three /itemnotify clicks do. Here they are
    // the inventory's own clicks, so the original's checks (the slot, 2H against the offhand, class, a bag's fit)
    // refuse what it would refuse. What cannot go back into the item's place goes into the inventory.
    auto say = [this](std::string t) { chat(ChatEvent::Kind::System, std::move(t)); };
    const std::vector<std::string> w = game::exchange_words(args);
    if (!w.empty() && (iequals(w[0], "list") || (w.size() > 1 && iequals(w[1], "list")))) {
        exchange_slot_list(say);
        return;
    }
    if (!w.empty() && iequals(w[0], "help")) {
        exchange_help(say);
        return;
    }
    if (w.size() < 2) {
        say("Usage: /exchange \"<item name|id>\" <slot> (/exchange help)");
        return;
    }
    if (state_ != ConnectionState::InZone || pstatus_.dead) return;
    if (inventory_.cursor()) {
        say("Exchange: Your mouse pointer must be clear to move an item.");
        return;
    }
    if (spells_.casting.spell != game::kNoSpell && !(profile_ && rules_class() == 8)) { // 8: Bard
        say("Exchange: Cannot /exchange while casting");
        return;
    }
    const auto dest = game::exchange_slot(w[1]);
    if (!dest) {
        say(std::format("Exchange: {} slot not found", w[1]));
        return;
    }
    // The item: worn slots first, then the general slots and their bags, as MQ2Exchange's ItemFind looks. One only
    // worn already is refused; a copy in the packs is taken over it.
    const bool by_id = !w[0].empty() && w[0].find_first_not_of("0123456789") == std::string::npos;
    auto matches = [&](const Item& it) {
        if (by_id) return std::to_string(it.id) == w[0];
        return iequals(it.name, w[0]);
    };
    std::optional<ItemSlot> found;
    bool worn_only = false;
    for (std::int16_t s = 0; s <= kSlotGeneral10 && !found; ++s) {
        const Item* it = inventory_.at(ItemSlot::possessions(s));
        if (!it) continue;
        if (matches(*it)) {
            if (s < kEquipmentSlots) worn_only = true;
            else found = ItemSlot::possessions(s);
        }
        if (found || s < kEquipmentSlots || !it->is_bag()) continue;
        for (const auto& b : it->contents)
            if (matches(b.item)) {
                found = ItemSlot::possessions(s, static_cast<std::int16_t>(b.index));
                break;
            }
    }
    if (!found) {
        say(worn_only ? std::string("Exchange: Item is already in a worn slot.")
                      : std::format("Exchange: Couldn't find {} in your inventory", w[0]));
        return;
    }
    const Item* item = inventory_.at(*found);
    if (item->attuneable && item->attuned == 0) {
        // The original asks to attune first (eqstr 5912) and moves nothing until the answer: equipping it once by hand
        // answers that; an exchange does not answer it for the player.
        say(std::format("Exchange: {} must be attuned first: equip it by hand once.", item->name));
        return;
    }
    const std::uint32_t id = item->id;
    const std::string name = item->name;
    const ItemSlot worn = ItemSlot::possessions(*dest);
    click_slot(*found, true); // picks it up (Shift: a whole stack, without the quantity dialog)
    const Item* held = inventory_.cursor();
    if (!held || held->id != id) return; // not picked up (the click said why, if anything)
    click_slot(worn); // puts it on, the slot's item onto the cursor
    held = inventory_.cursor();
    const Item* now_worn = inventory_.at(worn);
    if (!now_worn || now_worn->id != id) {
        // Refused, and still on the cursor (a slot it does not fit, a 2H weapon with the offhand full, a class it is
        // not for: the click said why, or nothing): back where it was.
        if (held && held->id == id) click_slot(*found);
        say(std::format("Exchange: {} cannot go in the {} slot.", name, game::kExchangeSlotNames[*dest]));
        return;
    }
    if (!held) return; // the slot was empty: done
    click_slot(*found); // the slot's old item into the item's place
    if (inventory_.cursor() && !stow_cursor_in_packs()) // it does not fit there (a bag into a bag, too big for it)
        say(std::format("Exchange: No room in the inventory for {}; it is on your cursor.", inventory_.cursor()->name));
}

void GameConnection::unequip_command(const std::string& args) {
    // MQ2Exchange's UnequipCmd: the worn slot's item into the first free general slot or bag slot.
    auto say = [this](std::string t) { chat(ChatEvent::Kind::System, std::move(t)); };
    const std::vector<std::string> w = game::exchange_words(args);
    if (!w.empty() && (iequals(w[0], "list") || (w.size() > 1 && iequals(w[1], "list")))) {
        exchange_slot_list(say);
        return;
    }
    if (!w.empty() && iequals(w[0], "help")) {
        exchange_help(say);
        return;
    }
    if (w.empty()) {
        say("Usage: /unequip <slot> (/exchange help list)");
        return;
    }
    if (state_ != ConnectionState::InZone || pstatus_.dead) return;
    if (inventory_.cursor()) {
        say("Unequip: Your mouse pointer must be clear to move an item.");
        return;
    }
    if (spells_.casting.spell != game::kNoSpell && !(profile_ && rules_class() == 8)) { // 8: Bard
        say("Unequip: Cannot /unequip while casting");
        return;
    }
    const auto slot = game::exchange_slot(w[0]);
    if (!slot) {
        say(std::format("Unequip: {} slot not found", w[0]));
        return;
    }
    const ItemSlot worn = ItemSlot::possessions(*slot);
    const Item* there = inventory_.at(worn);
    if (!there) {
        say(std::format("Unequip: There is nothing in the {} slot to unequip", game::kExchangeSlotNames[*slot]));
        return;
    }
    const std::uint32_t id = there->id;
    click_slot(worn, true); // picks it up (Shift: a whole stack of ammo, without the quantity dialog)
    const Item* held = inventory_.cursor();
    if (!held || held->id != id) return;
    if (!stow_cursor_in_packs()) {
        click_slot(worn); // back on
        say("Unequip: No room in any bags to unequip.");
    }
}

bool GameConnection::consume(const ItemSlot& slot, bool automatic) {
    // Only what the character carries (EQEmu would eat from the bank too).
    if (slot.type != kInvPossessions) return false;
    Item* item = inventory_.at(slot);
    if (!in_zone_before_exit() || !item || pstatus_.dead) return false;
    bool drink = item->item_type == kItemTypeDrink;
    if (item->item_type != kItemTypeFood && !drink) return false;
    // EQEmu answers a full character with OP_Stamina only and eats nothing (Handle_OP_Consume over 6000).
    if ((drink ? spells_.thirst : spells_.hunger) >= 6000) return false;
    send_zone(encode_consume(slot, automatic, drink));
    consume_pending_ = true;
    // EQEmu's Consume deletes one without a client update.
    if (item->stackable() && item->stack_count > 1) --item->stack_count;
    else inventory_.take(slot);
    return true;
}

void GameConnection::auto_consume() {
    if (consume_pending_ || !in_zone_before_exit()) return;
    bool hungry = spells_.hunger < kAutoEatLevel, thirsty = spells_.thirst < kAutoEatLevel;
    if (!hungry && !thirsty) return;
    auto wanted = [&](const Item& it) {
        return (hungry && it.item_type == kItemTypeFood) || (thirsty && it.item_type == kItemTypeDrink);
    };
    for (std::int16_t s = kSlotGeneral1; s <= kSlotGeneral10; ++s) {
        const Item* it = inventory_.at(ItemSlot::possessions(s));
        if (!it) continue;
        if (wanted(*it)) {
            consume(ItemSlot::possessions(s), true);
            return;
        }
        for (const auto& b : it->contents)
            if (wanted(b.item)) {
                consume(ItemSlot::possessions(s, static_cast<std::int16_t>(b.index)), true);
                return;
            }
    }
}

// ---------------------------------------------------------------- kept items (Hailstone; game/kept_items.h)

void GameConnection::load_kept_items() {
    kept_items_.clear();
    ++kept_revision_;
    std::filesystem::path path = own_files().kept_items();
    if (path.empty()) return;
    core::file_writer().settle(path); // not the list from before a save still on its way
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    std::ostringstream text;
    text << in.rdbuf();
    kept_items_.parse(text.str());
}

void GameConnection::set_item_kept(std::uint32_t id, std::string_view name, bool on) {
    set_items_kept({{id, std::string(name)}}, on);
}

void GameConnection::set_items_kept(const std::vector<std::pair<std::uint32_t, std::string>>& items, bool on) {
    std::vector<std::uint32_t> marked; // the items this call marks
    for (const auto& [id, name] : items)
        if (kept_items_.set(id, name, on)) marked.push_back(id);
    if (marked.empty()) return;
    ++kept_revision_;
    core::ui_revision::bump(core::ui_revision::Source::Game); // Keep may clear Sell too, even outside a UI click.
    if (on) {
        // An item is marked Keep or Sell, not both (net/sell_items.h).
        bool unsold = false;
        for (std::uint32_t id : marked) unsold = sell_items_.set(id, {}, false) || unsold;
        if (unsold) {
            ++sell_revision_;
            save_sell_items();
        }
        const auto newly = [&](std::uint32_t id) { return std::find(marked.begin(), marked.end(), id) != marked.end(); };
        // An existing server-side offer must stop too: guarding only the next button press leaves it for sale. Only
        // an offered item (listed with the server) ends it: a newly kept satchel item without a price is not for sale.
        if ((trader_.trader || trader_.start_pending) &&
            std::any_of(trader_.slots.begin(), trader_.slots.end(), [&](const auto& slot) {
                if (!slot.active) return false;
                if (newly(slot.item_id)) return true;
                const Item* item = inventory_.at(slot.where);
                return item && std::any_of(item->contents.begin(), item->contents.end(),
                                           [&](const auto& c) { return newly(c.item.id); });
            })) {
            trader_end();
            chat(ChatEvent::Kind::System, "Trader mode stopped because an offered item is now marked Keep.");
        }
        if (barter_window_.buyer_mode &&
            std::any_of(barter_window_.lines.begin(), barter_window_.lines.end(), [&](const auto& line) {
                return line.enabled && line.toggle &&
                    std::any_of(line.trade_items.begin(), line.trade_items.end(), [&](const auto& item) {
                        return kept_items_.kept(item.item_id);
                    });
            })) {
            barter_start_stop();
            chat(ChatEvent::Kind::System, "Buyer mode stopped because a compensation item is now marked Keep.");
        }
    }
    std::filesystem::path path = own_files().kept_items();
    if (path.empty()) return; // no character yet: kept for this session only
    core::file_writer().replace(path, kept_items_.format()); // (file thread; unchanged: not written)
}

void GameConnection::load_sell_items() {
    sell_items_.clear();
    ++sell_revision_;
    std::filesystem::path path = own_files().sell_items();
    if (path.empty()) return;
    core::file_writer().settle(path); // not the list from before a save still on its way
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    std::ostringstream text;
    text << in.rdbuf();
    sell_items_.parse(text.str());
}

bool GameConnection::save_sell_items() {
    std::filesystem::path path = own_files().sell_items();
    if (path.empty()) return false; // no character yet: kept for this session only
    core::file_writer().replace(path, sell_items_.format()); // (file thread; unchanged: not written)
    return true;
}

bool GameConnection::set_items_sell_marked(const std::vector<std::pair<std::uint32_t, std::string>>& items, bool on) {
    bool changed = false;
    for (const auto& [id, name] : items) {
        if (on && kept_items_.kept(id)) continue; // Keep stays: a kept item is never marked Sell
        changed = sell_items_.set(id, name, on) || changed;
    }
    if (!changed) return !own_files().empty();
    ++sell_revision_;
    core::ui_revision::bump(core::ui_revision::Source::Game);
    return save_sell_items();
}

bool GameConnection::refuse_kept_id(std::uint32_t id, std::string_view verb) {
    if (!kept_items_.kept(id)) return false;
    Item item;
    item.id = id;
    item.name = kept_items_.items().at(id);
    return refuse_kept(&item, verb);
}

bool GameConnection::refuse_kept(const Item* item, std::string_view verb) {
    if (!item || !kept_items_.holds_kept(*item)) return false;
    const bool inside = !kept_items_.kept(item->id); // a bag holding a kept item
    chat(ChatEvent::Kind::System,
         inside ? std::format("Your {} holds an item marked Keep: unmark it in the Advanced Inventory window to {} the bag.",
                              item->name, verb)
                : std::format("Your {} is marked Keep: unmark it in the Advanced Inventory window to {} it.", item->name,
                              verb));
    return true;
}

} // namespace hailstone::net
