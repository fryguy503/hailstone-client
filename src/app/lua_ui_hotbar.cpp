// The hot bar window's own menu and settings, a hotbutton's Change Size / Assign Icon, and the icon selection window
// (app/lua_ui_hotbar.h; the original's CHotButtonWnd and CIconSelectionWnd).

#include "app/lua_ui_hotbar.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <format>

#include <imgui.h>
#include <lua.hpp>

#include "app/actions_ui.h"
#include "app/lua_ui_record.h"
#include "app/lua_ui_windows.h"
#include "app/ui_input.h"
#include "game/hot_button_sets.h"
#include "game/icon_selection.h"
#include "game/keymap.h"
#include "game/quantity_dialog.h"
#include "net/game_connection.h"
#include "plugin/lua_keep.h"
#include "ui/lua/lua_host.h"
#include "ui/settings_revision.h"
#include "ui/ui_ini.h"

namespace hailstone::app {

namespace {

struct Bar {
    HotBarSettings settings;
    ui::UiIni* ini = nullptr;
    std::string section;
    StockWindow* window = nullptr;
};
std::array<Bar, game::kHotBars> g_bars;

bool valid_bar(int bar) { return bar >= 0 && bar < game::kHotBars; }

struct PagingField {
    const char* lua;
    const char* ini;
};
constexpr PagingField kStartingPage{"defaultPage", "HotbarStartPage"};
constexpr std::array kOverridePages = {
    PagingField{"shiftPage", "HotbarShiftPage"}, PagingField{"ctrlPage", "HotbarCtrlPage"},
    PagingField{"altPage", "HotbarAltPage"}, PagingField{"combatPage", "HotbarCombatPage"},
    PagingField{"petPage", "HotbarPetPage"},
};

int read_saved_page(const IniFile& ini, std::string_view section, const PagingField& field, int minimum) {
    const int page = ini.get_int(section, field.ini, minimum);
    return page >= minimum && page <= game::kHotPages ? page - 1 : minimum - 1;
}

std::string text(UiHost& host, std::uint32_t id, std::vector<std::string> args = {}) {
    return host.conn ? host.conn->strings().format(id, args) : std::string();
}

std::string screen_of(int bar) { return bar == 0 ? "HotButtonWnd" : "HotButtonWnd" + std::to_string(bar + 1); }

std::string layout_lock_key(int bar) { return "hud.lockLayout." + screen_of(bar); }
std::string position_lock_key(int bar) { return "hud.lock." + screen_of(bar); }
std::string button_lock_key(int bar) { return "hud.hotbar." + std::to_string(bar + 1) + ".buttonsLocked"; }
constexpr std::string_view all_positions_lock = "hud.hotbar.global.positionsLocked";
constexpr std::string_view all_buttons_lock = "hud.hotbar.global.buttonsLocked";

bool lock_enabled(const UiHost& host, std::string_view key) {
    return host.layout_setting && host.layout_setting(key) == "1";
}

// CHotButtonWnd::StoreIniInfo: PercentSize, ShowKeyMap and ShowSpinner ("%d") into the character's UI ini.
void store(int bar) {
    Bar& b = g_bars[static_cast<std::size_t>(bar)];
    if (!b.ini) return;
    b.ini->put(b.section, "PercentSize", std::to_string(b.settings.percent));
    b.ini->put(b.section, "ShowKeyMap", b.settings.key_map ? "1" : "0");
    b.ini->put(b.section, "ShowSpinner", b.settings.spinner ? "1" : "0");
}

UiHost::MenuRow row(std::string t, std::function<void()> act = {}) {
    UiHost::MenuRow r;
    r.text = std::move(t);
    r.act = std::move(act);
    return r;
}

UiHost::MenuRow separator() {
    UiHost::MenuRow r;
    r.separator = true;
    return r;
}

// CContextMenu::EnableMenuItem(row, false): disabled, in the disabled colour.
UiHost::MenuRow disabled(UiHost::MenuRow r) {
    r.enabled = false;
    r.rgb = UiHost::kMenuDisabledRgb;
    return r;
}

// A ConfirmationDialog(handler, id, question, 0xc: Yes / No, -1: no time limit) whose Yes runs `yes`.
void ask(UiHost& host, std::uint32_t question, std::function<void()> yes) {
    UiHost::Confirm c;
    c.text = text(host, question);
    c.done = [yes = std::move(yes)](bool ok) {
        if (ok && yes) yes();
    };
    host.confirm = std::move(c);
}

// ---------------------------------------------------------------- IconSelectionWnd (CIconSelectionWnd)

class IconSelectionWindow;
IconSelectionWindow* g_icon_selection = nullptr;

// The window's choices (EQUI_IconSelectionWnd.xml).
const std::vector<std::string> kTypeChoices = {"Item", "Spell", "Menu"};
const std::vector<std::string> kPerPageChoices = {"50", "100", "500", "1000", "All"};

class IconSelectionWindow : public StockWindow {
public:
    IconSelectionWindow() : StockWindow("IconSelectionWnd", false) { g_icon_selection = this; }
    ~IconSelectionWindow() override {
        if (g_icon_selection == this) g_icon_selection = nullptr;
    }

