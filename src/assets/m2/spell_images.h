#pragma once

// m2spells --images (docs/m2-models.md "Spell images"): a picture of each spell look the archive folder's spells use.
// Looks whose kits play the same models in the same places (whatever their sounds) are one picture, named for the
// first of them: images/<spell_visual>.webm, a short video of the look cast from one figure at another, and
// images/<spell_visual>.jpg, a still of it. The viewer's --model-batch draws them from the job list
// (assets/look_jobs.h, each job a spell:<spell_visual>, app/model_batch_spells.h). index.html shows the stills by
// their spells' names with a search, a video playing on hover and in the zoom.

#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "assets/look_jobs.h"
#include "assets/m2/m2_spells.h"
#include "assets/m2/race_images.h"

namespace hailstone::assets {

struct SpellImage {
    std::vector<SpellLookEntry> rows; // every look of this picture, in the order given; the first names it
    std::string file;                 // "images/67.jpg", relative to the spell-images folder
};

// The looks of `entries` that draw something (a model in a kit the picture plays: precast, cast, impact,
// casterimpact, targetimpact, state or missile), by their first spell's name (any case), then by number.
std::vector<SpellImage> spell_images(const std::vector<SpellLookEntry>& entries);

// The looks of `entries` some spell of `spells` uses (SpellDbcTables::player_spells), in their order.
std::vector<SpellLookEntry> looks_of_spells(const std::vector<SpellLookEntry>& entries, const std::set<std::int32_t>& spells);

// The picture's comment: "spell_visual: ...", "spells: ..." (the first look's, at most six names), a line for each
// kit with models ("impact: Spells\Fire_Impact.m2 (chest, scale 0.5)"), a channel kit's as not drawn. With `names`, a
// model named by number has its listed name after it, as race_image_comment's.
std::string spell_image_comment(const SpellImage& image, const ListedNames* names = nullptr);

// The viewer's jobs: each picture's first look (a spell: job), its file and comment.
std::vector<LookJob> spell_image_jobs(const std::vector<SpellImage>& images, const ListedNames* names = nullptr);

// spell-images/index.html: every picture under its first spell's initial, its looks, spells and models under it, and
// a search box (which finds the listed names too); a picture not drawn yet says so.
std::string spell_images_index(const std::vector<SpellImage>& images, const ListedNames* names = nullptr);

} // namespace hailstone::assets
