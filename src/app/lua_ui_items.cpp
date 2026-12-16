// The item windows: inventory, bags, loot, merchant, bank, trade and give. Each follows its original class
// (CInventoryWnd, CContainerMgr / CContainerWnd, CLootWnd, CMerchantWnd, CBankWnd, CTradeWnd, CGiveWnd); item
// clicks go through GameConnection::click_slot, the client's CInvSlot::HandleLButtonUp (pick up, drop, swap,
// split, sell-select while a merchant is open, drop into a trade, bank moves, loot).

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>

#include <imgui.h>

#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "app/ui_input.h"
#include "core/log.h"
#include "core/sha256.h"
#include "game/augments.h"
#include "game/bank.h"
#include "game/hot_button_menu.h"
#include "game/quantity_dialog.h"
#include "game/inventory.h"
#include "game/item_links.h"
#include "game/keymap.h"
#include "game/merchant.h"
#include "game/server_ext.h"
#include "game/tradeskill.h"
#include "game/world_state.h"
#include "net/game_connection.h"
#include "net/trade_packets.h"

namespace hailstone::app {

namespace {

int index_after(std::string_view id, std::string_view prefix) {
    if (id.size() <= prefix.size() || id.substr(0, prefix.size()) != prefix) return -1;
    int v = -1;
    auto rest = id.substr(prefix.size());
    auto [p, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), v);
    return ec == std::errc() && p == rest.data() + rest.size() ? v : -1;
}

// The keys held (none without ImGui: app/ui_input.h).
bool shift() { return ui_keys().shift; }
bool ctrl() { return ui_keys().ctrl; }

// The money buttons count platinum first: Money0 platinum .. Money3 copper; wire coin types count copper first.
int coin_type(int button) { return 3 - button; }

std::uint32_t coin_of(const net::Coins& c, int type) {
    switch (type) {
    case 0: return c.copper;
    case 1: return c.silver;
    case 2: return c.gold;
    default: return c.platinum;
    }
}

// A money button where coin lives at `location` (net::kCoin*): with coin on the cursor it drops there, else that
// pile's coin of the button's type comes to the cursor (the original asks how many in its quantity window; here
// the whole pile comes, Ctrl takes one).
void money_click(net::GameConnection& c, int location, int type, std::uint32_t pile, bool shared = false) {
    if (auto held = c.held_coin()) {
        c.move_coin(net::kCoinCursor, location, held->first, shared ? 3 : held->first, held->second);
        return;
    }
    if (pile == 0) return;
    c.move_coin(location, net::kCoinCursor, type, type, ctrl() ? 1u : pile);
}

// The merchant window as the inventory's coin buttons see it (0x698290 asks for its mail page).
class ParcelPage {
public:
    virtual ~ParcelPage() = default;
    // The merchant window shows, on its mail (Parcels) page (CMerchantWnd_GetCurrentPageHandler == 2).
    virtual bool parcels_shown(UiHost& host) = 0;
    // 0x6f2120: the merchant window's own selected item and its list's selection are cleared.
    virtual void drop_selection(UiHost& host) = 0;
};

std::function<bool()> merchant_quantity_owner(UiHost& host) {
    const auto* conn = host.conn;
    const auto serial = conn && conn->merchant() ? conn->merchant()->serial : 0;
    return [&host, conn, serial] {
        return host.conn == conn && conn && conn->merchant() && conn->merchant()->serial == serial;
    };
}

// CInventoryWnd::ClickedMoneyButton (GameConnection::inventory_money_button): coin on the
// cursor goes into the inventory as this button's coin; otherwise the quantity dialog opens at the button's centre
// with max = start = the inventory's coins of that type (none: nothing; one, Shift: all, Ctrl: 1 at once) and its
// answer comes onto the cursor. Before the dialog, on the merchant's Parcels page, 0x698290
// (GameConnection::parcel_coin_button): the bag item picked is let go and, with coins of that type, the button is
// outlined and the merchant window's selection cleared. Hailstone: there the answer is the money picked for sending
// (GameConnection::set_parcel_money; nothing moves until the page sends it), as there is no SendMoneyWnd to drop
// the cursor's coin on. Its question closes with that merchant session.
void inventory_money_click(UiHost& host, int coin, ParcelPage* page) {
    const auto& r = host.click_rect;
    std::array<std::int32_t, 4> rect{static_cast<std::int32_t>(r[0]), static_cast<std::int32_t>(r[1]),
                                     static_cast<std::int32_t>(r[2]), static_cast<std::int32_t>(r[3])};
    game::MoneyButtonOut out = host.conn->inventory_money_button(coin, -1, r[0] >= 0 ? &rect : nullptr);
    if (out.kind != game::MoneyButtonOut::Kind::AskQuantity) return;
    game::QuantityOpen q;
    q.max = q.start = host.conn->inventory_coin(coin);
    q.x = out.x;
    q.y = out.y;
    const bool parcels = page && page->parcels_shown(host);
    if (parcels) {
        host.conn->parcel_coin_button(coin, q.max);
        if (q.max > 0) page->drop_selection(host);
    }
    std::function<bool()> owner = parcels ? merchant_quantity_owner(host) : std::function<bool()>{};
    open_quantity(host, q, [&host, coin, parcels](std::int32_t n) {
        if (!host.conn) return;
        if (parcels && host.conn->merchant() && host.conn->merchant()->open) {
            if (n > 0) host.conn->set_parcel_money(coin, static_cast<std::uint32_t>(n));
            return;
        }
        host.conn->inventory_money_button(coin, n, nullptr);
    }, std::move(owner));
}

const ChildArt kNone{ChildArt::None, {}, {}};

// Hailstone: the inventory and bank windows' Auto-Inventory button (not the original's): the cursor's item into the
// inventory as /autoinventory puts it (cmd_autoinventory, which says so when there is no room). Enabled while the
// cursor holds an item.
constexpr std::string_view kAutoInventoryChild = "Hailstone_AutoInventory";

} // namespace

bool inventory_money_button(UiHost& host, int coin) {
    if (!host.conn || coin < 0 || coin > 3) return false;
    inventory_money_click(host, coin, nullptr); // the Parcels page's coin pick is its window's (a UI page)
    return true;
}

bool alt_currency_select_row(UiHost& host, int row) {
    if (!host.conn) return false;
    const auto ids = host.conn->alt_currency_list();
    if (row < 0 || row >= static_cast<int>(ids.size())) return false;
    host.conn->select_alt_currency(ids[static_cast<std::size_t>(row)]);
    return true;
}

bool alt_currency_reclaim_button(UiHost& host) {
    // Reclaim: every item of the picked currency the player carries back into it, as RoF2's does: one
    // OP_AltCurrencyReclaim with the flag set, and the server takes them all (worn, general slots and bags, cursor;
    // EQEmu Handle_OP_AltCurrencyReclaim's NukeItem). Sent while the button is enabled
    // (Send_OP_AltCurrencyReclaim_00690820 tests it): the currency has an item, carried or not.
    const auto* a = host.conn ? host.conn->selected_alt_currency() : nullptr;
    if (!a || a->entry.item_id == 0) return false;
    host.conn->alt_currency_reclaim(a->entry.id, 0, true);
    return true;
}

bool alt_currency_create_button(UiHost& host) {
    // Create Item, as the original's press (0x6905f0 with -1, from CInventoryWnd::WndNotification 0x693748): refused
    // unless the button is enabled (the currency has an item and some is held; the cursor plays no part), else the
    // quantity dialog always opens (0x725b00), at the button's centre, with max = start = the amount held capped at
    // the entry's max stack (+0x14), with no floor. CQuantityWnd::Open itself closes at once with nothing sent when
    // that max is 0 (max == min), and answers at once with 1 when it is 1 (max - min below 2) or with the Shift /
    // Ctrl pick; game::quantity_dialog_open does the same.
    const auto* a = host.conn ? host.conn->selected_alt_currency() : nullptr;
    if (!a || a->entry.item_id == 0 || a->amount == 0) return false;
    // GetAltCurrency (0x7d5350) and +0x14 compared signed (jle), the smaller kept.
    const auto held = static_cast<std::int32_t>(a->amount);
    const auto stack = static_cast<std::int32_t>(a->entry.stack_size);
    game::QuantityOpen q;
    q.max = q.start = std::min(held, stack);
    if (const auto& r = host.click_rect; r[0] >= 0) {
        // the button's screen rect: left + (right - left) / 2, top + (bottom - top) / 2
        const auto l = static_cast<std::int32_t>(r[0]), t = static_cast<std::int32_t>(r[1]);
        q.x = l + (static_cast<std::int32_t>(r[2]) - l) / 2;
        q.y = t + (static_cast<std::int32_t>(r[3]) - t) / 2;
    }
    // The dialog's answer goes through 0x6905f0 again (WndNotification 0x693a03 passes it the count while +0x234 is
    // set), which tests the button again and, for a count above 0, sends 0x339 for the currency picked then.
    open_quantity(host, q, [&host](std::int32_t v) {
        const auto* now = host.conn ? host.conn->selected_alt_currency() : nullptr;
        if (v > 0 && now && now->entry.item_id != 0 && now->amount != 0)
            host.conn->alt_currency_reclaim(now->entry.id, static_cast<std::uint32_t>(v), false);
    });
    return true;
}

namespace {

// ---------------------------------------------------------------- InventoryWindow (CInventoryWnd)

bool open_crystal_quantity(UiHost& host, net::CrystalKind kind) {
    if (!host.conn) return false;
    const auto limit = host.conn->crystal_create_limit(kind);
    if (!limit) return false;
    game::QuantityOpen request;
    request.max = request.start = static_cast<std::int32_t>(limit);
    if (const auto& r = host.click_rect; r[0] >= 0) {
        request.x = static_cast<std::int32_t>((r[0] + r[2]) * 0.5f);
        request.y = static_cast<std::int32_t>((r[1] + r[3]) * 0.5f);
    }
    const auto* connection = host.conn;
    const auto context = connection->interaction_context();
    open_quantity(host, request, [&host, kind, connection, context](std::int32_t count) {
        if (count > 0 && host.conn == connection && host.conn->interaction_context() == context)
            host.conn->create_crystals(kind, static_cast<std::uint32_t>(count));
    });
    return true;
}

class InventoryWindow : public StockWindow {
public:
    explicit InventoryWindow(ParcelPage* merchant) : StockWindow("InventoryWindow", false), merchant_(merchant) {}