    // 0x68f330 on bar / button's {icon type, icon} at x, y (the button's centre).
    void open(UiHost& host, int bar, int button, float x, float y) {
        if (!host.hot_buttons) return;
        ranges(host);
        const game::HotButton& b = host.hot_buttons->current(bar, button);
        owner_ = {bar, button};
        if (!sel_.open(b.icon_type, b.icon_slot)) return;
        combo_type_ = sel_.type(); // CComboWnd::SetChoice(type)
        // placed at x, y kept on the screen (CXWndManager +0x10c / +0x110), centred without a point
        ImVec2 ds = ui_display_size();
        auto r = host.textures ? host.textures->screen_rect(screen_) : std::nullopt;
        int w = r ? r->w : 450, h = r ? r->h : 300;
        int px = static_cast<int>(x), py = static_cast<int>(y);
        if (px < 0 || py < 0) {
            px = (static_cast<int>(ds.x) - w) / 2;
            py = (static_cast<int>(ds.y) - h) / 2;
        } else {
            if (static_cast<int>(ds.x) < w + px) px = static_cast<int>(ds.x) - w;
            if (static_cast<int>(ds.y) < h + py) py = static_cast<int>(ds.y) - h;
        }
        move_ = std::array<int, 2>{px, py};
        open_ = true;
    }
    // Shown some other way (hs.ShowWindow, /windows): the original's caches are made at start-up (InitIconCaches),
    // so it lists the current type's icons (Spell at first) without an owner.
    void set_shown(UiHost& host, bool show) override {
        if (show) ranges(host);
        open_ = show;
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (id == "ISW_PageIndex_Label") {
            out.text = std::to_string(sel_.page_number());
        } else if (id == "ISW_PageRange_Label") {
            out.text = sel_.range_text();
        } else if (id == "ISW_Slot_EditBox") {
            out.text = std::to_string(sel_.selected());
        } else if (id == "ISW_SelectedItem_Button") {
            // its +0x240 decal: the selected icon (GetIcon)
            if (auto c = icon(host, sel_.selected())) {
                out.decal.kind = ChildArt::Image;
                out.decal.cell = *c;
            } else {
                out.decal.kind = ChildArt::None;
            }
        } else if (id == "ISW_IconTemplate_Button") {
            out.shown = false; // only copied into ISW_Icons
        }
    }

    const ComboData* combo(UiHost&, std::string_view id) override {
        if (id == "ISW_Type_Combobox") {
            type_combo_.choices = kTypeChoices;
            type_combo_.selected = combo_type_ >= 0 && combo_type_ < 3 ? combo_type_ : -1;
            return &type_combo_;
        }
        if (id == "ISW_PerPage_Combobox") {
            per_page_combo_.choices = kPerPageChoices;
            per_page_combo_.selected = sel_.per_page_choice();
            return &per_page_combo_;
        }
        return nullptr;
    }

    bool combo_select(UiHost& host, std::string_view id, int index) override {
        ranges(host);
        if (id == "ISW_Type_Combobox") {
            combo_type_ = index;
            sel_.choose_type(index);
        } else if (id == "ISW_PerPage_Combobox") {
            sel_.choose_per_page(index);
        } else {
            return false;
        }
        return true;
    }

    // ISW_Slot_EditBox's notifications 6 and 0x21: SetSelectedIcon(the number typed).
    bool set_text(UiHost& host, std::string_view id, const std::string& t) override {
        if (id != "ISW_Slot_EditBox") return false;
        ranges(host);
        sel_.set_selected(std::atoi(t.c_str()));
        return true;
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (button != "left") return false;
        ranges(host);
        if (id == "ISW_PageLeft_Button") {
            sel_.page_left();
        } else if (id == "ISW_PageRight_Button") {
            sel_.page_right();
        } else if (id == "ISW_Accept_Button") {
            // sub_0068e710: hidden, and the owner's WndNotification(this, 0x28, {type, selected}): 0x550040 sets the
            // button's icon (on the page it shows now) and saves.
            open_ = false;
            if (owner_ && !hot_bar_buttons_locked(host, owner_->first) && host.hot_buttons && host.set_hot_button) {
                game::HotButton b = host.hot_buttons->current(owner_->first, owner_->second);
                if (!b.empty()) {
                    b.icon_type = sel_.type();
                    b.icon_slot = sel_.selected();
                    host.set_hot_button(owner_->first, owner_->second, b);
                }
            }
            owner_.reset();
        } else if (id.starts_with("ISW_Icon:")) {
            // a click on one of ISW_Icons' buttons (CXWnd::IsDescendantOf): SetSelectedIcon(its icon, +0x34)
            int n = 0;
            auto rest = id.substr(9);
            std::from_chars(rest.data(), rest.data() + rest.size(), n);
            sel_.set_selected(n);
        } else {
            return false;
        }
        return true;
    }

