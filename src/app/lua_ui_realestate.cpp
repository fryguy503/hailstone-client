// The real estate windows (CRealEstatePurchaseWnd, CRealEstateManageWnd, CRealEstateItemsWnd,
// CRealEstateNeighborhoodWnd, CRealEstatePlotSearchWnd) over the connection's real estate state
// (net/game_connection_real_estate.cpp, game/real_estate.h). What each shows and sends follows the original's
// functions named below; the packs draw them
// (ui/<pack>/realestate*.lua). Child ids are this client's, the windows being the packs' own.

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <string>
#include <unordered_map>

#include <imgui.h>

#include "app/lua_ui_windows.h"
#include "app/spawn_interaction.h"
#include "app/ui_input.h"
#include "core/saturate.h"
#include "game/augments.h"
#include "game/dbstr_types.h"
#include "game/inventory.h"
#include "game/merchant.h"
#include "game/quantity_dialog.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

using game::kReNone;
using net::GameConnection;
using net::ReType;

std::string eqstr(UiHost& host, std::uint32_t id, std::vector<std::string> args = {}) {
    return host.conn ? host.conn->strings().format(id, args) : std::string();
}

ListData make_list(std::initializer_list<std::pair<const char*, int>> cols) {
    ListData d;
    d.columns = static_cast<int>(cols.size());
    for (auto [l, w] : cols) {
        d.labels.emplace_back(l);
        d.widths.push_back(w);
    }
    return d;
}

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

constexpr Rgb kRed{1.0f, 0.0f, 0.0f}; // 0xffff0000, the original's refused / expired colour

std::string guild_name(const GameConnection& c, std::int32_t id) {
    if (id == -1) return {};
    auto it = c.guild().names.find(static_cast<std::uint32_t>(id));
    return it == c.guild().names.end() ? std::to_string(id) : it->second;
}

// Coin in copper as the four piles (platinum first), as the windows split the escrow's coin entry.
std::array<std::uint64_t, 4> split_copper(std::uint64_t c) {
    return {c / 1000, (c / 100) % 10, (c / 10) % 10, c % 10};
}

std::string coin_line(std::uint64_t copper) {
    auto p = split_copper(copper);
    std::string s = game::coin_text(static_cast<std::uint32_t>(p[0]), static_cast<std::uint32_t>(p[1]),
                                    static_cast<std::uint32_t>(p[2]), static_cast<std::uint32_t>(p[3]));
    return s.empty() ? "0 copper" : s;
}

// A currency other than coin: its name, dbstr type 0x12 of the currency id (the plural, as CInventoryWnd's Alt.
// Currency list and CNewPointMerchantWnd read it; type 0x13 is the AA categories), else the currency id.
std::string currency_line(const GameConnection& c, std::uint32_t currency, std::uint64_t amount) {
    if (currency == 0) return coin_line(amount);
    std::string name = c.strings().db_string(currency, 0x12);
    if (name.empty()) name = "currency " + std::to_string(currency);
    return std::to_string(amount) + " " + name;
}

// One cost leaf's text (0x5aa5e0): the amount's magnitude; coin as FormatMoneyWords @0x4dc5f0 (" 1 platinum 2 gold");
// another currency as " %I64d " and its name (0x5aa540): CDBStr of the name id that the PC's point table (+0x298c, the
// OP_AltCurrency entries) gives for {currency, sub} (0x7f7e70: none gives 0, except {999999, 1}), type 0x11 for an
// amount of 1, else 0x12. A negative currency has no name.
std::string cost_leaf_text(const GameConnection& c, const net::ReCostLeaf& leaf) {
    const auto signed_amount = static_cast<std::int64_t>(leaf.amount);
    const std::uint64_t amount = signed_amount < 0 ? ~leaf.amount + 1 : leaf.amount;
    if (leaf.currency == 0) return game::money_words(static_cast<std::int64_t>(amount));
    std::string text = " " + std::to_string(amount) + " ";
    if (static_cast<std::int32_t>(leaf.currency) < 0) return text;
    std::uint32_t name_id = leaf.currency == 999999 && leaf.sub == 1 ? 999999u : 0u;
    if (auto it = c.alt_currencies().find(leaf.currency);
        it != c.alt_currencies().end() && it->second.entry.sub_id == leaf.sub)
        name_id = it->second.entry.name_id;
    return text + c.strings().db_string(name_id, amount == 1 ? 0x11 : 0x12);
}

// One cost entry's text (RealEstate::PopulateCostCombo @0x74d240 -> 0x5aa760): its leaves joined by ",".
std::string cost_text(const GameConnection& c, const net::ReCostEntry& e) {
    std::string s;
    for (const auto& leaf : e.leaves) {
        if (!s.empty()) s += ",";
        s += cost_leaf_text(c, leaf);
    }
    return s;
}

void fill_cost_combo(const GameConnection& c, std::uint32_t group, ComboData& combo, std::vector<std::uint32_t>& keys,
                     std::optional<std::uint32_t> selected_key) {
    // RealEstate::PopulateCostCombo @0x74d240: the group's entries, each one choice with its key as the item data.
    combo.choices.clear();
    keys.clear();
    const net::ReCostSet* set = c.real_estate().cost_set(group);
    if (!set) {
        combo.selected = -1;
        return;
    }
    int keep = combo.selected;
    for (const auto& e : set->entries) {
        // An entry whose text is empty (no leaves) is not listed.
        std::string text = cost_text(c, e);
        if (text.empty()) continue;
        combo.choices.push_back(std::move(text));
        keys.push_back(e.key);
    }
    combo.selected = -1;
    if (selected_key) {
        for (std::size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == *selected_key) combo.selected = static_cast<int>(i);
    } else if (keep >= 0 && keep < static_cast<int>(keys.size())) {
        combo.selected = keep;
    } else if (!keys.empty()) {
        combo.selected = 0;
    }
}

bool owns_plot(const GameConnection& c, const net::ReRecord* r) {
    // 0x4d6b10: a house or crate stands for its plot (the nearest plot above it); a player plot whose owner is
    // the player.
    const auto& m = c.real_estate();
    for (int i = 0; r && i < 10; ++i) {
        ReType t = m.definition_type(r->definition);
        if (!game::re_is_house_type(t) && !game::re_is_crate_type(t)) break;
        r = m.record(r->parent);
    }
    return r && m.definition_type(r->definition) == ReType::Plot && !r->owner.empty() &&
           iequals(r->owner, c.character_name());
}

std::int32_t neighborhood_guild(const GameConnection& c, const net::ReRecord* r) {
    const auto& m = c.real_estate();
    for (int i = 0; r && i <= 10; ++i) {
        if (game::re_is_neighborhood_type(m.definition_type(r->definition))) return r->guild_id;
        r = m.record(r->parent);
    }
    return -1;
}

void ask_confirm(UiHost& host, std::string text, int timeout_ms, std::function<void()> yes) {
    UiHost::Confirm c;
    c.text = std::move(text);
    c.timeout_ms = timeout_ms;
    c.done = [y = std::move(yes)](bool ok) {
        if (ok) y();
    };
    host.confirm = std::move(c);
}

// Dialog 0x65 (eqstr 7635 with the target's name); its Yes transfers the plot to that same target, by id and name as
// they were when it was asked (GameConnection::re_transfer refuses another).
void ask_transfer(UiHost& host, net::GameConnection& c) {
    const std::uint32_t target = c.target();
    auto t = c.world().spawns.find(target);
    std::string name = t == c.world().spawns.end() ? std::string() : t->second.name;
    std::string text = eqstr(host, 0x1dd3, {name});
    ask_confirm(host, std::move(text), 10000, [&host, target, name = std::move(name)] {
        if (host.conn) host.conn->re_transfer(target, name);
    });
}

