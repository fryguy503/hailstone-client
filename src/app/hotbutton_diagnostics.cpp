#include "app/hotbutton_diagnostics.h"

#include <algorithm>
#include <bitset>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <utility>

#include "app/actions_ui.h"
#include "app/lua_ui_hotbar.h"
#include "app/lua_ui_windows.h"
#include "core/sha256.h"
#include "game/hot_button_menu.h"
#include "game/mechanics/tables.h"
#include "net/game_connection.h"
#include "ui/settings_revision.h"

namespace hailstone::app {

namespace {

using game::HotButton;
using game::HotButtonType;
using Choices = std::vector<HotbuttonReplacement>;
constexpr std::size_t kSuggestions = 12;

bool available(const UiHost& host) {
    return host.in_game && host.actions && host.hot_buttons == &host.actions->hot_buttons();
}

bool gem_changing(const net::GameConnection& conn, int gem) {
    const auto& spells = conn.spell_state();
    return conn.memorizing_set() || (spells.memorizing && spells.memorizing->gem == gem) ||
           spells.memorize_sent_gem == gem;
}

bool has_commands(const game::Social& social) {
    // Unknown slash commands can belong to add-ons. Never run them or ask a Lua social to render its face.
    return social.is_lua() || std::any_of(social.lines.begin(), social.lines.end(), [](const auto& line) {
        return line.find_first_not_of(" \t\r\n") != std::string::npos;
    });
}

std::string social_location(int index) {
    return std::format("Socials page {}, slot {}", index / game::kSocialButtons + 1, index % game::kSocialButtons + 1);
}

HotButton linked(HotButtonType type, int slot) {
    HotButton button;
    button.type = type;
    button.slot = slot;
    return button;
}

void offer_items(const game::Inventory& inventory, Choices& choices) {
    auto offer = [&](const net::Item& item) {
        const auto& effect = item.effects[net::kEffectClick];
        if (choices.size() >= kSuggestions || item.item_class != 0 || !item.id ||
            !game::is_spell_id(static_cast<std::uint32_t>(effect.effect))) return;
        auto button = game::inventory_hot_button(item.slot, &item, false);
        if (!button) return;
        const auto found = game::hot_button_item_slot(inventory, *button);
        if (!found || !found->same(item.slot)) return;
        std::string where = net::possessions_slot_name(item.slot.slot);
        if (item.slot.sub >= 0) where += std::format(", slot {}", item.slot.sub + 1);
        choices.push_back({item.name.empty() ? std::format("Item {}", item.id) : item.name, std::move(where),
                           std::move(*button), std::to_string(effect.effect)});
    };
    for (const auto& [key, item] : inventory.items()) {
        if (key.first != net::kInvPossessions || key.second < 0 || key.second >= net::kSlotCursor) continue;
        offer(item);
        for (const auto& child : item.contents) offer(child.item);
        if (choices.size() >= kSuggestions) break;
    }
}

Choices replacements(UiHost& host, HotButtonType type) {
    Choices choices;
    const auto& store = *host.hot_buttons;
    if (type == HotButtonType::SpellGem && host.conn) {
        const auto& conn = *host.conn;
        for (int i = 0; i < std::min(conn.usable_gems(), game::kSpellGems); ++i) {
            const auto spell = conn.spell_state().gems[static_cast<std::size_t>(i)].spell;
            if (!game::is_spell_id(spell) || gem_changing(conn, i)) continue;
            const auto* data = conn.spell_table().get(spell);
            choices.push_back({std::format("Gem {}", i + 1), data ? data->name : std::format("Spell {}", spell),
                               linked(type, i), std::to_string(spell)});
        }
    } else if (type == HotButtonType::ItemLink && host.conn) {
        offer_items(host.conn->inventory(), choices);
    } else if (type == HotButtonType::Social) {
        for (int i = 0; i < game::kSocialCount && choices.size() < kSuggestions; ++i) {
            const auto& social = store.social(i);
            if (social.empty() || !has_commands(social)) continue;
            // A renamed or edited social in the same slot must be reviewed again. Keep its commands out of the view.
            Sha256 target;
            target.update(social.name);
            for (const auto& line : social.lines) {
                target.update("\n");
                target.update(line);
            }
            if (social.is_lua()) target.update(to_hex(game::lua_social_hash(social.lua)));
            choices.push_back({social.name, social_location(i), linked(type, i), to_hex(target.finish())});
        }
    } else if ((type == HotButtonType::Ability || type == HotButtonType::CombatSkill) && host.conn) {
        const bool combat = type == HotButtonType::CombatSkill;
        const int count = static_cast<int>(combat ? store.combat_skills.size() : store.abilities.size());
        for (int i = 0; i < count; ++i) {
            auto button = linked(type, i);
            const auto skill = static_cast<std::uint32_t>(host.actions->button_skill(button));
            if (skill == game::mechanics::skill::kSlam ? !slam_available(host) : !game::mechanics::skill_activated(skill))
                continue;
            auto name = host.actions->button_label(*host.conn, button);
            if (name.empty()) name = std::format("Skill {}", skill);
            choices.push_back({std::move(name), std::format("{} slot {}", combat ? "Combat" : "Abilities", i + 1),
                               std::move(button), std::to_string(skill)});
        }
    }
    choices.push_back({"Clear hotbutton", "Only this page changes. The shortcut stays assigned.", {}, {}});
    return choices;
}

// Populated gems, click effects and assigned actions are shared by all the broken links of that kind.
const Choices& choices_for(UiHost& host, std::map<HotButtonType, Choices>& options, int bar, int page, int slot) {
    const auto type = host.hot_buttons->at(bar, page, slot).type;
    auto [it, added] = options.try_emplace(type);
    if (added) it->second = replacements(host, type);
    return it->second;
}

// Resolve the same indirections as ActionsUi::hot_button. A physically empty hotbar slot is legal, as are
// inventory-slot shortcuts, command buttons without labels and skills unavailable in the player's current form.
std::optional<HotbuttonDiagnostic> diagnose(UiHost& host, int bar, int page, int slot) {
    const auto& store = *host.hot_buttons;
    const auto& b = store.at(bar, page, slot);
    if (b.empty()) return {};
    HotbuttonDiagnostic row{};
    switch (b.type) {
    case HotButtonType::SpellGem: {
        if (!host.conn || b.slot < 0 || b.slot >= game::kSpellGems || gem_changing(*host.conn, b.slot)) return {};
        const auto spell = host.conn->spell_state().gems[static_cast<std::size_t>(b.slot)].spell;
        if (spell != game::kNoSpell && spell != 0) return {};
        row.gem = b.slot + 1;
        row.title = std::format("Empty spell gem {}", row.gem);
        row.reason = std::format("No spell is memorized in gem {}.", row.gem);
        break;
    }
    case HotButtonType::ItemLink:
        if (!host.conn || game::hot_button_item_slot(host.conn->inventory(), b)) return {};
        row.title = b.label.empty() ? "Missing item link" : b.label;
        row.reason = b.item_id ? std::format("Item {} is not equipped or in your bags.", b.item_id)
                               : "No carried item matches this link.";
        break;
    case HotButtonType::Social: {
        // Indices above the social table are alternate abilities (game::social_passage_of_time).
        if (b.slot < 0 || b.slot >= game::kSocialCount) return {};
        const auto& social = store.social(b.slot);
        if (has_commands(social)) return {};
        row.title = social.empty() ? "Empty social" : social.name;
        row.reason = social_location(b.slot) + " has no commands.";
        break;
    }
    case HotButtonType::CombatSkill:
    case HotButtonType::Ability: {
        const bool combat = b.type == HotButtonType::CombatSkill;
        const auto count = combat ? store.combat_skills.size() : store.abilities.size();
        if (b.slot < 0 || static_cast<std::size_t>(b.slot) >= count || host.actions->button_skill(b) != -1) return {};
        row.title = combat ? "Missing combat skill" : "Missing ability";
        row.reason = std::format("No skill is assigned to {} slot {}.", combat ? "Combat" : "Abilities", b.slot + 1);
        break;
    }
    default: return {};
    }
    row.bar = bar;
    row.page = page;
    row.slot = slot;
    row.identity = std::format("{}:{}:{}:{}:{}", std::filesystem::hash_value(host.actions->char_ini_path()),
                               bar, page, slot, game::format_hot_button(b));
    return row;
}

} // namespace

HotbuttonDiagnosticsRevision hotbutton_diagnostics_revision(const UiHost& host) {
    HotbuttonDiagnosticsRevision rev;
    if (!available(host)) return rev;
    rev.actions = host.actions->hotbutton_revision();
    rev.settings = ui::settings_revision();
    if (host.conn) {
        const auto& spells = host.conn->spell_state();
        rev.inventory = host.conn->inventory().revision();
        rev.content = host.conn->content_revision();
        rev.usable = host.conn->usable_gems();
        for (std::size_t i = 0; i < rev.spells.size(); ++i) rev.spells[i] = spells.gems[i].spell;
        if (spells.memorizing) rev.memorizing = spells.memorizing->gem;
        rev.sent = spells.memorize_sent_gem;
        rev.loading_set = host.conn->memorizing_set();
        rev.slam = slam_available(host);
    }
    return rev;
}

std::vector<HotbuttonDiagnostic> scan_hotbuttons(UiHost& host) {
    std::vector<HotbuttonDiagnostic> result;
    if (!available(host)) return result;
    std::map<HotButtonType, Choices> options;
    for (int bar = 0; bar < game::kHotBars; ++bar) {
        const bool locked = hot_bar_buttons_locked(host, bar);
        for (int page = 0; page < game::kHotPages; ++page) {
            for (int slot = 0; slot < game::kHotButtons; ++slot) {
                auto row = diagnose(host, bar, page, slot);
                if (!row) continue;
                if (locked) {
                    row->reason += " Unlock the bar's buttons to edit this slot.";
                } else {
                    row->choices = choices_for(host, options, bar, page, slot);
                }
                result.push_back(std::move(*row));
            }
        }
    }
    return result;
}

bool apply_hotbutton_repairs(UiHost& host, std::span<const HotbuttonRepair> repairs, bool validate_only,
                             std::string& error) {
    if (repairs.empty()) return true;
    if (!available(host) || !host.trusted_ui || host.actions->char_ini_path().empty() || host.actions->read_only_) {
        error = "This character's hotbuttons cannot be edited.";
        return false;
    }
    std::bitset<game::kHotBars * game::kHotPages * game::kHotButtons> seen;
    std::map<HotButtonType, Choices> options;
    for (const auto& edit : repairs) {
        if (edit.bar < 0 || edit.bar >= game::kHotBars || edit.page < 0 || edit.page >= game::kHotPages ||
            edit.slot < 0 || edit.slot >= game::kHotButtons) {
            error = "Invalid hotbutton location.";
            return false;
        }
        const auto index = static_cast<std::size_t>((edit.bar * game::kHotPages + edit.page) * game::kHotButtons + edit.slot);
        if (seen.test(index)) {
            error = "Choose one change per hotbutton.";
            return false;
        }
        seen.set(index);
        if (hot_bar_buttons_locked(host, edit.bar)) {
            error = "Unlock the affected bars in Hotbar Manager before changing hotbuttons.";
            return false;
        }
        const auto current = diagnose(host, edit.bar, edit.page, edit.slot);
        if (!current || current->identity != edit.identity) {
            error = "A hotbutton changed or works again. Review the changes before applying.";
            return false;
        }
        const auto& choices = choices_for(host, options, edit.bar, edit.page, edit.slot);
        if (std::none_of(choices.begin(), choices.end(), [&](const auto& choice) {
                return choice.button == edit.button && choice.target == edit.target;
            })) {
            error = "A replacement changed. Choose it again before applying.";
            return false;
        }
    }
    if (!host.actions->hotbutton_file_current(error)) return false;
    if (validate_only) return true;
    auto staged = std::make_unique<game::HotButtonStore>(*host.hot_buttons);
    for (const auto& edit : repairs) staged->at(edit.bar, edit.page, edit.slot) = edit.button;
    return host.actions->save_hotbutton_edits(std::move(*staged), error);
}

} // namespace hailstone::app