    void set_shown(UiHost& host, bool show) override {
        if (!show && open_ && host.conn && host.conn->confirmation() && host.conn->confirmation()->id == net::kConfirmDestroy)
            host.conn->answer_confirmation(false);
        open_ = show;
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        const auto& c = *host.conn;
        // OnProcessFrame: the AA experience label and gauges from level 51 (GetLevel >= 0x33).
        if (id == "AltAdvLabel" || id == "AltAdvGauge" || id == "AAVitalityGauge") {
            out.shown = c.player_status().level >= 51;
        } else if (id == "IW_ConsumeKrono" || id == "InvSlotKrono" || id == "IW_SubscriptionTime") {
            out.shown = false; // no Krono and no subscription on this server (KronoManager status never comes)
        } else if (id == "ShroudProgressButton") {
            out.shown = out.enabled = c.shroud_progress_available();
        } else if (id == "ShroudModeLabel") {
            if (c.shrouded()) out.text = c.monster_shrouded() ? "Monster Mission" : "Shrouded";
        } else if (int m = index_after(id, "IW_Money"); m >= 0 && m < 4) {
            out.text = std::to_string(coin_of(c.coins(), coin_type(m)));
            // the outline 0x698290 puts on the button picked for the Parcels page (CButtonWnd +0x259)
            if (const auto& ms = c.merchant(); ms && ms->open) out.checked = ms->parcel_coin == m;
        } else if (id == "IW_GoodPoints" || id == "IW_EvilPoints") {
            const auto& crystals = c.crystals();
            out.text = std::to_string(crystals ? (id == "IW_GoodPoints" ? crystals->radiant : crystals->ebon) : 0u);
        } else if (id == "IW_CrystalBalances") {
            out.checked = c.crystals().has_value();
        } else if (id == "IW_CreateRadiant" || id == "IW_CreateEbon") {
            out.enabled = c.crystal_create_limit(id == "IW_CreateRadiant" ? net::CrystalKind::Radiant : net::CrystalKind::Ebon) > 0;
        } else if (id == "IW_ReclaimCrystals") {
            out.enabled = c.can_reclaim_crystals();
        } else if (id == "AltCurr_MaxStackLabel") {
            const auto* a = c.selected_alt_currency();
            out.text = a ? std::format("Max stack: {}", a->entry.stack_size) : std::string();
        } else if (id == "AltCurr_CreateItemButton") {
            // CInventoryWnd 0x690100 (0x6903a2-0x6903f3): off when the picked currency's entry has no item id
            // (FUN_007f7ef0's +0xc below 1), otherwise on while any is held (GetAltCurrency 0x7d5350 not 0). The
            // cursor plays no part.
            const auto* a = c.selected_alt_currency();
            out.enabled = a && a->entry.item_id != 0 && a->amount > 0;
        } else if (id == "AltCurr_ReclaimButton") {
            // CInventoryWnd 0x690100 (0x6903a2-0x690402): enabled whenever the picked currency's entry has an item
            // id (FUN_007f7ef0 returns its +0xc, tested >= 1), whether any of it is carried or not.
            const auto* a = c.selected_alt_currency();
            out.enabled = a && a->entry.item_id != 0;
        } else if (id == "AltCurr_DisplayMissingButton") {
            out.checked = c.alt_currency_show_missing();
        } else if (id == kAutoInventoryChild) {
            out.enabled = c.inventory().cursor() != nullptr;
        }
    }

    // The Alt. Currency page (not decoded; EQEmu's OP_AltCurrency): icon, name and amount per currency the server
    // listed as shown (Display Missing adds the ones at 0). Create Item takes some out onto the cursor (the quantity
    // dialog, at most a stack), Reclaim puts every carried item of it back (OP_AltCurrencyReclaim). A name is dbstr
    // type 0x12 of the currency id (CInventoryWnd's list fill), "Currency <n>" when the game folder has none.
    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn || id != "AltCurr_PointList") return nullptr;
        currencies_ = {};
        currencies_.columns = 3;
        currencies_.labels = {"", "Currency", "Amount"};
        currencies_.widths = {24, 200, 60};
        const std::uint32_t picked = host.conn->alt_currency_selected();
        for (std::uint32_t cid : host.conn->alt_currency_list()) {
            const auto& a = host.conn->alt_currencies().at(cid);
            ListRow r;
            std::string name = host.conn->strings().db_string(cid, 0x12);
            if (name.empty()) name = std::format("Currency {}", cid);
            r.texts = {"", std::move(name), std::to_string(a.amount)};
            if (host.textures) r.icon = host.textures->item_icon(a.entry.icon);
            if (cid == picked) currencies_.selected = static_cast<int>(currencies_.rows.size());
            currencies_.rows.push_back(std::move(r));
        }
        return &currencies_;
    }
    // The rows are worked out again here: a UI pack that draws the page itself never asks for list().
    bool list_click(UiHost& host, std::string_view id, int row, bool, int) override {
        if (id != "AltCurr_PointList") return false;
        if (host.conn) alt_currency_select_row(host, row);
        return true;
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        auto& c = *host.conn;
        if (id == "IW_Destroy") c.destroy_held(); // CInventoryWnd::DestroyHeld (Fast Item Destroy)
        else if (id == "Hailstone_ConfirmDestroy") {
            // LB doubles as a page key. Keep the game's cursor identity and timeout even with Fast Item Destroy.
            if (!open_ || !c.inventory().cursor()) return false;
            c.destroy_held(true);
        }
        else if (id == "IW_Tinting") {
            if (!c.shrouded() && host.show_window) host.show_window("BodyTintWnd");
        }
        else if (id == "IW_FacePick") { // CInventoryWnd::WndNotification: CPlayerCustomizationWnd's Activate
            if (host.show_window) host.show_window("PlayerCustomizationWnd");
        }
        else if (id == "IW_AltAdvBtn") { // the Alt. Adv. button: the AA window, as its key (TOGGLE_ALTADVWIN) opens it
            if (host.run_command) host.run_command(static_cast<int>(game::KeyCommand::TOGGLE_ALTADVWIN));
        }
        else if (id == "IW_Skills") { // CInventoryWnd::WndNotification @0x693490: toggles CSkillsWnd
            if (host.run_command) host.run_command(static_cast<int>(game::KeyCommand::TOGGLE_SKILLS_WND));
        }
        else if (id == "ShroudProgressButton") {
            if (c.shroud_progress_available() && host.show_window) host.show_window("ShroudProgressWnd");
        }
        else if (id == "DoneButton" || id == "IW_DoneButton") set_shown(host, false);
        else if (id == "AltCurr_DisplayMissingButton") c.set_alt_currency_show_missing(!c.alt_currency_show_missing());
        else if (id == "AltCurr_ReclaimButton") return alt_currency_reclaim_button(host); // false: refused, not sent
        else if (id == "AltCurr_CreateItemButton") alt_currency_create_button(host);
        else if (id == "IW_CreateRadiant") return open_crystal_quantity(host, net::CrystalKind::Radiant);
        else if (id == "IW_CreateEbon") return open_crystal_quantity(host, net::CrystalKind::Ebon);
        else if (id == "IW_ReclaimCrystals") return c.reclaim_crystals();
        else if (int m = index_after(id, "IW_Money"); m >= 0 && m < 4)
            inventory_money_click(host, m, merchant_);
        else if (id == "IW_CharacterView") c.drop_on_doll(); // CInventoryWnd::HandleLButtonUp
        else if (id == kAutoInventoryChild) c.say("/autoinventory");
        else return false;
        return true;
    }

    std::optional<int> tab_page(UiHost&, std::string_view id) override {
        if (id == "IW_Subwindows") return page_;
        return std::nullopt;
    }
    void set_tab_page(UiHost&, std::string_view id, int page) override {
        if (id == "IW_Subwindows") page_ = page;
    }

private:
    // The currencies the list shows, in its order (hs.AltCurrencies lists them alike).
    ParcelPage* merchant_;
    int page_ = 0;
    ListData currencies_;
};

// ---------------------------------------------------------------- bag windows (CContainerMgr / CContainerWnd)

// Hailstone: a bag in a personal or shared bank slot opens and closes with the bank-bag volume (audio.open_bank).
// Conservative fallback: only those two slot types count. A slot of any other type, or one this classifier does not
// know, uses the ordinary bag volume (audio.open_bag), so a bag never goes quiet on a volume it was not meant for. The
// bank window opening itself has no known sound to put on a volume (docs/todo.md, docs/unknowns.md).
bool in_bank_slot(const net::ItemSlot& s) { return s.type == net::kInvBank || s.type == net::kInvSharedBank; }

// The bag windows, one per slot a bag opens from, each named after its slot (Hailstone's names): a bag always opens
// in its slot's window, whose place and size are kept by name, so it comes back where it was left. The original's
// windows are a pool (CContainerMgr's CContainerWnds; which one a bag gets is not traced) that a pack does not have to
// copy: the place a player gives a bag belongs to the bag's slot. A slot with no window here (a bag in a world
// container or a trade slot) does not open. A larger bank needs only a larger count.
struct BagFamily {
    std::string_view prefix;
    std::int16_t type;
    std::int16_t first_slot;
    int count;
};
constexpr BagFamily kBagFamilies[] = {
    {"Pack", net::kInvPossessions, net::kSlotGeneral1, net::kSlotGeneral10 - net::kSlotGeneral1 + 1},
    {"BankPack", net::kInvBank, 0, game::kBankSlotsBig},
    {"SharedBankPack", net::kInvSharedBank, 0, game::kSharedBankSlots},
};

// The window of the bag in top-level slot `s`, as its family and number (1-based), if it has one.
std::optional<std::pair<const BagFamily*, int>> bag_window_of(const net::ItemSlot& s) {
    if (!s.top_level()) return std::nullopt;
    for (const BagFamily& f : kBagFamilies) {
        const int n = s.slot - f.first_slot + 1;
        if (s.type == f.type && n >= 1 && n <= f.count) return std::pair{&f, n};
    }
    return std::nullopt;
}

net::ItemSlot bag_window_slot(const BagFamily& f, int n) {
    return net::ItemSlot{f.type, static_cast<std::int16_t>(f.first_slot + n - 1), -1, -1, 0, 0};
}