// A record in a window title: its name, and " (<id>)" for a GM (CRealEstatePurchaseWnd_SetPlotInfo @0x74dcb0,
// CRealEstateItemsWnd_UpdateTitleAndCounts @0x7320d0).
std::string record_title(const net::GameConnection& c, const net::ReRecord& r) {
    std::string t = r.name;
    if (c.player_is_gm()) t += " (" + std::to_string(r.id) + ")";
    return t;
}

// ---------------------------------------------------------------------------------------------------------------
// RealEstatePurchaseWnd: CRealEstatePurchaseWnd_SetPlotInfo @0x74dcb0 and WndNotification @0x74d500.
class PurchaseWindow : public StockWindow {
public:
    PurchaseWindow() : StockWindow("RealEstatePurchaseWnd", false) {}

    bool shown(UiHost& host) override { return host.conn && host.conn->real_estate_ui().purchase_open; }
    void set_shown(UiHost& host, bool show) override {
        if (host.conn) host.conn->set_real_estate_window(GameConnection::ReWindow::Purchase, show);
    }

    std::string title(UiHost& host) override {
        // The title: the record's name (+0x38, "%s%s"), with " (<id>)" for a GM (the PC's vt+0x90).
        const net::ReRecord* r = record(host);
        return r ? record_title(*host.conn, *r) : std::string();
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        const net::ReRecord* r = record(host);
        if (!r) return;
        const auto& c = *host.conn;
        const auto& m = c.real_estate();
        const net::ReDefinition* d = m.definition(r->definition);
        if (!d) return;
        State s = state(host, *r, *d);
        bool guild = d->type == ReType::GuildPlot;
        if (id == "AddressLabel") out.text = r->address;
        else if (id == "NameLabel") out.text = r->name;
        else if (id == "TypeLabel") out.text = guild ? "Guild" : "Player";
        else if (id == "OwnerLabel") out.text = guild ? guild_name(c, r->guild_id) : r->owner;
        else if (id == "CapacityLabel") out.text = std::to_string(d->capacity);
        else if (id == "VaultLabel") out.text = std::to_string(d->vault_capacity);
        else if (id == "PetLabel") out.text = std::to_string(d->pet_capacity < 0 ? d->capacity : d->pet_capacity);
        else if (id == "CategoryLabel") out.text = c.strings().db_string(d->category, 0x1b);
        else if (id == "DescriptionLabel") out.text = eqstr(host, guild ? 0x3416 : 0x3415);
        else if (id == "NeighborhoodGuildLabel") {
            // The neighborhood's guild, red when it is not the player's.
            std::int32_t g = neighborhood_guild(c, r);
            out.shown = g != -1;
            out.text = guild_name(c, g);
            if (g != -1 && static_cast<std::uint32_t>(g) != c.guild().guild_id) out.color = kRed;
        } else if (id == "PurchaseButton") {
            out.shown = !s.mine;
            out.enabled = s.purchasable && host.conn->re_can_purchase(r->id, false);
        } else if (id == "SellButton") out.shown = s.mine;
        else if (id == "TransferButton") out.shown = s.transfer;
        else if (id == "ManageButton") out.enabled = s.owned;
        else if (id == "OptOutCheck") {
            out.checked = r->opt_out;
            out.enabled = s.manage;
        } else if (id == "UpkeepCombo") out.enabled = s.manage;
    }

    const ComboData* combo(UiHost& host, std::string_view id) override {
        const net::ReRecord* r = record(host);
        const net::ReDefinition* d = r ? host.conn->real_estate().definition(r->definition) : nullptr;
        if (!d) return nullptr;
        if (id == "PriceCombo") {
            fill_cost_combo(*host.conn, d->price_group, price_, price_keys_, std::nullopt);
            return &price_;
        }
        if (id == "UpkeepCombo") {
            fill_cost_combo(*host.conn, d->upkeep_group, upkeep_, upkeep_keys_,
                            r->owner.empty() && r->guild_id == -1 ? std::nullopt : std::optional(r->upkeep_set));
            return &upkeep_;
        }
        return nullptr;
    }
    bool combo_select(UiHost& host, std::string_view id, int index) override {
        if (id == "PriceCombo") {
            combo(host, id);
            price_.selected = index;
            return true;
        }
        if (id != "UpkeepCombo") return false;
        combo(host, id);
        upkeep_.selected = index;
        // The upkeep choice of an owned yard: escrow action 2 with the entry's key (0x5aee30's check is the
        // server's here); for others the combo goes back to the record's.
        const net::ReRecord* yard = host.conn->real_estate().record(host.conn->real_estate().occupancy().yard);
        if (yard && index >= 0 && index < static_cast<int>(upkeep_keys_.size()) &&
            (owns_plot(*host.conn, yard) || host.conn->player_is_gm()))
            host.conn->re_set_upkeep(upkeep_keys_[static_cast<std::size_t>(index)]);
        return true;
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        auto& c = *host.conn;
        if (id == "PurchaseButton") {
            // RealEstate_CanPurchasePlot (verbose), then 0x45be with the combos' keys; the window hides.
            const net::ReRecord* r = record(host);
            combo(host, "PriceCombo"); // the choices as they stand (a pack may not have drawn them)
            combo(host, "UpkeepCombo");
            if (!r || price_.selected < 0 || price_.selected >= static_cast<int>(price_keys_.size())) return true;
            std::uint32_t upkeep = upkeep_.selected >= 0 && upkeep_.selected < static_cast<int>(upkeep_keys_.size())
                                       ? upkeep_keys_[static_cast<std::size_t>(upkeep_.selected)]
                                       : 0;
            c.re_purchase(price_keys_[static_cast<std::size_t>(price_.selected)], upkeep);
        } else if (id == "SellButton") {
            // RealEstate_CanSellCurrentPlot (verbose), then dialog 100: eqstr 7634 for 10 s; yes sends 0x792c.
            if (c.re_can_sell(true) && record(host))
                ask_confirm(host, eqstr(host, 0x1dd2), 10000, [&host] { if (host.conn) host.conn->re_sell(); });
        } else if (id == "TransferButton") {
            // RealEstate_CanTransferPlotToTarget (verbose), then dialog 0x65: eqstr 7635 with the target's name.
            if (c.re_can_transfer(true)) {
                ask_transfer(host, c);
            }
        } else if (id == "ManageButton") c.real_estate_command("manage");
        else if (id == "ItemsButton") c.real_estate_command("items");
        else if (id == "OptOutCheck") {
            // 0x6573 {the yard, the box's new state} (0x5b09d0's check is the server's here).
            const net::ReRecord* yard = c.real_estate().record(c.real_estate().occupancy().yard);
            if (yard) c.re_opt_out(!yard->opt_out);
        } else return false;
        return true;
    }

private:
    struct State {
        bool owned = false, purchasable = false, manage = false, mine = false, transfer = false;
    };
    const net::ReRecord* record(UiHost& host) {
        if (!host.conn) return nullptr;
        return host.conn->real_estate().record(host.conn->real_estate_ui().purchase_re);
    }
    State state(UiHost& host, const net::ReRecord& r, const net::ReDefinition& d) {
        // SetPlotInfo: +0x22c buyable (not owned and a price), +0x22d manage (0x4ff6c0's access 0xc, read here
        // as the player's own plot or GM), +0x22e the owner's (the player's plot, GM, or a guild plot of the
        // player's guild), +0x22f transfer (the owner's, not a guild plot).
        const auto& c = *host.conn;
        State s;
        bool own = owns_plot(c, &r) || c.player_is_gm();
        bool guild_own = d.type == ReType::GuildPlot && r.guild_id != -1 && static_cast<std::uint32_t>(r.guild_id) == c.guild().guild_id;
        const net::ReCostSet* price = c.real_estate().cost_set(d.price_group);
        s.owned = c.real_estate().already_owned(r.id);
        s.purchasable = !s.owned && price && !price->entries.empty();
        s.manage = !s.purchasable && own;
        s.mine = !s.purchasable && (own || guild_own);
        s.transfer = s.mine && d.type != ReType::GuildPlot;
        return s;
    }

