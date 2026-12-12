#include "assets/m2/race_images.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <tuple>

#include "assets/file_ids.h"
#include "assets/m2/images_page.h"
#include "core/ascii_case.h"

namespace hailstone::assets {

namespace {

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = ascii_lower(c);
    return out;
}

// A skin's file name without its folder and .blp, as race_visuals.txt shows it.
std::string skin_name(std::string_view file) {
    const auto slash = file.find_last_of("\\/");
    std::string name(slash == std::string_view::npos ? file : file.substr(slash + 1));
    if (lowered(name).ends_with(".blp")) name.resize(name.size() - 4);
    return name;
}

std::string scale_text(float scale) {
    char s[32];
    std::snprintf(s, sizeof s, "%.2f", static_cast<double>(scale));
    return s;
}

// A skin as race_visuals.txt shows it, and its listed name's stem after it when it has one.
std::string skins_text(const CreatureLook& l, const ListedNames* names = nullptr) {
    std::string out;
    for (const std::string& s : l.skins) {
        if (s.empty()) continue;
        out += (out.empty() ? "" : ", ") + skin_name(s);
        if (const std::string listed = listed_name(names, s); !listed.empty()) out += " (" + skin_name(listed) + ")";
    }
    return out;
}

// The model as its rows name it, and its listed name after it when it has one.
std::string model_text(const std::string& model, const ListedNames* names) {
    const std::string listed = listed_name(names, model);
    return listed.empty() ? model : model + " (" + listed + ")";
}

// A row's geosets as race_visuals.txt shows them: a 3.3.5 row's four bits a group ("0x21"), a newer row's variants
// ("103 202"); empty for none.
std::string geosets_text(const CreatureLook& l) {
    if (!l.geoset_ids.empty()) {
        std::string out;
        for (const std::uint16_t id : l.geoset_ids) out += (out.empty() ? "" : " ") + std::to_string(id);
        return out;
    }
    if (!l.geosets) return {};
    char g[32];
    std::snprintf(g, sizeof g, "0x%x", l.geosets);
    return g;
}

std::string displays_text(const RaceImage& image) {
    std::string out;
    for (const CreatureLook& l : image.rows) out += (out.empty() ? "" : ", ") + std::to_string(l.display);
    return out;
}

// Each scale the rows give, once, in their order.
std::string scales_text(const RaceImage& image) {
    std::vector<std::string> seen;
    for (const CreatureLook& l : image.rows) {
        std::string s = scale_text(l.scale);
        if (std::find(seen.begin(), seen.end(), s) == seen.end()) seen.push_back(std::move(s));
    }
    std::string out;
    for (const std::string& s : seen) out += (out.empty() ? "" : ", ") + s;
    return out;
}

} // namespace

std::string listed_name(const ListedNames* names, std::string_view file) {
    if (!names) return {};
    const auto id = file_id_of(file);
    if (!id) return {};
    const auto it = names->find(*id);
    return it == names->end() ? std::string() : it->second;
}

std::vector<RaceImage> race_images(const std::vector<CreatureLook>& rows) {
    // By model (any case), then its looks in the order of their first rows.
    std::map<std::string, std::vector<RaceImage>> by_model;
    // (model, skins, geosets), any case -> its index among its model's looks.
    std::map<std::tuple<std::string, std::array<std::string, 3>, std::uint32_t, std::vector<std::uint16_t>>, std::size_t>
        where;
    for (const CreatureLook& l : without_character_npcs(rows)) {
        const std::string model = lowered(l.model);
        std::array<std::string, 3> skins;
        for (std::size_t i = 0; i < skins.size(); ++i) skins[i] = lowered(l.skins[i]);
        const auto key = std::make_tuple(model, skins, l.geosets, l.geoset_ids);
        auto& looks = by_model[model];
        if (const auto it = where.find(key); it != where.end()) {
            looks[it->second].rows.push_back(l);
            continue;
        }
        where.emplace(key, looks.size());
        looks.push_back(RaceImage{l.model, {l}, "images/" + std::to_string(l.display) + ".jpg"});
    }
    std::vector<RaceImage> out;
    for (auto& [model, looks] : by_model)
        for (RaceImage& image : looks) out.push_back(std::move(image));
    return out;
}

std::string race_image_comment(const RaceImage& image, const ListedNames* names) {
    std::string out = "creaturedisplay: " + displays_text(image) + "\n";
    out += "model: " + model_text(image.model, names) + "\n";
    out += "scale: " + scales_text(image) + "\n";
    if (!image.rows.empty()) {
        if (const std::string skins = skins_text(image.rows.front(), names); !skins.empty())
            out += "skins: " + skins + "\n";
        if (const std::string g = geosets_text(image.rows.front()); !g.empty()) out += "geosets: " + g + "\n";
    }
    out += "drawn by Hailstone (m2races --images, hailstone --model-batch)";
    return out;
}

std::vector<LookJob> race_image_jobs(const std::vector<RaceImage>& images, const ListedNames* names) {
    std::vector<LookJob> jobs;
    jobs.reserve(images.size());
    for (const RaceImage& image : images)
        if (!image.rows.empty())
            jobs.push_back(LookJob{image.rows.front().display, image.file, race_image_comment(image, names)});
    return jobs;
}

std::string race_images_index(const std::vector<RaceImage>& images, const ListedNames* names) {
    std::vector<ImageSection> sections;
    std::size_t at = 0;
    while (at < images.size()) {
        const std::string model = lowered(images[at].model);
        ImageSection section{model_text(images[at].model, names), {}};
        for (; at < images.size() && lowered(images[at].model) == model; ++at) {
            const RaceImage& image = images[at];
            if (image.rows.empty()) continue;
            const std::string rows = displays_text(image);
            const std::string skins = skins_text(image.rows.front(), names);
            ImageCard card;
            card.file = image.file;
            card.title = "creaturedisplay " + rows;
            card.lines.push_back("scale " + scales_text(image));
            if (!skins.empty()) card.lines.push_back("skins " + skins);
            if (const std::string g = geosets_text(image.rows.front()); !g.empty()) card.lines.push_back("geosets " + g);
            card.find = lowered(model_text(image.model, names) + " " + rows + " " + skins + " " + scales_text(image));
            section.cards.push_back(std::move(card));
        }
        sections.push_back(std::move(section));
    }
    return images_page("Race images", "Find by model, row, skin or scale", sections);
}

} // namespace hailstone::assets