// The open containers, in no order: each shows in its slot's window. A container closes when its bag leaves its
// slot.
struct Containers {
    // An open container, the bag it opened on (its item id and serial), and the bag type it had then: the close
    // wave uses that type, never whatever stands in the slot at closing time (CContainerMgr::CloseContainer
    // @0x65d2f0, whose wave plays at 0x65d180).
    struct OpenBag {
        net::ItemSlot slot;
        std::uint32_t type = 0;
        std::uint32_t item_id = 0;
        std::string serial;
    };
    std::vector<OpenBag> open;
    // CInvSlotMgr +0x2010: set by CloseAllBags, cleared by OpenAllBags; TOGGLE_INV_BAGS (0x6989e0) opens while
    // it is set, else closes. The constructor (@0x697d00) sets it, so the first press opens.
    bool all_closed = true;
    // +0x2011, the same for the bank's bags (0x698d60, CMD_TOGGLE_BANK_BAGS), also set by the constructor.
    bool bank_all_closed = true;
    std::uint64_t bank_serial = 0;
    OpenBag* find(const net::ItemSlot& s) {
        for (OpenBag& o : open)
            if (o.slot.same(s)) return &o;
        return nullptr;
    }
    // Opens `s` (holding `bag`). False for a slot with no window (bag_window_of).
    bool add(const net::ItemSlot& s, const net::Item* bag) {
        if (!bag_window_of(s)) return false;
        open.push_back({s, bag ? bag->bag_type : 0u, bag ? bag->id : 0u, bag ? bag->serial : std::string()});
        return true;
    }
    // Whether `bag` is the bag `o` opened on. A bag swapped into the slot (the cursor's bag put down on it) is a
    // different one: the original's pick-up of the open bag closes its container (CInvSlot::HandleLButtonUp
    // @0x695670), and a swap picks it up.
    static bool same_bag(const OpenBag& o, const net::Item& bag) {
        if (bag.id != o.item_id) return false;
        return o.serial.empty() || bag.serial.empty() || bag.serial == o.serial;
    }
    // Closes `s` if it is open, with the type it opened with.
    std::optional<std::uint32_t> close(const net::ItemSlot& s) {
        for (auto it = open.begin(); it != open.end(); ++it)
            if (it->slot.same(s)) {
                const std::uint32_t type = it->type;
                open.erase(it);
                return type;
            }
        return std::nullopt;
    }
    void prune(net::GameConnection& c) {
        // The bank window hiding (CBankWnd::OnShow @0x627760) runs CContainerMgr::CloseAllContainers @0x65d4e0:
        // every still-present container closes, carried bags too, each through 0x65d180 (where CloseContainer's
        // close wave plays as well), and 0x697e40 sets both all-closed flags.
        const auto serial = c.bank() ? c.bank()->serial : 0;
        if (bank_serial != 0 && serial != bank_serial) {
            for (const OpenBag& o : open) c.container_sound(o.type, false, in_bank_slot(o.slot));
            open.clear();
            all_closed = bank_all_closed = true;
        }
        bank_serial = serial;
        // A container whose bag left its slot closes as well, with the close wave of the bag it opened with: the
        // original closes it through CloseContainer, which always plays (a picked-up bag, CInvSlot::HandleLButtonUp
        // @0x695670; the server's removal, Handle_OP_MoveItem_Apply @0x4c1ba0). So does one whose slot now holds
        // another bag (same_bag).
        std::erase_if(open, [&](const OpenBag& o) {
            bool gone = in_bank_slot(o.slot) && !c.bank();
            if (!gone) {
                const net::Item* bag = c.inventory().at(o.slot);
                gone = !bag || !bag->is_bag() || !same_bag(o, *bag);
            }
            if (gone) c.container_sound(o.type, false, in_bank_slot(o.slot));
            return gone;
        });
        // Hailstone: a tradeskill window showing a bag that is no longer in its slot closes too, so that its
        // Combine never names one bag's id with another's slot (the original's handling is not traced:
        // docs/unknowns.md).
        const auto& t = c.tradeskill();
        if (t.open && !t.world) {
            const net::Item* bag = c.inventory().at(t.container_slot);
            if (!bag || !bag->is_bag() || bag->id != t.container_id) c.close_tradeskill();
        }
    }
};

Containers& containers() {
    static Containers c;
    return c;
}

// Opens or closes a bag's window (CInvSlot::HandleRButtonUp: an open container closes, else
// CContainerMgr::OpenContainer @0x65cae0). A tradeskill bag opens in the tradeskill window instead of its own when
// GameConnection::container_opens_tradeskill says so (the TradeskillCtrlClick option, CtrlBypass: by default a right
// click, ctrl+right click for the bag's own window; Experiment goes to the bag's own window). Closing the bag
// closes a tradeskill window showing it too.
void toggle_container(UiHost& host, const net::ItemSlot& s) {
    auto& cs = containers();
    if (host.conn) cs.prune(*host.conn);
    // CContainerMgr::OpenContainer / CloseContainer's own sound, the bag's type deciding it. A close uses the type
    // the bag opened with, so a slot that has lost or replaced it still sounds as that bag.
    if (cs.find(s)) {
        const std::optional<std::uint32_t> type = cs.close(s);
        if (host.conn && type) host.conn->container_sound(*type, false, in_bank_slot(s));
        if (!host.conn) return;
        const auto& t = host.conn->tradeskill();
        if (t.open && !t.world && t.container_slot.same(s)) host.conn->close_tradeskill();
        return;
    }
    const net::Item* bag = host.conn ? host.conn->inventory().at(s) : nullptr;
    if (bag && host.conn && host.conn->container_opens_tradeskill(s, ctrl())) {
        // The right click's sound comes from CContainerMgr::OpenContainer @0x65cae0 before the window choice, so a
        // bag that opens in the tradeskill window sounds too.
        host.conn->container_sound(bag->bag_type, true, in_bank_slot(s));
        host.conn->open_tradeskill_bag(s);
        host.conn->notify_container_opened(s);
        return;
    }
    if (!cs.add(s, bag)) return; // a slot with no bag window
    if (bag && host.conn) {
        host.conn->container_sound(bag->bag_type, true, in_bank_slot(s));
        host.conn->notify_container_opened(s);
    }
}

bool container_open(const net::ItemSlot& s) { return containers().find(s) != nullptr; }

} // namespace

// CInvSlotMgr_OpenAllBags @0x6987b0: every bag in general slots 23..32 that is not placeable and not open goes
// through CContainerMgr::OpenContainer, straight to its own window (no tradeskill window, unlike a right click).
void open_all_bags(UiHost& host) {
    auto& cs = containers();
    if (host.conn) {
        for (std::int16_t g = net::kSlotGeneral1; g <= net::kSlotGeneral10; ++g) {
            net::ItemSlot s = net::ItemSlot::possessions(g);
            const net::Item* bag = host.conn->inventory().at(s);
            if (bag && bag->is_bag() && bag->placeable_flags() == 0 && !container_open(s) && cs.add(s, bag)) {
                host.conn->container_sound(bag->bag_type, true);
                host.conn->notify_container_opened(s);
            }
        }
    }
    cs.all_closed = false;
}

// CInvSlotMgr_CloseAllBags @0x698900: every open bag in general slots 23..32 closes (CContainerMgr::CloseContainer).
void close_all_bags(UiHost& host) {
    for (std::int16_t g = net::kSlotGeneral1; g <= net::kSlotGeneral10; ++g) {
        net::ItemSlot s = net::ItemSlot::possessions(g);
        if (container_open(s)) toggle_container(host, s);
    }
    containers().all_closed = true;
}

void reset_containers() { containers() = Containers{}; }

int bag_window_place(std::string_view name) {
    int place = 0;
    for (const BagFamily& f : kBagFamilies) {
        if (name.size() > f.prefix.size() && name.substr(0, f.prefix.size()) == f.prefix) {
            const std::string_view digits = name.substr(f.prefix.size());
            int n = 0;
            auto [p, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), n);
            if (ec == std::errc() && p == digits.data() + digits.size() && digits[0] != '0' && n >= 1 && n <= f.count)
                return place + n - 1;
        }
        place += f.count;
    }
    return -1;
}

// Once a frame: a container closes when the bank window hides or its bag leaves its slot (Containers::prune), so
// that the close wave plays even when no key or click asks for it.
void prune_bag_windows(net::GameConnection& conn) { containers().prune(conn); }

void toggle_all_bags(UiHost& host) {
    if (containers().all_closed) open_all_bags(host);
    else close_all_bags(host);
}

// CMD_TOGGLE_BANK_BAGS (0x698d60): by +0x2011, CInvSlotMgr_OpenAllBankBags @0x698a00 or its close (@0x698bf0).
// Open, only while the bank window shows: every bag in the bank's slots (CBankWnd::GetNumBankSlots) and the shared
// bank's two that is not placeable and not open, then the flag clears. Close: every open bag in those slots closes
// (CContainerMgr::CloseContainer), then the flag is set.
void toggle_all_bank_bags(UiHost& host) {
    auto& cs = containers();
    if (host.conn) cs.prune(*host.conn);
    if (cs.bank_all_closed) {
        if (!host.conn || !host.conn->bank()) return;
        auto open = [&](std::int16_t type, int slots) {
            for (std::int16_t i = 0; i < slots; ++i) {
                net::ItemSlot s{type, i, -1, -1, 0, 0};
                const net::Item* bag = host.conn->inventory().at(s);
                if (bag && bag->is_bag() && bag->placeable_flags() == 0 && !container_open(s) && cs.add(s, bag))
                    host.conn->container_sound(bag->bag_type, true, true);
            }
        };
        open(net::kInvBank, host.conn->bank()->slots);
        open(net::kInvSharedBank, game::kSharedBankSlots);
        cs.bank_all_closed = false;
        return;
    }
    std::vector<net::ItemSlot> bank;
    for (const Containers::OpenBag& o : cs.open)
        if ((o.slot.type == net::kInvBank || o.slot.type == net::kInvSharedBank) && o.slot.top_level())
            bank.push_back(o.slot);
    for (const net::ItemSlot& s : bank) toggle_container(host, s);
    cs.bank_all_closed = true;
}

namespace {

class BagWindow : public StockWindow {
public:
    BagWindow(const BagFamily& f, int n)
        : StockWindow(std::string(f.prefix) + std::to_string(n), false), slot_(bag_window_slot(f, n)) {}