    ComboData price_, upkeep_;
    std::vector<std::uint32_t> price_keys_, upkeep_keys_;
};

// ---------------------------------------------------------------------------------------------------------------
// RealEstateManageWnd: the access lists (CRealEstateManageWnd_RefreshAccessLists @0x744200), the escrow page
// (RefreshBalanceList @0x741930, RefreshUpkeepList @0x742cd0) and WndNotification @0x745090, on the yard.
class ManageWindow : public StockWindow {
public:
    ManageWindow() : StockWindow("RealEstateManageWnd", false) {}

    bool shown(UiHost& host) override { return host.conn && host.conn->real_estate_ui().manage_open; }
    void set_shown(UiHost& host, bool show) override {
        if (host.conn) host.conn->set_real_estate_window(GameConnection::ReWindow::Manage, show);
    }
    std::string title(UiHost& host) override {
        const net::ReRecord* r = yard(host);
        return r ? (r->address.empty() ? r->name : r->address) : std::string();
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        const net::ReRecord* r = yard(host);
        if (!r) return;
        auto& c = *host.conn;
        bool own = owns_plot(c, r) || c.player_is_gm();
        // "Perm_<group>_<bit>": the access table's bits.
        if (id.starts_with("Perm_")) {
            int g = 0, b = 0;
            if (std::sscanf(std::string(id).c_str(), "Perm_%d_%d", &g, &b) == 2 && g >= 0 && g < net::kReAccessGroups &&
                b >= 0 && b < net::kReAccessBits) {
                out.checked = (access(host).groups[static_cast<std::size_t>(g)].bits >> b) & 1u;
                out.enabled = own;
            }
            return;
        }
        if (id == "TimeLeftLabel") {
            // RealEstate_FormatTimeRemaining of the least days; red when expired.
            double days = game::re_upkeep_days(c.real_estate(), *r);
            out.text = game::re_format_time_left(days);
            if (days == 0) out.color = kRed;
        } else if (id == "DepositButton") {
            out.enabled = c.re_can_deposit();
        } else if (id == "WithdrawButton") out.enabled = balance_sel_ >= 0 && balance_sel_ < static_cast<int>(balance_rows_.size());
        else if (id == "AddMemberButton" || id == "UpkeepCombo") out.enabled = own;
        else if (id == "RemoveMemberButton" || id == "MemberGroupCombo")
            out.enabled = own && member_sel_ >= 0 && member_sel_ < static_cast<int>(access(host).members.size());
    }

    const ListData* list(UiHost& host, std::string_view id) override {
        const net::ReRecord* r = yard(host);
        if (!r) return nullptr;
        auto& c = *host.conn;
        if (id == "MemberList") {
            members_ = make_list({{"Name", 160}, {"Group", 120}});
            for (const auto& mem : access(host).members)
                members_.rows.push_back(ListRow{{mem.name, group_name(mem.group)}});
            members_.selected = member_sel_;
            return &members_;
        }
        if (id == "BalanceList") {
            // The escrow by currency; the coin entry (key 0, total copper) as its four denominations.
            balance_ = make_list({{"Currency", 140}, {"Balance", 120}});
            balance_rows_.clear();
            for (const auto& b : r->escrow) {
                auto total = saturate_cast<std::uint64_t>(b.amount); // the server's f64: NaN or negative 0
                if (b.currency == 0) {
                    static const char* kNames[] = {"Platinum", "Gold", "Silver", "Copper"};
                    auto piles = split_copper(total);
                    for (int i = 0; i < 4; ++i) {
                        balance_.rows.push_back(ListRow{{kNames[i], std::to_string(piles[static_cast<std::size_t>(i)])}});
                        balance_rows_.push_back({0, static_cast<std::uint32_t>(3 - i), total});
                    }
                } else {
                    std::string name = c.strings().db_string(b.currency, 0x12);
                    balance_.rows.push_back(ListRow{{name.empty() ? "currency " + std::to_string(b.currency) : name, std::to_string(total)}});
                    balance_rows_.push_back({b.currency, 1, total});
                }
            }
            balance_.selected = balance_sel_;
            return &balance_;
        }
        if (id == "UpkeepList") {
            // The daily cost per currency of the record's upkeep entry and the days each pays for.
            upkeep_list_ = make_list({{"Currency", 140}, {"Daily", 120}, {"Time Left", 90}});
            const net::ReDefinition* d = c.real_estate().definition(r->definition);
            const net::ReCostSet* set = d ? c.real_estate().cost_set(d->upkeep_group) : nullptr;
            if (set)
                for (const auto& e : set->entries) {
                    if (e.key != r->upkeep_set) continue;
                    for (const auto& leaf : e.leaves) {
                        double balance = 0;
                        for (const auto& b : r->escrow)
                            if (b.currency == leaf.currency) balance = b.amount;
                        double days = leaf.amount ? balance / static_cast<double>(leaf.amount) : -1.0;
                        ListRow row{{leaf.currency == 0 ? "Coin" : currency_line(c, leaf.currency, 0).substr(2),
                                     currency_line(c, leaf.currency, leaf.amount), game::re_format_time_left(days)}};
                        if (days == 0) row.cell_colors = {std::nullopt, std::nullopt, kRed};
                        upkeep_list_.rows.push_back(std::move(row));
                    }
                }
            return &upkeep_list_;
        }
        return nullptr;
    }
    bool list_click(UiHost&, std::string_view id, int row, bool, int) override {
        if (id == "MemberList") member_sel_ = row;
        else if (id == "BalanceList") balance_sel_ = row;
        else return false;
        return true;
    }

