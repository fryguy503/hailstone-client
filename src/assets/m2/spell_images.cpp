#include "assets/m2/spell_images.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <utility>

#include "assets/m2/images_page.h"
#include "core/ascii_case.h"

namespace hailstone::assets {

namespace {

// The kits a picture plays, in the order its comment lists them; the channel kit is never played (m2_effects.h).
constexpr std::array<SpellKit, 7> kDrawnKits = {SpellKit::Precast,      SpellKit::Cast,  SpellKit::CasterImpact,
                                                SpellKit::Missile,      SpellKit::Impact, SpellKit::TargetImpact,
                                                SpellKit::State};

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = ascii_lower(c);
    return out;
}

std::string number_text(float v) {
    char s[32];
    std::snprintf(s, sizeof s, "%g", static_cast<double>(v));
    return s;
}

// What a look draws, any case: its drawn kits' models, where and how big; empty when it draws nothing.
std::string drawn_key(const SpellVisualLook& look) {
    std::string key;
    for (const SpellKit k : kDrawnKits)
        for (const SpellModel& m : look.kit(k).models) {
            key += std::to_string(static_cast<int>(k)) + "|" + lowered(m.m2model) + "|" +
                   std::to_string(static_cast<int>(m.point)) + "|" + std::to_string(m.attach) + "|" +
                   number_text(m.scale) + "|" + number_text(m.offset.x) + " " + number_text(m.offset.y) + " " +
                   number_text(m.offset.z) + "|" + number_text(m.turn) + "|" + number_text(m.pitch) + "\n";
        }
    return key;
}

std::string lead_name(const SpellImage& image) {
    if (image.rows.empty() || image.rows.front().spells.empty()) return {};
    return image.rows.front().spells.front().first;
}

std::string visuals_text(const SpellImage& image) {
    std::string out;
    for (const SpellLookEntry& e : image.rows) out += (out.empty() ? "" : ", ") + std::to_string(e.visual);
    return out;
}

// The first look's spells as spell_visuals.txt's comment gives them: "Fireball (133, 143, 145, 3140, ...), ...".
std::string spells_text(const SpellImage& image) {
    if (image.rows.empty()) return {};
    const auto& spells = image.rows.front().spells;
    std::string out;
    std::size_t shown = 0;
    for (const auto& [name, ids] : spells) {
        if (shown == 6) {
            out += ", ... (" + std::to_string(spells.size() - shown) + " more)";
            break;
        }
        out += (shown++ == 0 ? "" : ", ") + (name.empty() ? std::string("(no name)") : name) + " (";
        for (std::size_t i = 0; i < ids.size() && i < 4; ++i) out += (i == 0 ? "" : ", ") + std::to_string(ids[i]);
        out += ids.size() > 4 ? ", ...)" : ")";
    }
    return out;
}

// A kit's models: "Spells\Fire_Cast_Hand.m2 (lefthand, righthand)", each model once with its places and size.
std::string kit_text(const SpellKitLook& kit, const ListedNames* names) {
    std::vector<std::pair<std::string, std::vector<std::string>>> models; // model -> its places
    for (const SpellModel& m : kit.models) {
        const std::string listed = listed_name(names, m.m2model);
        const std::string model = listed.empty() ? m.m2model : m.m2model + " (" + listed + ")";
        std::string where(spell_point_name(m.point));
        if (m.scale != 1.0f) where += " scale " + number_text(m.scale);
        auto it = std::find_if(models.begin(), models.end(), [&](const auto& x) { return x.first == model; });
        if (it == models.end()) it = models.insert(models.end(), {model, {}});
        if (std::find(it->second.begin(), it->second.end(), where) == it->second.end()) it->second.push_back(where);
    }
    std::string out;
    for (const auto& [model, places] : models) {
        out += (out.empty() ? "" : ", ") + model + " (";
        for (std::size_t i = 0; i < places.size(); ++i) out += (i == 0 ? "" : ", ") + places[i];
        out += ")";
    }
    return out;
}

std::string initial_of(const SpellImage& image) {
    const std::string name = lead_name(image);
    if (name.empty()) return "No name";
    const char c = ascii_lower(name.front());
    return c >= 'a' && c <= 'z' ? std::string(1, static_cast<char>(c - 'a' + 'A')) : std::string("#");
}

} // namespace

