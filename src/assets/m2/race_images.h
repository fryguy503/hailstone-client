#pragma once

// m2races --images (docs/m2-models.md "Race images"): a picture of each look of the archive folder's creatures. A
// look is a model with its skins and geosets; rows that differ only in scale (or in sounds, blood and the like) are
// one picture, named for the first of them: images/<creaturedisplay>.jpg. The viewer's --model-batch draws them from
// the job list (assets/look_jobs.h), each with its rows, model, scales, skins and geosets as its comment, and
// index.html shows them by model with a search.

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "assets/look_jobs.h"
#include "assets/m2/m2_creatures.h"

namespace hailstone::assets {

// The names a listfile (wow-listfile's community-listfile.csv: "number;path") gives the files a CASC install names by
// number, by number: so a look's model and skins read as "creature/felorc/felorc.m2", not only "fileid\1339502.m2".
using ListedNames = std::unordered_map<std::uint32_t, std::string>;
// The name `names` gives a file named by number (fileid\<n>.<ext>), or empty (no names, a named file, or not listed).
std::string listed_name(const ListedNames* names, std::string_view file);

struct RaceImage {
    std::string model;              // as the first row names it
    std::vector<CreatureLook> rows; // every row of this look, in the order given; the first names the picture
    std::string file;               // "images/41304.jpg", relative to the race-images folder
};

// The looks of `rows` (any order of models), by model name (any case), then each model's looks in the order of their
// first rows. A player race's NPCs and the other rows of their models (without_character_npcs) are left out, as
// race_visuals.txt leaves them out.
std::vector<RaceImage> race_images(const std::vector<CreatureLook>& rows);

// The picture's comment: "creaturedisplay: ...", "model: ...", "scale: ..." (each scale its rows give, once),
// "skins: ..." (file names without folder or .blp), "geosets: ..." when any. With `names`, a file named by number
// has its listed name after it: "fileid\1339502.m2 (creature/felorc/felorc.m2)", "1352638 (felorcskin_a)".
std::string race_image_comment(const RaceImage& image, const ListedNames* names = nullptr);

// The viewer's jobs: each look's first row, its file and comment.
std::vector<LookJob> race_image_jobs(const std::vector<RaceImage>& images, const ListedNames* names = nullptr);

// race-images/index.html: every picture by model, its rows, scales and skins under it, and a search box (which finds
// the listed names too); a picture not drawn yet says so.
std::string race_images_index(const std::vector<RaceImage>& images, const ListedNames* names = nullptr);

} // namespace hailstone::assets
