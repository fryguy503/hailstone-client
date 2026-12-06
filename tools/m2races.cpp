// m2races [--locale LOCALE] ARCHIVES OUT_FOLDER
// m2races [--locale LOCALE] ARCHIVES find TEXT
// Writes OUT_FOLDER/race_visuals.txt (docs/m2-models.md "Creature models"): each creature model of the archive folder
// with notes for choosing it (the animations it has, its size, the EQ animations it lacks and what plays instead, its
// points, its own particles, its parts hidden at the stand), then its CreatureDisplayInfo rows, those
// that look the same (scale, geosets and skins) on one line. The player races' models (Character\...) are left
// out: their rows are NPCs dressed by other tables, not creatures. ARCHIVES is an archive folder, searched as a
// pack's m2/assets.txt mpq is (assets/mpq/mpq_archive_set.h). The file is written anew each time; it is a list to
// read, not read by the client. When OUT_FOLDER has no eq_race_model_overrides.txt, a starting one is written (its
// keys and an example, commented out). Files already there are kept. Nothing is written into ARCHIVES.
// find: lists the rows of the creature models whose name holds TEXT (any case), folded as above.

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <glm/glm.hpp>

#include "assets/m2/m2.h"
#include "assets/m2/m2_creatures.h"
#include "assets/mpq/mpq_archive_set.h"
#include "core/path_utf8.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

int usage() {
    std::fprintf(stderr, "usage: m2races [--locale LOCALE] ARCHIVES OUT_FOLDER\n"
                         "       m2races [--locale LOCALE] ARCHIVES find TEXT\n");
    return 2;
}

