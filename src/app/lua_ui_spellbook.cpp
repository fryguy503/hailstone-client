// The spell book as a whole, for UIs that show it as one list rather than the stock window's pages of 8
// (ui/modern/spellbook.lua), and the spell sets (game/spell_sets.h; GameConnection::memorize_set):
//
//   book = hs.SpellBook()        -- every scribed spell: { slot (0-based), id, name, icon, level, mana, endurance,
//                                   castTime, recastTime, recoveryTime, range, aeRange, duration, beneficial,
//                                   targetType, skill, skillName, category, categoryName, subcategory,
//                                   subcategoryName, resist, deletable, gem (0-based, when memorized) }
//   state = hs.SpellBookState()  -- { open, sitting, sittingOrMounted, gems = { id or -1 x12 }, usableGems,
//                                   memorizing = { gem, spell } or nil, settingSet, scribing,
//                                   cursorSpell (book slot or nil), holdingScroll,
//                                   swapSlot (the book slot picked up to move, or nil) }
//   texture, u0, v0, u1, v1 = hs.SpellIcon(icon)    -- a spell icon (A_SpellIcons), nil when its sheet is missing
//   ok = hs.SpellBookClick(slot)  -- the book's click on that book slot: sitting or mounted, a
//                                   scroll on the cursor is scribed there, else the spell goes on the cursor for a gem
//   hs.SpellBookSwap(slot)       -- the stock book's quick right click on that book slot (Send_OP_SwapSpell): the first
//                                   picks it up (state.swapSlot), the same slot again puts it back, another slot asks
//                                   the server to swap the two (the book follows the server's echo); while a swap or
//                                   delete is unanswered nothing is sent and the picked slot stays
//   ok = hs.SpellBookDelete(slot, spellId) -- asks the server to delete that spell from the book slot; false when
//                                   nothing was sent (disconnected, not that spell there, not deletable, busy (a swap
//                                   or delete unanswered too), or a shown box)
//   hs.SpellBookMemorize(slot, gem)  -- memorizes the slot's spell into gem (0-based), as the cursor and a gem click do
//                                   (an empty gem only: StartSpellMemorization with bReplace 0)
//   hs.ShowSpell(id [, temporary])   -- the spell's display window (CSpellDisplayManager::ShowSpell)
//   title, stml = hs.SpellDetails(id) -- the spell display window's text (game/spell_display.h: duration, level,
//                                   skill, mana, cast time, timers, the effect description), STML lines.
//                                   Includes the extended data when the character's option is enabled.
//   rev [, stml] = hs.SpellSlotLines(id [, known]) -- (QoL: Buff Slot Details, for a buff or song's tooltip) the
//                                   spell's effect slot lines alone, coloured, joined by <BR> ("" for none), and a
//                                   number that changes when they do: pass the last one back as `known` and the text
//                                   comes only when it changed. nil while the option is off (or the server's [qol]
//                                   turns it off) or for an unknown spell.
//   sets = hs.SpellSets()        -- 10 of { name, inUse, spells = { id or -1 x12 } }
//   hs.SaveSpellSet(name)        -- the gems as a set (SaveLoadout)
//   n = hs.SaveSpellSet(name, spells) -- (Hailstone's set editor) `spells` (gem 1..12: id, or -1 / nil for none) as
//                                   set `name`, nothing memorized and nothing said; its number after the sort, nil
//                                   when all 10 are in use by other names
//   n = hs.EditSpellSet(n, name, spells) -- (the set editor) set n renamed and given `spells` (a set already called
//                                   `name` is replaced); its number after the sort, nil when n is not in use
//   ok = hs.MemorizeSpellSet(n)  -- 1-based; MemorizeSet
//   hs.DeleteSpellSet(n)         -- 1-based
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

#include <imgui.h>
#include <lua.hpp>

#include "app/actions_ui.h"
#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "app/spell_ui.h"
#include "ui/lua/lua_host.h"
#include "ui/lua/paint_tracking.h"
#include "game/augments.h"
#include "game/spell_display.h"
#include "net/game_connection.h"
#include "plugin/lua_keep.h"
#include "ui/ui_textures.h"

namespace hailstone::app {

namespace {

UiHost& host(lua_State* L) { return *static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1))); }

void set_int(lua_State* L, const char* k, lua_Integer v) {
    lua_pushinteger(L, v);
    lua_setfield(L, -2, k);
}
void set_num(lua_State* L, const char* k, lua_Number v) {
    lua_pushnumber(L, v);
    lua_setfield(L, -2, k);
}
void set_str(lua_State* L, const char* k, const std::string& v) {
    lua_pushlstring(L, v.data(), v.size());
    lua_setfield(L, -2, k);
}
void set_bool(lua_State* L, const char* k, bool v) {
    lua_pushboolean(L, v);
    lua_setfield(L, -2, k);
}

std::int32_t as_id(std::uint32_t spell) { return spell == game::kNoSpell ? -1 : static_cast<std::int32_t>(spell); }