    // Its slot while the bag there is open.
    const net::ItemSlot* slot(UiHost& host) {
        if (!host.conn) return nullptr;
        auto& cs = containers();
        cs.prune(*host.conn);
        return cs.find(slot_) ? &slot_ : nullptr;
    }
    const net::ItemSlot* bag_slot(UiHost& host) override { return slot(host); }
    const net::Item* bag(UiHost& host) {
        const net::ItemSlot* s = slot(host);
        return s ? host.conn->inventory().at(*s) : nullptr;
    }

    bool shown(UiHost& host) override { return bag(host) != nullptr; }
    void set_shown(UiHost& host, bool show) override {
        if (!show)
            if (const net::ItemSlot* s = slot(host)) toggle_container(host, *s);
    }
    std::string title(UiHost& host) override {
        const net::Item* b = bag(host);
        return b ? b->name : std::string();
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if ((id == "StandardDoneButton" || id == "CombineDoneButton") && button == "left") {
            set_shown(host, false);
            return true;
        }
        if (id == "Container_Combine" && button == "left") { // CContainerWnd::HandleCombine
            const net::ItemSlot* s = slot(host);
            if (s && s->type == net::kInvPossessions) host.conn->combine_container(s->slot);
            return true;
        }
        return false;
    }
    std::optional<std::pair<std::string, int>> bag_info(UiHost& host) override {
        const net::Item* b = bag(host);
        if (!b) return std::nullopt;
        return std::pair{b->name, static_cast<int>(b->bag_slots)};
    }
    const net::Item* bag_item(UiHost& host, int index) override {
        if (index < 0) return bag(host); // the container itself
        const net::ItemSlot* s = slot(host);
        const net::Item* b = bag(host);
        if (!s || !b || index >= b->bag_slots) return nullptr; // (past the bag: no slot of it, nor one aliased by int16)
        net::ItemSlot in = *s;
        in.sub = static_cast<std::int16_t>(index);
        return host.conn->inventory().at(in);
    }
    bool bag_click(UiHost& host, int index, std::string_view button, bool outside) override {
        const net::ItemSlot* s = slot(host);
        const net::Item* b = bag(host);
        // Only the bag's own slots: -1 (sub -1) would be the bag itself, and 65536 + k would alias slot k as an int16.
        if (!s || !b || index < 0 || index >= b->bag_slots) return false;
        net::ItemSlot in = *s;
        in.sub = static_cast<std::int16_t>(index);
        if (button == "leftheld") return item_left_held(host, in);
        if (button == "left") host.conn->click_slot(in, shift(), ctrl());
        else if ((button == "right" || button == "rightup") && !outside) item_right_click(host, in);
        return true;
    }

private:
    net::ItemSlot slot_;
};

// The open world container (a tradeskill object in the zone, OP_ClickObjectAction) in its own window, when it has one
// (game::WorldContainer::window): ten slots, Combine and Done. Its slots are the world inventory's (kInvWorld).
class WorldContainerWindow : public StockWindow {
public:
    static constexpr int kSlots = 10;
    WorldContainerWindow() : StockWindow("WorldContainer", false) {}

    const game::WorldContainer* container(UiHost& host) {
        if (!host.conn) return nullptr;
        const auto& wc = host.conn->world_container();
        return wc && wc->window ? &*wc : nullptr;
    }
    const net::ItemSlot* bag_slot(UiHost& host) override { return container(host) ? &slot_ : nullptr; }
    bool shown(UiHost& host) override { return container(host) != nullptr; }
    void set_shown(UiHost& host, bool show) override {
        if (!show && container(host)) host.conn->close_world_container();
    }
    std::string title(UiHost& host) override {
        const game::WorldContainer* wc = container(host);
        return wc ? wc->name : std::string();
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!container(host) || button != "left") return false;
        if (id == "StandardDoneButton" || id == "CombineDoneButton") {
            host.conn->close_world_container();
            return true;
        }
        if (id == "Container_Combine") {
            host.conn->combine_world_container();
            return true;
        }
        return false;
    }
    std::optional<std::pair<std::string, int>> bag_info(UiHost& host) override {
        const game::WorldContainer* wc = container(host);
        if (!wc) return std::nullopt;
        return std::pair{wc->name.empty() ? std::string("Container") : wc->name, kSlots};
    }
    const net::Item* bag_item(UiHost& host, int index) override {
        if (index < 0 || index >= kSlots || !container(host)) return nullptr;
        return host.conn->inventory().at(net::ItemSlot{net::kInvWorld, static_cast<std::int16_t>(index), -1, -1, 0, 0});
    }
    bool bag_click(UiHost& host, int index, std::string_view button, bool outside) override {
        if (index < 0 || index >= kSlots || !container(host)) return false;
        net::ItemSlot in{net::kInvWorld, static_cast<std::int16_t>(index), -1, -1, 0, 0};
        if (button == "left") host.conn->click_slot(in, shift(), ctrl());
        else if ((button == "right" || button == "rightup") && !outside) item_right_click(host, in);
        return true;
    }

private:
    net::ItemSlot slot_{net::kInvWorld, -1, -1, -1, 0, 0};
};

// ---------------------------------------------------------------- LootWnd (CLootWnd)

class LootWindow : public StockWindow {
public:
    LootWindow() : StockWindow("LootWnd", false) {}
    bool shown(UiHost& host) override {
        return host.conn && host.conn->loot_session() && host.conn->loot_session()->open;
    }
    void set_shown(UiHost& host, bool show) override {
        if (!show && host.conn) host.conn->end_loot();
    }
    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn || !host.conn->loot_session()) return;
        if (id == "LW_CorpseName") out.text = game::display_name(host.conn->loot_session()->corpse_name);
    }
    const net::Item* slot_item(UiHost& host, std::string_view id) override {
        int n = index_after(id, "LW_LootSlot");
        if (n < 0 || !host.conn || !host.conn->loot_session()) return nullptr;
        const auto& items = host.conn->loot_session()->items;
        auto it = items.find(static_cast<std::int16_t>(net::kCorpseSlotBegin + n));
        return it == items.end() ? nullptr : &it->second;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool outside) override {
        if (!host.conn) return false;
        auto& c = *host.conn;
        if (int n = index_after(id, "LW_LootSlot"); n >= 0) {
            auto slot = static_cast<std::int16_t>(net::kCorpseSlotBegin + n);
            if (button == "left") c.click_slot(net::ItemSlot::corpse(slot), shift(), ctrl()); // onto the cursor
            else if ((button == "right" || button == "rightup") && !outside) c.loot_item(slot, true, shift(), ctrl()); // auto loot
            return true;
        }
        if (button != "left") return false;
        if (id == "BroadcastButton") {
            if (!c.loot_session()) return false; // the window's last frame after the server closed the corpse
            // CLootWnd_LinkItemToChat @0x6bcf20: every item of the window, in slot order, as a link into the active
            // chat window's input (ItemBase::CreateItemTagString, CEditWnd::AddItemTag), which then has the focus.
            std::vector<std::string> tags;
            for (const auto& [slot, item] : c.loot_session()->items)
                tags.push_back(game::make_item_link(item, c.server_ext().wide_item_links(c)));
            request_chat_link_all(std::move(tags));
            return true;
        }
        if (id == "LootAllButton") c.loot_all();
        else if (id == "DoneButton") c.end_loot();
        else return false;
        return true;
    }
};

// ---------------------------------------------------------------- MerchantWnd (CMerchantWnd)

std::string coin_column(std::int64_t copper, int type) {
    std::int64_t v = type == 3 ? copper / 1000 : (copper / static_cast<std::int64_t>(type == 2 ? 100 : type == 1 ? 10 : 1)) % 10;
    return std::to_string(v);
}

// UpdateList's ScrollKnown: the scroll's spell is known, or, for a spell of a group with a rank, one of a higher
// rank is: from the group's top rank down while above the scroll's. The original's SpellBookInfo::IsSpellKnown
// (@0x449cd0) reads only the spell book, so a learned discipline tome still shows. Deliberate change from RoF2:
// the profile's discipline list counts as well, so a tome already learned is left out too.
bool merchant_scroll_known(UiHost& host, const net::Item& item) {
    const auto& book = host.conn->spell_state().book;
    auto known = [&](std::uint32_t id) {
        return std::find(book.begin(), book.end(), id) != book.end() || host.conn->knows_discipline(id);
    };
    const std::int32_t id = item.effects[net::kEffectScroll].effect;
    if (id <= 0) return false;
    if (known(static_cast<std::uint32_t>(id))) return true;
    const auto& table = host.conn->spell_table();
    const game::SpellData* sp = table.get(static_cast<std::uint32_t>(id));
    if (!sp || sp->spell_group <= 0 || sp->spell_rank < 0) return false;
    for (const game::SpellData* s = table.by_group_and_rank(sp->spell_group, sp->spell_subgroup, -1, false);
         s && s->spell_rank > sp->spell_rank;
         s = table.by_group_and_rank(s->spell_group, s->spell_subgroup, s->spell_rank - 1, true))
        if (known(s->id)) return true;
    return false;
}


// UpdateList: a row is left out while the list shows only what the player can use (merchant_show_all off).
bool merchant_row_hidden(UiHost& host, const net::Item& item) {
    const auto& prof = host.conn->profile();
    return !host.conn->merchant_show_all() && prof &&
           game::merchant_usable_hides(
               item, prof->class_, prof->race, [&] { return merchant_scroll_known(host, item); },
               host.conn->server_class_mask());
}

// HandleBuy / HandleSell open the dialog at the Buy button's client rectangle's top left.
void at_merchant_button(UiHost& host, game::QuantityOpen& q) {
    if (host.click_rect[0] >= 0) {
        q.x = static_cast<std::int32_t>(host.click_rect[0]);
        q.y = static_cast<std::int32_t>(host.click_rect[1]);
    }
}

const net::MerchantSession* open_merchant(UiHost& host) {
    return host.conn && host.conn->merchant() && host.conn->merchant()->open ? &*host.conn->merchant() : nullptr;
}