    const ComboData* combo(UiHost& host, std::string_view id) override {
        const net::ReRecord* r = yard(host);
        if (!r) return nullptr;
        if (id == "UpkeepCombo") {
            const net::ReDefinition* d = host.conn->real_estate().definition(r->definition);
            if (!d) return nullptr;
            fill_cost_combo(*host.conn, d->upkeep_group, upkeep_, upkeep_keys_, r->upkeep_set);
            return &upkeep_;
        }
        if (id == "MemberGroupCombo") {
            group_combo_.choices.clear();
            for (std::uint32_t g = 0; g < net::kReAccessGroups; ++g) group_combo_.choices.push_back(group_name(g));
            const auto& mem = access(host).members;
            group_combo_.selected = member_sel_ >= 0 && member_sel_ < static_cast<int>(mem.size())
                                        ? static_cast<int>(mem[static_cast<std::size_t>(member_sel_)].group)
                                        : -1;
            return &group_combo_;
        }
        return nullptr;
    }
    bool combo_select(UiHost& host, std::string_view id, int index) override {
        if (!yard(host)) return false;
        if (id == "UpkeepCombo") {
            combo(host, id);
            if (index >= 0 && index < static_cast<int>(upkeep_keys_.size()))
                host.conn->re_set_upkeep(upkeep_keys_[static_cast<std::size_t>(index)]);
            return true;
        }
        if (id == "MemberGroupCombo") {
            net::ReAccess a = access(host);
            if (member_sel_ < 0 || member_sel_ >= static_cast<int>(a.members.size()) || index < 0 ||
                index >= net::kReAccessGroups)
                return true; // (a group the combo offers: its choices are the access groups)
            a.members[static_cast<std::size_t>(member_sel_)].group = static_cast<std::uint32_t>(index);
            save(host, a);
            return true;
        }
        return false;
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        const net::ReRecord* r = yard(host);
        auto& c = *host.conn;
        if (id.starts_with("Perm_")) {
            int g = 0, b = 0;
            if (!r || std::sscanf(std::string(id).c_str(), "Perm_%d_%d", &g, &b) != 2 || g < 0 || g >= net::kReAccessGroups ||
                b < 0 || b >= net::kReAccessBits)
                return true;
            net::ReAccess a = access(host);
            a.groups[static_cast<std::size_t>(g)].bits ^= 1u << b;
            save(host, a);
            return true;
        }
        if (id == "DepositButton") c.re_escrow(net::ReEscrowAction::Deposit);
        else if (id == "AddDayButton") c.re_escrow(net::ReEscrowAction::AddDay);
        else if (id == "AddWeekButton") c.re_escrow(net::ReEscrowAction::AddWeek);
        else if (id == "WithdrawAllButton") c.re_escrow(net::ReEscrowAction::WithdrawAll);
        else if (id == "WithdrawButton") withdraw(host);
        else if (id == "TransferButton") {
            if (c.re_can_transfer(true)) {
                ask_transfer(host, c);
            }
        } else if (id == "AddMemberButton") {
            if (!r) return true;
            const auto context = c.zone_action_context();
            const auto estate = r->id;
            UiHost::TextEntry e;
            e.prompt = "Name";
            e.min_chars = 1;
            e.max_chars = 64;
            e.done = [this, &host, context, estate](const std::string& name) {
                if (name.empty() || !still_on_yard(host, context, estate)) return;
                net::ReAccess a = access(host);
                a.members.push_back({name, 1}); // a visitor to start with
                save(host, a);
            };
            host.text_entry = std::move(e);
        } else if (id == "RemoveMemberButton") {
            net::ReAccess a = access(host);
            if (member_sel_ >= 0 && member_sel_ < static_cast<int>(a.members.size())) {
                a.members.erase(a.members.begin() + member_sel_);
                member_sel_ = -1;
                save(host, a);
            }
        } else return false;
        return true;
    }

private:
    struct BalanceRow {
        std::uint32_t currency = 0, coin_type = 0;
        std::uint64_t total = 0; // coin: all of it in copper
    };
    const net::ReRecord* yard(UiHost& host) {
        if (!host.conn) return nullptr;
        return host.conn->real_estate().record(host.conn->real_estate().occupancy().yard);
    }
    bool still_on_yard(UiHost& host, std::uint64_t context, std::uint32_t estate) {
        const auto* record = yard(host);
        return record && record->id == estate && host.conn->zone_action_context() == context;
    }
    net::ReAccess access(UiHost& host) {
        const net::ReAccess* a = host.conn->real_estate().access(host.conn->real_estate().occupancy().yard);
        return a ? *a : net::ReAccess{};
    }
    void save(UiHost& host, const net::ReAccess& a) {
        // Queued, as the original: GameConnection::re_save_access.
        host.conn->re_save_access(host.conn->real_estate().occupancy().yard, a);
    }
    static std::string group_name(std::uint32_t g) {
        // The seven access groups in table order (as read from the live saves).
        static const char* kGroups[] = {"Everyone", "Visitor", "Acquaintance", "Friend", "Trustee", "Co-Owner", "Reserved"};
        return g < 7 ? kGroups[g] : std::to_string(g);
    }
    void withdraw(UiHost& host) {
        // SendEscrowFromCursor's second path: the quantity window (max: the balance in that denomination, at most
        // 1e9), then escrow action 1 {currency, coin type (alternate currencies 1), amount}.
        const auto* record = yard(host);
        if (!record || balance_sel_ < 0 || balance_sel_ >= static_cast<int>(balance_rows_.size())) return;
        const auto context = host.conn->zone_action_context();
        const auto estate = record->id;
        BalanceRow b = balance_rows_[static_cast<std::size_t>(balance_sel_)];
        std::uint64_t max = b.currency == 0 ? b.total / static_cast<std::uint64_t>(std::pow(10.0, b.coin_type)) : b.total;
        max = std::min<std::uint64_t>(max, 1000000000);
        if (max == 0) return;
        game::QuantityOpen q;
        q.max = static_cast<std::int32_t>(max);
        q.start = static_cast<std::int32_t>(max);
        if (host.click_rect[0] >= 0) {
            q.x = static_cast<std::int32_t>((host.click_rect[0] + host.click_rect[2]) / 2);
            q.y = static_cast<std::int32_t>((host.click_rect[1] + host.click_rect[3]) / 2);
        }
        open_quantity(host, q, [this, &host, context, estate, b](std::int32_t n) {
            if (n > 0 && still_on_yard(host, context, estate))
                host.conn->re_escrow(net::ReEscrowAction::Withdraw, {{b.currency, b.coin_type, static_cast<std::uint64_t>(n)}});
        });
    }

    ListData members_, balance_, upkeep_list_;
    std::vector<BalanceRow> balance_rows_;
    ComboData upkeep_, group_combo_;
    std::vector<std::uint32_t> upkeep_keys_;
    int member_sel_ = -1, balance_sel_ = -1;
};

// ---------------------------------------------------------------------------------------------------------------
// RealEstateItemsWnd: the item rows of the yard, house and crate (CRealEstateItemsWnd_RefreshItemList @0x736bc0),
// the buttons (WndNotification @0x73cc50) and the item's context menu (ShowItemContextMenu @0x7375f0 and the 0x65 +
// index arms).
class ItemsWindow : public StockWindow {
public:
    ItemsWindow() : StockWindow("RealEstateItemsWnd", false) {}

    bool shown(UiHost& host) override { return host.conn && host.conn->real_estate_ui().items_open; }
    void set_shown(UiHost& host, bool show) override {
        if (host.conn) host.conn->set_real_estate_window(GameConnection::ReWindow::Items, show);
    }

    std::string title(UiHost& host) override {
        // CRealEstateItemsWnd_UpdateTitleAndCounts @0x7320d0: "Items - " and the yard's name (+0x38), else the
        // house's, each with " (<id>)" for a GM; with neither, "Real Estate Items". The crate is not named.
        if (!host.conn) return {};
        const auto& estate = host.conn->real_estate();
        const net::ReRecord* r = estate.record(estate.occupancy().yard);
        if (!r) r = estate.record(estate.occupancy().house);
        return r ? "Items - " + record_title(*host.conn, *r) : std::string("Real Estate Items");
    }