// A shown box owns its own bindings. Never operate on the display character behind it.
ActionsUi* click_actions(UiHost& h) {
    return h.in_game && h.conn && !h.box_call ? h.actions : nullptr;
}

int click_gem(const net::GameConnection& c, std::uint32_t id) {
    for (int g = 0; g < c.usable_gems(); ++g)
        if (c.spell_state().gems[static_cast<std::size_t>(g)].spell == id) return g + 1;
    return 0;
}

void click_record(lua_State* L, const game::SpellData* spell, const ClickBinding& binding, int gem) {
    set_int(L, "id", binding.spell);
    set_int(L, "button", binding.button);
    set_int(L, "mods", binding.mods);
    set_int(L, "gem", gem);
    set_int(L, "icon", spell ? spell->spell_icon : -1);
    set_int(L, "cast", spell ? spell->cast_time : 0);
    set_int(L, "mana", spell ? spell->mana : 0);
    set_num(L, "range", spell ? spell->range : 0);
    if (spell) set_str(L, "name", spell->name);
    else {
        lua_pushfstring(L, "Unknown spell %I", static_cast<lua_Integer>(binding.spell));
        lua_setfield(L, -2, "name");
    }
}

// hs.ClickCasting([into]) returns character settings, bindings, keyboard conflicts and eligible gems, or nil outside play.
int ClickCastingView(lua_State* L) {
    auto& h = host(L);
    auto* actions = click_actions(h);
    if (!actions) return 0;
    const auto& model = actions->click_casting;
    auto& c = *h.conn;
    // A caller's __newindex may edit the vector while we fill its rows. At most one
    // binding per button and modifier mask can exist.
    std::array<ClickBinding, ImGuiMouseButton_COUNT * 8> bindings;
    const auto count = std::min(bindings.size(), model.bindings.size());
    std::copy_n(model.bindings.begin(), count, bindings.begin());
    if (lua_istable(L, 1)) lua_pushvalue(L, 1);
    else lua_createtable(L, 0, 7);
    set_int(L, "owner", model.owner);
    set_bool(L, "enabled", model.enabled);
    set_bool(L, "group", model.group);
    set_bool(L, "raid", model.raid);
    // The map can change without visiting this window (copy layout, hotbar editor,
    // diagnostics). Refill the same table and clear previous conflicts as well.
    const auto shortcuts = ClickCasting::shortcuts(actions->keymap());
    if (lua_getfield(L, -1, "conflicts") != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
    }
    for (int mask = 0; mask < 8; ++mask) {
        for (int button = 2; button < 5; ++button) {
            const int index = mask * 5 + button;
            const int cmd = shortcuts[static_cast<std::size_t>(index)];
            if (cmd < 0) lua_pushnil(L);
            else {
                const auto id = game::command_label_eqstr(cmd);
                auto label = id ? c.strings().format(id, {}) : std::string{};
                if (label.empty()) label = game::command_label_fallback(cmd);
                plugin::push_made(L, std::move(label));
            }
            lua_rawseti(L, -2, index);
        }
    }
    lua_setfield(L, -2, "conflicts");
    // Refill caller-owned arrays and their rows. A spell set change can shorten either one.
    for (const bool gems : {false, true}) {
        const char* field = gems ? "gems" : "bindings";
        if (lua_getfield(L, -1, field) != LUA_TTABLE) {
            lua_pop(L, 1);
            lua_newtable(L);
        }
        const auto old = static_cast<int>(lua_rawlen(L, -1));
        int n = 0;
        const auto add = [&](const ClickBinding& b, const game::SpellData* spell, int gem) {
            if (lua_rawgeti(L, -1, ++n) != LUA_TTABLE) {
                lua_pop(L, 1);
                lua_createtable(L, 0, 9);
            }
            click_record(L, spell, b, gem);
            lua_rawseti(L, -2, n);
        };
        if (gems) {
            for (int i = 0; i < c.usable_gems(); ++i) {
                const auto id = c.spell_state().gems[static_cast<std::size_t>(i)].spell;
                const auto* s = c.spell_table().get(id);
                if (s && net::GameConnection::click_cast_spell(*s)) add({-1, 0, id}, s, i + 1);
            }
        } else {
            for (std::size_t i = 0; i < count; ++i) {
                const auto& b = bindings[i];
                add(b, c.spell_table().get(b.spell), click_gem(c, b.spell));
            }
        }
        for (int i = n + 1; i <= old; ++i) {
            lua_pushnil(L);
            lua_rawseti(L, -2, i);
        }
        lua_setfield(L, -2, field);
    }
    return 1;
}

// hs.SetClickCasting(enabled, group, raid) changes only the three switches and returns success.
int SetClickCasting(lua_State* L) {
    auto* actions = click_actions(host(L));
    if (actions) {
        auto& model = actions->click_casting;
        model.enabled = lua_toboolean(L, 1) != 0;
        model.group = lua_toboolean(L, 2) != 0;
        model.raid = lua_toboolean(L, 3) != 0;
        plugin::cxx_guard(L, [&] { actions->save_click_casting(); });
    }
    lua_pushboolean(L, actions != nullptr);
    return 1;
}