std::vector<SpellImage> spell_images(const std::vector<SpellLookEntry>& entries) {
    std::vector<SpellImage> out;
    std::map<std::string, std::size_t> where; // drawn_key -> its picture
    for (const SpellLookEntry& e : entries) {
        const std::string key = drawn_key(e.look);
        if (key.empty()) continue;
        if (const auto it = where.find(key); it != where.end()) {
            out[it->second].rows.push_back(e);
            continue;
        }
        where.emplace(key, out.size());
        out.push_back(SpellImage{{e}, "images/" + std::to_string(e.visual) + ".jpg"});
    }
    std::stable_sort(out.begin(), out.end(), [](const SpellImage& a, const SpellImage& b) {
        const std::string x = lowered(lead_name(a)), y = lowered(lead_name(b));
        if (x.empty() != y.empty()) return y.empty(); // the looks of no named spell last
        if (x != y) return x < y;
        return a.rows.front().visual < b.rows.front().visual;
    });
    return out;
}

std::vector<SpellLookEntry> looks_of_spells(const std::vector<SpellLookEntry>& entries, const std::set<std::int32_t>& spells) {
    std::vector<SpellLookEntry> out;
    for (const SpellLookEntry& e : entries)
        for (const auto& [name, ids] : e.spells)
            if (std::any_of(ids.begin(), ids.end(), [&](std::int32_t id) { return spells.count(id) != 0; })) {
                out.push_back(e);
                break;
            }
    return out;
}

std::string spell_image_comment(const SpellImage& image, const ListedNames* names) {
    std::string out = "spell_visual: " + visuals_text(image) + "\n";
    if (const std::string spells = spells_text(image); !spells.empty()) out += "spells: " + spells + "\n";
    if (!image.rows.empty()) {
        const SpellVisualLook& look = image.rows.front().look;
        for (const SpellKit k : kDrawnKits)
            if (const std::string models = kit_text(look.kit(k), names); !models.empty())
                out += std::string(spell_kit_name(k)) + ": " + models + "\n";
        if (const std::string models = kit_text(look.kit(SpellKit::Channel), names); !models.empty())
            out += "channel (not drawn): " + models + "\n";
    }
    out += "drawn by Hailstone (m2spells --images, hailstone --model-batch): cast, missile, landing";
    return out;
}

std::vector<LookJob> spell_image_jobs(const std::vector<SpellImage>& images, const ListedNames* names) {
    std::vector<LookJob> jobs;
    jobs.reserve(images.size());
    for (const SpellImage& image : images)
        if (!image.rows.empty())
            jobs.push_back(
                LookJob{image.rows.front().visual, image.file, spell_image_comment(image, names), LookKind::Spell});
    return jobs;
}

std::string spell_images_index(const std::vector<SpellImage>& images, const ListedNames* names) {
    std::vector<ImageSection> sections;
    for (const SpellImage& image : images) {
        if (image.rows.empty()) continue;
        const std::string initial = initial_of(image);
        if (sections.empty() || sections.back().heading != initial) sections.push_back(ImageSection{initial, {}});
        ImageCard card;
        card.file = image.file;
        card.video = image.file.substr(0, image.file.rfind('.')) + ".webm";
        card.title = "spell_visual " + visuals_text(image);
        std::string find = card.title;
        if (const std::string spells = spells_text(image); !spells.empty()) {
            card.lines.push_back(spells);
            find += " " + spells;
        }
        const SpellVisualLook& look = image.rows.front().look;
        for (const SpellKit k : kDrawnKits)
            if (const std::string models = kit_text(look.kit(k), names); !models.empty()) {
                card.lines.push_back(std::string(spell_kit_name(k)) + " " + models);
                find += " " + models;
            }
        card.find = lowered(find);
        sections.back().cards.push_back(std::move(card));
    }
    return images_page("Spell images", "Find by spell, spell_visual or model", sections, false, 3);
}

} // namespace hailstone::assets