// Hailstone: an inventory slot or a stock row can be reused without closing the merchant.
// Check cheap fields while the picker is visible. Compare the full item, including any children,
// only at the two clicks, so a same-serial refresh cannot substitute a different item tree.
Sha256Digest merchant_item_snapshot(const net::Item& item) {
    ByteWriter writer;
    net::write_item(writer, item);
    return sha256(writer.data());
}

void merchant_item_quantity(UiHost& host, const game::QuantityOpen& q, const net::Item& item,
                            std::optional<std::uint32_t> stock, std::function<void(std::int32_t)> done) {
    const auto* merchant = open_merchant(host);
    if (!merchant) return;
    auto selected = [&host, conn = host.conn, session = merchant->serial, rate = merchant->rate,
                     stock, where = item.slot]() -> const net::Item* {
        const auto* m = open_merchant(host);
        if (host.conn != conn || !m || m->serial != session || m->rate != rate) return nullptr;
        if (stock) {
            if (m->considered != stock) return nullptr;
            auto it = m->items.find(*stock);
            return it == m->items.end() ? nullptr : &it->second;
        }
        return m->selected && m->selected->same(where) ? conn->inventory().at(where) : nullptr;
    };
    auto current = [selected, id = item.id, instance = item.instance_id, serial = item.serial, price = item.price,
                    count = item.stack_count, available = item.merchant_slot] {
        const auto* now = selected();
        return now && now->id == id && now->instance_id == instance && now->serial == serial &&
               now->price == price && now->stack_count == count && now->merchant_slot == available;
    };
    auto accept = [selected, original = merchant_item_snapshot(item), done = std::move(done)](std::int32_t n) {
        const auto* now = selected();
        if (now && merchant_item_snapshot(*now) == original) done(n);
    };
    open_quantity(host, q, std::move(accept), std::move(current));
}

} // namespace

std::vector<std::uint32_t> merchant_list_slots(UiHost& host) {
    std::vector<std::uint32_t> out;
    if (const auto* m = open_merchant(host))
        for (const auto& [mslot, item] : m->items)
            if (!merchant_row_hidden(host, item)) out.push_back(mslot);
    return out;
}

bool merchant_select_row(UiHost& host, int row) {
    const auto slots = merchant_list_slots(host);
    if (row < 0 || row >= static_cast<int>(slots.size())) return false;
    host.conn->merchant_consider(slots[static_cast<std::size_t>(row)]); // the item is considered now: Buy, its price
    return true;
}

bool merchant_buy_button(UiHost& host) {
    // CMerchantWnd::HandleBuy: the quantity dialog at the Buy button (game::merchant_buy_limits: the merchant's
    // count capped at the stack, start 1 for a scroll with a spell); RequestGetItem with the answer.
    const auto* m = open_merchant(host);
    if (!m || !m->considered || !m->items.count(*m->considered)) return false;
    const auto& it = m->items.at(*m->considered);
    game::QuantityOpen q;
    if (it.stackable()) {
        auto lim = game::merchant_buy_limits(static_cast<std::int32_t>(it.merchant_slot), static_cast<std::int32_t>(it.max_stack),
                                             it.item_type == 20 && it.effects[net::kEffectScroll].effect > 0);
        q.max = lim.max, q.start = lim.start;
    } else {
        q.max = q.start = 1;
    }
    at_merchant_button(host, q);
    const std::uint32_t slot = *m->considered;
    merchant_item_quantity(host, q, it, slot, [&host, slot](std::int32_t n) {
        if (host.conn && n > 0) host.conn->merchant_buy(slot, static_cast<std::uint32_t>(n));
    });
    return true;
}

bool merchant_sell_button(UiHost& host) {
    // HandleSell: max = start = the stack count (1 unstackable).
    const auto* m = open_merchant(host);
    const net::Item* it = m && m->selected ? host.conn->inventory().at(*m->selected) : nullptr;
    if (!it) return false;
    auto lim = game::merchant_sell_limits(it->stackable() ? static_cast<std::int32_t>(it->stack_count) : 1);
    game::QuantityOpen q;
    q.max = lim.max, q.start = lim.start;
    at_merchant_button(host, q);
    const net::ItemSlot where = *m->selected;
    merchant_item_quantity(host, q, *it, std::nullopt, [&host, where](std::int32_t n) {
        if (host.conn && n > 0) host.conn->merchant_sell(where, static_cast<std::uint32_t>(n));
    });
    return true;
}

namespace {

class MerchantWindow : public StockWindow, public ParcelPage {
public:
    MerchantWindow() : StockWindow("MerchantWnd", false) {}
    bool parcels_shown(UiHost& host) override {
        const auto* m = session(host);
        return m && (m->tabs & 4) && page_ == 2;
    }
    void drop_selection(UiHost& host) override {
        if (host.conn) host.conn->merchant_drop_considered();
    }
    bool shown(UiHost& host) override { return session(host) != nullptr; }
    void set_shown(UiHost& host, bool show) override {
        if (!show && host.conn) host.conn->close_merchant();
    }
    std::string title(UiHost& host) override {
        const auto* m = session(host);
        return m ? m->name : std::string();
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        const auto* m = session(host);
        if (!m) return;
        const net::Item* item = considered(host);
        // CMerchantWnd shows the buttons of the page on show: Buy / Sell on Purchase, Recover on Recover, Retrieve,
        // Send, To and Note on Parcels.
        static constexpr std::string_view kPurchase[] = {"MW_Buy_Button", "MW_Sell_Button"};
        static constexpr std::string_view kRecover[] = {"MW_Recover_Button"};
        static constexpr std::string_view kParcels[] = {"MW_Retrieve_Button", "MW_Send_Button", "MW_Send_To_Label",
                                                        "MW_Send_To_Edit", "MW_Note_Label", "MW_Note_Edit"};
        // Buy and Sell share a place: Sell while an inventory item is being considered, else Buy.
        bool selling = m->selected && host.conn->inventory().at(*m->selected);
        if (id == kPurchase[0]) out.shown = page_ == 0 && !selling;
        if (id == kPurchase[1]) out.shown = page_ == 0 && selling;
        if (id == "MW_UsableButton" || id == "MW_UsableLabel") out.shown = page_ == 0; // children of MW_PurchasePage
        for (auto x : kRecover) if (id == x) out.shown = page_ == 1;
        for (auto x : kParcels) if (id == x) out.shown = page_ == 2;
        if (id == "MW_Session") {
            out.text = std::to_string(m->serial);
        } else if (id == "MW_ParcelPage") {
            out.shown = (m->tabs & 4) != 0;
        } else if (id == "MW_SendStatus") {
            out.text = send_error_;
        } else if (id == "MW_MerchantName") {
            out.text = m->name;
        } else if (id == "MW_SelectedItemLabel") {
            if (item) out.text = item->name;
        } else if (id == "MW_SelectedPriceLabel") {
            if (item) out.text = price_text(host, *m, *item);
        } else if (id == "MW_SelectedItem") {
            out.decal = item && host.textures ? image(host.textures->item_icon(game::item_icon(*item))) : kNone;
        } else if (id == "MW_Buy_Button") {
            out.enabled = buy_slot(*m).has_value() && m->pending == 0;
        } else if (id == "MW_Sell_Button") {
            out.enabled = m->selected && host.conn->inventory().at(*m->selected) && m->pending == 0;
        } else if (id == "MW_Send_Button") {
            out.enabled = (m->tabs & 4) && m->selected && host.conn->inventory().at(*m->selected) && !send_to_.empty() &&
                          !m->parcel_sending && m->pending == 0;
        } else if (id == "MW_Send_To_Edit") {
            out.text = send_to_;
        } else if (id == "MW_Note_Edit") {
            out.text = note_;
        } else if (id == "MW_Recover_Button" || id == "MW_Retrieve_Button") {
            out.enabled = false; // buyback is not built; parcels are taken from Hailstone's list (hs.Parcels)
        } else if (id == "MW_Inspect_Button" || id == "MW_Preview_Button") {
            out.enabled = item != nullptr;
        } else if (id == "MW_UsableButton") {
            out.checked = !(host.conn && host.conn->merchant_show_all());
        }
    }

    const ListData* list(UiHost& host, std::string_view id) override {
        const auto* m = session(host);
        if (!m || id != "ItemList") return nullptr;
        data_ = {};
        data_.columns = 9;
        // The coin columns' headings are coin pictures in the XML (Header_PlatCoin ..): their abbreviations here.
        data_.labels = {"", "Item Name", "Qty", "pp", "gp", "sp", "cp", "Lvl", ""};
        data_.widths = {24, 140, 28, 72, 24, 24, 24, 24, 20};
        slots_.clear();
        // While an inventory item is being considered no merchant row is.
        bool selling = m->selected && host.conn->inventory().at(*m->selected);
        int row = 0;
        for (const auto& [mslot, item] : m->items) {
            if (merchant_row_hidden(host, item)) continue;
            ListRow r;
            std::int64_t price = item.price;
            // PurchasePageHandler::UpdateList: the merchant quantity and the level, "--" when there is none.
            std::string qty = game::merchant_quantity_text(static_cast<std::int32_t>(item.merchant_slot));
            std::int32_t level = game::merchant_list_level(item, [&]() -> std::optional<std::int32_t> {
                const auto& p = host.conn->profile();
                const auto& sc = item.effects[net::kEffectScroll];
                const game::SpellData* sp =
                    sc.effect > 0 ? host.conn->spell_table().get(static_cast<std::uint32_t>(sc.effect)) : nullptr;
                if (!p || !sp || p->class_ < 1 || !(item.classes & (1u << (p->class_ - 1)))) return std::nullopt;
                std::uint8_t l = host.conn->spell_level_needed(*sp, p->class_);
                return l == 0xff ? std::nullopt : std::optional<std::int32_t>(l);
            });
            r.texts = {"", item.name, qty, coin_column(price, 3), coin_column(price, 2), coin_column(price, 1),
                       coin_column(price, 0), game::merchant_level_text(level), ""};
            // A server's client may fill the Lvl column (the NMS patch: a spell scroll's level over the class mask).
            if (auto lvl = host.conn->server_ext().merchant_level(*host.conn, item)) r.texts[7] = *lvl;
            if (host.textures) r.icon = host.textures->item_icon(game::item_icon(item));
            if (m->considered && *m->considered == mslot && !selling) data_.selected = row;
            slots_.push_back(mslot);
            data_.rows.push_back(std::move(r));
            ++row;
        }
        return &data_;
    }