    void frame(UiHost& host) override {
        // The server's 0x21ec answer pops the menu up at the click.
        if (!host.conn || !host.conn->real_estate_ui().menu) return;
        net::ReMenu menu = *host.conn->real_estate_ui().menu;
        host.conn->re_close_menu();
        open_menu(host, menu);
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        if (const auto filter = filter_for(id)) {
            out.checked = (filters_ & *filter) != 0;
            return;
        }
        if (id == "LayoutsButton") {
            out.enabled = host.context_menus() && host.conn->housing_layouts() &&
                          (!host.conn->housing_busy() || host.conn->restoring_layout());
            return;
        }
        if (id == "CursorItemLabel") {
            if (const auto* held = host.conn->inventory().cursor()) out.text = "Held item: " + held->name;
            return;
        }
        out.enabled = item_action_enabled(*host.conn, id, selected(*host.conn));
    }

    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn) return nullptr;
        const auto& estate = host.conn->real_estate();
        const auto places = locations(estate.occupancy());
        if (id == "CapacityList") {
            capacities_ = make_list({{"Location", 80}, {"Items", 86}, {"Vault", 86}});
            for (const auto& place : places) {
                const auto* record = estate.record(place.estate);
                const auto* definition = record ? estate.definition(record->definition) : nullptr;
                if (!definition) continue;
                const auto* summary = estate.summary(place.estate);
                const auto total = summary ? summary->rows.size() : 0;
                const auto vault = summary ? static_cast<std::size_t>(std::count_if(
                    summary->rows.begin(), summary->rows.end(), [](const net::ReItemRow& row) {
                        return row.item.id != 0 && row.item.placeable_flags() == 0;
                    })) : 0;
                ListRow row{{place.label, capacity_text(summary, total, definition->capacity),
                             capacity_text(summary, vault, definition->vault_capacity)}};
                row.cell_colors = {std::nullopt, capacity_color(summary, total, definition->capacity),
                                   capacity_color(summary, vault, definition->vault_capacity)};
                capacities_.rows.push_back(std::move(row));
            }
            return &capacities_;
        }
        if (id != "ItemList") return nullptr;
        list_ = make_list({{"", 24}, {"Item", 200}, {"Where", 70}, {"State", 70}, {"Owner", 110}});
        rows_.clear();
        for (const auto& place : places) {
            const auto* summary = estate.summary(place.estate);
            if (!summary || !(filters_ & place.filter)) continue;
            for (const auto& r : summary->rows) {
                if (!row_visible(*host.conn, r)) continue;
                ListRow row{{"", r.item.name.empty() ? r.name : r.item.name, place.label, r.placed ? "Placed" : "Stored",
                             r.text}};
                if (host.textures) row.icon = host.textures->item_icon(game::item_icon(r.item));
                list_.rows.push_back(std::move(row));
                rows_.push_back({place.estate, r.re, r.item_id, r.item.serial});
                if (selection_ && *selection_ == rows_.back()) list_.selected = static_cast<int>(rows_.size() - 1);
            }
        }
        return &list_;
    }

    bool list_click(UiHost& host, std::string_view id, int row, bool right, int) override {
        if (id != "ItemList") return false;
        if (!host.conn || row < 0 || row >= static_cast<int>(rows_.size())) return true;
        const ItemKey& key = rows_[static_cast<std::size_t>(row)];
        const net::ReItemRow* r = resolve(*host.conn, key);
        if (!r) return true;
        selection_ = key;
        if (right) {
            const auto [x, y] = pointer_position();
            host.conn->re_request_menu(r->item.serial, r->re, r->item_id, x, y, r->item.id);
        }
        return true;
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        if (const auto filter = filter_for(id)) {
            filters_ ^= *filter;
            if (selection_ && !selected(*host.conn)) selection_.reset();
            return true;
        }
        auto& c = *host.conn;
        if (id == "LayoutsButton") {
            if (c.housing_layouts() && c.real_estate_ui().items_open) open_layouts(host);
            return true;
        }
        if (id == "HelpButton" || id == "TrophiesButton") {
            c.real_estate_command(id == "HelpButton" ? "overview" : "trophies");
            return true;
        }
        const net::ReItemRow* r = selected(c);
        const auto enabled = item_action_enabled(c, id, r);
        if (!enabled) return false;
        if (!*enabled) return true;
        if (id == "InventoryButton") {
            c.re_to_inventory(r->item.serial, r->re, r->item_id);
        } else if (const auto destination = storage_destination(id); destination != 0) {
            if (const auto* held = c.inventory().cursor()) store_held_item(host, *held, destination);
            else c.re_to_storage(r->item.serial, r->re, r->item_id, destination);
        } else if (id == "LocateButton") {
            c.find_real_estate_item(r->re, r->item_id);
        } else if (id == "PlaceButton") {
            const auto [x, y] = pointer_position();
            if (c.inventory().cursor()) c.re_place_cursor_item(x, y);
            else c.re_place_row(r->item.serial, r->re, r->item_id, x, y);
        } else if (id == "InspectButton") {
            if (r->item.id != 0 && host.inspect_item) host.inspect_item(r->item);
            else c.re_inspect(r->re, r->item_id);
        } else {
            const bool store = id == "StowButton";
            const bool pack = id == "PackButton";
            const auto context = c.zone_action_context();
            const auto occupancy = c.real_estate().occupancy();
            // WndNotification @0x73cc50: eqstr 5218 (Store All, dialog 100), 5238 (Pack, 0x65), 5239 (Unpack, 0x66),
            // Yes / No, 10 s; a timeout sends nothing (DialogResponse @0x735480 acts only on a yes).
            ask_confirm(host, eqstr(host, store ? 5218 : pack ? 5238 : 5239), 10000,
                        [&host, context, occupancy, store, pack] {
                if (!host.conn || host.conn->zone_action_context() != context) return;
                const auto& estate = host.conn->real_estate();
                const auto& current = estate.occupancy();
                if (estate.pending() || host.conn->placement().active() || current.yard != occupancy.yard ||
                    (!store && current.crate != occupancy.crate)) return;
                if (store) host.conn->re_store_all();
                else host.conn->re_pack_crate(pack);
            });
        }
        return true;
    }

    static std::vector<UiHost::MenuRow> menu_rows(UiHost& host, const net::ReMenu& menu, ItemsWindow* window = nullptr) {
        if (!host.conn) return {};
        using Rows = std::vector<UiHost::MenuRow>;
        Rows rows;
        UiHost::MenuRow title;
        title.text = menu.name;
        title.rgb = 0x00ff00;
        title.enabled = false;
        rows.push_back(std::move(title));

        auto action_menu = std::make_shared<const net::ReMenu>(menu);
        const auto context = host.conn->zone_action_context();
        std::unordered_map<std::int32_t, std::shared_ptr<Rows>> groups;
        for (const auto& entry : menu.entries) {
            if (menu.restricted && ((entry.type == 2 && entry.param == 1) || entry.type == 3 || entry.type == 4 ||
                                    entry.type == 0xb || entry.type == 0xe))
                continue;

            const bool group = entry.type == 0xa;
            const bool database_text = group || entry.type == 9;
            UiHost::MenuRow row;
            row.text = database_text ? host.conn->strings().db_string(entry.text, game::eContextMenu)
                                     : eqstr(host, entry.text);
            if (row.text.empty()) row.text = "Item action (" + std::to_string(entry.text) + ")";
            row.enabled = menu_action_enabled(*host.conn, menu, entry.type);

            // A group can be nested, and a database action can be directly in the item's menu.
            Rows* target = &rows;
            if (database_text && entry.sub != -1) {
                if (const auto parent = groups.find(entry.sub); parent != groups.end())
                    target = parent->second.get();
            }
            if (group) {
                auto children = std::make_shared<Rows>();
                row.submenu = [children] { return *children; };
                groups.insert_or_assign(entry.param, std::move(children));
            } else if (row.enabled) {
                row.act = [&host, window, context, action_menu, entry] {
                    if (!host.conn || host.conn->zone_action_context() != context) return;
                    choose(host, *action_menu, entry, window);
                };
            }
            target->push_back(std::move(row));
        }
        return rows;
    }

    static bool menu_action_enabled(const GameConnection& c, const net::ReMenu& menu, std::int32_t type) {
        switch (type) {
        case 2: case 3: case 4: case 5:
            return !c.real_estate().pending() && !c.placement().active();
        case 0xc: case 0xd:
            return menu.spawn_id != 0 && c.world().spawns.contains(menu.spawn_id);
        case 0x11:
            return c.re_house_swap_source(menu.re, menu.item).has_value();
        case 0: case 1: case 7: case 8: case 9: case 0xa: case 0xb: case 0xe: case 0x13:
            return true;
        default:
            return false;
        }
    }

    static void choose(UiHost& host, const net::ReMenu& m, const net::ReMenu::Entry& e, ItemsWindow* window) {
        auto& c = *host.conn;
        if (!c.in_zone_before_exit() || !menu_action_enabled(c, m, e.type)) return;
        switch (e.type) {
        case 0: c.set_real_estate_window(GameConnection::ReWindow::Manage, !c.real_estate_ui().manage_open); break;
        case 1: c.re_travel(m.re, m.item); break;
        case 2: {
            const auto [x, y] = pointer_position(std::pair{m.x, m.y});
            c.re_place_row(m.key, m.re, m.item, x, y, static_cast<std::uint32_t>(e.param));
            break;
        }
        case 3:
            c.re_to_storage(m.key, m.re, m.item, net::re_container_index(c.real_estate().record_type(m.re)));
            break;
        case 4: c.re_to_inventory(m.key, m.re, m.item); break;
        case 5: c.re_item_op(net::kOpReMenu5, m.re, m.item, 0); break;
        case 7: c.re_inspect(m.re, m.item); break;
        case 8: c.re_item_op(net::kOpReMenu8, m.re, m.item, static_cast<std::uint32_t>(e.param)); break;
        case 9: c.re_item_op(net::kOpReMenu9, m.re, m.item, static_cast<std::uint32_t>(e.param)); break;
        case 0xb: {
            const bool open = !c.real_estate_ui().items_open;
            c.set_real_estate_window(GameConnection::ReWindow::Items, open);
            if (open && window) window->select_menu_item(host, m);
            break;
        }
        case 0xc: case 0xd: right_click_spawn(c, m.spawn_id, true, true); break;
        case 0xe:
            if (host.activate_tip) host.activate_tip(0x4b + kTipForce);
            break;
        case 0x11: {
            const auto source = c.re_house_swap_source(m.re, m.item);
            if (!source) break;
            const std::string prompt = c.strings().has(5337) ? eqstr(host, 5337)
                : "Swap the placed house with this house? Its items will be moved into storage in the replacement house.";
            ask_confirm(host, prompt, 30000,
                        [&host, context = c.zone_action_context(), source = *source, re = m.re, item = m.item] {
                if (host.conn && host.conn->zone_action_context() == context)
                    host.conn->re_swap_houses(source, re, item);
            });
            break;
        }
        case 0x13: c.re_item_op(net::kOpReMenu13, m.re, m.item, static_cast<std::uint32_t>(e.param)); break;
        default: break;
        }
    }