// hs.BindClickCast(oldButton, oldMods, button, mods, spell) adds (oldButton -1), edits or removes (spell 0).
int BindClickCast(lua_State* L) {
    const int old_button = held_int(luaL_checkinteger(L, 1));
    const int old_mods = held_int(luaL_checkinteger(L, 2));
    const int button = held_int(luaL_checkinteger(L, 3));
    const int mods = held_int(luaL_checkinteger(L, 4));
    const auto id = luaL_checkinteger(L, 5);
    auto& h = host(L);
    auto* actions = click_actions(h);
    const auto refuse = [&](const char* text) {
        lua_pushboolean(L, false);
        lua_pushstring(L, text);
        return 2;
    };
    if (!actions) return refuse("Enter the world to change bindings.");
    auto& model = actions->click_casting;
    const auto* old = model.find(old_button, old_mods);
    if (!old && (old_button != -1 || id == 0)) return refuse("Binding no longer exists.");
    if (id == 0) {
        model.bindings.erase(model.bindings.begin() + (old - model.bindings.data()));
    } else {
        if (!ClickCasting::valid(button, mods)) return refuse("Reserved mouse shortcut.");
        if (const auto* in_use = model.find(button, mods); in_use && in_use != old)
            return refuse("That shortcut already has a binding.");
        const auto command = ClickCasting::shortcuts(actions->keymap())[static_cast<std::size_t>(mods * 5 + button)];
        if (command >= 0) {
            lua_pushboolean(L, false);
            lua_pushfstring(L, "Already assigned to %s in Controls.", game::command_label_fallback(command));
            return 2;
        }
        if (id < 1 || id > INT32_MAX) return refuse("Invalid spell.");
        const ClickBinding b{button, mods, static_cast<std::uint32_t>(id)};
        const auto* spell = h.conn->spell_table().get(b.spell);
        if (!spell || !net::GameConnection::click_cast_spell(*spell))
            return refuse("Choose a beneficial single-target spell.");
        if ((!old || old->spell != b.spell) && !click_gem(*h.conn, b.spell))
            return refuse("Memorize that spell first.");
        if (old) model.bindings[static_cast<std::size_t>(old - model.bindings.data())] = b;
        else plugin::cxx_guard(L, [&] { model.bindings.push_back(b); });
    }
    plugin::cxx_guard(L, [&] { actions->save_click_casting(); });
    lua_pushboolean(L, true);
    return 1;
}

int mouse_modifiers(const ImGuiIO& io) {
    return (io.KeyShift ? 1 : 0) | (io.KeyCtrl ? 2 : 0) | (io.KeyAlt ? 4 : 0);
}

// hs.CaptureClickCast() returns the clicked button and modifier mask over the editor's recording field.
int CaptureClickCast(lua_State* L) {
    auto* actions = click_actions(host(L));
    if (!actions || !ImGui::GetCurrentContext() || actions->click_casting.capturing_keys) return 0;
    auto& model = actions->click_casting;
    // The key map runs before the next paint. A pointer can enter and click in that same frame.
    model.recording = true;
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_NoNavOverride)) return 0;
    for (int i = 0; i < ImGuiMouseButton_COUNT; ++i) {
        if (!ImGui::IsMouseClicked(i)) continue;
        model.take(i);
        lua_pushinteger(L, i);
        lua_pushinteger(L, mouse_modifiers(ImGui::GetIO()));
        return 2;
    }
    return 0;
}

// A custom frame can display a copied roster long after its actor has gone. Its last
// ImGui item identifies the control, and the snapshot identifies the intended actor.
struct ClickFrame {
    std::uint32_t item;
    std::uint32_t spawn;
    std::uint64_t incarnation;
};