    // Hailstone: "ItemList:<row>" refers to a goods row as last read. "ParcelList:<slot>" uses the parcel's
    // server slot so a change in the order of the visible rows cannot change the item being inspected.
    const net::Item* slot_item(UiHost& host, std::string_view id) override {
        const auto* m = session(host);
        if (!m) return nullptr;
        constexpr std::string_view parcel_prefix = "ParcelList:";
        if (id.starts_with(parcel_prefix)) {
            if (page_ != 2) return nullptr;
            const auto key = id.substr(parcel_prefix.size());
            std::uint32_t slot = 0;
            auto [end, ec] = std::from_chars(key.data(), key.data() + key.size(), slot);
            if (ec != std::errc() || end != key.data() + key.size()) return nullptr;
            const auto it = m->parcels.find(slot);
            return it == m->parcels.end() ? nullptr : &it->second.item;
        }
        const int row = index_after(id, "ItemList:");
        if (row < 0 || row >= static_cast<int>(slots_.size())) return nullptr;
        auto it = m->items.find(slots_[static_cast<std::size_t>(row)]);
        return it == m->items.end() ? nullptr : &it->second;
    }

    bool list_click(UiHost& host, std::string_view id, int row, bool right, int) override {
        if (id != "ItemList" || row < 0 || row >= static_cast<int>(slots_.size())) return false;
        if (!merchant_select_row(host, row)) return false;
        if (right) inspect_selected(host);
        return true;
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        const auto* m = session(host);
        if (!m || button != "left") return false;
        auto& c = *host.conn;
        if (id == "MW_Buy_Button") {
            merchant_buy_button(host);
        } else if (id == "MW_Sell_Button") {
            merchant_sell_button(host);
        } else if (id == "MW_Send_Button") {
            // The mail page's RequestPutItem: a stack asks how many (the whole stack to start), then the parcel.
            if (m->selected) {
                if (const net::Item* it = c.inventory().at(*m->selected)) {
                    net::ItemSlot where = *m->selected;
                    std::string to = send_to_, note = note_;
                    send_error_.clear();
                    auto send = [this, &host, where, to, note](std::int32_t n) {
                        if (host.conn && n > 0)
                            send_error_ = host.conn->send_parcel(where, static_cast<std::uint32_t>(n), to, note);
                    };
                    if (it->stackable() && it->stack_count > 1) {
                        game::QuantityOpen q;
                        q.max = q.start = static_cast<std::int32_t>(it->stack_count);
                        at_merchant_button(host, q);
                        merchant_item_quantity(host, q, *it, std::nullopt, std::move(send));
                    } else {
                        send(1);
                    }
                }
            }
        } else if (id == "MW_UsableButton") {
            c.set_merchant_show_all(!c.merchant_show_all()); // WndNotification: +0x60 = !Checked, the list rebuilt
        } else if (id == "MW_Done_Button") {
            c.close_merchant();
        } else if (id == "MW_Inspect_Button") {
            inspect_selected(host);
        } else if (id == "MW_Preview_Button") {
            // WndNotification @0x6f3f90: Send_OP_ItemPreviewRequest(the selected item) and the preview shown.
            if (const net::Item* it = considered(host)) host.conn->preview_item(it);
        } else {
            return false;
        }
        return true;
    }

    bool set_text(UiHost& host, std::string_view id, const std::string& text) override {
        session(host);
        if (id == "MW_Send_To_Edit") send_to_ = text.substr(0, 63);
        else if (id == "MW_Note_Edit") note_ = text.substr(0, 127);
        else return false;
        return true;
    }

    std::optional<int> tab_page(UiHost& host, std::string_view id) override {
        session(host);
        if (id == "MW_MerchantSubwindows") return page_;
        return std::nullopt;
    }
    void set_tab_page(UiHost& host, std::string_view id, int page) override {
        const auto* m = session(host);
        if (id == "MW_MerchantSubwindows") page_ = page == 2 && (!m || !(m->tabs & 4)) ? 0 : page;
    }

private:
    static ChildArt image(const std::optional<ui::UiTextures::Cell>& c) {
        if (!c) return kNone;
        ChildArt a;
        a.kind = ChildArt::Image;
        a.cell = *c;
        return a;
    }
    const net::MerchantSession* session(UiHost& host) {
        const auto* m = open_merchant(host);
        // The window can stay visible between two consecutive merchant sessions.
        if (!m || owner_ != host.conn || serial_ != m->serial) {
            owner_ = host.conn;
            serial_ = m ? m->serial : 0;
            page_ = 0;
            slots_.clear();
            send_to_.clear();
            note_.clear();
            send_error_.clear();
        }
        return m;
    }
    std::optional<std::uint32_t> buy_slot(const net::MerchantSession& m) const {
        if (m.considered && m.items.count(*m.considered)) return m.considered;
        return std::nullopt;
    }
    // The item being considered: the one picked from the inventory to sell, else the merchant's selected one.
    const net::Item* considered(UiHost& host) {
        const auto* m = session(host);
        if (!m) return nullptr;
        if (m->selected)
            if (const net::Item* it = host.conn->inventory().at(*m->selected)) return it;
        if (auto s = buy_slot(*m)) return &m->items.at(*s);
        return nullptr;
    }
    // CMerchantWnd::DisplayBuyOrSellPrice: the merchant's price, or what the item sells for.
    std::string price_text(UiHost& host, const net::MerchantSession& m, const net::Item& item) {
        std::int64_t copper = item.price;
        if (m.selected && host.conn->inventory().at(*m.selected) == &item) copper = game::sell_value(item, m.rate, 1);
        return game::coin_text(static_cast<std::uint32_t>(copper / 1000), static_cast<std::uint32_t>(copper / 100 % 10),
                               static_cast<std::uint32_t>(copper / 10 % 10), static_cast<std::uint32_t>(copper % 10));
    }
    void inspect_selected(UiHost& host) {
        if (const net::Item* it = considered(host); it && host.inspect_item) host.inspect_item(*it);
    }
    int page_ = 0;
    std::vector<std::uint32_t> slots_;
    ListData data_;
    const net::GameConnection* owner_ = nullptr;
    std::uint64_t serial_ = 0;
    std::string send_error_;
    std::string send_to_, note_; // the Parcels page's To and Note boxes
};

// ---------------------------------------------------------------- BankWnd / BigBankWnd (CBankWnd)

class BankWindow : public StockWindow {
public:
    BankWindow(const char* screen, int size, std::string prefix) : StockWindow(screen, false), size_(size), p_(std::move(prefix)) {}
    // CBankWnd is created from "BigBankWnd" (24 slots) or "BankWnd" (16), by the account's bank size.
    bool shown(UiHost& host) override {
        return host.conn && host.conn->bank() && host.conn->bank()->slots == size_;
    }
    void set_shown(UiHost& host, bool show) override {
        if (!show && host.conn) host.conn->close_bank();
    }
    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!shown(host)) return;
        const auto& c = *host.conn;
        auto bc = c.bank_coins();
        if (id == p_ + "BankerName") out.text = c.bank()->name;
        else if (int m = index_after(id, p_ + "Money"); m >= 0 && m < 4) out.text = std::to_string(*bc.of(coin_type(m), false));
        else if (id == p_ + "SharedMoney0") out.text = std::to_string(bc.shared_platinum);
        else if (id == "AltStorageButton") out.shown = out.enabled = c.can_open_shroud_bank();
        else if (id == "ChangeButton") out.enabled = c.can_exchange_bank_coins();
        else if (id == kAutoInventoryChild) out.enabled = c.inventory().cursor() != nullptr;
    }
    const net::Item* slot_item(UiHost& host, std::string_view id) override {
        auto s = slot_of(id);
        return s && host.conn ? host.conn->inventory().at(*s) : nullptr;
    }
    // A bank slot past the open bank's count takes no Alt + left click (InvSlot_IsBankSlotBeyondLimit @00694140).
    bool alt_left_shows(UiHost& host, std::string_view id) override {
        auto s = slot_of(id);
        if (!s) return true;
        if (!shown(host)) return false;
        return s->type != net::kInvBank || s->slot < host.conn->bank()->slots;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool outside) override {
        if (!shown(host)) return false;
        auto& c = *host.conn;
        if (auto s = slot_of(id)) {
            if (button == "left") c.click_slot(*s, shift(), ctrl());
            else if ((button == "right" || button == "rightup") && !outside) item_right_click(host, *s);
            return true;
        }
        if (button != "left") return false;
        auto bc = c.bank_coins();
        if (int m = index_after(id, p_ + "Money"); m >= 0 && m < 4) money_click(c, net::kCoinBank, coin_type(m), *bc.of(coin_type(m), false));
        else if (id == p_ + "SharedMoney0") money_click(c, net::kCoinSharedBank, 3, bc.shared_platinum, true);
        else if (id == "AutoButton") c.auto_bank();
        else if (id == "ChangeButton") return c.exchange_bank_coins();
        else if (id == "AltStorageButton") c.open_shroud_bank();
        else if (id == kAutoInventoryChild) c.say("/autoinventory");
        else if (id == "DoneButton") c.close_bank();
        else return false;
        return true;
    }

private:
    std::optional<net::ItemSlot> slot_of(std::string_view id) const {
        if (int n = index_after(id, p_ + "BankSlot"); n >= 0 && n < size_)
            return net::ItemSlot{net::kInvBank, static_cast<std::int16_t>(n), -1, -1, 0, 0};
        if (int n = index_after(id, p_ + "SharedBankSlot"); n >= 0 && n < 2)
            return net::ItemSlot{net::kInvSharedBank, static_cast<std::int16_t>(n), -1, -1, 0, 0};
        return std::nullopt;
    }
    int size_;
    std::string p_;
};