private:
    using PointerPosition = std::pair<std::int32_t, std::int32_t>;

    static PointerPosition pointer_position(std::optional<PointerPosition> fallback = std::nullopt) {
        const ImVec2 mouse = ui_mouse_pos();
        if (ui_mouse_pos_valid(&mouse))
            return {saturate_cast<std::int32_t>(mouse.x), saturate_cast<std::int32_t>(mouse.y)};
        if (fallback) return *fallback;
        const ImVec2 display = ui_display_size();
        return {saturate_cast<std::int32_t>(display.x * 0.5f), saturate_cast<std::int32_t>(display.y * 0.5f)};
    }

    // Build the list only on a click. Both packs use the existing menu, text entry and confirmation windows.
    static void open_layouts(UiHost& host) {
        auto& c = *host.conn;
        const auto& layouts = *c.housing_layouts();
        const auto context = c.zone_action_context();
        const auto scope = c.housing_scope();
        const auto current = [&host, context, scope] {
            return host.conn && host.conn->zone_action_context() == context && host.conn->real_estate_ui().items_open &&
                   host.conn->housing_scope() == scope;
        };
        const auto [x, y] = pointer_position();
        std::vector<UiHost::MenuRow> rows;
        auto add = [&rows](std::string label, bool enabled, std::function<void()> act) {
            auto& row = rows.emplace_back();
            row.text = std::move(label);
            row.enabled = enabled;
            row.act = std::move(act);
        };
        if (c.restoring_layout()) {
            add("Stop layout restore", true, [&host, current] {
                if (current()) host.conn->cancel_housing_restore();
            });
        } else {
            const bool ready = !c.housing_busy() && !c.real_estate().pending() && !c.placement().active();
            add(scope ? "Save layout here..." : "Stand on an estate you can edit", ready && scope.has_value(),
                [&host, current, scope] {
                    if (!current() || !scope) return;
                    UiHost::TextEntry entry;
                    entry.prompt = "Name this layout of movable items";
                    entry.min_chars = 1;
                    entry.max_chars = 32;
                    entry.owner_valid = current;
                    entry.done = [&host, current, scope](const std::string& name) {
                        if (current()) host.conn->save_housing_layout(name, *scope);
                    };
                    host.text_entry = std::move(entry);
                });
            auto restore = [&host, current, &add, ready](const std::string& name) {
                auto action = name.empty() ? std::string("Undo last restore") : "Restore " + name;
                add(action, ready, [&host, current, name, action] {
                    if (!current()) return;
                    const auto plan = host.conn->plan_housing_restore(name);
                    const auto count = plan.after.poses.size();
                    if (!count) {
                        host.conn->restore_housing_layout(name, plan); // explains why no move applies
                        return;
                    }
                    auto text = std::format("{}? Move {} matching item(s) here, one at a time. Skip {} missing or "
                                            "changed item(s). Closing Items stops after any move already sent.",
                                            action, count, plan.skipped);
                    if (!name.empty()) text += " This replaces the previous Undo.";
                    ask_confirm(host, std::move(text), 30000, [&host, current, name, plan] {
                        if (current()) host.conn->restore_housing_layout(name, plan);
                    });
                });
            };
            if (layouts.undo && scope == layouts.undo->before.scope) restore({});
            for (const auto& [name, layout] : layouts.named)
                if (scope == layout.scope) restore(name);
            if (!layouts.named.empty()) {
                auto& remove = rows.emplace_back();
                remove.text = "Delete saved layout...";
                remove.enabled = ready;
                remove.submenu = [&host, current] {
                    std::vector<UiHost::MenuRow> choices;
                    if (!current() || !host.conn->housing_layouts()) return choices;
                    for (const auto& entry : host.conn->housing_layouts()->named) {
                        auto& choice = choices.emplace_back();
                        choice.text = entry.first;
                        choice.act = [&host, current, name = entry.first, layout = entry.second] {
                            if (!current()) return;
                            ask_confirm(host, "Delete the saved layout " + name + "?", 30000,
                                        [&host, current, name, layout] {
                                if (current()) host.conn->delete_housing_layout(name, layout);
                            });
                        };
                    }
                    return choices;
                };
            }
        }
        host.open_menu(static_cast<float>(x), static_cast<float>(y), std::move(rows));
    }

    enum ItemFilter : unsigned {
        Yard = 1u << 0, House = 1u << 1, Crate = 1u << 2, Stored = 1u << 3,
        Placed = 1u << 4, Placeable = 1u << 5, Vault = 1u << 6, Owned = 1u << 7, Unowned = 1u << 8,
    };

    struct ItemKey {
        std::uint32_t summary, re, item;
        std::string serial;
        bool operator==(const ItemKey&) const = default;
    };

    struct Location {
        std::uint32_t estate;
        const char* label;
        ItemFilter filter;
    };

    static std::array<Location, 3> locations(const game::ReOccupancy& occ) {
        return {{{occ.yard, "Yard", Yard}, {occ.house, "House", House}, {occ.crate, "Crate", Crate}}};
    }

    static std::optional<ItemFilter> filter_for(std::string_view id) {
        static constexpr std::pair<std::string_view, ItemFilter> filters[] = {
            {"ShowYard", Yard}, {"ShowHouse", House}, {"ShowCrate", Crate}, {"ShowStored", Stored},
            {"ShowPlaced", Placed}, {"ShowPlaceable", Placeable}, {"ShowVault", Vault},
            {"ShowOwned", Owned}, {"ShowUnowned", Unowned},
        };
        for (const auto& [name, filter] : filters)
            if (id == name) return filter;
        return std::nullopt;
    }

    static unsigned row_filters(const GameConnection& c, const net::ReItemRow& row) {
        const bool owned = !row.text.empty() && iequals(row.text, c.character_name());
        unsigned filters = (row.placed ? Placed : Stored) | (owned ? Owned : Unowned);
        if (row.item.id != 0) filters |= row.item.placeable_flags() != 0 ? Placeable : Vault;
        return filters;
    }

    bool row_visible(const GameConnection& c, const net::ReItemRow& row) const {
        const unsigned required = row_filters(c, row);
        return (filters_ & required) == required;
    }

    const net::ReItemRow* resolve(const GameConnection& c, const ItemKey& key) const {
        const auto& estate = c.real_estate();
        for (const auto& place : locations(estate.occupancy())) {
            if (place.estate != key.summary || !(filters_ & place.filter)) continue;
            const auto* summary = estate.summary(place.estate);
            if (!summary) return nullptr;
            const auto row = std::find_if(summary->rows.begin(), summary->rows.end(), [&](const net::ReItemRow& candidate) {
                return candidate.re == key.re && candidate.item_id == key.item && candidate.item.serial == key.serial;
            });
            return row != summary->rows.end() && row_visible(c, *row) ? &*row : nullptr;
        }
        return nullptr;
    }

    const net::ReItemRow* selected(const GameConnection& c) const {
        return selection_ ? resolve(c, *selection_) : nullptr;
    }

    void select_menu_item(UiHost& host, const net::ReMenu& menu) {
        if (!host.conn) return;
        const auto& estate = host.conn->real_estate();
        selection_.reset();
        for (const auto& place : locations(estate.occupancy())) {
            const auto* summary = estate.summary(place.estate);
            if (!summary) continue;
            for (const auto& row : summary->rows) {
                if (row.re != menu.re || row.item_id != menu.item) continue;
                filters_ |= place.filter | row_filters(*host.conn, row);
                selection_ = ItemKey{place.estate, row.re, row.item_id, row.item.serial};
                return;
            }
        }
    }

    static std::uint32_t storage_destination(std::string_view id) {
        if (id == "ClosetButton") return 2;
        if (id == "ShedButton") return 3;
        if (id == "CrateButton") return 6;
        return 0;
    }

    static std::uint32_t storage_estate(const game::ReOccupancy& occ, std::uint32_t destination) {
        if (destination == 2) return occ.house;
        if (destination == 3) return occ.yard;
        return occ.crate;
    }

    static void store_held_item(UiHost& host, const net::Item& held, std::uint32_t destination) {
        auto& c = *host.conn;
        if (!held.stackable() || held.stack_count <= 1) {
            c.re_store_cursor(destination);
            return;
        }
        const auto zone = c.zone_action_context();
        const auto placement = c.inventory().cursor_placement();
        const auto estate = storage_estate(c.real_estate().occupancy(), destination);
        game::QuantityOpen quantity;
        quantity.max = quantity.start = static_cast<std::int32_t>(
            std::min<std::uint32_t>(held.stack_count, std::numeric_limits<std::int32_t>::max()));
        if (host.click_rect[0] >= 0) {
            quantity.x = static_cast<std::int32_t>((host.click_rect[0] + host.click_rect[2]) / 2);
            quantity.y = static_cast<std::int32_t>((host.click_rect[1] + host.click_rect[3]) / 2);
        }
        open_quantity(host, quantity, [&host, zone, placement, estate, destination](std::int32_t amount) {
            if (!host.conn || amount <= 0 || host.conn->zone_action_context() != zone ||
                host.conn->inventory().cursor_placement() != placement ||
                storage_estate(host.conn->real_estate().occupancy(), destination) != estate) return;
            host.conn->re_store_cursor(destination, static_cast<std::uint32_t>(amount));
        });
    }

    static std::optional<bool> item_action_enabled(const GameConnection& c, std::string_view id,
                                                   const net::ReItemRow* row) {
        const auto& estate = c.real_estate();
        const auto& occ = estate.occupancy();
        const bool ready = !estate.pending() && !c.placement().active() && !c.restoring_layout();
        const auto* held = c.inventory().cursor();
        if (const auto destination = storage_destination(id); destination != 0) {
            if (held) return ready && c.re_can_store_cursor(destination);
            const auto target = storage_estate(occ, destination);
            return row && ready && target != kReNone && (row->re != target || row->placed);
        }
        if (id == "InspectButton") return row != nullptr;
        if (id == "LocateButton") return row && row->placed && c.can_find_real_estate_item(row->re);
        if (id == "InventoryButton") return row && ready;
        if (id == "PlaceButton") {
            if (held) return ready && occ.current != kReNone && held->placeable_flags() != 0;
            return row && ready && !row->placed && row->item.placeable_flags() != 0;
        }
        if (id == "StowButton") return ready && occ.yard != kReNone;
        if (id == "PackButton" || id == "UnpackButton") return ready && occ.yard != kReNone && occ.crate != kReNone;
        return std::nullopt;
    }

    static std::string capacity_text(const game::ReItemSummary* summary, std::size_t used, std::int32_t maximum) {
        return (summary ? std::to_string(used) : "?") + " / " +
               (maximum >= 0 ? std::to_string(maximum) : "Unlimited");
    }

    static std::optional<Rgb> capacity_color(const game::ReItemSummary* summary, std::size_t used, std::int32_t maximum) {
        return summary && maximum > 0 && used >= static_cast<std::size_t>(maximum) ? std::optional(kRed) : std::nullopt;
    }

    void open_menu(UiHost& host, const net::ReMenu& menu) {
        host.open_menu(static_cast<float>(menu.x), static_cast<float>(menu.y), menu_rows(host, menu, this));
    }

    ListData list_, capacities_;
    std::vector<ItemKey> rows_;
    std::optional<ItemKey> selection_;
    static constexpr unsigned kAllFilters = Yard | House | Crate | Stored | Placed | Placeable | Vault | Owned | Unowned;
    unsigned filters_ = kAllFilters;
};