int click_member(lua_State* L, bool raid, const char* name, int into, ClickFrame frame) {
    auto& h = host(L);
    auto* actions = click_actions(h);
    if (!actions || !ImGui::GetCurrentContext()) return 0;
    auto& model = actions->click_casting;
    if (!model.enabled || !(raid ? model.raid : model.group) || model.bindings.empty()) return 0;
    // Called only on a hovered member. Hovering can expose a running cooldown or moving recipient.
    namespace paint = ui::lua::paint;
    paint::note(paint::kVolatile, "Click casting hover");
    const auto& io = ImGui::GetIO();
    const int mods = mouse_modifiers(io);
    const auto caller = ui::lua::LuaUi::caller_tag();
    // Always yield to an existing key assignment, even one made after saving
    // this binding. Check the release too in case the mapping changed mid-click.
    const auto shortcuts = ClickCasting::shortcuts(actions->keymap());
    const auto blocked = [&](const ClickBinding& b) {
        return model.capturing_keys || shortcuts[static_cast<std::size_t>(b.mods * 5 + b.button)] >= 0;
    };
    auto& press = model.press;
    if (press) {
        const int button = press->binding.button;
        if (io.MouseClickedTime[button] != press->clicked_at ||
            (!ImGui::IsMouseDown(button) && !ImGui::IsMouseReleased(button))) press.reset();
    }
    if (press) {
        const int button = press->binding.button;
        const bool same = press->item == frame.item && press->caller == caller &&
                          (!frame.item || (frame.spawn == press->spawn && frame.incarnation == press->incarnation)) &&
                          !blocked(press->binding) && press->raid == raid && press->name == name &&
                          press->binding.mods == mods &&
                          io.MouseDragMaxDistanceSqr[button] < io.MouseDragThreshold * io.MouseDragThreshold;
        if (!same) press->spawn = 0;
        if (ImGui::IsMouseReleased(button)) {
            const auto id = press->binding.spell;
            const auto spawn = press->spawn;
            const auto incarnation = press->incarnation;
            press.reset();
            if (same && spawn) {
                paint::note(paint::kEffect, "Click cast");
                plugin::cxx_guard(L, [&] { h.conn->click_cast_member(raid, name, id, spawn, true, incarnation); });
            }
            lua_pushboolean(L, true);
            return 1;
        }
        if (!same) {
            lua_pushboolean(L, true);
            return 1;
        }
    }
    if (!*name) return 0;
    const ClickBinding* binding = press ? &press->binding : nullptr;
    bool down = false;
    if (!binding) {
        for (const auto& b : model.bindings) {
            if (b.mods != mods || blocked(b)) continue;
            if (ImGui::IsMouseClicked(b.button)) {
                binding = &b;
                down = true;
                break;
            }
            if (!binding || b.button < binding->button) binding = &b;
        }
    }
    if (!binding) return 0;
    const auto chosen = *binding;
    plugin::LuaScratch<net::ClickCastResult> scratch(L);
    auto& result = *scratch;
    plugin::cxx_guard(L, [&] {
        result = h.conn->click_cast_member(raid, name, chosen.spell, 0, false);
        if (frame.item && result.spawn_id &&
            (result.spawn_id != frame.spawn || result.incarnation != frame.incarnation))
            result.reason = "Member changed";
    });
    if (down) {
        model.take(chosen.button);
        plugin::cxx_guard(L, [&] {
            press = ClickCasting::Press{chosen, raid, name, result.reason.empty() ? result.spawn_id : 0,
                                        result.incarnation, io.MouseClickedTime[chosen.button],
                                        std::string(caller), frame.item};
            if (!result.reason.empty()) h.conn->show_chat("Click casting: " + result.reason + ".");
        });
    }
    lua_pushboolean(L, press.has_value());
    if (lua_istable(L, into)) lua_pushvalue(L, into);
    else lua_createtable(L, 0, 12);
    click_record(L, h.conn->spell_table().get(chosen.spell), chosen, result.gem + 1);
    lua_pushstring(L, name);
    lua_setfield(L, -2, "member");
    set_str(L, "reason", result.reason);
    set_num(L, "distance", result.distance);
    set_num(L, "range", result.range);
    scratch.release();
    return 2;
}

// hs.ClickCastMember(raid, member [, into]) returns whether the gesture was taken, plus a preview if bound.
int ClickCastMember(lua_State* L) {
    // Only the UI pack owns the built-in roster hit regions. Add-on windows
    // must associate the click with an actual item and a live actor.
    if (!ui::lua::LuaUi::caller_tag().empty()) return 0;
    const bool raid = lua_toboolean(L, 1) != 0;
    const char* name = luaL_checkstring(L, 2);
    return click_member(L, raid, name, 3, {});
}

// hs.ClickCastFrame(raid, member, spawnID, incarnation [, into]) handles the last player button in a UI window.
int ClickCastFrame(lua_State* L) {
    const bool raid = lua_toboolean(L, 1) != 0;
    const char* name = luaL_checkstring(L, 2);
    const auto spawn = luaL_checkinteger(L, 3);
    const auto incarnation = luaL_checkinteger(L, 4);
    if (ui::lua::LuaUi::drawing_window().empty() || !ImGui::GetCurrentContext() || !*name ||
        spawn <= 0 || spawn > UINT32_MAX || incarnation <= 0) return 0;
    const auto item = ImGui::GetItemID();
    const bool hovered = ImGui::IsItemHovered();
    if (!item || (!hovered && !ImGui::IsItemActive())) return 0;
    return click_member(L, raid, hovered ? name : "", 5,
                        {item, static_cast<std::uint32_t>(spawn), static_cast<std::uint64_t>(incarnation)});
}