    std::optional<std::array<int, 2>> take_move(UiHost&) override {
        auto m = move_;
        move_.reset();
        return m;
    }

    // The icon n of the current type (IconCache::GetIcon).
    std::optional<ui::UiTextures::Cell> icon(UiHost& host, std::int32_t n) const {
        return hot_button_custom_icon(host, sel_.type(), n);
    }
    const game::IconSelection& selection() const { return sel_; }

private:
    // InitIconCaches: the four caches' ranges from the skin's grid animations.
    void ranges(UiHost& host) {
        for (int t = 0; t < game::kIconTypes; ++t) {
            std::optional<std::int32_t> cells;
            if (host.textures)
                if (auto c = host.textures->grid_cells(game::icon_type_animation(t))) cells = *c;
            sel_.ranges[t] = game::icon_cache_range(t, cells);
        }
    }

    game::IconSelection sel_;
    int combo_type_ = 1; // ISW_Type_Combobox starts on Spell
    std::optional<std::pair<int, int>> owner_; // the CHotButton (+0x224): bar, button
    std::optional<std::array<int, 2>> move_;
    ComboData type_combo_, per_page_combo_;
};

// first, last, selected = hs.IconSelectionIcons()   -- the icon selection window's page: its icons first..last
int IconSelectionIcons(lua_State* L) {
    if (!g_icon_selection) return 0;
    const game::IconSelection& s = g_icon_selection->selection();
    lua_pushinteger(L, s.first());
    lua_pushinteger(L, s.last());
    lua_pushinteger(L, s.selected());
    return 3;
}

// tex, u0, v0, u1, v1 = hs.IconSelectionIcon(n)   -- icon n of the window's type (nothing: none)
int IconSelectionIcon(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (!g_icon_selection || !host) return 0;
    auto c = g_icon_selection->icon(*host, static_cast<std::int32_t>(luaL_checkinteger(L, 1)));
    if (!c) return 0;
    lua_pushlightuserdata(L, c->id);
    lua_pushnumber(L, c->u0);
    lua_pushnumber(L, c->v0);
    lua_pushnumber(L, c->u1);
    lua_pushnumber(L, c->v1);
    return 5;
}

// value = hs.HotBarSetting(bar, name)   -- bar 1..10's "PercentSize", "ShowKeyMap" or "ShowSpinner"
int HotBarSetting(lua_State* L) {
    int bar = held_index(luaL_checkinteger(L, 1));
    std::string_view name = luaL_checkstring(L, 2);
    if (!valid_bar(bar)) return 0;
    const HotBarSettings& s = g_bars[static_cast<std::size_t>(bar)].settings;
    if (name == "PercentSize") lua_pushinteger(L, s.percent);
    else if (name == "ShowKeyMap") lua_pushboolean(L, s.key_map);
    else if (name == "ShowSpinner") lua_pushboolean(L, s.spinner);
    else return 0;
    return 1;
}

// hs.UI.hotbars.SetSetting(bar, name, value): use the same owner as the bar's right-click menu and Gamepad.
int HotBarSetSetting(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    const int bar = held_index(luaL_checkinteger(L, 1));
    const std::string_view name = luaL_checkstring(L, 2);
    if (!host || !valid_bar(bar)) return 0;
    auto& b = g_bars[static_cast<std::size_t>(bar)];
    bool changed = false;
    if (b.ini && (name == "ShowKeyMap" || !hot_bar_layout_locked(*host, bar))) {
        if (name == "PercentSize") {
            const auto size = luaL_checkinteger(L, 3);
            if (size >= game::kHotButtonPercentMin && size <= game::kHotButtonPercentMax) {
                b.settings.percent = static_cast<int>(size);
                changed = true;
            }
        } else if (name == "ShowKeyMap" || name == "ShowSpinner") {
            luaL_checktype(L, 3, LUA_TBOOLEAN);
            (name == "ShowKeyMap" ? b.settings.key_map : b.settings.spinner) = lua_toboolean(L, 3) != 0;
            changed = true;
        }
    }
    if (changed) store(bar);
    lua_pushboolean(L, changed);
    return 1;
}

// rules = hs.UI.hotbars.Paging(bar [, into])   -- Hailstone's paging rules, 1-based pages: defaultPage, shiftPage,
// ctrlPage, altPage, combatPage, petPage (0: off), and basePage (picked by hand) and effectivePage (shown now).
int HotBarPaging(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    const int bar = held_index(luaL_checkinteger(L, 1));
    if (!host || !host->hot_buttons || !valid_bar(bar)) return 0;
    const auto& store = *host->hot_buttons;
    const auto& rules = store.paging_rules(bar);
    record::push(L, 2, 8);
    auto put = [L](const char* key, int page) {
        lua_pushinteger(L, page + 1);
        lua_setfield(L, -2, key);
    };
    put(kStartingPage.lua, rules.start);
    for (std::size_t i = 0; i < kOverridePages.size(); ++i) put(kOverridePages[i].lua, rules.overrides[i]);
    put("basePage", store.base_page(bar));
    put("effectivePage", store.page(bar));
    return 1;
}

// hs.UI.hotbars.SetPaging(bar, rules)   -- sets the paging rules (Paging's fields), saved to the character's UI.ini.
int HotBarSetPaging(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    const int bar = held_index(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    if (!host || !host->hot_buttons || !valid_bar(bar)) {
        lua_pushliteral(L, "Hotbar is unavailable.");
        return 1;
    }
    auto& b = g_bars[static_cast<std::size_t>(bar)];
    if (!b.ini || !b.ini->loaded()) {
        lua_pushliteral(L, "No character layout is loaded.");
        return 1;
    }
    auto read = [L](const PagingField& field, int minimum) {
        lua_pushstring(L, field.lua);
        lua_rawget(L, 2);
        int integer = 0;
        const auto page = lua_tointegerx(L, -1, &integer);
        lua_pop(L, 1);
        return integer && page >= minimum && page <= game::kHotPages ? static_cast<int>(page) - 1 : -2;
    };
    game::HotBarPagingRules rules;
    rules.start = read(kStartingPage, 1);
    for (std::size_t i = 0; i < kOverridePages.size(); ++i) rules.overrides[i] = read(kOverridePages[i], 0);
    if (rules.start < 0 || std::ranges::find(rules.overrides, -2) != rules.overrides.end()) {
        lua_pushliteral(L, "Choose a starting page from 1 to 10 and an override from 0 to 10.");
        return 1;
    }
    const auto restore_base = lua_isinteger(L, 3) ? lua_tointeger(L, 3) : 0;
    if (rules == host->hot_buttons->paging_rules(bar)) {
        if (restore_base >= 1 && restore_base <= game::kHotPages)
            host->hot_buttons->set_page(bar, static_cast<int>(restore_base) - 1);
        return 0;
    }
    // Keep the runtime and its saved rules together on write failure. Layout profiles capture these same fields.
    IniFile saved = b.ini->file();
    auto put = [&](const PagingField& field, int page, int minimum) {
        if (page == minimum) saved.erase(b.section, field.ini);
        else saved.set_int(b.section, field.ini, page + 1);
    };
    put(kStartingPage, rules.start, 0);
    for (std::size_t i = 0; i < kOverridePages.size(); ++i) put(kOverridePages[i], rules.overrides[i], -1);
    if (!b.ini->replace_file(std::move(saved))) {
        lua_pushliteral(L, "Could not save the hotbar paging rules.");
        return 1;
    }
    host->hot_buttons->set_paging_rules(bar, rules);
    ui::bump_settings_revision();
    if (restore_base >= 1 && restore_base <= game::kHotPages)
        host->hot_buttons->set_page(bar, static_cast<int>(restore_base) - 1);
    return 0;
}

// n = hs.UI.hotbars.SettingsRevision()   -- Hailstone: a count that moves whenever anything the bars' settings are
// read from changes (the pack's settings, the character's UI ini, the paging rules; ui/settings_revision.h). A pack
// that keeps the settings it read reads them again only when it moved.
int HotBarSettingsRevision(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(ui::settings_revision() & 0x7fffffffffffffffu));
    return 1;
}

// hs.UI.hotbars.CheckRange(on)   -- Hailstone: whether Info and PageInfo give a spell gem's outOfRange for the rest of
// this frame (off at each frame's start: UiHost::hot_range_check).
int HotBarCheckRange(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (host) host->hot_range_check = lua_toboolean(L, 1) != 0;
    return 0;
}

// context = hs.UI.hotbars.Context([into])   -- shift, ctrl, alt, combat (server flag), pet, target, autoAttack and autoFire.
int HotBarContext(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    record::push(L, 1, 8);
    auto put = [L](const char* key, bool value) {
        lua_pushboolean(L, value);
        lua_setfield(L, -2, key);
    };
    const auto context = host && host->hot_buttons ? host->hot_buttons->paging_context() : game::HotBarPagingContext{};
    put("shift", context[0]);
    put("ctrl", context[1]);
    put("alt", context[2]);
    const auto* conn = host && host->in_game ? host->conn : nullptr;
    put("combat", conn && conn->in_combat());
    put("autoAttack", conn && conn->auto_attack());
    put("autoFire", conn && conn->auto_fire());
    put("pet", conn && conn->pets().focused && conn->world().spawns.contains(conn->pets().focused));
    put("target", conn && conn->target() && conn->world().spawns.contains(conn->target()));
    return 1;
}

// hs.HotBarActionSpec(bar, page, slot) returns the exact contents for a pending swap, or no results.
// The coordinates start at one, as in PageInfo.
int HotBarActionSpec(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    const int bar = held_index(luaL_checkinteger(L, 1));
    const int page = held_index(luaL_checkinteger(L, 2));
    const int slot = held_index(luaL_checkinteger(L, 3));
    if (!host || !host->in_game || !host->actions) return 0;
    plugin::LuaScratch<std::optional<std::string>> spec(L);
    *spec = host->actions->hot_button_spec(bar, page, slot);
    if (!*spec) {
        spec.release();
        return 0;
    }
    lua_pushlstring(L, (*spec)->data(), (*spec)->size());
    spec.release();
    return 1;
}

bool read_action_position(lua_State* L, const char* key, ActionsUi::ActionSlot& slot) {
    lua_pushstring(L, key);
    lua_rawget(L, -2);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    auto read = [L](int index) {
        lua_rawgeti(L, -1, index);
        int integer = 0;
        const auto value = lua_tointegerx(L, -1, &integer);
        lua_pop(L, 1);
        return integer ? held_index(value) : -1;
    };
    slot = {read(1), read(2), read(3)};
    lua_pop(L, 1);
    return valid_bar(slot.bar) && slot.page >= 0 && slot.page < game::kHotPages &&
           slot.slot >= 0 && slot.slot < game::kHotButtons;
}

bool read_action_spec(lua_State* L, const char* key, std::string& spec) {
    lua_pushstring(L, key);
    lua_rawget(L, -2);
    std::size_t length = 0;
    const char* text = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &length) : nullptr;
    const bool valid = text && length <= 4096;
    if (valid) spec.assign(text, length);
    lua_pop(L, 1);
    return valid;
}

// ok [, error] = hs.UI.hotbars.SwapActions(moves [, validateOnly]). Each move has from/to coordinates
// and fromSpec/toSpec for its actual original slots, even when the batch visits a slot more than once.
int HotBarSwapActions(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    luaL_checktype(L, 1, LUA_TTABLE);
    const bool validate_only = lua_toboolean(L, 2);
    auto bad = [L](const char* text) {
        lua_pushboolean(L, false);
        lua_pushstring(L, text);
        return 2;
    };
    if (!host || !host->in_game || !host->actions || !host->trusted_ui || !ui::lua::LuaUi::caller_tag().empty())
        return bad("Hotbutton moves are unavailable.");
    const std::size_t count = lua_rawlen(L, 1);
    if (count > game::kHotBars * game::kHotPages * game::kHotButtons) return bad("Too many pending hotbutton moves.");
    plugin::LuaScratch<std::vector<ActionsUi::ActionSwap>> plan(L);
    plan->resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        lua_rawgeti(L, 1, static_cast<lua_Integer>(i + 1));
        auto& move = (*plan)[i];
        const bool valid = lua_istable(L, -1) && read_action_position(L, "from", move.from) &&
                           read_action_position(L, "to", move.to) && read_action_spec(L, "fromSpec", move.from_spec) &&
                           read_action_spec(L, "toSpec", move.to_spec);
        lua_pop(L, 1);
        if (!valid) {
            plan.release();
            return bad("A pending hotbutton move had invalid slot coordinates.");
        }
        // The manager checks soft button locks and the override when the draft drag happens. Apply may come later,
        // after the key was released. A legacy hard lock still vetoes changes to either affected bar.
        if (hot_bar_layout_locked(*host, move.from.bar) || hot_bar_layout_locked(*host, move.to.bar)) {
            plan.release();
            return bad("Unlock the affected bars before applying hotbutton moves.");
        }
    }
    plugin::LuaScratch<std::string> error(L);
    const bool ok = host->actions->swap_hot_button_actions(*plan, validate_only, *error);
    lua_pushboolean(L, ok);
    if (!ok) lua_pushlstring(L, error->data(), error->size());
    error.release();
    plan.release();
    return ok ? 1 : 2;
}