class ShroudBankWindow : public StockWindow {
public:
    ShroudBankWindow() : StockWindow("AltStorageWnd", false) {}
    bool shown(UiHost& host) override { return host.conn && host.conn->shroud_bank().has_value(); }
    void set_shown(UiHost& host, bool show) override {
        if (!show && shown(host)) host.conn->close_shroud_bank();
    }
    void frame(UiHost& host) override {
        if (!shown(host)) selected_.reset();
    }
    const ListData* list(UiHost& host, std::string_view id) override {
        if (!shown(host) || id != "ItemList") return nullptr;
        const auto& bank = *host.conn->shroud_bank();
        revision_ = bank.revision;
        keys_.clear();
        list_ = {};
        list_.columns = 2;
        list_.labels = {"Item", "Quantity"};
        list_.widths = {220, 70};
        list_.alt_right_click = true;
        if (!bank.loaded) return &list_;
        for (const auto& entry : bank.entries) {
            if (selected_ == entry.key) list_.selected = static_cast<int>(keys_.size());
            keys_.push_back(entry.key);
            ListRow row{{entry.name, std::to_string(entry.quantity)}};
            if (host.textures) row.icon = host.textures->item_icon(entry.icon);
            list_.rows.push_back(std::move(row));
        }
        if (list_.selected < 0) selected_.reset();
        return &list_;
    }
    bool list_click(UiHost& host, std::string_view id, int row, bool right, int) override {
        if (!shown(host) || id != "ItemList" || row < 0 || static_cast<std::size_t>(row) >= keys_.size() ||
            revision_ != host.conn->shroud_bank()->revision) return false;
        selected_ = keys_[static_cast<std::size_t>(row)];
        if (right) host.conn->inspect_shroud_bank(revision_, *selected_, ui_keys().alt);
        return true;
    }
    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!shown(host)) return;
        const auto& bank = *host.conn->shroud_bank();
        if (id == "GetButton" || id == "InspectButton") {
            out.enabled = selected_.has_value() && bank.loaded && revision_ == bank.revision &&
                          (id == "InspectButton" || !bank.pending_key);
        } else if (id == "CountLabel") {
            if (bank.loaded) out.text = std::to_string(bank.entries.size());
        } else if (id == "TimerLabel") {
            if (bank.loaded && bank.retention_seconds) {
                const auto time = bank.retention_seconds;
                out.text = std::format("{:02d}:{:02d}:{:02d}", time / 3600, time / 60 % 60, time % 60);
            }
        } else if (id == "Status") {
            if (!bank.loaded) out.text = "Waiting for the Shroud Bank inventory…";
            else if (bank.pending_key) out.text = "Withdrawing item…";
            else if (bank.entries.empty()) out.text = "The Shroud Bank is empty.";
        }
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!shown(host) || button != "left") return false;
        auto& c = *host.conn;
        if (id == "DoneButton") c.close_shroud_bank();
        else if (id == "GetButton" && selected_) c.withdraw_shroud_bank(revision_, *selected_);
        else if (id == "InspectButton" && selected_) c.inspect_shroud_bank(revision_, *selected_, false);
        else return false;
        return true;
    }

private:
    std::uint64_t revision_ = 0;
    std::optional<std::uint64_t> selected_;
    std::vector<std::uint64_t> keys_;
    ListData list_;
};

// ---------------------------------------------------------------- TradeWnd (CTradeWnd) / GiveWnd (CGiveWnd)

class TradeWindow : public StockWindow {
public:
    TradeWindow(const char* screen, bool npc, std::string prefix)
        : StockWindow(screen, false), npc_(npc), p_(std::move(prefix)) {}
    bool shown(UiHost& host) override { return session(host) != nullptr; }
    void set_shown(UiHost& host, bool show) override {
        if (!show && host.conn && session(host)) {
            log::debug("trade: the {} window was closed, cancelling", npc_ ? "give" : "trade");
            host.conn->trade_cancel();
        }
    }
    void child(UiHost& host, std::string_view id, Child& out) override {
        const auto* t = session(host);
        if (!t) return;
        std::string me = host.conn->world().player() ? host.conn->world().player()->name : std::string();
        if (id == p_ + "HisName" || id == p_ + "NPCName") out.text = game::display_name(t->partner_name);
        else if (id == p_ + "MyName") out.text = me;
        else if (int m = index_after(id, p_ + "MyMoney"); m >= 0 && m < 4)
            out.text = std::to_string(t->my_coins[static_cast<std::size_t>(coin_type(m))]);
        else if (int h = index_after(id, p_ + "HisMoney"); h >= 0 && h < 4)
            out.text = std::to_string(t->their_coins[static_cast<std::size_t>(coin_type(h))]);
    }
    const net::Item* slot_item(UiHost& host, std::string_view id) override {
        const auto* t = session(host);
        if (!t) return nullptr;
        int n = index_after(id, npc_ ? p_ + "MyItemSlot" : p_ + "TradeSlot");
        if (n < 0) return nullptr;
        if (n < 8) return host.conn->inventory().at(net::ItemSlot{net::kInvTrade, static_cast<std::int16_t>(n), -1, -1, 0, 0});
        auto it = t->theirs.find(static_cast<std::int16_t>(n - 8));
        return it == t->theirs.end() ? nullptr : &it->second;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool outside) override {
        const auto* t = session(host);
        if (!t) return false;
        auto& c = *host.conn;
        int n = index_after(id, npc_ ? p_ + "MyItemSlot" : p_ + "TradeSlot");
        if (n >= 0) {
            if (button == "left" && n < 8) c.click_slot(net::ItemSlot{net::kInvTrade, static_cast<std::int16_t>(n), -1, -1, 0, 0}, shift(), ctrl());
            else if ((button == "right" || button == "rightup") && !outside)
                if (const net::Item* it = slot_item(host, id); it && host.inspect_item) host.inspect_item(*it);
            return true;
        }
        if (button != "left") return false;
        if (int m = index_after(id, p_ + "MyMoney"); m >= 0 && m < 4) {
            c.trade_drop_cursor_coin();
            return true;
        }
        if (id == p_ + "Trade_Button" || id == p_ + "Give_Button") c.trade_accept();
        else if (id == p_ + "Cancel_Button") c.trade_cancel();
        else return false;
        return true;
    }

private:
    const net::TradeSession* session(UiHost& host) {
        if (!host.conn || !host.conn->trade() || !host.conn->trade()->open || host.conn->trade()->with_npc != npc_) return nullptr;
        return &*host.conn->trade();
    }
    bool npc_;
    std::string p_;
};

} // namespace

void open_container(UiHost& host, const net::ItemSlot& s) {
    if (!containers().find(s)) toggle_container(host, s);
}

// A quick right click on an item (CInvSlot::HandleRButtonUp, GameConnection::right_click_item): a bag opens or
// closes its container, a book is read, a common item is used (OP_ItemVerifyRequest: clickies, food and drink,
// scrolls and tomes on servers that scribe them). The item display is the held button's (inspect_held).
void item_right_click(UiHost& host, const net::ItemSlot& slot) {
    const UiKeys keys = ui_keys();
    item_right_click(host, slot, {keys.shift, keys.ctrl, keys.alt});
}

void item_right_click(UiHost& host, const net::ItemSlot& slot, net::SlotClickKeys keys) {
    if (!host.conn) return;
    using R = net::GameConnection::SlotRightClick;
    switch (host.conn->right_click_item(slot, keys)) {
    case R::ToggleContainer: toggle_container(host, slot); break;
    default: break; // the item preview went out (GameConnection::preview_item); the trader's selection is not built
    }
}

bool item_left_held(UiHost& host, const net::ItemSlot& slot) {
    if (!host.conn || !host.in_game || host.cursor_button || host.cursor_spell) return false;
    const auto& inv = host.conn->inventory();
    const auto& coins = host.conn->cursor_coins();
    if (inv.cursor() || std::any_of(coins.begin(), coins.end(), [](std::uint32_t c) { return c != 0; })) return false;
    const UiKeys keys = ui_keys();
    auto b = game::inventory_hot_button(slot, inv.at(slot), keys.alt); // GetKeyboardFlags & 0xc
    if (!b) return false;
    host.cursor_button = std::move(*b);
    ++host.cursor_serial;
    return true;
}

namespace {

// ---------------------------------------------------------------- TradeskillWnd (CTradeskillWnd)

// The tradeskill window (game/tradeskill.h, CTradeSkillWnd::WndNotification @0x77e7f0) over EQEmu's recipe
// packets: the container (SkillLabel, ContainerIcon, ContainerName), favourites (Add / Remove the selected recipe,
// kept in the UI ini; Show: OP_RecipesFavorite), the search (Min. / Max. Trivial, 0 and 999 when the window opens,
// Partial Name, Search Recipes or Enter in the name box: OP_RecipesSearch; both wait 5 s), the matching recipes
// (RecipeList: name, trivial in its colour; a click asks for the components), the components (RequiredIcon0..9,
// the item names as tooltips), Combine (OP_RecipeAutoCombine: the server takes the components from the inventory;
// then 2.1 s), Experiment (CContainerMgr::OpenExperimentContainer: the container's own window, this one closes),
// Auto-Inventory (the cursor item) and Close.
// Hailstone's children on top (not in the original's XML): ComponentList (one row per component: name, "have /
// need" against the general slots and their bags, green when there are enough, red when not), MakeableLabel (how
// many combines the carried components make), CombineCountEdit and the batch buttons CombineOneButton,
// CombineCountButton (that many), CombineAllButton (until they run out) and CombineStopButton
// (GameConnection::tradeskill_start_batch), and CombineProgressLabel.
class TradeskillWindow : public StockWindow {
public:
    TradeskillWindow() : StockWindow("TradeskillWnd", false) {}