// hs.SpellBook() returns an array of scribed spell records with zero-based slot and optional zero-based gem.
int SpellBook(lua_State* L) {
    auto& h = host(L);
    // The names made for a row, in a box the state owns across their pushes (plugin/lua_keep.h).
    std::string& text = plugin::lua_keep<std::string>(L);
    const auto set_made = [&](const char* k, const auto& make) {
        plugin::cxx_guard(L, [&] { text = make(); });
        set_str(L, k, text);
    };
    lua_newtable(L);
    if (!h.conn) return 1;
    const auto& c = *h.conn;
    const auto& st = c.spell_state();
    const auto& strings = c.strings();
    const std::uint32_t cls = c.profile() ? c.profile()->class_ : 0;
    int n = 0;
    for (int slot = 0; slot < game::kSpellBookSize; ++slot) {
        std::uint32_t id = st.book[static_cast<std::size_t>(slot)];
        if (id == game::kNoSpell || id == 0) continue;
        const game::SpellData* s = c.spell_table().get(id);
        if (!s) continue;
        lua_createtable(L, 0, 25);
        set_int(L, "slot", slot);
        set_int(L, "id", id);
        set_str(L, "name", s->name);
        set_int(L, "icon", s->spell_icon);
        set_int(L, "level", c.spell_level_needed(*s, cls));
        set_int(L, "mana", s->mana);
        set_int(L, "endurance", s->endurance_cost);
        set_int(L, "castTime", s->cast_time);
        set_int(L, "recastTime", s->recast_time);
        set_int(L, "recoveryTime", s->recovery_time);
        set_num(L, "range", s->range);
        set_num(L, "aeRange", s->ae_range);
        set_int(L, "duration", s->duration_cap);
        set_bool(L, "beneficial", s->spell_type != 0);
        set_int(L, "targetType", s->target_type);
        set_int(L, "skill", s->skill);
        if (h.skill_name) set_made("skillName", [&] { return h.skill_name(s->skill); });
        set_int(L, "category", s->category);
        set_made("categoryName", [&] {
            return s->category > 0 ? strings.db_string(static_cast<std::uint32_t>(s->category), 5) : std::string();
        });
        set_int(L, "subcategory", s->subcategory);
        set_made("subcategoryName", [&] {
            return s->subcategory > 0 ? strings.db_string(static_cast<std::uint32_t>(s->subcategory), 5) : std::string();
        });
        set_int(L, "resist", s->resist);
        set_bool(L, "deletable", s->deletable);
        for (int g = 0; g < game::kSpellGems; ++g)
            if (st.gems[static_cast<std::size_t>(g)].spell == id) set_int(L, "gem", g);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

// hs.SpellBookState() returns a table with book, posture, memorization and cursor state and a one-based gems array.
// It returns an empty table while disconnected.
int SpellBookState(lua_State* L) {
    auto& h = host(L);
    lua_createtable(L, 0, 10);
    if (!h.conn) return 1;
    const auto& c = *h.conn;
    const auto& st = c.spell_state();
    set_bool(L, "open", c.spell_book_open());
    set_bool(L, "sitting", c.sitting());
    set_bool(L, "sittingOrMounted", c.sitting_or_mounted());
    lua_createtable(L, game::kSpellGems, 0);
    for (int g = 0; g < game::kSpellGems; ++g) {
        lua_pushinteger(L, as_id(st.gems[static_cast<std::size_t>(g)].spell));
        lua_rawseti(L, -2, g + 1);
    }
    lua_setfield(L, -2, "gems");
    set_int(L, "usableGems", c.usable_gems());
    if (st.memorizing) {
        lua_createtable(L, 0, 2);
        set_int(L, "gem", st.memorizing->gem);
        set_int(L, "spell", st.memorizing->spell);
        lua_setfield(L, -2, "memorizing");
    }
    set_bool(L, "settingSet", c.memorizing_set());
    set_bool(L, "scribing", st.scribing.has_value());
    if (h.cursor_spell) set_int(L, "cursorSpell", *h.cursor_spell);
    set_bool(L, "holdingScroll", c.cursor_scroll_spell() != 0);
    if (c.spell_book_swap_slot() >= 0) set_int(L, "swapSlot", c.spell_book_swap_slot());
    return 1;
}

// hs.SpellIcon(icon) returns texture, u0, v0, u1, v1 or nil if the texture is unavailable.
int SpellIcon(lua_State* L) {
    auto& h = host(L);
    auto icon = h.textures ? h.textures->spell_icon(static_cast<std::int32_t>(luaL_checkinteger(L, 1))) : std::nullopt;
    if (!icon) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlightuserdata(L, icon->id);
    lua_pushnumber(L, icon->u0);
    lua_pushnumber(L, icon->v0);
    lua_pushnumber(L, icon->u1);
    lua_pushnumber(L, icon->v1);
    return 5;
}

// hs.SpellBookClick(slot) returns true if the click on a zero-based slot requested scribing or picked up a spell.
int SpellBookClick(lua_State* L) {
    auto& h = host(L);
    int slot = held_int(luaL_checkinteger(L, 1));
    bool ok = false;
    if (h.conn && slot >= 0 && slot < game::kSpellBookSize && h.conn->sitting_or_mounted()) {
        auto& c = *h.conn;
        // CSpellBookWnd @0x75e790, sitting (or mounted): a scroll on the cursor is scribed into the slot
        // (StartSpellScribe); else the spell goes on the cursor (AttachToCursor type 1) when CanStartMemming allows.
        if (c.cursor_scroll_spell() != 0) {
            c.scribe_cursor(slot);
            ok = true;
        } else if (c.can_start_memming(slot)) {
            h.cursor_button.reset();
            h.cursor_spell = slot;
            ++h.cursor_serial;
            ok = true;
        }
    }
    lua_pushboolean(L, ok);
    return 1;
}

// hs.SpellBookSwap(slot) clicks a zero-based book slot for a swap and returns nothing. While a swap or delete is
// unanswered, nothing is sent and the picked slot stays.
int SpellBookSwap(lua_State* L) {
    auto& h = host(L);
    if (h.conn) h.conn->spell_book_swap_click(held_int(luaL_checkinteger(L, 1)));
    return 0;
}

// hs.SpellBookDelete(slot, spellId) asks the server to delete that spell from the zero-based book slot and returns
// true when the request was sent. False when nothing was sent: disconnected, a shown box's character (h.box_call),
// delete_spell refused it (including while a swap or delete is unanswered), or the request could not be sent. A
// spell on the cursor from that slot is let go when the request is sent.
int SpellBookDelete(lua_State* L) {
    auto& h = host(L);
    const int slot = held_int(luaL_checkinteger(L, 1));
    const auto spell_id = static_cast<std::uint32_t>(luaL_checkinteger(L, 2));
    bool ok = false;
    if (h.conn && !h.box_call) {
        ok = h.conn->delete_spell(slot, spell_id);
        if (ok && h.cursor_spell && *h.cursor_spell == slot) h.cursor_spell.reset();
    }
    lua_pushboolean(L, ok);
    return 1;
}

// hs.SpellBookMemorize(slot, gem) requests memorization from the book. Both indices start at zero. Returns nothing.
int SpellBookMemorize(lua_State* L) {
    auto& h = host(L);
    if (forward_ui_call(L, h, "SpellBookMemorize")) return 0; // (a shown box's character: app/box_ui_call.h)
    int slot = held_int(luaL_checkinteger(L, 1)), gem = held_int(luaL_checkinteger(L, 2));
    // HandleSpellLeftClick's StartSpellMemorization(slot, gem, bReplace 0) @0x75bf30 refuses a gem that holds a
    // spell; Hailstone's replace_gem_spell lets it through (UiHost::gem_takes_book_spell). The book is never
    // written over.
    if (h.gem_takes_book_spell(gem)) {
        const bool was_memorizing = h.conn->spell_state().memorizing.has_value();
        h.conn->memorize(slot, gem);
        // Off the cursor only once the memorize has started: one refused (standing, casting, a memorize under way)
        // leaves the spell held, as the gem's own drop does (lua_ui_hud.cpp gem_click).
        if (!was_memorizing && h.conn->spell_state().memorizing && h.cursor_spell && *h.cursor_spell == slot)
            h.cursor_spell.reset();
    }
    return 0;
}

// hs.ShowSpell(spellId [, temporary]) opens the spell display and returns nothing.
int ShowSpell(lua_State* L) {
    host(L).show_spell(static_cast<std::int32_t>(luaL_checkinteger(L, 1)), lua_toboolean(L, 2) != 0);
    return 0;
}

// hs.SpellSlotLines' cache: the last few spells' lines. A buff tray asks every frame while a tooltip is open; the
// lines change only with the spell, the player's level or a colour, so a frame on the same buff builds nothing,
// pushes one number and allocates nothing.
struct SlotLinesCache {
    struct Entry {
        std::uint32_t spell = 0; // 0: empty
        std::int32_t level = 0;
        game::SpellSlotColors colors;
        lua_Integer revision = 0;
        std::string text;
    };
    std::array<Entry, 8> entries;
    std::size_t next = 0;
    lua_Integer revision = 0;
};

// hs.SpellSlotLines(spellId [, knownRevision]) returns revision, text or just revision when unchanged.
// It returns nil when the spell is unknown or slot details are disabled.
int SpellSlotLines(lua_State* L) {
    auto& h = host(L);
    const auto id = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    const lua_Integer known = luaL_optinteger(L, 2, 0);
    const game::SpellData* s = h.conn ? h.conn->spell_table().get(id) : nullptr;
    // The option as the server's [qol] buff_slot_details allows it (app/qol_policy.h).
    if (!s || !h.get_option || h.get_option("qol_buff_slot_details") <= 0) {
        lua_pushnil(L);
        return 1;
    }
    auto& cache = plugin::lua_state_value<SlotLinesCache>(L);
    const std::int32_t level = h.conn->player_status().level;
    const game::SpellSlotColors colors = spell_slot_colors(h.slot_colors, h.get_option);
    SlotLinesCache::Entry* e = nullptr;
    for (auto& x : cache.entries)
        if (x.spell == id && x.level == level && x.colors == colors) e = &x;
    if (!e) {
        e = &cache.entries[cache.next];
        cache.next = (cache.next + 1) % cache.entries.size();
        e->spell = 0; // (empty until it is built)
        plugin::cxx_guard(L, [&] { e->text = spell_slot_text(*s, *h.conn, colors); });
        e->spell = id;
        e->level = level;
        e->colors = colors;
        e->revision = ++cache.revision;
    }
    lua_pushinteger(L, e->revision);
    if (e->revision == known) return 1;
    lua_pushlstring(L, e->text.data(), e->text.size());
    return 2;
}

// hs.SpellDetails(spellId) returns title, description or nil for an unknown spell.
int SpellDetails(lua_State* L) {
    auto& h = host(L);
    const game::SpellData* s =
        h.conn ? h.conn->spell_table().get(static_cast<std::uint32_t>(luaL_checkinteger(L, 1))) : nullptr;
    if (!s) {
        lua_pushnil(L);
        return 1;
    }
    const auto& c = *h.conn;
    // The display in a box the state owns across the pushes (plugin/lua_keep.h).
    game::SpellDisplay& d = plugin::lua_keep<game::SpellDisplay>(L);
    plugin::cxx_guard(L, [&] {
        // The character's choice, as the server's [qol] spell_slot_details allows it (app/qol_policy.h).
        const bool extended = h.get_option ? h.get_option("show_extended_spell_data") > 0
                                           : c.client_option(game::ClientOption::ShowExtendedSpellData);
        d = spell_display(*s, c, h.character, extended, spell_slot_colors(h.slot_colors, h.get_option));
    });
    lua_pushlstring(L, d.title.data(), d.title.size());
    lua_pushlstring(L, d.description.data(), d.description.size());
    return 2;
}

// hs.DisplaySpellId(index) returns the spell ID for the one-based display instance, or nil.
int DisplaySpellId(lua_State* L) {
    lua_Integer n = luaL_checkinteger(L, 1);
    const auto& displays = host(L).spell_displays;
    if (n < 1 || static_cast<lua_Unsigned>(n) > displays.size()) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, displays[static_cast<std::size_t>(n - 1)].first);
    return 1;
}

// hs.DisplayItemData(index) returns the item record for the one-based item display index, or nil.
int DisplayItemData(lua_State* L) {
    lua_Integer n = luaL_checkinteger(L, 1);
    const auto* displays = host(L).item_displays;
    if (!displays || n < 1 || static_cast<lua_Unsigned>(n) > displays->size()) {
        lua_pushnil(L);
        return 1;
    }
    const auto& item = (*displays)[static_cast<std::size_t>(n - 1)];
    lua_createtable(L, 0, 19);
    set_int(L, "id", item.id);
    set_int(L, "icon", game::item_icon(item));
    set_str(L, "name", item.name);
    set_str(L, "lore", item.lore);
    set_int(L, "value", item.value);
    set_int(L, "stack_count", item.stack_count);
    set_int(L, "stackCount", item.stack_count); // camelCase as hs's other tables; the snake_case keys stay for callers
    set_int(L, "damage", item.damage);
    set_int(L, "delay", item.delay);
    set_int(L, "item_type", item.item_type);
    set_int(L, "itemType", item.item_type);
    set_int(L, "favor", item.favor);
    auto spell_id = [&](net::ItemEffectKind kind) {
        const auto& effect = item.effects[kind];
        return effect.present() ? effect.effect : 0;
    };
    set_int(L, "scrollSpell", spell_id(net::kEffectScroll));
    set_int(L, "focusSpell", spell_id(net::kEffectFocus));
    set_int(L, "procSpell", spell_id(net::kEffectProc));
    const auto& proc = item.effects[net::kEffectProc];
    // The item's proc rate modifier: RoF2's ItemSpells ProcRate (+0x1c) and EQEmu's field are signed.
    set_int(L, "procRate", proc.present() ? static_cast<std::int32_t>(proc.proc_rate()) : 0);
    set_int(L, "procLevel", proc.present() ? proc.level2 : 0); // the level the proc needs (level is its caster level)
    set_int(L, "wornSpell", spell_id(net::kEffectWorn));
    set_int(L, "clickSpell", spell_id(net::kEffectClick));
    return 1;
}

// hs.SpellSets() returns a one-based array of {name, inUse, spells} records, including unused slots.
int SpellSets(lua_State* L) {
    auto& h = host(L);
    lua_createtable(L, game::kSpellLoadouts, 0);
    if (!h.conn) return 1;
    for (int n = 0; n < game::kSpellLoadouts; ++n) {
        const auto& s = h.conn->spell_loadouts().at(n);
        lua_createtable(L, 0, 3);
        static const std::string kNone; // (a std::string() here would be a copy alive across the push)
        set_str(L, "name", s.in_use ? s.name : kNone);
        set_bool(L, "inUse", s.in_use);
        lua_createtable(L, game::kLoadoutGems, 0);
        for (int k = 0; k < game::kLoadoutGems; ++k) {
            lua_pushinteger(L, s.spells[static_cast<std::size_t>(k)]);
            lua_rawseti(L, -2, k + 1);
        }
        lua_setfield(L, -2, "spells");
        lua_rawseti(L, -2, n + 1);
    }
    return 1;
}

// A set's 12 spells from a Lua table at `idx`: an id >= 0, anything else (nil, -1, not a number) an empty gem.
std::array<std::int32_t, game::kLoadoutGems> loadout_spells(lua_State* L, int idx) {
    luaL_checktype(L, idx, LUA_TTABLE);
    ui::lua::unview(L, idx);
    std::array<std::int32_t, game::kLoadoutGems> spells{};
    for (int k = 0; k < game::kLoadoutGems; ++k) {
        lua_rawgeti(L, idx, k + 1);
        int ok = 0;
        lua_Integer id = lua_tointegerx(L, -1, &ok);
        lua_pop(L, 1);
        spells[static_cast<std::size_t>(k)] = ok && id >= 0 && id <= INT32_MAX ? static_cast<std::int32_t>(id) : -1;
    }
    return spells;
}

// hs.SaveSpellSet(name) saves the current gems and returns nothing. hs.SaveSpellSet(name, spells) takes a one-based
// array of spell ids (-1 for empty) and returns the one-based set index or nil on failure.
int SaveSpellSet(lua_State* L) {
    auto& h = host(L);
    if (lua_isnoneornil(L, 2)) {
        if (h.conn) h.conn->save_loadout(luaL_checkstring(L, 1));
        return 0;
    }
    std::size_t len = 0;
    const char* name = luaL_checklstring(L, 1, &len);
    auto spells = loadout_spells(L, 2);
    int at = -1;
    if (h.conn && len > 0 &&
        h.conn->spell_loadouts().save_set({name, len}, spells, &at) == game::SpellLoadouts::SaveResult::Saved && at >= 0)
        lua_pushinteger(L, at + 1);
    else
        lua_pushnil(L);
    return 1;
}

// hs.EditSpellSet(index, name, spells) takes a one-based set index and a spell array as for hs.SaveSpellSet.
// Returns the resulting one-based index or nil on failure.
int EditSpellSet(lua_State* L) {
    auto& h = host(L);
    int n = held_index(luaL_checkinteger(L, 1));
    std::size_t len = 0;
    const char* name = luaL_checklstring(L, 2, &len);
    auto spells = loadout_spells(L, 3);
    int at = -1;
    if (h.conn && h.conn->spell_loadouts().edit(n, {name, len}, spells, &at) && at >= 0)
        lua_pushinteger(L, at + 1);
    else
        lua_pushnil(L);
    return 1;
}

// hs.MemorizeSpellSet(index) returns whether the client accepted the one-based set index for memorization.
int MemorizeSpellSet(lua_State* L) {
    auto& h = host(L);
    if (forward_ui_call(L, h, "MemorizeSpellSet")) return 1; // (a shown box's character: app/box_ui_call.h)
    lua_pushboolean(L, h.conn && h.conn->memorize_loadout(held_index(luaL_checkinteger(L, 1))));
    return 1;
}

// hs.DeleteSpellSet(index) deletes the set at the one-based index and returns nothing.
int DeleteSpellSet(lua_State* L) {
    auto& h = host(L);
    if (h.conn) h.conn->delete_loadout(held_index(luaL_checkinteger(L, 1)));
    return 0;
}

} // namespace