// ok = hs.HotBarMenu(bar [, x, y])   -- bar 1..10's window menu at x, y (default: the mouse; a pad's bar)
int HotBarMenu(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    int bar = held_index(luaL_checkinteger(L, 1));
    if (!host || !valid_bar(bar)) return 0;
    ImVec2 mp = ui_mouse_pos();
    if (!ui_mouse_pos_valid(&mp)) mp = ImVec2(ui_display_size().x / 2, ui_display_size().y / 2);
    // (held to a screen's range: a double past float's would make the cast undefined)
    float x = lua_isnumber(L, 2) ? static_cast<float>(std::clamp(lua_tonumber(L, 2), -1e6, 1e6)) : mp.x;
    float y = lua_isnumber(L, 3) ? static_cast<float>(std::clamp(lua_tonumber(L, 3), -1e6, 1e6)) : mp.y;
    open_hot_bar_menu(*host, bar, x, y);
    lua_pushboolean(L, !host->menus.empty());
    return 1;
}

} // namespace

const HotBarSettings& hot_bar_settings(int bar) {
    static const HotBarSettings kNone;
    return valid_bar(bar) ? g_bars[static_cast<std::size_t>(bar)].settings : kNone;
}

void load_hot_bar_settings(int bar, ui::UiIni& ini, std::string_view section, game::HotButtonStore* buttons) {
    if (!valid_bar(bar)) return;
    Bar& b = g_bars[static_cast<std::size_t>(bar)];
    b.ini = &ini;
    b.section = std::string(section);
    // ReadUIINIString_IfEnabled(section, key, the current value) and atoi
    auto read = [&](const char* key, int current) {
        auto v = ini.get(section, key);
        return v ? std::atoi(v->c_str()) : current;
    };
    b.settings = HotBarSettings{};
    b.settings.percent = read("PercentSize", b.settings.percent);
    b.settings.key_map = read("ShowKeyMap", b.settings.key_map ? 1 : 0) != 0;
    b.settings.spinner = read("ShowSpinner", b.settings.spinner ? 1 : 0) != 0;
    if (buttons) {
        game::HotBarPagingRules rules;
        rules.start = read_saved_page(ini.file(), section, kStartingPage, 1);
        for (std::size_t i = 0; i < kOverridePages.size(); ++i)
            rules.overrides[i] = read_saved_page(ini.file(), section, kOverridePages[i], 0);
        buttons->set_paging_rules(bar, rules);
    }
    ui::bump_settings_revision();
}

