#include "assets/m2/item_images.h"

#include <algorithm>
#include <array>
#include <map>
#include <tuple>
#include <utility>

#include "assets/m2/images_page.h"
#include "core/ascii_case.h"

namespace hailstone::assets {

namespace {

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = ascii_lower(c);
    return out;
}

// A file as its rows name it, and its listed name after it when it has one.
std::string file_text(const std::string& file, const ListedNames* names) {
    const std::string listed = listed_name(names, file);
    return listed.empty() ? file : file + " (" + listed + ")";
}

// Each of `values` once, in their order, between commas.
std::string once_each(const std::vector<std::string>& values) {
    std::vector<std::string> seen;
    for (const std::string& v : values)
        if (!v.empty() && std::find(seen.begin(), seen.end(), v) == seen.end()) seen.push_back(v);
    std::string out;
    for (const std::string& s : seen) out += (out.empty() ? "" : ", ") + s;
    return out;
}

std::string rows_text(const ItemImage& image) {
    std::string out;
    for (const ItemDbcEntry& e : image.rows) out += (out.empty() ? "" : ", ") + std::to_string(e.itemdbc);
    return out;
}

std::string displays_text(const ItemImage& image) {
    std::vector<std::string> displays;
    for (const ItemDbcEntry& e : image.rows) displays.push_back(std::to_string(e.display));
    return once_each(displays);
}

std::string glows_text(const ItemImage& image, const ListedNames* names) {
    std::vector<std::string> glows;
    for (const ItemDbcEntry& e : image.rows)
        for (const ItemGlowSlot& slot : e.look.effects)
            if (!slot.m2model.empty() && slot.m2model != "none") glows.push_back(file_text(slot.m2model, names));
    return once_each(glows);
}

std::string kind_text(const ItemImage& image) {
    return image.rows.empty() ? std::string() : item_kind_name(image.rows.front().item_class, image.rows.front().subclass);
}

} // namespace

std::string item_kind_name(std::uint32_t item_class, std::uint32_t subclass) {
    // Item.dbc's classes and subclasses (ItemClass.dbc, ItemSubClass.dbc): 2 weapons, 4 armour.
    static constexpr std::array<const char*, 21> kWeapons{
        "One-handed axes", "Two-handed axes", "Bows",          "Guns",           "One-handed maces",
        "Two-handed maces", "Polearms",       "One-handed swords", "Two-handed swords", "Warglaives",
        "Staves",          "Bear claws",      "Cat claws",     "Fist weapons",   "Miscellaneous weapons",
        "Daggers",         "Thrown",          "Spears",        "Crossbows",      "Wands",
        "Fishing poles"};
    if (item_class == 2 && subclass < kWeapons.size()) return kWeapons[subclass];
    if (item_class == 4 && subclass == 0) return "Held in the off hand";
    if (item_class == 4 && subclass == 6) return "Shields";
    return "Class " + std::to_string(item_class) + ", subclass " + std::to_string(subclass);
}

std::vector<ItemImage> item_images(const std::vector<ItemDbcEntry>& rows) {
    std::vector<ItemImage> out;
    std::map<std::pair<std::string, std::string>, std::size_t> where; // (model, texture), any case -> its look
    for (const ItemDbcEntry& e : rows) {
        if (e.look.m2model.empty()) continue;
        const auto key = std::make_pair(lowered(e.look.m2model), lowered(e.look.m2texture));
        if (const auto it = where.find(key); it != where.end()) {
            out[it->second].rows.push_back(e);
            continue;
        }
        where.emplace(key, out.size());
        out.push_back(ItemImage{e.look.m2model, e.look.m2texture, {e}, "images/" + std::to_string(e.itemdbc) + ".jpg"});
    }
    auto order = [](const ItemImage& i) {
        const ItemDbcEntry& f = i.rows.front();
        return std::make_tuple(f.item_class, f.subclass, lowered(i.model), lowered(i.texture));
    };
    std::stable_sort(out.begin(), out.end(), [&](const ItemImage& a, const ItemImage& b) { return order(a) < order(b); });
    return out;
}

std::string item_image_comment(const ItemImage& image, const ListedNames* names) {
    std::string out = "itemdbc: " + rows_text(image) + "\n";
    out += "model: " + file_text(image.model, names) + "\n";
    if (!image.texture.empty()) out += "texture: " + file_text(image.texture, names) + "\n";
    out += "display: " + displays_text(image) + "\n";
    out += "kind: " + kind_text(image) + "\n";
    if (const std::string glows = glows_text(image, names); !glows.empty()) out += "glows (not drawn): " + glows + "\n";
    out += "drawn by Hailstone (m2items --images, hailstone --model-batch)";
    return out;
}

std::vector<LookJob> item_image_jobs(const std::vector<ItemImage>& images, const ListedNames* names) {
    std::vector<LookJob> jobs;
    jobs.reserve(images.size());
    for (const ItemImage& image : images)
        if (!image.rows.empty())
            jobs.push_back(
                LookJob{image.rows.front().itemdbc, image.file, item_image_comment(image, names), LookKind::Item});
    return jobs;
}

std::string item_images_index(const std::vector<ItemImage>& images, const ListedNames* names) {
    std::vector<ImageSection> sections;
    for (const ItemImage& image : images) {
        if (image.rows.empty()) continue;
        const std::string kind = kind_text(image);
        if (sections.empty() || sections.back().heading != kind) sections.push_back(ImageSection{kind, {}});
        ImageCard card;
        card.file = image.file;
        card.title = "itemdbc " + rows_text(image);
        card.lines.push_back(file_text(image.model, names));
        if (!image.texture.empty()) card.lines.push_back("texture " + file_text(image.texture, names));
        card.lines.push_back("display " + displays_text(image));
        const std::string glows = glows_text(image, names);
        if (!glows.empty()) card.lines.push_back("glows " + glows);
        card.find = lowered(kind + " " + card.title + " " + file_text(image.model, names) + " " +
                            file_text(image.texture, names) + " " + displays_text(image) + " " + glows);
        sections.back().cards.push_back(std::move(card));
    }
    return images_page("Item images", "Find by model, item row, texture, display or kind", sections, true);
}

} // namespace hailstone::assets