// ---------------------------------------------------------------------------------------------------------------
// RealEstateNeighborhoodWnd: the lists ReadNeighborhoodList @0x74ab50 fills, WndNotification @0x74a3a0.
class NeighborhoodWindow : public StockWindow {
public:
    NeighborhoodWindow() : StockWindow("RealEstateNeighborhoodWnd", false) {}

    bool shown(UiHost& host) override { return host.conn && host.conn->real_estate_ui().neighborhood_open; }
    void set_shown(UiHost& host, bool show) override {
        if (host.conn) host.conn->set_real_estate_window(GameConnection::ReWindow::Neighborhood, show);
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        if (id == "GoButton") out.enabled = selected(host) != kReNone;
    }

    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn) return nullptr;
        const auto& ui = host.conn->real_estate_ui();
        if (id == "NeighborhoodList") {
            hoods_ = make_list({{"Neighborhood", 180}, {"Guild", 120}, {"Player Plots", 80}, {"Guild Plots", 80}});
            for (const auto& r : ui.neighborhoods)
                hoods_.rows.push_back(ListRow{{r.name, guild_name(*host.conn, r.guild_id),
                                               std::to_string(r.player_used) + "/" + std::to_string(r.player_plots),
                                               std::to_string(r.guild_used) + "/" + std::to_string(r.guild_plots)}});
            hoods_.selected = -1;
            for (std::size_t i = 0; i < ui.neighborhoods.size(); ++i)
                if (ui.neighborhoods[i].id == sel_) hoods_.selected = static_cast<int>(i);
            return &hoods_;
        }
        if (id == "PlayerList") {
            players_ = make_list({{"Player", 160}});
            for (const auto& p : ui.neighborhood_players) players_.rows.push_back(ListRow{{p}});
            return &players_;
        }
        if (id == "GuildList") {
            guilds_ = make_list({{"Guild", 160}});
            for (auto g : ui.neighborhood_guilds) guilds_.rows.push_back(ListRow{{guild_name(*host.conn, g)}});
            return &guilds_;
        }
        return nullptr;
    }
    bool list_click(UiHost& host, std::string_view id, int row, bool, int) override {
        if (id != "NeighborhoodList") return id == "PlayerList" || id == "GuildList";
        const auto& rows = host.conn->real_estate_ui().neighborhoods;
        if (row < 0 || row >= static_cast<int>(rows.size())) return true;
        // A row selected: 0x2691 subtype 2 with its id (the members' lists come back as kind 2).
        sel_ = rows[static_cast<std::size_t>(row)].id;
        host.conn->re_search(2, sel_);
        return true;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        auto& c = *host.conn;
        if (id == "GoButton") {
            // 0x218c {the neighborhood, -1}.
            if (selected(host) != kReNone) c.re_travel(selected(host), kReNone);
        } else if (id == "MyPlotsButton") c.re_search(0, c.real_estate().occupancy().root);
        else if (id == "MyItemsButton") c.re_search(1, c.real_estate().occupancy().root);
        else return false;
        return true;
    }