void register_hot_bar_window(int bar, StockWindow* window) {
    if (valid_bar(bar)) g_bars[static_cast<std::size_t>(bar)].window = window;
}

void unregister_hot_bar_window(int bar, StockWindow* window) {
    if (!valid_bar(bar) || g_bars[static_cast<std::size_t>(bar)].window != window) return;
    g_bars[static_cast<std::size_t>(bar)].window = nullptr;
    g_bars[static_cast<std::size_t>(bar)].ini = nullptr; // the UI ini goes with the windows
}

bool hot_bar_layout_locked(const UiHost& host, int bar) {
    return lock_enabled(host, layout_lock_key(bar));
}

bool hot_bar_buttons_locked(const UiHost& host, int bar, bool allow_modifier) {
    if (hot_bar_layout_locked(host, bar)) return true;
    if (!lock_enabled(host, all_buttons_lock) && !lock_enabled(host, button_lock_key(bar))) return false;
    if (!allow_modifier) return true;
    const std::string modifier = host.layout_setting("hud.hotbar.global.buttonLockOverride");
    const UiKeys keys = ui_keys();
    return !((modifier == "Shift" && keys.shift) || (modifier == "Ctrl" && keys.ctrl) ||
             (modifier == "Alt" && keys.alt));
}

void open_hot_bar_size(UiHost& host, int bar, float x, float y) {
    if (!valid_bar(bar) || hot_bar_layout_locked(host, bar) || host.quantity) return;
    game::QuantityOpen q;
    q.min = game::kHotButtonPercentMin;
    q.max = game::kHotButtonPercentMax;
    q.start = g_bars[static_cast<std::size_t>(bar)].settings.percent;
    q.x = static_cast<std::int32_t>(x);
    q.y = static_cast<std::int32_t>(y);
    q.use_keys = false;
    q.has_title = true; // "Percent"
    open_quantity(host, q, [&host, bar](std::int32_t v) {
        if (hot_bar_layout_locked(host, bar)) return;
        // WndNotification 0x24: PercentSize = the quantity, StoreIniInfo (the buttons take it in their
        // CHotButtonWnd_UpdateButtonStates: CHotButton::SetButtonSize(PercentSize, 1))
        g_bars[static_cast<std::size_t>(bar)].settings.percent = v;
        store(bar);
    });
}