    bool shown(UiHost& host) override {
        bool open = host.conn && host.conn->tradeskill().open;
        if (open && !was_open_) min_ = "0", max_ = "999", text_.clear(); // CTradeSkillWnd_ResetRecipeDisplay
        was_open_ = open;
        if (!open) return false;
        const auto& t = host.conn->tradeskill();
        if (t.world) return host.conn->world_container().has_value();
        const net::Item* bag = host.conn->inventory().at(t.container_slot);
        if (!bag || bag->id != t.container_id) { // the bag left its slot
            host.conn->close_tradeskill();
            return false;
        }
        return true;
    }
    void set_shown(UiHost& host, bool show) override {
        if (!show && host.conn) host.conn->close_tradeskill();
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        const auto& t = host.conn->tradeskill();
        const net::RecipeReply* r = t.selected_recipe();
        if (id == "MinTrivialEdit") out.text = min_;
        else if (id == "MaxTrivialEdit") out.text = max_;
        else if (id == "SearchTextEdit") out.text = text_;
        else if (id == "ContainerName") out.text = t.container_name;
        else if (id == "SkillLabel") {
            // "Tradeskill (skill)" in the XML: the container's tradeskill and the character's value in it.
            out.text = t.container_name;
            if (const auto& p = host.conn->profile()) {
                game::ContainerUser u{p->class_, static_cast<std::int32_t>(p->race), static_cast<std::int32_t>(p->deity),
                                     host.conn->research_class_mask()};
                game::ContainerSkill sk = game::container_tradeskill(t.object_type, 0, 0, 0, u);
                if (sk.skill >= 0 && sk.skill != 0xff) {
                    auto skill = static_cast<std::uint32_t>(sk.skill);
                    out.text = std::format("{} ({})", host.conn->skill_name(skill), host.conn->skill_value(skill));
                }
            }
        }
        else if (id == "ContainerIcon") {
            out.decal = image(host.textures ? host.textures->item_icon(t.container_icon) : std::nullopt);
            out.tooltip = t.container_name;
        } else if (int n = index_after(id, "RequiredIcon"); n >= 0 && n < 10) {
            const net::RecipeComponent* c =
                t.details && n < static_cast<int>(t.details->components.size()) ? &t.details->components[static_cast<std::size_t>(n)] : nullptr;
            out.decal = c && host.textures ? image(host.textures->item_icon(c->icon)) : kNone;
            if (c) out.tooltip = c->name;
        } else if (id == "AddFavoriteButton" || id == "RemoveFavoriteButton") {
            // sub_0077c9b0 (every 250 ms): a selected recipe; Add with an empty place and the recipe not among the
            // favourites, Remove with it among them.
            const auto& f = host.conn->recipe_favorites();
            bool fav = r && game::is_recipe_favorite(f, r->recipe_id);
            bool room = std::find(f.begin(), f.end(), 0u) != f.end();
            out.enabled = id == "AddFavoriteButton" ? r && room && !fav : fav;
        } else if (id == "SearchButton") out.enabled = search_ready(host);
        else if (id == "InspectRecipeButton") out.enabled = r != nullptr;
        else if (id == "CombineButton") out.enabled = combine_ready(host) && !t.batch;
        else if (id == "CombineOneButton" || id == "CombineCountButton" || id == "CombineAllButton")
            out.enabled = !t.batch && host.conn->batch_refusal().empty();
        else if (id == "CombineStopButton") out.enabled = t.batch.has_value();
        else if (id == "CombineCountEdit") out.text = count_;
        else if (id == "MakeableLabel") {
            game::RecipeNeeds needs = host.conn->tradeskill_needs();
            if (!needs.components.empty())
                out.text = std::format("{}{}", needs.complete ? "" : "up to ", needs.makeable);
        } else if (id == "CombineProgressLabel" && t.batch) {
            out.text = t.batch->wanted ? std::format("Combining {} of {}", t.batch->done, t.batch->wanted)
                                       : std::format("Combining: {} done", t.batch->done);
        }
        else if (id == "AutoInvButton") out.enabled = host.conn->inventory().cursor() != nullptr;
    }
    bool set_text(UiHost&, std::string_view id, const std::string& text) override {
        if (id == "MinTrivialEdit") min_ = text;
        else if (id == "MaxTrivialEdit") max_ = text;
        else if (id == "SearchTextEdit") text_ = text;
        else if (id == "CombineCountEdit") count_ = text;
        else return false;
        return true;
    }

    const ListData* list(UiHost& host, std::string_view id) override {
        if (host.conn && id == "ComponentList") return components(host);
        if (!host.conn || id != "RecipeList") return nullptr;
        const auto& t = host.conn->tradeskill();
        list_ = {};
        list_.columns = 2;
        list_.labels = {"Recipe Name", "Trivial"};
        list_.widths = {140, 50};
        ids_.clear();
        std::int32_t skill = skill_value(host);
        for (const auto& r : t.recipes) {
            ListRow row;
            row.texts = {r.name, std::to_string(r.trivial)};
            // sub_0077bd30: the trivial column in the colour of trivial - skill.
            row.cell_colors = {std::nullopt, argb_to_rgb(game::recipe_trivial_color(static_cast<std::int32_t>(r.trivial), skill))};
            if (r.recipe_id == t.selected) list_.selected = static_cast<int>(list_.rows.size());
            ids_.push_back(r.recipe_id);
            list_.rows.push_back(std::move(row));
        }
        return &list_;
    }
    bool list_click(UiHost& host, std::string_view id, int row, bool, int) override {
        if (!host.conn || id != "RecipeList") return false;
        if (row >= 0 && row < static_cast<int>(ids_.size())) host.conn->tradeskill_select(ids_[static_cast<std::size_t>(row)]);
        return true;
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn) return false;
        if (index_after(id, "RequiredIcon") >= 0 || id == "ContainerIcon") return true;
        if (button != "left") return false;
        auto& c = *host.conn;
        const auto& t = c.tradeskill();
        if (id == "SearchButton") {
            // Send_OP_RecipesSearch: the edits' atoi (999 for a missing maximum box only).
            if (search_ready(host))
                c.tradeskill_search(static_cast<std::uint32_t>(std::atoi(min_.c_str())),
                                    static_cast<std::uint32_t>(std::atoi(max_.c_str())), text_);
        }
        else if (id == "ShowFavoritesButton") c.tradeskill_show_favorites();
        else if (id == "InspectRecipeButton") return c.tradeskill_inspect(t.selected);
        else if (id == "AddFavoriteButton") c.tradeskill_favorite(t.selected, true);
        else if (id == "RemoveFavoriteButton") c.tradeskill_favorite(t.selected, false);
        else if (id == "CombineButton") {
            if (combine_ready(host) && !t.batch) c.tradeskill_combine();
        }
        else if (id == "CombineOneButton") c.tradeskill_start_batch(1);
        else if (id == "CombineCountButton") {
            int n = std::atoi(count_.c_str());
            if (n > 0) c.tradeskill_start_batch(static_cast<std::uint32_t>(n));
        }
        else if (id == "CombineAllButton") c.tradeskill_start_batch(0);
        else if (id == "CombineStopButton") c.tradeskill_stop_batch();
        else if (id == "AutoInvButton") c.auto_inventory();
        else if (id == "ExperimentButton") {
            // Experiment: back to the container's own window.
            net::ItemSlot bag = t.container_slot;
            bool world = t.world;
            if (world) c.show_world_container_window();
            else c.close_tradeskill();
            auto& cs = containers();
            if (!world && cs.find(bag) == nullptr) cs.add(bag, c.inventory().at(bag));
        } else if (id == "CloseButton") c.close_tradeskill();
        else return false;
        return true;
    }

private:
    static ChildArt image(const std::optional<ui::UiTextures::Cell>& c) {
        if (!c) return kNone;
        ChildArt a;
        a.kind = ChildArt::Image;
        a.cell = *c;
        return a;
    }
    // sub_0077c9b0: Search waits for +0x444; Combine for +0x36c +4, a selected recipe, an empty cursor (no item) and
    // no item request pending.
    static bool search_ready(UiHost& host) {
        return host.conn && net::GameConnection::now_ms() > host.conn->tradeskill().request_ready_ms;
    }
    static bool combine_ready(UiHost& host) {
        if (!host.conn) return false;
        const auto& t = host.conn->tradeskill();
        return net::GameConnection::now_ms() > t.combine_ready_ms && t.selected_recipe() && !t.combining &&
               !host.conn->inventory().cursor();
    }
    // CTradeSkillWnd_UpdateSkillLabel's value (+0x43c): the container's tradeskill as the character has it.
    static std::int32_t skill_value(UiHost& host) {
        const auto& p = host.conn->profile();
        if (!p) return 0;
        const auto& t = host.conn->tradeskill();
        game::ContainerUser u{p->class_, static_cast<std::int32_t>(p->race), static_cast<std::int32_t>(p->deity),
                             host.conn->research_class_mask()};
        game::ContainerSkill sk = game::container_tradeskill(t.object_type, 0, 0, 0, u);
        if (sk.skill < 0 || sk.skill == 0xff) return 0;
        return static_cast<std::int32_t>(host.conn->skill_value(static_cast<std::uint32_t>(sk.skill)));
    }

    // ComponentList: game::recipe_needs as rows (name, "have / need"; the item's icon), green with enough, else red.
    const ListData* components(UiHost& host) {
        game::RecipeNeeds n = host.conn->tradeskill_needs();
        components_ = {};
        components_.columns = 2;
        components_.labels = {"Component", "Have"};
        components_.widths = {140, 50};
        for (const game::ComponentNeed& c : n.components) {
            ListRow row;
            row.texts = {c.name, std::format("{} / {}", c.have, c.need)};
            row.color = c.have >= c.need ? Rgb{0.35f, 0.85f, 0.35f} : Rgb{0.95f, 0.3f, 0.3f};
            if (host.textures) row.icon = host.textures->item_icon(c.icon);
            components_.rows.push_back(std::move(row));
        }
        return &components_;
    }

    // CTradeSkillWnd_ResetRecipeDisplay (AboutToShow): 0, 999 and nothing.
    std::string min_ = "0", max_ = "999", text_;
    std::string count_ = "1";
    ListData components_;
    bool was_open_ = false;
    ListData list_;
    std::vector<std::uint32_t> ids_;
};

} // namespace

void add_item_windows(std::vector<std::unique_ptr<StockWindow>>& out) {
    auto merchant = std::make_unique<MerchantWindow>();
    ParcelPage* parcels = merchant.get(); // both windows live in `out`, for as long as each other
    out.push_back(std::make_unique<TradeskillWindow>());
    out.push_back(std::make_unique<InventoryWindow>(parcels));
    for (const BagFamily& f : kBagFamilies)
        for (int n = 1; n <= f.count; ++n) out.push_back(std::make_unique<BagWindow>(f, n));
    out.push_back(std::make_unique<WorldContainerWindow>());
    out.push_back(std::make_unique<LootWindow>());
    out.push_back(std::move(merchant));
    out.push_back(std::make_unique<BankWindow>("BankWnd", 16, "BW_"));
    out.push_back(std::make_unique<BankWindow>("BigBankWnd", 24, "BIGB_"));
    out.push_back(std::make_unique<ShroudBankWindow>());
    out.push_back(std::make_unique<TradeWindow>("TradeWnd", false, "TRDW_"));
    out.push_back(std::make_unique<TradeWindow>("GiveWnd", true, "GVW_"));
}

} // namespace hailstone::app
