// GameConnection: real estate (player housing, guild halls, placed objects) as RealEstateManagerClient and the
// CRealEstate*Wnd windows handle it (the functions named
// below). The state is game::RealEstateManager; the packets net/real_estate_packets.h. A stock EQEmu server sends
// none of these; a server with housing (Project Triune) sends them with the original's numbers.

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <string>

#include "core/log.h"
#include "game/coords.h"
#include "game/guild_ranks.h"
#include "game/slash_commands.h"
#include "net/game_connection.h"

namespace hailstone::net {

namespace {

using game::kReNone;

constexpr std::uint32_t kConfirmRealEstateOffer = 0x89; // CEverQuest's dialog 0x89 (the 0x5a63 offer)
constexpr std::int32_t kGuildPermBuyPlot = 0x1b, kGuildPermSellPlot = 0x1c;
constexpr std::uint32_t kExpansionPlayerPlot = 0x10000, kExpansionGuildPlot = 0x20000;
constexpr std::uint32_t kGuildPlotMask = 0x80, kNeighborhoodMask = 0x10; // 1 << (8 - 1), 1 << (5 - 1)

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

} // namespace

bool GameConnection::handle_real_estate(const AppPacket& p) {
    game::RealEstateManager& m = real_estate_;
    auto bad = [&p] {
        log::warn("real estate: a bad 0x{:04x} ({} bytes) ignored", p.opcode, p.data.size());
        return true;
    };
    auto changed = [this] { ++re_ui_.changes; };
    switch (p.opcode) {
    case kOpRePlacementUpdate: {
        const auto update = decode_re_placement_update(p);
        if (!update) return bad();
        if (in_zone_before_exit() && !zone_change_pending_) placement_.update_pending_item(*update);
        return true;
    }
    case kOpReAnchorOffer: {
        const auto offer = decode_re_anchor_offer(p);
        if (!offer) return bad();
        if (!in_zone_before_exit() || zone_change_pending_) return true;
        discard_questions([](const Confirmation& c) { return c.id == kConfirmReAnchor; });
        std::string destination;
        if (offer->guild_anchor()) {
            destination = offer->destination.empty() ? "a guild housing anchor"
                : std::format("the housing anchor for guild {}", offer->destination);
        } else {
            destination = offer->destination.empty() ? "a personal housing anchor"
                : std::format("a personal housing anchor in {}", offer->destination);
        }
        std::string prompt = std::format("{} offers to teleport you to {}. Accept?", offer->caster, destination);
        Confirmation question{kConfirmReAnchor, std::move(prompt), {}, ItemSlot::invalid(),
                              accept_re_anchor_offer(*offer)};
        question.timeout_ms = 30000;
        question.plain_text = true;
        ask(std::move(question));
        return true;
    }
    case kOpReNop1:
    case kOpReNop2: return true;
    case kOpReCatalog: {
        // 0x2698: ReadDefsFromPacket, ReadCostsFromPacket, 0x5aaad0.
        auto v = decode_re_catalog(p);
        if (!v) return bad();
        m.set_catalog(std::move(*v));
        changed();
        return true;
    }
    case kOpReRecord:
    case kOpReSetCurrent: {
        auto v = decode_re_record(p);
        if (!v) return bad();
        std::uint32_t id = v->id;
        if (p.opcode == kOpReSetCurrent) m.set_current(std::move(*v));
        else m.add_record(std::move(*v));
        if (p.opcode == kOpReSetCurrent && re_ui_.items_open) load_housing_layouts();
        // 0x63fd refreshes an open plot window on that record (CRealEstatePurchaseWnd_SetPlotInfo).
        if (p.opcode == kOpReRecord && re_ui_.purchase_open && re_ui_.purchase_re == id) re_show_plot(id);
        changed();
        return true;
    }
    case kOpReRemove: {
        auto v = decode_re_record(p);
        if (!v) return bad();
        m.remove_record(v->id);
        changed();
        return true;
    }
    case kOpReAccess:
    case kOpReAccessUpdate: {
        auto v = decode_re_access(p);
        if (!v) return bad();
        // HandleMessage @0x5b2500: 0x485d (not 0x3968) sends the queued edits before it is applied.
        if (p.opcode == kOpReAccessUpdate && !re_access_queue_.empty() && in_zone_before_exit()) re_flush_access_edits();
        m.set_access(v->re, std::move(v->access));
        changed();
        return true;
    }
    case kOpReItemSummary:
    case kOpReItemRows:
    case kOpReItemRowAdd: {
        auto v = decode_re_item_list(p);
        if (!v) return bad();
        m.add_item_rows(*v);
        changed();
        return true;
    }
    case kOpReItemSummaryUpdate: {
        auto list = decode_re_item_list(p);
        if (!list) return bad();
        auto& row = list->rows.front();
        RePlacementUpdate update{row.item.serial, {}, row.re, row.item_id};
        if (m.update_item_row(list->re, std::move(row))) {
            if (placement_.active() && update.key.size() == 16 && update.key == placement_.ghost().key) {
                placement_.update_pending_item(update);
                if (!m.pending()) system(0x1469, {}, 0xf);
            }
            changed();
        }
        return true;
    }
    case kOpReItemSummaryRename: {
        auto v = decode_re_rename(p);
        if (!v) return bad();
        m.rename_summary(v->re, std::move(v->name));
        changed();
        return true;
    }
    case kOpReItemRemoved: {
        auto v = decode_re_item_removed(p);
        if (!v) return bad();
        m.remove_item(v->re, v->item_id);
        if (placement_.active() && placement_.ghost().re == v->re && placement_.ghost().item_id == v->item_id) {
            placement_.stop();
            m.clear_pending();
            system(0x1468, {}, 0xd);
        }
        changed();
        return true;
    }
    case kOpReItemSummaryForget: {
        auto v = decode_re_dword(p);
        if (!v) return bad();
        m.forget_summary(static_cast<std::uint32_t>(*v));
        changed();
        return true;
    }
    case kOpReResult: {
        // RealEstate::ShowResultCode @0x5ae1f0: its line in chat colour 13; any answer releases the latch.
        auto v = decode_re_dword(p);
        if (!v) return bad();
        if (std::uint32_t msg = game::re_result_message(*v)) system(msg, {}, 0xd);
        // Code 0 commits a placement session (ItemPlacement_Stop(1, 1); the object itself comes on 0x1045).
        if (re_restore_) {
            if (*v != 0 || re_restore_->step != HousingRestore::Step::Commit)
                stop_housing_restore("The server did not confirm placement");
            else re_restore_->result = true;
        }
        if (*v == 0 && placement_.active()) placement_.stop();
        m.clear_pending();
        changed();
        return true;
    }
    case kOpReSellResult:
    case kOpReTransferResult: {
        auto v = decode_re_dword(p);
        if (!v) return bad();
        std::uint32_t msg = p.opcode == kOpReSellResult ? game::re_sell_message(*v) : game::re_transfer_message(*v);
        if (msg) system(msg, {}, 0xd);
        changed();
        return true;
    }
    case kOpReSearch: {
        auto v = decode_re_search_reply(p);
        if (!v) return bad();
        switch (v->kind) {
        case ReSearchReply::PlotList:
            // ReadSearchResults: only while the plot search window exists (here: always), the title and the rows.
            re_ui_.plot_search_title = std::move(v->title);
            re_ui_.plots = std::move(v->plots);
            break;
        case ReSearchReply::Neighborhoods:
            // ReadNeighborhoodList kinds 0 / 1: the lists cleared, the selection lost (+0x228 = -1), the header,
            // and with the show byte the window shown.
            re_ui_.neighborhoods = std::move(v->neighborhoods);
            re_ui_.neighborhood_selected = kReNone;
            if (!re_ui_.neighborhoods.empty()) re_ui_.neighborhood_header = v->header_id;
            if (v->show) re_ui_.neighborhood_open = true;
            break;
        case ReSearchReply::Members:
            re_ui_.neighborhood_players = std::move(v->players);
            re_ui_.neighborhood_guilds = std::move(v->guilds);
            break;
        case ReSearchReply::Record:
            m.merge_search_record(v->record);
            if (v->auto_open) re_show_plot(v->record.id);
            break;
        case ReSearchReply::Ignored: break;
        }
        changed();
        return true;
    }
    case kOpRePurchase:
        // u8: non-zero shows the manage window (if it exists: always here).
        if (!p.data.empty() && p.data[0] != std::byte{0}) re_ui_.manage_open = true;
        changed();
        return true;
    case kOpReEscrow: {
        // RealEstate::EscrowParse @0x741670 (only while the manage window exists: always here). With the u8 at
        // +0x... clear, action 0 (else, set, action 1) and an entry: the first entry, a coin (currency 0), sets the
        // cursor's coin of its type (0 copper .. 3 platinum, the profile's +0x33d4 .. +0x33c8), so a withdrawal
        // arrives on the cursor. Action 2 (with the u8 clear) refreshes the upkeep combo only.
        auto v = decode_re_escrow(p);
        if (!v) return bad();
        bool coin = (v->b == 0 && v->action == 0) || (v->b != 0 && v->action == 1);
        if (coin && !v->entries.empty() && v->entries.front().currency == 0 && v->entries.front().coin_type < 4)
            cursor_coins_[v->entries.front().coin_type] = static_cast<std::uint32_t>(v->entries.front().amount);
        changed();
        return true;
    }
    case kOpReOwnedA:
    case kOpReOwnedB:
    case kOpReOwnedC: {
        auto v = decode_re_id_list(p);
        if (!v) return bad();
        auto list = p.opcode == kOpReOwnedA   ? game::RealEstateManager::OwnedList::A
                    : p.opcode == kOpReOwnedB ? game::RealEstateManager::OwnedList::B
                                              : game::RealEstateManager::OwnedList::C;
        m.set_owned(list, *v);
        changed();
        return true;
    }
    case kOpReOwnedAToggle:
    case kOpReOwnedBToggle: {
        auto v = decode_re_list_toggle(p);
        if (!v) return bad();
        m.toggle_owned(p.opcode == kOpReOwnedAToggle ? game::RealEstateManager::OwnedList::A
                                                     : game::RealEstateManager::OwnedList::B,
                       v->id, v->add);
        changed();
        return true;
    }
    case kOpReNpcItem: {
        auto v = decode_re_npc_item(p);
        if (!v) return bad();
        placement_.forget_npc(v->spawn_id);
        placement_.bind_npc(*v);
        re_npc_items_.insert_or_assign(v->spawn_id, std::move(*v));
        return true;
    }
    case kOpReContextMenu: {
        // CRealEstateItemsWnd_ShowItemContextMenu @0x7375f0 (only while the items window exists: always here).
        auto v = decode_re_menu(p);
        if (!v) return bad();
        re_ui_.menu = std::move(*v);
        changed();
        return true;
    }
    case kOpReInspect: {
        // ItemClient::CreateItemClient then CItemDisplayManager::ShowItem.
        auto v = decode_re_inspect(p);
        if (!v) return bad();
        queue_item_display(std::move(*v));
        return true;
    }
    case kOpReOffer: {
        // 0x5ad760 keeps the 0xbc-byte body; eqstr 7636 "Do you wish to accept %1 from %2?" (%1 the estate's
        // name, else "this real estate"; %2 the text at +0x0c) for 5 minutes. The answer is
        // ConfirmationDialog_HandleResponse's 0x89.
        auto v = decode_re_transaction(p);
        if (!v) return bad();
        std::string what = "this real estate";
        if (const ReRecord* r = m.record(v->re)) what = r->name;
        Confirmation c;
        c.id = kConfirmRealEstateOffer;
        std::vector<std::string> args{what, v->text0c};
        c.text = files_->strings.format(0x1dd4, args);
        c.offer = p;
        c.timeout_ms = 300000;
        ask(std::move(c));
        return true;
    }
    case kOpRePlacedItem: {
        // HandleWorldMessage 0x1045: a new key adds (EQPlacedItemManager::Add, the actor built); a known one takes
        // the data (EQPlacedItem_CopyFrom). NPC items always without collision (H 43.154).
        auto v = decode_re_placed_item(p);
        if (!v) return bad();
        if (v->npc_item) v->no_collision = true;
        m.add_placed(*v);
        if (re_restore_ && re_restore_->step == HousingRestore::Step::Commit &&
            v->re == re_restore_->plan.after.scope.estate) {
            const auto& target = re_restore_->plan.after.poses[re_restore_->index];
            if (v->item_id == target.item) {
                if (target.matches(*v)) re_restore_->published = true;
                else stop_housing_restore("The server placed the item differently");
            }
        }
        changed();
        return true;
    }
    case kOpRePlacedItemRemove: {
        auto v = decode_re_placed_item_remove(p);
        if (!v) return bad();
        m.remove_placed(v->re, v->item_id);
        changed();
        return true;
    }
    case kOpReAreas: {
        auto v = decode_re_areas(p);
        if (!v) return bad();
        m.set_areas(std::move(*v));
        changed();
        return true;
    }
    case kOpRePlotSearchOpen: {
        // HandleWorldMessage 0x2b35: the mode byte into the window (+0x24c), then it toggles.
        auto v = decode_re_dword(p);
        if (!v) return bad();
        re_ui_.plot_search_mode = static_cast<std::uint8_t>(*v);
        set_real_estate_window(ReWindow::PlotSearch, !re_ui_.plot_search_open);
        return true;
    }
    case kOpRePlace: {
        // HandleWorldMessage @0x4d058a: the object, its index, the flags and the area codes, the latch released
        // (0x5adb60), then BeginPlacement.
        auto v = decode_re_place_reply(p);
        if (!v) return bad();
        if (re_canceled_preview_ && v->item.re == re_canceled_preview_->re &&
            v->item.item_id == re_canceled_preview_->item && v->item.key == re_canceled_preview_->key) {
            re_canceled_preview_.reset();
            if (!re_restore_) m.clear_pending();
            return true;
        }
        m.clear_pending();
        placement_.begin(*v);
        if (re_restore_) housing_reply(*v);
        if (v->item.npc_item)
            for (const auto& [id, npc] : re_npc_items_) {
                placement_.bind_npc(npc);
                if (placement_.npc_spawn_id()) break;
            }
        changed();
        return true;
    }
    case kOpRePlaceStop:
        // HandleWorldMessage 0x6213: ItemPlacement_Stop.
        if (re_restore_) stop_housing_restore("The server canceled placement");
        placement_.stop();
        changed();
        return true;
    default: return false;
    }
}

void GameConnection::real_estate_tick() {
    // CRealEstateManageWnd::OnProcessFrame @0x748180: the queued access edits once 3000 ms have passed since +0x228.
    if (!re_access_queue_.empty() && in_zone_before_exit() && session_now_ms() - re_access_stamp_ms_ > 3000)
        re_flush_access_edits();
    // RealEstateManagerClient_Process, from the main loop.
    const game::Spawn* me = world_.player();
    real_estate_.process(static_cast<std::uint32_t>(now_ms()), me != nullptr, game::world_to_server(position_));
    if (re_restore_ || re_layout_read_.valid() || re_layout_write_.valid()) housing_tick();
}

void GameConnection::reset_real_estate_for_zone() {
    // The manager keeps what the original keeps across a zone (RealEstateManager::reset_for_zone); the windows'
    // state, the placement and the placed NPC marks are this client's and are dropped.
    re_restore_.reset();
    re_canceled_preview_.reset();
    re_layouts_.reset();
    re_layout_read_ = {};
    re_layout_write_ = {};
    real_estate_.reset_for_zone();
    placement_.stop();
    re_npc_items_.clear();
    re_ui_ = RealEstateUi{};
}

void GameConnection::set_real_estate_window(ReWindow w, bool open) {
    switch (w) {
    case ReWindow::Items:
        re_ui_.items_open = open;
        if (!open) cancel_housing_restore();
        else if (real_estate_.occupancy().root != kReNone) load_housing_layouts();
        break;
    case ReWindow::Manage:
        // CRealEstateManageWnd::AboutToShow @0x747e50: the yard must be a known record, else eqstr 727.
        if (open && !real_estate_.record(real_estate_.occupancy().yard)) {
            system(0x2d7, {}, 0xd);
            return;
        }
        re_ui_.manage_open = open;
        break;
    case ReWindow::Neighborhood: re_ui_.neighborhood_open = open; break;
    case ReWindow::PlotSearch:
        // CRealEstatePlotSearchWnd::AboutToShow @0x74bb00: only in a neighborhood (the root's type group 5), else
        // eqstr 8078; showing it sends the empty name search (0x74ba70 → 0x74b920("", 1)).
        if (open) {
            if (!game::re_is_neighborhood_type(real_estate_.occupancy().root_type)) {
                system(0x1f8e, {}, 0xd);
                return;
            }
            re_search(4, real_estate_.occupancy().root, {}, {}, {}, 1);
        }
        re_ui_.plot_search_open = open;
        break;
    case ReWindow::Purchase: re_ui_.purchase_open = open; break;
    }
    ++re_ui_.changes;
}

void GameConnection::real_estate_command(std::string_view args) {
    // The first word selects the housing window. An unrecognized word prints the command usage.
    std::string_view rest = args;
    std::string word = game::next_cmd_arg(rest);
    if (iequals(word, "items")) return set_real_estate_window(ReWindow::Items, !re_ui_.items_open);
    if (iequals(word, "manage")) return set_real_estate_window(ReWindow::Manage, !re_ui_.manage_open);
    if (iequals(word, "plot")) return set_real_estate_window(ReWindow::PlotSearch, !re_ui_.plot_search_open);
    if (iequals(word, "trophies")) {
        if (in_zone_before_exit() && !zone_change_pending_ && server_window_requests_.size() < 64)
            server_window_requests_.push_back({"TributeTrophyWnd", WindowVisibility::Toggle});
        return;
    }
    if (iequals(word, "overview")) {
        if (in_zone_before_exit() && !zone_change_pending_)
            context_tip(0x100000 + 0x51); // Force the housing help page even when automatic tips are disabled.
        return;
    }
    system(0x1d57, {}, 0xf);
}

void GameConnection::re_search(std::uint32_t subtype, std::uint32_t id, std::string_view s0, std::string_view s1,
                               std::string_view s2, std::uint8_t flag) {
    if (!in_zone_before_exit()) return;
    send_zone(encode_re_search(subtype, id, s0, s1, s2, flag));
}

void GameConnection::re_travel(std::uint32_t id, std::uint32_t secondary) {
    if (!in_zone_before_exit()) return;
    send_zone(encode_re_travel(id, secondary));
}

void GameConnection::re_plot_select(std::uint32_t plot) {
    if (!in_zone_before_exit()) return;
    send_zone(encode_re_plot_select(plot));
}

bool GameConnection::re_can_purchase(std::uint32_t re, bool verbose) {
    // RealEstate_CanPurchasePlot @0x5b1890.
    const game::RealEstateManager& m = real_estate_;
    if (!profile_ || m.pending()) return false;
    const ReRecord* r = m.record(re);
    if (!r) return false;
    ReType type = m.definition_type(r->definition);
    if (!game::re_is_owner_type(type)) return false;
    // 0x5ad900: the PC's vt+0x90, read here as the GM flag (docs/unknowns.md).
    if (player_is_gm()) return true;
    auto say = [&](std::uint32_t id) {
        if (verbose) system(id, {}, 0xd);
        return false;
    };
    // 0x5b5b60: under a guild plot the account needs 0x20000, else 0x10000 (the PC's vt+0x5c: the expansions).
    // Both walks up (0x5b5b60, 0x5b5130) are FindChildAtPosition @0x4d6790 at depth 0: the record and at most 10
    // parents, so a parent cycle from the server (A under B under A) ends (find_up).
    const bool guild_area = m.find_up(r, kGuildPlotMask) != nullptr;
    if (!guild_area && !(world_expansions_ & kExpansionPlayerPlot)) return say(0x14c3);
    if (guild_area && !(world_expansions_ & kExpansionGuildPlot)) return say(0x1536);
    // 0x5b5b90 (a guild plot under feature restriction 10) prints a line 0x7dbc50 builds: not traced; such
    // accounts are refused by the server instead.
    if (m.already_owned(re)) return say(0x191b);
    // 0x5b5130: the nearest neighborhood's guild, when it has one, must be the player's (5317).
    if (const ReRecord* up = m.find_up(r, kNeighborhoodMask))
        if (up->guild_id != -1 && static_cast<std::uint32_t>(up->guild_id) != guild_.guild_id) return say(0x14c5);
    if (type != ReType::GuildPlot) return true;
    if (guild_.guild_id == 0xffffffffu) return say(0x2f3);
    if (has_guild_permission(kGuildPermBuyPlot)) return true;
    return say(0x2f2);
}

void GameConnection::re_purchase(std::uint32_t price_key, std::uint32_t upkeep_key) {
    // CRealEstatePurchaseWnd's Purchase: 0x45be {the plot, the price and upkeep combos' keys}; the window hides.
    if (!in_zone_before_exit() || !re_can_purchase(re_ui_.purchase_re, true)) return;
    send_zone(encode_re_purchase(re_ui_.purchase_re, price_key, upkeep_key));
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
    set_real_estate_window(ReWindow::Purchase, false);
}

bool GameConnection::re_can_sell(bool verbose) {
    // RealEstate_CanSellCurrentPlot @0x5b3430 on the current estate, 0x5b7fa0's checks as far as they are
    // traced: a player plot must be the player's (2), a guild plot needs 0x20000 (8) and the player's guild (9);
    // then a guild plot needs guild permission 28 (0x2f5). Its other refusals (3, 5, 6, 7, 10..13) are the server's.
    const game::RealEstateManager& m = real_estate_;
    if (!profile_ || m.pending()) return false;
    const ReRecord* r = m.record(m.occupancy().current);
    if (!r) return false;
    if (player_is_gm()) return true;
    ReType type = m.definition_type(r->definition);
    std::int32_t code = 0;
    if (type == ReType::Plot) {
        if (!iequals(r->owner, character_)) code = 2;
    } else if (type == ReType::GuildPlot) {
        if (!(world_expansions_ & kExpansionGuildPlot)) code = 8;
        else if (static_cast<std::uint32_t>(r->guild_id) != guild_.guild_id) code = 9;
    } else {
        code = 1;
    }
    if (code != 0) {
        if (verbose) system(game::re_sell_message(code), {}, 0xd);
        return false;
    }
    if (type != ReType::GuildPlot || has_guild_permission(kGuildPermSellPlot)) return true;
    if (verbose) system(0x2f5, {}, 0xd);
    return false;
}

void GameConnection::re_sell() {
    // The confirm (eqstr 7634) is the window's; Yes sends 0x792c for the current estate.
    if (!in_zone_before_exit() || !re_can_sell(true)) return;
    send_zone(encode_re_sell(real_estate_.occupancy().current));
}

bool GameConnection::re_can_transfer(bool verbose) {
    // RealEstate_CanTransferPlotToTarget @0x5b1380: a current estate and a player target (eqstr 3278 otherwise);
    // 0x5b50b0: a player plot the player owns (2 if not; anything else 1).
    const game::RealEstateManager& m = real_estate_;
    if (!world_.player() || m.pending()) return false;
    const ReRecord* r = m.record(m.occupancy().current);
    if (!r) return false;
    auto t = world_.spawns.find(world_.target_id);
    if (t == world_.spawns.end() || t->second.is_npc || t->second.id == world_.player_id) {
        if (verbose) system(0xcce, {}, 0xd);
        return false;
    }
    std::int32_t code = 1;
    if (m.definition_type(r->definition) == ReType::Plot) code = player_is_gm() || iequals(r->owner, character_) ? 0 : 2;
    if (code == 0) return true;
    if (verbose) system(game::re_transfer_message(code), {}, 0xd);
    return false;
}

void GameConnection::re_transfer(std::uint32_t target, const std::string& name) {
    // RealEstate_SendTransferPlot @0x5b1470: 0x507f {the current estate, the target's name at +0x6c}.
    if (!in_zone_before_exit() || !re_can_transfer(true)) return;
    auto t = world_.spawns.find(world_.target_id);
    if (t == world_.spawns.end()) return;
    // Hailstone: only to the player the question named. The original reads the target at the Yes, so a target
    // changed while the question was up (10 s) would get the plot instead.
    if (world_.target_id != target || t->second.name != name) {
        log::debug("real estate: the target changed while the transfer was asked; nothing sent");
        return;
    }
    send_zone(encode_re_transfer(real_estate_.occupancy().current, t->second.name));
}

void GameConnection::re_opt_out(bool opt_out) {
    if (!in_zone_before_exit()) return;
    send_zone(encode_re_opt_out(real_estate_.occupancy().yard, opt_out));
}

std::optional<ReEscrow::Entry> GameConnection::re_cursor_deposit() const {
    const Item* item = inventory().cursor();
    if (item) {
        if (item->stack_count == 0) return std::nullopt;
        for (const auto& [id, currency] : alt_currencies_) {
            if (id != 0 && item->id == currency.entry.item_id && real_estate_.accepts_escrow_currency(id))
                return ReEscrow::Entry{id, currency.entry.sub_id, item->stack_count};
        }
        return std::nullopt;
    }
    for (std::uint32_t type = 4; type > 0; --type)
        if (std::uint32_t held = cursor_coins_[type - 1]) return ReEscrow::Entry{0, type - 1, held};
    return std::nullopt;
}

bool GameConnection::re_can_deposit() const {
    return in_zone_before_exit() && !zone_change_pending_ && !real_estate_.pending() &&
           real_estate_.already_owned(real_estate_.occupancy().yard) && re_cursor_deposit().has_value();
}

void GameConnection::re_escrow(ReEscrowAction action, std::vector<ReEscrow::Entry> entries) {
    if (!in_zone_before_exit() || zone_change_pending_) return;
    const std::uint32_t yard = real_estate_.occupancy().yard;
    if (!real_estate_.already_owned(yard)) return;
    if (action != ReEscrowAction::Deposit || !entries.empty()) {
        send_zone(encode_re_escrow(action, yard, std::move(entries)));
        return;
    }

    const auto deposit = re_cursor_deposit();
    if (!deposit) return;
    if (real_estate_.pending() || !send_zone(encode_re_escrow(action, yard, {*deposit}))) return;
    if (deposit->currency == 0) {
        cursor_coins_[deposit->coin_type] = 0;
    } else {
        // The server updates the stack. Keep the same held token from being submitted twice while it replies.
        real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
    }
}

void GameConnection::re_save_access(std::uint32_t re, const ReAccess& access) {
    // WndNotification @0x745090: the edit is made to the table, the estate goes into the set at +0x2c4 and +0x228
    // takes CDisplay's time stamp.
    if (!in_zone_before_exit()) return;
    real_estate_.set_access(re, access);
    re_access_queue_.insert(re);
    re_access_stamp_ms_ = session_now_ms();
    ++re_ui_.changes;
}

void GameConnection::re_flush_access_edits() {
    // CRealEstateManageWnd_SendQueuedUpdates @0x747ed0: in estate order, 0x3146 with the manager's table for each
    // queued estate that has one; the set is emptied and +0x228 restamped.
    for (const std::uint32_t re : re_access_queue_)
        if (const ReAccess* access = real_estate_.access(re)) send_zone(encode_re_access_save(re, *access));
    re_access_queue_.clear();
    re_access_stamp_ms_ = session_now_ms();
}

void GameConnection::re_to_storage(std::string_view key, std::uint32_t re, std::uint32_t item, std::uint32_t destination) {
    if (!in_zone_before_exit() || restoring_layout()) return;
    send_zone(encode_re_to_storage(key, re, item, destination));
}

bool GameConnection::re_can_store_cursor(std::uint32_t destination) const {
    if (!in_zone_before_exit() || zone_change_pending_ || restoring_layout() || real_estate_.pending() || !inventory().cursor())
        return false;
    const auto& occupancy = real_estate_.occupancy();
    switch (destination) {
    case 2: return real_estate_.record(occupancy.house) != nullptr;
    case 3: return real_estate_.record(occupancy.yard) != nullptr;
    case 6: return real_estate_.record(occupancy.crate) != nullptr;
    default: return false;
    }
}

bool GameConnection::re_store_cursor(std::uint32_t destination, std::uint32_t quantity) {
    if (!re_can_store_cursor(destination)) return false;
    const auto* held = inventory().cursor();
    const auto count = held->stack_count;
    if (count == 0 || quantity > count || (quantity == 0 && count > 1)) return false;
    const auto placement = inventory().cursor_placement();
    const auto yard = real_estate_.occupancy().yard;
    const auto still_current = [&] {
        return re_can_store_cursor(destination) && inventory().cursor_placement() == placement &&
               inventory().cursor()->stack_count == count && real_estate_.occupancy().yard == yard;
    };
    if (!send_zone(encode_re_store_cursor(held->serial, destination, quantity), true, still_current)) return false;
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
    return true;
}

void GameConnection::re_to_inventory(std::string_view key, std::uint32_t re, std::uint32_t item) {
    if (!in_zone_before_exit() || restoring_layout()) return;
    send_zone(encode_re_to_inventory(key, re, item));
}

void GameConnection::re_set_upkeep(std::uint32_t key) {
    if (!in_zone_before_exit()) return;
    ReEscrow v;
    v.action = static_cast<std::uint32_t>(ReEscrowAction::SetUpkeep);
    v.re = real_estate_.occupancy().yard;
    v.f8 = key;
    send_zone(encode(v));
}

void GameConnection::re_item_op(std::uint16_t op, std::uint32_t re, std::uint32_t item, std::uint32_t param) {
    if (!in_zone_before_exit() || restoring_layout()) return;
    send_zone(op == kOpReMenu5 ? encode_re_menu5(re, item) : encode_re_item_op(op, re, item, param));
}

std::optional<std::pair<std::uint32_t, std::uint32_t>> GameConnection::re_house_swap_source(std::uint32_t re,
                                                                                          std::uint32_t item) const {
    const auto& occ = real_estate_.occupancy();
    if (!in_zone_before_exit() || restoring_layout() || real_estate_.pending() || placement_.active() ||
        occ.yard == kReNone || (re != occ.yard && re != occ.house && re != occ.crate))
        return std::nullopt;

    const auto* yard = real_estate_.summary(occ.yard);
    const auto* selected = real_estate_.summary(re);
    if (!yard || !selected) return std::nullopt;
    const auto replacement = std::find_if(selected->rows.begin(), selected->rows.end(), [=](const ReItemRow& row) {
        return row.re == re && row.item_id == item && !row.placed;
    });
    if (replacement == selected->rows.end()) return std::nullopt;

    const auto placed_house = std::find_if(yard->rows.begin(), yard->rows.end(), [&](const ReItemRow& row) {
        const auto contained_estate = static_cast<std::uint32_t>(row.item.unknowna4);
        return row.placed && re_container_index(real_estate_.record_type(contained_estate)) == 2;
    });
    if (placed_house == yard->rows.end()) return std::nullopt;
    return std::pair{placed_house->re, placed_house->item_id};
}

void GameConnection::re_swap_houses(std::pair<std::uint32_t, std::uint32_t> source, std::uint32_t re, std::uint32_t item) {
    if (re_house_swap_source(re, item) != source) return;
    send_zone(encode_re_swap_houses(source.first, source.second, re, item));
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
}

void GameConnection::re_store_all() {
    // CRealEstateItemsWnd_DialogResponse @0x735480 (dialog 100): 0x6917 only while no request is pending, then the
    // pending latch is set.
    if (!in_zone_before_exit() || restoring_layout() || real_estate_.pending()) return;
    send_zone(encode_re_store_all());
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
}

void GameConnection::re_pack_crate(bool pack) {
    // DialogResponse @0x735480 (dialogs 0x65 / 0x66): 0x613d {1} / {0}, as Store All.
    if (!in_zone_before_exit() || restoring_layout() || real_estate_.pending()) return;
    send_zone(encode_re_pack_crate(pack));
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
}

void GameConnection::re_inspect(std::uint32_t re, std::uint32_t item) {
    if (!in_zone_before_exit()) return;
    send_zone(encode_re_inspect(re, item));
}

void GameConnection::re_request_menu(std::string_view key, std::uint32_t re, std::uint32_t item, std::int32_t x,
                                     std::int32_t y, std::uint32_t f2f8) {
    if (!in_zone_before_exit()) return;
    send_zone(encode_re_menu_request(key, re, item, x, y, f2f8));
}

bool GameConnection::re_request_placed_menu(std::uint32_t re, std::uint32_t item, const glm::vec3& actor,
                                            float actor_radius, std::int32_t x, std::int32_t y) {
    // CEverQuest::RMouseUp (not while placing): the player's +0x64.. and height; 0x542a90's body.
    const game::Spawn* me = world_.player();
    if (!me || placement_.active() || !in_zone_before_exit()) return false;
    if (!game::placed_menu_in_reach(actor, actor_radius, position_, me->heights.height, re, real_estate_.occupancy().current))
        return false;
    send_zone(encode_re_menu_request(re, item, x, y));
    return true;
}

std::optional<std::pair<std::uint32_t, std::uint32_t>> GameConnection::re_npc_item(std::uint32_t spawn_id) const {
    auto it = re_npc_items_.find(spawn_id);
    if (it == re_npc_items_.end() || it->second.re == kReNone) return std::nullopt;
    return std::pair{it->second.re, it->second.item};
}

bool GameConnection::re_request_npc_item_menu(std::uint32_t spawn_id, std::int32_t x, std::int32_t y) {
    // Housing menus are available within 60 units of the NPC or from elsewhere on its estate.
    auto ids = re_npc_item(spawn_id);
    auto sp = world_.spawns.find(spawn_id);
    if (!ids || sp == world_.spawns.end() || !in_zone_before_exit()) return false;
    if (!game::npc_item_menu_in_reach(sp->second.position, position_, ids->first, real_estate_.occupancy().current))
        return false;
    send_zone(encode_re_menu_request(ids->first, ids->second, x, y));
    return true;
}

bool GameConnection::re_place_cursor_item(std::int32_t x, std::int32_t y) {
    // CEverQuest::LMouseUp @0x5388xx: a placeable item (ItemBase_IsPlaceable), unless (no current estate or Shift)
    // and wearable: then the request, or nothing while one is pending.
    const Item* held = inventory().cursor();
    if (!held || held->placeable_flags() == 0 || !in_zone_before_exit() || placement_.active()) return false;
    if (real_estate_.pending() || restoring_layout()) return true;
    RePlaceRequest q;
    q.key = held->serial.empty() ? std::string("0000000000000000") : held->serial;
    q.index = {0, kReCursorSlot, -1, -1};
    q.x = x;
    q.y = y;
    re_canceled_preview_.reset();
    send_zone(encode(q));
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
    return true;
}

void GameConnection::re_place_row(const std::string& serial, std::uint32_t re, std::uint32_t item, std::int32_t x,
                                  std::int32_t y, std::uint32_t operation) {
    if (!in_zone_before_exit() || restoring_layout() || real_estate_.pending() || placement_.active() || re == kReNone || item == kReNone)
        return;
    RePlaceRequest q;
    if (!serial.empty()) q.key = serial;
    q.re = re;
    q.item = item;
    q.operation = operation;
    q.x = x;
    q.y = y;
    re_canceled_preview_.reset();
    send_zone(encode(q));
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
}

void GameConnection::placement_set_mode(int mode) {
    // ItemPlacement_SetMode: a change shows the mode's name (ItemPlacement_ShowModeChanged), a refusal eqstr 5270
    // with it (ItemPlacement_ShowModeNotAllowed).
    if (!placement_.active()) return;
    if (placement_.set_mode(mode)) {
        system(game::place_mode_name(placement_.mode()));
    } else if (mode >= 0) {
        system(5270, {files_->strings.format(game::place_mode_name(mode), std::vector<std::string>{})});
    }
}

void GameConnection::placement_update(const glm::vec3& world, const glm::vec3& lo, const glm::vec3& hi,
                                      std::uint32_t extra_code) {
    if (!placement_.active()) return;
    placement_.move_to(world);
    placement_.validate(real_estate_.areas(), real_estate_.occupancy().root, lo, hi);
    if (placement_.code() == 0 && extra_code != 0) placement_.set_code(extra_code);
}

bool GameConnection::placement_click(const glm::vec3& box_a, const glm::vec3& box_b) {
    // The listener's slot 2 (Send_Opcode_0x711a): only with a valid code; RealEstateManagerClient_SetRequestPending.
    if (!placement_.active() || restoring_layout() || !in_zone_before_exit() || real_estate_.pending()) return false;
    if (placement_.ghost().npc_item) {
        const auto id = placement_.npc_spawn_id();
        const auto spawn = id ? world_.spawns.find(*id) : world_.spawns.end();
        if (spawn == world_.spawns.end() || spawn->second.removal_pending) return false;
    }
    auto p = placement_.confirm(box_a, box_b);
    if (!p) return false;
    send_zone(std::move(*p));
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
    return true;
}

void GameConnection::re_show_plot(std::uint32_t re) {
    re_ui_.purchase_re = re;
    re_ui_.purchase_open = true;
    ++re_ui_.changes;
}

} // namespace hailstone::net
