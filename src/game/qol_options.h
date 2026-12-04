#pragma once

// The Options window's QoL tab (docs/dev-ui.md "QoL tab"): Hailstone's own display conveniences, each a switch, none
// the original's. The ideas come from the hailstone-qol add-on (THIRD_PARTY.md); the code is the client's own.
//
// The switches kept here are the client's (hailstone.ini qol.*), for every character. The tab also shows switches
// kept elsewhere: Show extended spell data (a per-character client option, game/client_options.h) and two pairs of
// /mapfilter filters (mq/map_filter.h, set_map_npcs_con / set_map_target_line).

#include <optional>
#include <string>
#include <string_view>

#include "game/spell_slot_colors.h"

namespace hailstone { class Config; }

namespace hailstone::game {

struct Spawn;

struct QolOptions {
    bool npc_level = true;        // an NPC's level on its name plate, in the target window and on map labels
    bool npc_class = true;        // an NPC's class tag (playable classes only) on its name plate and in the target window
    bool map_click_target = true; // a click on an NPC's map mark targets it
    bool map_shift_nav = true;    // Shift + click on the map walks there (the navigator)
    bool buff_slot_details = true; // a buff or song tooltip's effect slots (the modern pack's buff trays)
    SpellSlotColors slot_colors;  // Spell Slot Details' colours (game/spell_slot_colors.h)
};

// hailstone.ini qol.npc_level, qol.npc_class, qol.map_click_target, qol.map_shift_nav, qol.buff_slot_details; the colours as RRGGBB in
// qol.color_label, _number, _duration, _message, _description, _recast, _effect and _slot_text, written only when not
// the default.
QolOptions load_qol_options(const Config& config);
void store_qol_options(const QolOptions& options, Config& config);

// The options (hs.Option / hs.SetOption): qol_npc_level, qol_npc_class, qol_map_click_target, qol_map_shift_nav,
// qol_buff_slot_details, each
// 0 / 1; qol_color_label, _number, _duration, _message, _description, _recast, _effect, _slot_text, each 0xRRGGBB
// (set -1 for the default again); qol_colors (read only), a fingerprint of the eight that changes when one does, so a
// window that keeps coloured text (the books' spell details) asks one option, not eight. nullopt / false for another
// name.
std::optional<int> qol_option(const QolOptions& options, std::string_view name);
bool set_qol_option(QolOptions& options, std::string_view name, int value);

// The NPC tag after a living NPC's name (name plates, the target window's caption; the map's labels take the level
// alone): " [12 WAR]", " [12]" or " [WAR]", appended to `out`; nothing for a player, a corpse or with neither shown.
//   class: a playable class (1-16) only, by its short name (the server's where it sets one, game/eq_names.h).
//   level: none for an NPC whose class id is past the playable ones (merchants, bankers, guildmasters and the other
//   service classes), as none for its class; an NPC with no class (0) keeps it; level 0 shows none.
// The hailstone-qol add-on's rule (THIRD_PARTY.md). Appended in place: name plates call it for every plate, every
// frame.
void append_npc_tag(std::string& out, const Spawn& spawn, bool level, bool cls);

} // namespace hailstone::game