bool UiHost::gem_takes_book_spell(int gem) const {
    if (!conn || gem < 0 || gem >= game::kSpellGems) return false;
    if (conn->spell_state().gems[static_cast<std::size_t>(gem)].spell == game::kNoSpell) return true;
    // Hailstone: a deliberate difference (docs/mechanics.md "Spell gems"). A stock EQEmu server's MemSpell forgets
    // the gem's spell before memorizing the new one, and GameConnection's forget handler keeps quiet for it.
    return !get_option || get_option("replace_gem_spell") != 0;
}

void register_spellbook_api(lua_State* L, UiHost& h) {
    static const luaL_Reg fns[] = {{"SpellBook", SpellBook},       {"SpellBookState", SpellBookState},
                                   {"ClickCasting", ClickCastingView}, {"SetClickCasting", SetClickCasting},
                                   {"BindClickCast", BindClickCast}, {"ClickCastFrame", ClickCastFrame},
                                   {"ClickCastMember", ClickCastMember},
                                   {"CaptureClickCast", CaptureClickCast},
                                   {"SpellIcon", SpellIcon},       {"SpellBookClick", SpellBookClick},
                                   {"SpellBookMemorize", SpellBookMemorize}, {"ShowSpell", ShowSpell},
                                   {"SpellBookSwap", SpellBookSwap}, {"SpellBookDelete", SpellBookDelete},
                                   {"SpellDetails", SpellDetails}, {"DisplaySpellId", DisplaySpellId},
                                   {"SpellSlotLines", SpellSlotLines},
                                   {"DisplayItemData", DisplayItemData},
                                   {"SpellSets", SpellSets},       {"SaveSpellSet", SaveSpellSet},
                                   {"MemorizeSpellSet", MemorizeSpellSet}, {"DeleteSpellSet", DeleteSpellSet},
                                   {"EditSpellSet", EditSpellSet},
                                   {nullptr, nullptr}};
    lua_pushlightuserdata(L, &h);
    luaL_setfuncs(L, fns, 1);
}

} // namespace hailstone::app