void open_hot_bar_menu(UiHost& host, int bar, float x, float y, bool layout_lock) {
    if (!host.conn || !valid_bar(bar)) return;
    const std::string screen = screen_of(bar);
    const bool locked = hot_bar_layout_locked(host, bar);
    const bool buttons_locked = hot_bar_buttons_locked(host, bar);
    std::vector<UiHost::MenuRow> rows;
    // 6643 Window: CContextMenuManager's default menu (this client's window menu)
    rows.push_back(row(text(host, game::kStrHbWindow), [&host, screen] { host.window_menu = screen; }));
    rows.push_back(separator());
    // sub_0068abd0: the sets in use into the Load and Delete submenus (table order); both disabled with none
    const int sets = host.actions ? host.actions->hot_button_sets().in_use_count() : 0;
    auto set_rows = [&host, bar](bool load) {
        std::vector<UiHost::MenuRow> out;
        if (!host.actions) return out;
        for (int n = 0; n < game::kHotButtonSets; ++n) {
            const game::HotButtonSet& s = host.actions->hot_button_sets().at(n);
            if (!s.in_use) continue;
            out.push_back(row(s.name, [&host, bar, n, load] {
                // ConfirmationDialog 0x80 (8030) / 0x81 (8031); Yes: HotButtons_LoadFromIniFile
                ask(host, load ? game::kStrHbAskLoad : game::kStrHbAskDelete, [&host, bar, n, load] {
                    if (!host.actions || !host.conn) return;
                    if (load) {
                        if (!hot_bar_buttons_locked(host, bar)) host.actions->load_hot_button_set(*host.conn, bar, n);
                    } else {
                        host.actions->delete_hot_button_set(*host.conn, n);
                    }
                });
            }));
        }
        return out;
    };
    UiHost::MenuRow load = row(text(host, game::kStrHbLoadSet));
    load.submenu = [set_rows] { return set_rows(true); };
    rows.push_back(sets > 0 && !buttons_locked ? std::move(load) : disabled(std::move(load)));
    rows.push_back(row(text(host, game::kStrHbSaveSet), [&host, bar] {
        // CTextEntryWnd::Activate(this, 0, 8008, 1, 0x18, ""): its OK (0x26, 1) saves the set
        UiHost::TextEntry e;
        e.prompt = text(host, game::kStrHbEnterSetName);
        e.min_chars = 1;
        e.max_chars = static_cast<int>(game::kHotButtonSetNameMax);
        e.done = [&host, bar](const std::string& name) {
            if (host.actions && host.conn) host.actions->save_hot_button_set(*host.conn, bar, name);
        };
        host.text_entry = std::move(e);
    }));
    UiHost::MenuRow del = row(text(host, game::kStrHbDeleteSet));
    del.submenu = [set_rows] { return set_rows(false); };
    rows.push_back(sets > 0 ? std::move(del) : disabled(std::move(del)));
    UiHost::MenuRow clear = row(text(host, game::kStrHbClearAll), [&host, bar] {
        ask(host, game::kStrHbAskClear, [&host, bar] {
            if (host.actions && host.conn && !hot_bar_buttons_locked(host, bar))
                host.actions->clear_hot_bar(*host.conn, bar);
        });
    });
    rows.push_back(buttons_locked ? disabled(std::move(clear)) : std::move(clear));
    rows.push_back(separator());
    // 0x1964 Button Size: CQuantityWnd at the mouse
    UiHost::MenuRow size = row(text(host, game::kStrHbButtonSize), [&host, bar] {
        ImVec2 mp = ui_mouse_pos();
        if (!ui_mouse_pos_valid(&mp)) mp = ImVec2(-1, -1);
        open_hot_bar_size(host, bar, mp.x, mp.y);
    });
    rows.push_back(locked ? disabled(std::move(size)) : std::move(size));
    const HotBarSettings& s = g_bars[static_cast<std::size_t>(bar)].settings;
    // 0x19c8 Show Key Map / 0x1a2c Show Spinner: checked by the setting, toggle it and StoreIniInfo
    UiHost::MenuRow keys = row(text(host, game::kStrHbShowKeyMap), [bar] {
        auto& b = g_bars[static_cast<std::size_t>(bar)].settings;
        b.key_map = !b.key_map;
        store(bar);
    });
    keys.check = s.key_map;
    rows.push_back(std::move(keys));
    UiHost::MenuRow spinner = row(text(host, game::kStrHbShowSpinner), [&host, bar] {
        if (hot_bar_layout_locked(host, bar)) return;
        auto& b = g_bars[static_cast<std::size_t>(bar)].settings;
        b.spinner = !b.spinner;
        store(bar);
    });
    spinner.check = s.spinner;
    rows.push_back(locked ? disabled(std::move(spinner)) : std::move(spinner));
    // Lock layout (hud.lockLayout.<screen>): Hailstone's row, not the original's, and past what the original's lock
    // does. RoF2's window lock (CXWnd Locked, the ini's Locked) only stops a move or resize (CXWndManager::
    // HandleLButtonDown, CXWnd::vf13 @0x862e10); a hotbutton's pickup (0x553340), drop (0x552e00), clear (0x550c50) and
    // menu (0x5536b0) never read it. This lock also keeps the buttons in their slots; off, the bar is as the original's.
    if (layout_lock && host.set_layout_setting) {
        rows.push_back(separator());
        auto add_lock = [&](std::string label, std::string key) {
            UiHost::MenuRow lock = row(std::move(label), [&host, key] {
                if (host.set_layout_setting)
                    host.set_layout_setting(key, lock_enabled(host, key) ? "0" : "1");
            });
            lock.check = lock_enabled(host, key);
            rows.push_back(std::move(lock));
        };
        add_lock("Lock bar position", position_lock_key(bar));
        add_lock("Lock bar buttons", button_lock_key(bar));
        add_lock("Lock all positions", std::string(all_positions_lock));
        add_lock("Lock all buttons", std::string(all_buttons_lock));
        add_lock("Lock layout", layout_lock_key(bar));
    }
    // 0x1a90 Open New Bar (0x68b6f0): enabled while a bar is hidden; shows the first (its Show stored)
    int hidden = -1;
    for (int b = 0; b < game::kHotBars && hidden < 0; ++b)
        if (StockWindow* w = g_bars[static_cast<std::size_t>(b)].window; w && !w->shown(host)) hidden = b;
    UiHost::MenuRow open_new = row(text(host, game::kStrHbOpenNewBar), [&host] {
        for (int b = 0; b < game::kHotBars; ++b)
            if (StockWindow* w = g_bars[static_cast<std::size_t>(b)].window; w && !w->shown(host)) {
                w->set_shown(host, true);
                return;
            }
    });
    rows.push_back(hidden >= 0 ? std::move(open_new) : disabled(std::move(open_new)));
    host.open_menu(x, y, std::move(rows));
}