bool same_folder(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::error_code ec;
    return std::filesystem::equivalent(a, b, ec);
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string file_part(std::string_view path) {
    const auto slash = path.find_last_of('\\');
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

// The player races' models, whose rows are NPCs (a face, hair and gear from other tables), not creatures.
bool character_model(std::string_view model) { return lower(model).starts_with("character\\"); }

// A row's look: its scale, geosets and skins (their file names without the folder and .blp).
std::string look_of(const CreatureLook& l) {
    char head[32];
    std::snprintf(head, sizeof head, "scale %.2f", static_cast<double>(l.scale));
    std::string line = head;
    if (l.geosets) {
        char g[32];
        std::snprintf(g, sizeof g, "  geosets 0x%x", l.geosets);
        line += g;
    }
    std::string skins;
    for (const std::string& s : l.skins) {
        if (s.empty()) continue;
        std::string name = file_part(s);
        if (lower(name).ends_with(".blp")) name.resize(name.size() - 4);
        skins += (skins.empty() ? "" : ", ") + name;
    }
    if (!skins.empty()) line += "  skins " + skins;
    return line;
}

// A model's rows, those of the same look on one line ("creaturedisplay 161, 4210  scale 1.00  skins ..."), the looks
// in the order of their first row.
std::vector<std::string> folded_lines(const std::vector<CreatureLook>& looks) {
    std::vector<std::pair<std::string, std::string>> out; // look, its rows
    for (const CreatureLook& l : looks) {
        const std::string look = look_of(l);
        auto it = std::find_if(out.begin(), out.end(), [&](const auto& o) { return o.first == look; });
        if (it == out.end()) it = out.insert(out.end(), {look, "creaturedisplay "});
        else it->second += ", ";
        it->second += std::to_string(l.display);
    }
    std::vector<std::string> lines;
    for (const auto& [look, rows] : out) lines.push_back(rows + "  " + look);
    return lines;
}

// Model names in order whatever their case ("CREATURE\\..." among "Creature\\...").
struct NoCase {
    bool operator()(const std::string& a, const std::string& b) const { return lower(a) < lower(b); }
};
using ByModel = std::map<std::string, std::vector<CreatureLook>, NoCase>;

// The creature models' rows, by model in name order.
ByModel creatures(const CreatureDbcTables& tables) {
    ByModel by_model;
    for (CreatureLook& l : tables.looks())
        if (!character_model(l.model)) by_model[l.model].push_back(std::move(l));
    return by_model;
}

// The comment lines under a model's name: the animations it has (by AnimationData name, each once), then what helps
// choose it: its size, which of EQ's main animations it lacks and what plays instead, where EQ's items, the nameplate
// and spell effects go on it, its own particles, and its parts hidden at the stand (shown only in other animations).
// One line saying why when it cannot be read.
std::vector<std::string> model_notes(const MpqArchiveSet& archives, const std::string& model,
                                     const AnimationTable& names) {
    std::optional<std::vector<std::byte>> bytes;
    try {
        bytes = archives.read(model);
    } catch (const std::exception&) {
        return {"(cannot be read)"};
    }
    if (!bytes) return {"(not in the archive folder)"};
    auto m = read_m2(*bytes);
    if (!m) return {"(not read)"};
    std::vector<std::string> out;

    std::set<std::uint32_t> ids;
    std::string all;
    for (const M2Sequence& s : m->sequences) {
        if (!ids.insert(s.id).second) continue;
        const AnimationRow* row = names.row(s.id);
        all += (all.empty() ? "" : ", ") + (row ? row->name : std::to_string(s.id));
    }
    out.push_back(all.empty() ? "no animations" : all);

    // Its size: its vertices' at rest (the file's box is looser, made for culling).
    glm::vec3 lo(0.0f), hi(0.0f);
    if (!m->vertices.empty()) {
        lo = hi = m->vertices.front().position;
        for (const M2Vertex& v : m->vertices) {
            lo = glm::min(lo, v.position);
            hi = glm::max(hi, v.position);
        }
    }
    char size[160];
    std::snprintf(size, sizeof size, "height %.2f, length %.2f: about %.1f tall in EQ at scale 1 (an EQ human is 6), "
                  "before EQ's own size for the spawn", static_cast<double>(hi.z - lo.z),
                  static_cast<double>(hi.x - lo.x), static_cast<double>((hi.z - lo.z) * kM2ToEqScale));
    out.emplace_back(size);

    // EQ's main animations: those it lacks, and what plays (its AnimationData fallback, else EQ's own).
    static constexpr std::pair<const char*, const char*> kMain[] = {
        {"stand", "STND"}, {"walk", "WALK"}, {"run", "NRUN"},   {"attack", "SLPR"}, {"kick", "KICK"},
        {"hit", "FLCH"},   {"death", "CRMP"}, {"cast", "GCST"}, {"sit", "NSIT"},    {"swim", "SWIM"},
        {"jump", "JMPA"},
    };
    std::string lacks;
    for (const auto& [what, tag] : kMain) {
        std::string_view name;
        for (const CreatureAnimation& a : creature_animations())
            if (a.tag == tag) name = a.name;
        const auto id = names.id_of(name);
        const auto chosen = id ? m2_choose_sequence(*m, *id, 0, names) : std::nullopt;
        if (chosen && !chosen->fell_back) continue;
        std::string plays = "EQ's own fallback";
        if (chosen && !chosen->last_resort) {
            const AnimationRow* row = names.row(chosen->id);
            plays = row ? row->name : std::to_string(chosen->id);
            if (chosen->mode == 1) plays += " backwards";
        }
        lacks += (lacks.empty() ? "" : "; ") + std::string(what) + " (" + std::string(name) + ") plays " + plays;
    }
    out.push_back(lacks.empty() ? "has each of EQ's main animations"
                                : "lacks " + lacks);

    // Where EQ's items, the nameplate and spell effects go.
    std::string hands;
    for (const auto& [id, what] : {std::pair{1u, "right hand"}, std::pair{2u, "left hand"}, std::pair{0u, "shield"}})
        if (m2_attachment(*m, id)) hands += (hands.empty() ? "" : ", ") + std::string(what);
    std::string points;
    for (const auto& [id, what] : {std::pair{20u, "head"}, std::pair{34u, "chest"}, std::pair{19u, "feet"},
                                   std::pair{21u, "left hand"}, std::pair{22u, "right hand"}, std::pair{17u, "mouth"}})
        if (m2_attachment(*m, id)) points += (points.empty() ? "" : ", ") + std::string(what);
    out.push_back((hands.empty() ? std::string("holds no EQ items (no hand points)") : "holds EQ items at: " + hands) +
                  "; nameplate " + (m2_attachment(*m, 18) ? "at its point" : "at EQ's height") + "; spell effects " +
                  (points.empty() ? std::string("at the feet") : "at: " + points));

    if (!m->particle_emitters.empty() || !m->ribbons.empty())
        out.push_back(std::to_string(m->particle_emitters.size()) + " particle emitters, " +
                      std::to_string(m->ribbons.size()) + " ribbons of its own");

    // Parts unseen all through the stand, by the animations they are seen in: a death's bats, a spell's glow. A spawn
    // shows them while it plays one of those (AnimationClip::part_looks); one EQ never plays leaves them hidden.
    const auto stand_id = names.id_of("Stand");
    const auto stand = stand_id ? m2_choose_sequence(*m, *stand_id, 0, names) : std::nullopt;
    std::optional<std::vector<std::byte>> skin_bytes;
    try {
        skin_bytes = archives.read(m2_skin_name(model));
    } catch (const std::exception&) {
    }
    const auto skin = skin_bytes ? read_m2_skin(*skin_bytes) : std::nullopt;
    if (stand && skin) {
        for (std::size_t q = 0; m->animation_error.empty() && q < m->sequences.size(); ++q) {
            const M2Sequence& s = m->sequences[q];
            if (s.alias() || s.in_model()) continue;
            try {
                if (const auto anim = archives.read(m2_anim_name(model, s))) read_m2_anim(*m, q, *anim);
            } catch (const std::exception&) {
            }
        }
        std::map<std::string, std::set<std::uint16_t>> by_where; // where it is seen -> its parts
        for (const M2Skin::Batch& b : skin->batches) {
            if (m2_batch_seen(*m, b, stand->index)) continue;
            std::set<std::string> where;
            std::string seen;
            std::size_t more = 0;
            for (std::size_t q = 0; q < m->sequences.size(); ++q) {
                if (!m2_batch_seen(*m, b, q)) continue;
                const M2Sequence& s = m->sequences[q];
                const AnimationRow* row = names.row(s.id);
                std::string name = row ? row->name : std::to_string(s.id);
                if (s.variation) name += " " + std::to_string(s.variation); // "Stand 2": a fidget, not the stand
                if (!where.insert(name).second) continue;
                if (where.size() <= 6) seen += (seen.empty() ? "" : ", ") + name;
                else ++more;
            }
            if (more) seen += " and " + std::to_string(more) + " more";
            by_where[seen.empty() ? "no animation" : seen].insert(b.section);
        }
        std::string hidden;
        for (const auto& [where, parts] : by_where)
            hidden += (hidden.empty() ? "" : "; ") + std::to_string(parts.size()) +
                      (parts.size() == 1 ? " part" : " parts") + " seen in " + where;
        if (!hidden.empty()) out.push_back("hidden at the stand: " + hidden);
    }
    return out;
}

int find(const CreatureDbcTables& tables, std::string_view text) {
    const std::string want = lower(text);
    std::size_t found = 0;
    for (const auto& [model, looks] : creatures(tables)) {
        if (lower(model).find(want) == std::string::npos) continue;
        ++found;
        for (const std::string& line : folded_lines(looks)) std::printf("%-50s %s\n", model.c_str(), line.c_str());
    }
    if (found == 0) std::printf("no model's name holds \"%s\"\n", std::string(text).c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string_view> args(argv + 1, argv + argc);
    std::string locale;
    if (args.size() >= 2 && args[0] == "--locale") {
        locale = args[1];
        args.erase(args.begin(), args.begin() + 2);
    }
    const bool finding = args.size() == 3 && args[1] == "find";
    if (args.size() != 2 && !finding) return usage();
    const std::filesystem::path archives_path{std::u8string(args[0].begin(), args[0].end())};
    try {
        const auto archives = MpqArchiveSet::open(archives_path, locale);
        std::vector<std::string> problems;
        const CreatureDbcTables tables = CreatureDbcTables::read(*archives, &problems);
        for (const std::string& p : problems) std::fprintf(stderr, "m2races: %s\n", p.c_str());
        if (finding) return find(tables, args[2]);

        const std::filesystem::path out_folder{std::u8string(args[1].begin(), args[1].end())};
        // The player's archive folder is read-only to Hailstone: never write the files there.
        if (same_folder(out_folder, archives_path) || same_folder(out_folder, archives->data_folder())) {
            std::fprintf(stderr, "m2races: OUT_FOLDER is the archive folder; name another\n");
            return 1;
        }
        std::filesystem::create_directories(out_folder);

        const auto by_model = creatures(tables);
        std::string text =
            "# race_visuals.txt: the archive folder's creatures (CreatureDisplayInfo rows), written by m2races.\n"
            "# Each model with the animations it has, then the rows that draw it, those that look the same on one\n"
            "# line (they differ only in sounds, blood, portrait and the like): give a race any one of them in\n"
            "# eq_race_model_overrides.txt (creaturedisplay = <n>). The player races' models (Character\\...) are\n"
            "# left out. Not read by the client; written anew each time.\n";
        std::size_t rows = 0, lines = 0;
        for (const auto& [model, looks] : by_model) {
            text += "\n# " + model + "\n";
            for (const std::string& note : model_notes(*archives, model, tables.animations()))
                text += "#   " + note + "\n";
            for (const std::string& line : folded_lines(looks)) {
                text += line + "\n";
                ++lines;
            }
            rows += looks.size();
        }
        const std::filesystem::path out = out_folder / "race_visuals.txt";
        std::ofstream file(out, std::ios::binary | std::ios::trunc);
        file << text;
        if (!file) {
            std::fprintf(stderr, "m2races: %s cannot be written\n", path_utf8(out).c_str());
            return 1;
        }
        std::printf("%s: %zu rows of %zu creature models, in %zu looks\n", path_utf8(out).c_str(), rows,
                    by_model.size(), lines);

        const std::filesystem::path overrides = out_folder / "eq_race_model_overrides.txt";
        std::error_code ec;
        if (!std::filesystem::exists(overrides, ec)) {
            std::ofstream o(overrides, std::ios::binary);
            o << eq_race_model_overrides_template();
            if (!o) {
                std::fprintf(stderr, "m2races: %s cannot be written\n", path_utf8(overrides).c_str());
                return 1;
            }
            std::printf("%s: a starting one\n", path_utf8(overrides).c_str());
        }
        return problems.empty() ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "m2races: %s\n", e.what());
        return 1;
    }
}
