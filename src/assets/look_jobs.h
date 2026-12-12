#pragma once

// A list of looks to draw as pictures (the viewer's --model-batch, app/model_batch.h): each an extension's look (an
// M2 creature's CreatureDisplayInfo row, assets/actor_model_hooks.h find_extra_actor_look; an item's Item.dbc row,
// assets/item_model_hooks.h try_extra_item_look; or a spell look, game/effect_hooks.h try_extra_spell_block), the
// picture's file, and the text written into it as its comment. m2races writes one beside race_visuals.txt
// (race-images/jobs.txt), m2items one beside item_visuals.txt (item-images/jobs.txt), m2spells one beside
// spell_visuals.txt (spell-images/jobs.txt; docs/m2-models.md "Race images", "Item images", "Spell images").
//
// One job a line, tab-separated: the look (a creature's number, or "item:" or "spell:" and an item's or a spell look's
// number), the file (relative to the list's folder, '/' between folders), then the comment with "\n" for a new line
// and "\\" for a backslash. Lines starting with '#' and empty lines are skipped.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::assets {

enum class LookKind : std::uint8_t { Creature, Item, Spell };

struct LookJob {
    std::int32_t look = 0;
    std::string file;    // "images/41304.jpg"
    std::string comment; // may hold new lines
    LookKind kind = LookKind::Creature;
};

// The list's text: `header` lines (each written after "# "), then the jobs.
std::string write_look_jobs(const std::vector<LookJob>& jobs, const std::vector<std::string>& header = {});

// Its jobs; a line that is not one (no look above 0, no file, a file that climbs out of the folder or is absolute) is
// left out, with its line number and why in `problems`.
std::vector<LookJob> parse_look_jobs(std::string_view text, std::vector<std::string>* problems = nullptr);

} // namespace hailstone::assets
