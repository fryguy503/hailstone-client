#pragma once

// m2items --images (docs/m2-models.md "Item images"): a picture of each look of the archive folder's held items. A
// look is a model with its texture; items that share both (whatever their glows, which are not drawn) are one
// picture, named for the first of them: images/<itemdbc>.jpg. The viewer's --model-batch draws them from the job list
// (assets/look_jobs.h, each job an item:<itemdbc>), each with its rows, model, texture, displays and glows as its
// comment, and index.html shows them by kind of item with a search.

#include <cstdint>
#include <string>
#include <vector>

#include "assets/look_jobs.h"
#include "assets/m2/m2_models.h"
#include "assets/m2/race_images.h"

namespace hailstone::assets {

struct ItemImage {
    std::string model;               // as the first row names it
    std::string texture;             // as the first row names it; empty: the model's own
    std::vector<ItemDbcEntry> rows;  // every row of this look, in the order given; the first names the picture
    std::string file;                // "images/19019.jpg", relative to the item-images folder
};

// The kind of item a row is, as index.html heads its section: "One-handed swords", "Shields" ...; another class's
// "Class 9, subclass 2".
std::string item_kind_name(std::uint32_t item_class, std::uint32_t subclass);

// The looks of `rows`, by kind of item (their first row's class, then subclass), then by model and texture (any case).
std::vector<ItemImage> item_images(const std::vector<ItemDbcEntry>& rows);

// The picture's comment: "itemdbc: ...", "model: ...", "texture: ..." when it has one, "display: ..." (each once),
// "kind: ...", "glows: ..." (each glow model of its rows, once; not drawn) when any. With `names`, a file named by
// number has its listed name after it, as race_image_comment's.
std::string item_image_comment(const ItemImage& image, const ListedNames* names = nullptr);

// The viewer's jobs: each look's first row (an item: job), its file and comment.
std::vector<LookJob> item_image_jobs(const std::vector<ItemImage>& images, const ListedNames* names = nullptr);

// item-images/index.html: every picture by kind of item, its rows, model and texture under it, a box a kind to show
// or hide it, and a search box (which finds the listed names too); a picture not drawn yet says so.
std::string item_images_index(const std::vector<ItemImage>& images, const ListedNames* names = nullptr);

} // namespace hailstone::assets