void open_icon_selection(UiHost& host, int bar, int button, float x, float y) {
    if (g_icon_selection && valid_bar(bar)) g_icon_selection->open(host, bar, button, x, y);
}

std::optional<ui::UiTextures::Cell> hot_button_custom_icon(UiHost& host, std::int32_t type, std::int32_t icon) {
    const char* anim = game::icon_type_animation(type);
    if (!anim || !host.textures) return std::nullopt;
    std::optional<std::int32_t> cells;
    if (auto c = host.textures->grid_cells(anim)) cells = *c;
    const game::IconCacheRange r = game::icon_cache_range(type, cells);
    if (icon < r.min || icon >= r.max) return std::nullopt;
    return host.textures->grid_cell(anim, icon - r.base);
}

std::string hot_button_key_text(UiHost& host, int bar, int button) {
    if (!host.actions || !valid_bar(bar) || button < 0 || button >= game::kHotButtons) return {};
    const game::KeyCombo& k = host.actions->keymap().binding(0x25 + bar * game::kHotButtons + button, 0);
    return k.bound() ? game::key_text(k) : std::string(); // KeyCombo_IsSet, else ""
}

void add_hotbar_windows(std::vector<std::unique_ptr<StockWindow>>& out) {
    out.push_back(std::make_unique<IconSelectionWindow>());
}

void register_hotbar_api(lua_State* L, UiHost& h) {
    static const luaL_Reg fns[] = {{"IconSelectionIcons", IconSelectionIcons}, {"IconSelectionIcon", IconSelectionIcon},
                                   {"HotBarSetting", HotBarSetting}, {"HotBarSetSetting", HotBarSetSetting},
                                   {"HotBarPaging", HotBarPaging}, {"HotBarSetPaging", HotBarSetPaging},
                                   {"HotBarActionSpec", HotBarActionSpec}, {"HotBarSwapActions", HotBarSwapActions},
                                   {"HotBarContext", HotBarContext}, {"HotBarMenu", HotBarMenu},
                                   {"HotBarSettingsRevision", HotBarSettingsRevision},
                                   {"HotBarCheckRange", HotBarCheckRange}, {nullptr, nullptr}};
    lua_pushlightuserdata(L, &h);
    luaL_setfuncs(L, fns, 1);
}

} // namespace hailstone::app