private:
    std::uint32_t selected(UiHost& host) const {
        // The row picked, else the list's header id (+0x22c).
        if (sel_ != kReNone) return sel_;
        return host.conn ? host.conn->real_estate_ui().neighborhood_header : kReNone;
    }
    ListData hoods_, players_, guilds_;
    std::uint32_t sel_ = kReNone;
};

// ---------------------------------------------------------------------------------------------------------------
// RealEstatePlotSearchWnd: the name search (0x74b920), the PlotList ReadSearchResults @0x74c4c0 fills, and Go
// (WndNotification @0x74c110: with mode +0x24c set 0x796c, else /find kind 4).
class PlotSearchWindow : public StockWindow {
public:
    PlotSearchWindow() : StockWindow("RealEstatePlotSearchWnd", false) {}

    bool shown(UiHost& host) override { return host.conn && host.conn->real_estate_ui().plot_search_open; }
    void set_shown(UiHost& host, bool show) override {
        if (host.conn) host.conn->set_real_estate_window(GameConnection::ReWindow::PlotSearch, show);
    }
    std::string title(UiHost& host) override { return host.conn ? host.conn->real_estate_ui().plot_search_title : std::string(); }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        if (id == "NameEdit") out.text = name_;
        else if (id == "GoButton") out.enabled = selected(host) != nullptr;
    }
    bool set_text(UiHost&, std::string_view id, const std::string& text) override {
        if (id != "NameEdit") return false;
        name_ = text.substr(0, 63);
        return true;
    }

    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn || id != "PlotList") return nullptr;
        list_ = make_list({{"", 24}, {"Owner", 140}, {"Type", 60}, {"Address", 200}});
        for (const auto& p : host.conn->real_estate_ui().plots) {
            // The icon: items.icon from 500 (IconCache::GetIcon).
            ListRow row{{"", p.owner, p.type == ReType::GuildPlot ? "Guild" : "Player", p.address}};
            if (host.textures && p.icon >= 500) row.icon = host.textures->item_icon(p.icon);
            list_.rows.push_back(std::move(row));
        }
        list_.selected = -1;
        const auto& plots = host.conn->real_estate_ui().plots;
        for (std::size_t i = 0; i < plots.size(); ++i)
            if (plots[i].re == sel_) list_.selected = static_cast<int>(i);
        return &list_;
    }
    bool list_click(UiHost& host, std::string_view id, int row, bool, int) override {
        if (id != "PlotList") return false;
        const auto& plots = host.conn->real_estate_ui().plots;
        if (row >= 0 && row < static_cast<int>(plots.size())) sel_ = plots[static_cast<std::size_t>(row)].re;
        return true;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        auto& c = *host.conn;
        if (id == "SearchButton") {
            // CRealEstatePlotSearchWnd_SendSearchByName: {4, the root, 0}, the name at +0x5c, flag 1.
            c.re_search(4, c.real_estate().occupancy().root, {}, name_, {}, 1);
        } else if (id == "GoButton") {
            const net::RePlotRow* p = selected(host);
            if (!p) return true;
            if (c.real_estate_ui().plot_search_mode != 0) c.re_plot_select(p->re);
            else c.find_real_estate_plot(p->re);
        } else return false;
        return true;
    }

private:
    const net::RePlotRow* selected(UiHost& host) const {
        for (const auto& p : host.conn->real_estate_ui().plots)
            if (p.re == sel_) return &p;
        return nullptr;
    }
    ListData list_;
    std::string name_;
    std::uint32_t sel_ = kReNone;
};

} // namespace

void add_real_estate_windows(std::vector<std::unique_ptr<StockWindow>>& out) {
    out.push_back(std::make_unique<PurchaseWindow>());
    out.push_back(std::make_unique<ManageWindow>());
    out.push_back(std::make_unique<ItemsWindow>());
    out.push_back(std::make_unique<NeighborhoodWindow>());
    out.push_back(std::make_unique<PlotSearchWindow>());
}

std::vector<UiHost::MenuRow> real_estate_menu_rows(UiHost& host, const net::ReMenu& menu) {
    return ItemsWindow::menu_rows(host, menu);
}

} // namespace hailstone::app
