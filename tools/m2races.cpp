// m2races [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] [--dbdef FOLDER] [--listfile LISTFILE]
//         [--mappings] [--images] ARCHIVES OUT_FOLDER
// m2races [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] ARCHIVES find TEXT
// --casc: a local CASC install searched after the archives, as a pack's casc is (nothing is written into it); ARCHIVES
// may then be - (the install alone: its DB2 tables, with --dbdef's definitions, else the shipped m2/db2/dbdef/).
// When OUT_FOLDER has no eq_race_model_mappings.txt (or with --mappings, anew), it is written from the archive folder's
// AnimationData: EQ's animation tags and their AnimationData ids (docs/m2-models.md "Animation mappings"), for a pack
// whose creatures come from an install, whose table has no names. Without AnimationData names it is not written.
// Writes OUT_FOLDER/race_visuals.txt (docs/m2-models.md "Creature models"): each creature model of the archive folder
// with notes for choosing it (the animations it has, its size, the EQ animations it lacks and what plays instead, its
// points, its own particles, its parts hidden at the stand), then its CreatureDisplayInfo rows, those
// that look the same (scale, geosets and skins) on one line. The player races' NPCs are left out (character_npc:
// rows CreatureDisplayInfoExtra dresses, or of a Character\... model), not being creatures. ARCHIVES is an archive folder, searched as a
// pack's m2/assets.txt mpq is (assets/mpq/mpq_archive_set.h). The file is written anew each time; it is a list to
// read, not read by the client. When OUT_FOLDER has no eq_race_model_overrides.txt, a starting one is written (its
// keys and an example, commented out). Files already there are kept. Nothing is written into ARCHIVES.
// A model whose replaceable textures (skin1 to skin3) some of its rows leave unnamed gets the .blp files of its folder
// listed under it, to give with skin1 to skin3 = <file> (docs/m2-models.md "Creature models"). A model named by number
// ("retail\\centaur\\4036647.m2") has its folder's files by number too, named in no archive: LISTFILE (a listfile
// of numbers and names, "4036659;creature/centaur2_male/centaur2_male_body_1.blp") gives its folder and theirs.
// --images: also writes OUT_FOLDER/race-images/ (docs/m2-models.md "Race images"): jobs.txt, a picture to draw for each
// look (a model with its skins and geosets; rows differing only in scale share one, named for the first), and
// index.html, the pictures by model with a search. The pictures themselves are drawn into race-images/images/ by
// the client: hailstone --textures <pack> --model-batch OUT_FOLDER/race-images/jobs.txt (the command is printed).
// With --listfile, the models and skins named by number also carry their listed names in race_visuals.txt and, with
// --images, in the pictures' comments and index.html (whose search finds them).
// find: lists the rows of the creature models whose name holds TEXT (any case), folded as above.

#include <algorithm>
#include <array>
#include <iterator>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <vector>

#include <glm/glm.hpp>

#include "assets/file_ids.h"
#include "assets/m2/m2.h"
#include "assets/m2/m2_creatures.h"
#include "assets/m2/race_images.h"
#include "assets/mpq/mpq_archive_set.h"
#include "core/path_utf8.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

int usage() {
    std::fprintf(stderr, "usage: m2races [--locale LOCALE] [--casc INSTALL [--casc-product NAME]]\n"
                         "               [--dbdef FOLDER] [--listfile LISTFILE] [--mappings] [--images]\n"
                         "               ARCHIVES OUT_FOLDER\n"
                         "       m2races [--locale LOCALE] [--casc INSTALL [--casc-product NAME]]\n"
                         "               ARCHIVES find TEXT\n");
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


// A row's look: its scale, geosets and skins (their file names without the folder and .blp).
// A listed name with '\\' between folders, as file_part splits it.
std::string listed_slashes(std::string name) {
    for (char& c : name)
        if (c == '/') c = '\\';
    return name;
}

std::string look_of(const CreatureLook& l, const ListedNames* names = nullptr) {
    char head[32];
    std::snprintf(head, sizeof head, "scale %.2f", static_cast<double>(l.scale));
    std::string line = head;
    if (!l.geoset_ids.empty()) {
        line += "  geosets";
        for (const std::uint16_t id : l.geoset_ids) line += " " + std::to_string(id);
    } else if (l.geosets) {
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
        if (const std::string listed = listed_name(names, s); !listed.empty()) {
            std::string n = file_part(listed_slashes(listed));
            if (lower(n).ends_with(".blp")) n.resize(n.size() - 4);
            skins += " (" + n + ")";
        }
    }
    if (!skins.empty()) line += "  skins " + skins;
    return line;
}

// A model's rows, those of the same look on one line ("creaturedisplay 161, 4210  scale 1.00  skins ..."), the looks
// in the order of their first row.
std::vector<std::string> folded_lines(const std::vector<CreatureLook>& looks, const ListedNames* names = nullptr) {
    std::vector<std::pair<std::string, std::string>> out; // look, its rows
    for (const CreatureLook& l : looks) {
        const std::string look = look_of(l, names);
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
    for (CreatureLook& l : without_character_npcs(tables.looks())) by_model[l.model].push_back(std::move(l));
    return by_model;
}

// A .blp file of a model's folder: the name to give skin1 to skin3, and for a file named by number its listfile name
// without the folder and .blp.
struct SkinFile {
    std::string file;
    std::string listed;
};

// The .blp files of the creature models' folders, by folder (name_folder: the model's own, or for a model named by
// number its listfile name's).
struct FolderSkins {
    std::map<std::string, std::vector<SkinFile>> by_folder;
    std::map<std::string, std::string, NoCase> numbered_folder; // a model named by number -> its listfile folder
    bool listfile = false;                                       // --listfile was given

    const std::vector<SkinFile>* of(const std::string& model) const {
        std::string folder = name_folder(model);
        if (file_name_number(model)) {
            const auto f = numbered_folder.find(model);
            if (f == numbered_folder.end()) return nullptr;
            folder = f->second;
        }
        const auto it = by_folder.find(folder);
        return it == by_folder.end() ? nullptr : &it->second;
    }
};

bool is_blp(std::string_view name) { return lower(name).ends_with(".blp"); }

std::string stem(std::string_view name) {
    std::string out = file_part(name);
    if (const auto slash = out.find_last_of('/'); slash != std::string::npos) out.erase(0, slash + 1);
    if (const auto dot = out.rfind('.'); dot != std::string::npos) out.resize(dot);
    return out;
}

// Reads `listfile` line by line, calling `each(id, name)` for each entry. False when it does not open.
template <class Each>
bool read_listfile(const std::filesystem::path& listfile, Each each) {
    std::ifstream in(listfile, std::ios::binary);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line))
        if (const auto e = listfile_entry(line)) each(e->first, e->second);
    return true;
}

FolderSkins folder_skins(const MpqArchiveSet& archives, const ByModel& by_model,
                         const std::optional<std::filesystem::path>& listfile) {
    FolderSkins out;
    std::set<std::string> folders;            // the models' named folders
    std::map<std::uint32_t, std::string> ids; // models named by number: id -> model
    for (const auto& [model, looks] : by_model) {
        if (const auto id = file_name_number(model)) ids.emplace(*id, model);
        else folders.insert(name_folder(model));
    }
    for (const std::string& name : archives.listed_names())
        if (is_blp(name) && folders.count(name_folder(name))) out.by_folder[name_folder(name)].push_back({name, {}});
    if (!listfile || ids.empty()) return out;

    // Twice through: the models' folders first, then the .blp files of those folders the archives hold by number.
    out.listfile = read_listfile(*listfile, [&](std::uint32_t id, std::string_view name) {
        if (const auto it = ids.find(id); it != ids.end()) out.numbered_folder[it->second] = name_folder(name);
    });
    if (!out.listfile) throw std::runtime_error("the listfile " + path_utf8(*listfile) + " does not open");
    std::set<std::string> numbered;
    for (const auto& [model, folder] : out.numbered_folder) numbered.insert(folder);
    read_listfile(*listfile, [&](std::uint32_t id, std::string_view name) {
        if (!is_blp(name) || !numbered.count(name_folder(name)) || !archives.has_numbered(id)) return;
        out.by_folder[name_folder(name)].push_back({file_id_name(id, "blp"), stem(name)});
    });
    for (auto& [folder, files] : out.by_folder)
        std::sort(files.begin(), files.end(), [](const SkinFile& a, const SkinFile& b) {
            return lower(a.listed.empty() ? a.file : a.listed) < lower(b.listed.empty() ? b.file : b.listed);
        });
    return out;
}

// A list of part numbers, runs of three or more as a range ("0-7, 26, 27, 32"), cut after eight items.
std::string part_list(const std::set<std::uint16_t>& parts) {
    std::vector<std::string> items;
    for (auto it = parts.begin(); it != parts.end();) {
        auto end = it;
        while (std::next(end) != parts.end() && *std::next(end) == *end + 1) ++end;
        if (std::distance(it, end) >= 2) {
            items.push_back(std::to_string(*it) + "-" + std::to_string(*end));
        } else {
            for (auto i = it;; ++i) {
                items.push_back(std::to_string(*i));
                if (i == end) break;
            }
        }
        it = std::next(end);
    }
    std::string out;
    for (std::size_t i = 0; i < items.size() && i < 8; ++i) out += (i ? ", " : "") + items[i];
    if (items.size() > 8) out += ", ...";
    return out;
}

// The skins some of a model's rows leave unnamed (replaceable textures 11 to 13 it draws), the parts each draws (the
// part numbers mpqdump's model prints), and the files its folder offers for them, one a line. Nothing when every row
// names each it draws.
std::vector<std::string> skin_notes(const M2Model& m, const M2Skin* mesh, const std::string& model,
                                    const std::vector<CreatureLook>& looks, const FolderSkins& skins) {
    std::array<std::set<std::uint16_t>, 3> parts; // by slot
    if (mesh)
        for (const M2Skin::Batch& b : mesh->batches) {
            if (b.texture_combo >= m.texture_lookup.size()) continue;
            const std::uint16_t t = m.texture_lookup[b.texture_combo];
            if (t < m.textures.size() && m.textures[t].type >= 11 && m.textures[t].type <= 13)
                parts[m.textures[t].type - 11].insert(b.section);
        }
    std::string slots, drawn_parts;
    for (std::uint32_t t = 11; t <= 13; ++t) {
        const bool drawn = std::any_of(m.textures.begin(), m.textures.end(), [&](const M2Texture& x) {
            return x.type == t;
        });
        const bool unnamed = std::any_of(looks.begin(), looks.end(), [&](const CreatureLook& l) {
            return l.skins[t - 11].empty();
        });
        if (!drawn || !unnamed) continue;
        slots += (slots.empty() ? "skin" : ", skin") + std::to_string(t - 10);
        if (!mesh) continue;
        const auto& p = parts[t - 11];
        drawn_parts += (drawn_parts.empty() ? "" : "; ") + ("skin" + std::to_string(t - 10)) +
                       (p.empty() ? std::string(" draws no part")
                                  : " draws " + std::to_string(p.size()) + (p.size() == 1 ? " part (" : " parts (") +
                                        part_list(p) + ")");
    }
    if (slots.empty()) return {};
    std::string head = slots + " (replaceable textures) not named by every row";
    if (!drawn_parts.empty()) head += " (" + drawn_parts + ")";
    const std::vector<SkinFile>* files = skins.of(model);
    if (!files) {
        if (!file_name_number(model)) return {head + "; its folder has no .blp files"};
        if (!skins.listfile) return {head + "; its folder's files are named by number: --listfile lists them"};
        return {head + "; the listfile names neither it nor its folder's files"};
    }
    std::vector<std::string> out{head + "; its folder's files, for skin<n> = <file> (which slot each fills is not "
                                        "given; a small \"reflect\" one is not a skin):"};
    for (const SkinFile& f : *files) out.push_back("  " + f.file + (f.listed.empty() ? "" : "  " + f.listed));
    return out;
}

// The comment lines under a model's name: the animations it has (by AnimationData name, each once), then what helps
// choose it: its size, which of EQ's main animations it lacks and what plays instead, where EQ's items, the nameplate
// and spell effects go on it, the skins its rows leave unnamed (skin_notes), its own particles, and its parts hidden
// at the stand (shown only in other animations). One line saying why when it cannot be read.
std::vector<std::string> model_notes(const MpqArchiveSet& archives, const std::string& model,
                                     const std::vector<CreatureLook>& looks, const AnimationTable& names,
                                     const FolderSkins& skins) {
    std::optional<std::vector<std::byte>> bytes;
    try {
        bytes = archives.read(model);
    } catch (const std::exception&) {
        return {"(cannot be read)"};
    }
    if (!bytes) return {"(not in the archive folder)"};
    auto m = read_m2(*bytes, nullptr, [&](std::uint32_t id) { return archives.read(file_id_name(id, "skel")); });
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
    // A hand without its held-item point holds them at its spell hand point (m2_creature_model).
    for (const auto& [id, fallback, what] : {std::tuple{1u, 22u, "right hand"}, std::tuple{2u, 21u, "left hand"},
                                             std::tuple{0u, 0u, "shield"}}) {
        const bool own = m2_attachment(*m, id) != nullptr;
        if (own || (fallback && m2_attachment(*m, fallback)))
            hands += (hands.empty() ? "" : ", ") + std::string(what) + (own ? "" : " (its spell point)");
    }
    std::string points;
    for (const auto& [id, what] : {std::pair{20u, "head"}, std::pair{34u, "chest"}, std::pair{19u, "feet"},
                                   std::pair{21u, "left hand"}, std::pair{22u, "right hand"}, std::pair{17u, "mouth"}})
        if (m2_attachment(*m, id)) points += (points.empty() ? "" : ", ") + std::string(what);
    out.push_back((hands.empty() ? std::string("holds no EQ items (no hand points)") : "holds EQ items at: " + hands) +
                  "; nameplate " + (m2_attachment(*m, 18) ? "at its point" : "at EQ's height") + "; spell effects " +
                  (points.empty() ? std::string("at the feet") : "at: " + points));
    std::optional<std::vector<std::byte>> skin_bytes;
    try {
        if (const auto m2 = archives.read(model))
            for (const std::string& skin : m2_skin_names(model, *m2))
                if ((skin_bytes = archives.read(skin))) break;
    } catch (const std::exception&) {
    }
    const auto skin = skin_bytes ? read_m2_skin(*skin_bytes) : std::nullopt;
    for (std::string& line : skin_notes(*m, skin ? &*skin : nullptr, model, looks, skins))
        out.push_back(std::move(line));

    if (!m->particle_emitters.empty() || !m->ribbons.empty())
        out.push_back(std::to_string(m->particle_emitters.size()) + " particle emitters, " +
                      std::to_string(m->ribbons.size()) + " ribbons of its own");

    // Parts unseen all through the stand, by the animations they are seen in: a death's bats, a spell's glow. A spawn
    // shows them while it plays one of those (AnimationClip::part_looks); one EQ never plays leaves them hidden.
    const auto stand_id = names.id_of("Stand");
    const auto stand = stand_id ? m2_choose_sequence(*m, *stand_id, 0, names) : std::nullopt;
    if (stand && skin) {
        for (std::size_t q = 0; m->animation_error.empty() && q < m->sequences.size(); ++q) {
            const M2Sequence& s = m->sequences[q];
            if (s.alias() || s.in_model()) continue;
            try {
                if (const auto anim = archives.read(m2_anim_name(model, m->anim_files, s))) read_m2_anim(*m, q, *anim);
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

// The creature sounds of a model's rows (CreatureSoundData), one line each set: the EQ kinds a race block's
// `sounds = creature` gives them (eq_kind_sounds), each with its files' names (without folders), the rows after.
std::vector<std::string> sound_notes(const CreatureDbcTables& tables, const std::vector<CreatureLook>& looks) {
    std::map<std::int32_t, std::vector<std::int32_t>> by_sound; // CreatureSoundData row -> its CreatureDisplayInfo rows
    for (const CreatureLook& l : looks)
        if (l.sound_data > 0) by_sound[l.sound_data].push_back(l.display);
    std::map<std::int32_t, std::string> rows; // the rows, cut after eight
    for (const auto& [id, displays] : by_sound) {
        std::string& r = rows[id];
        for (std::size_t i = 0; i < displays.size() && i < 8; ++i) r += (i ? ", " : "") + std::to_string(displays[i]);
        if (displays.size() > 8) r += " and " + std::to_string(displays.size() - 8) + " more";
    }
    std::vector<std::string> out;
    for (const auto& [id, displays] : rows) {
        const auto sounds = tables.sounds(id);
        if (!sounds) continue;
        const auto kinds = eq_kind_sounds(*sounds);
        // The kinds of the same files on one: "hit1-4 X", not four times.
        std::vector<std::pair<std::string, std::string>> parts; // files, kinds
        for (std::size_t k = 0; k < kinds.size(); ++k) {
            if (kinds[k].empty()) continue;
            std::string files;
            std::size_t more = 0;
            for (const SpellSoundFile& f : kinds[k]) {
                if (files.size() > 60) {
                    ++more;
                    continue;
                }
                files += (files.empty() ? "" : ", ") + file_part(f.file);
            }
            if (more) files += " and " + std::to_string(more) + " more";
            const auto it = std::find_if(parts.begin(), parts.end(), [&](const auto& p) { return p.first == files; });
            if (it == parts.end()) parts.emplace_back(files, std::string(race_sound_kind_name(k)));
            else it->second += "/" + std::string(race_sound_kind_name(k));
        }
        if (parts.empty()) continue;
        std::string line = "sounds " + std::to_string(id) + " (creaturedisplay " + displays + "; sounds = creature):";
        for (const auto& [files, names] : parts) line += " " + names + " " + files + ";";
        line.pop_back();
        out.push_back(line);
    }
    return out;
}

// --images: race-images/jobs.txt and index.html, and the empty images/ the client draws into.
bool write_race_images(const ByModel& by_model, const std::filesystem::path& out_folder, const ListedNames* names) {
    std::vector<CreatureLook> rows;
    for (const auto& [model, looks] : by_model) rows.insert(rows.end(), looks.begin(), looks.end());
    const auto images = race_images(rows);
    const std::filesystem::path folder = out_folder / "race-images";
    std::error_code ec;
    std::filesystem::create_directories(folder / "images", ec);
    if (ec) {
        std::fprintf(stderr, "m2races: %s cannot be made: %s\n", path_utf8(folder / "images").c_str(),
                     ec.message().c_str());
        return false;
    }
    auto write = [](const std::filesystem::path& path, const std::string& text) {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << text;
        f.close();
        if (f) return true;
        std::fprintf(stderr, "m2races: %s cannot be written\n", path_utf8(path).c_str());
        return false;
    };
    const std::filesystem::path jobs = folder / "jobs.txt";
    if (!write(jobs, write_look_jobs(race_image_jobs(images, names),
                                     {"race-images/jobs.txt: a picture of each creature look, written by m2races --images.",
                                      "Drawn into images/ by: hailstone --textures <pack> --model-batch <this file>",
                                      "(pictures already there are kept; delete one to draw it again).",
                                      "Each line: creaturedisplay, picture, the comment written into it."})) ||
        !write(folder / "index.html", race_images_index(images, names)))
        return false;
    std::size_t drawn = 0;
    for (const RaceImage& image : images)
        if (std::filesystem::exists(folder / std::filesystem::path(image.file), ec)) ++drawn;
    std::printf("%s: %zu looks to picture (%zu drawn already)\n", path_utf8(jobs).c_str(), images.size(), drawn);
    // The pack is OUT_FOLDER's folder (OUT_FOLDER is its m2/), named in full.
    std::filesystem::path m2 = std::filesystem::absolute(out_folder, ec).lexically_normal();
    if (m2.filename().empty()) m2 = m2.parent_path(); // "pack/m2/"
    std::printf("draw them with (or all in one: python tools/m2_create_race_images.py <pack>/m2):\n"
                "  hailstone --textures \"%s\" --model-batch \"%s\"\n",
                path_utf8(m2.parent_path()).c_str(), path_utf8(m2 / "race-images" / "jobs.txt").c_str());
    return true;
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
    std::optional<std::filesystem::path> listfile;
    CascFolder casc;
    std::filesystem::path dbdef = shipped_db2_definitions();
    bool rewrite_mappings = false;
    bool images = false;
    for (;;) {
        if (!args.empty() && args[0] == "--mappings") {
            rewrite_mappings = true;
            args.erase(args.begin());
            continue;
        }
        if (!args.empty() && args[0] == "--images") {
            images = true;
            args.erase(args.begin());
            continue;
        }
        if (!(args.size() >= 2 && (args[0] == "--locale" || args[0] == "--listfile" || args[0] == "--casc" ||
                                   args[0] == "--casc-product" || args[0] == "--dbdef")))
            break;
        if (args[0] == "--locale") locale = args[1];
        else if (args[0] == "--dbdef")
            dbdef = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        else if (args[0] == "--casc")
            casc.folder = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        else if (args[0] == "--casc-product") casc.product = args[1];
        else listfile = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        args.erase(args.begin(), args.begin() + 2);
    }
    const bool finding = args.size() == 3 && args[1] == "find";
    if (args.size() != 2 && !finding) return usage();
    // "-": no archive folder (with --casc, the install alone).
    const std::filesystem::path archives_path{args[0] == "-" ? std::u8string()
                                                             : std::u8string(args[0].begin(), args[0].end())};
    try {
        const auto archives = MpqArchiveSet::open(archives_path, locale, casc);
        std::vector<std::string> problems;
        const CreatureDbcTables tables = CreatureDbcTables::read(*archives, &problems, dbdef);
        for (const std::string& p : problems) std::fprintf(stderr, "m2races: %s\n", p.c_str());
        if (finding) return find(tables, args[2]);

        const std::filesystem::path out_folder{std::u8string(args[1].begin(), args[1].end())};
        // The player's archive folder is read-only to Hailstone: never write the files there.
        if (same_folder(out_folder, archives_path) || same_folder(out_folder, archives->data_folder()) ||
            (!casc.folder.empty() && same_folder(out_folder, casc.folder))) {
            std::fprintf(stderr, "m2races: OUT_FOLDER is the archive folder; name another\n");
            return 1;
        }
        std::filesystem::create_directories(out_folder);

        const auto by_model = creatures(tables);
        const FolderSkins skins = folder_skins(*archives, by_model, listfile);
        // The listfile's names of the models and skins named by number, for the lists and pictures (none without it).
        ListedNames listed;
        if (listfile) {
            std::set<std::uint32_t> wanted;
            for (const auto& [model, looks] : by_model)
                for (const CreatureLook& l : looks) {
                    if (const auto id = file_id_of(l.model)) wanted.insert(*id);
                    for (const std::string& skin : l.skins)
                        if (const auto id = file_id_of(skin)) wanted.insert(*id);
                }
            if (!wanted.empty() && !read_listfile(*listfile, [&](std::uint32_t id, std::string_view name) {
                    if (wanted.count(id)) listed.emplace(id, std::string(name));
                }))
                throw std::runtime_error("the listfile " + path_utf8(*listfile) + " does not open");
            std::printf("%s: names for %zu of the %zu models and skins named by number\n", path_utf8(*listfile).c_str(),
                        listed.size(), wanted.size());
        }
        const ListedNames* const names = listfile ? &listed : nullptr;
        std::string text =
            "# race_visuals.txt: the archive folder's creatures (CreatureDisplayInfo rows), written by m2races.\n"
            "# Each model with the animations it has, then the rows that draw it, those that look the same on one\n"
            "# line (they differ only in sounds, blood, portrait and the like): give a race any one of them in\n"
            "# eq_race_model_overrides.txt (creaturedisplay = <n>). The player races' NPCs (dressed by\n"
            "# CreatureDisplayInfoExtra) are left out. Not read by the client; written anew each time.\n";
        std::size_t rows = 0, lines = 0;
        for (const auto& [model, looks] : by_model) {
            const std::string model_name = listed_name(names, model);
            text += "\n# " + model + (model_name.empty() ? "" : "  (" + model_name + ")") + "\n";
            for (const std::string& note : model_notes(*archives, model, looks, tables.animations(), skins))
                text += "#   " + note + "\n";
            for (const std::string& note : sound_notes(tables, looks)) text += "#   " + note + "\n";
            for (const std::string& line : folded_lines(looks, names)) {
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
        // EQ's animations by AnimationData id, for creatures from an install (whose table has no names).
        const std::filesystem::path mappings = out_folder / "eq_race_model_mappings.txt";
        if (rewrite_mappings || !std::filesystem::exists(mappings, ec)) {
            if (!tables.animations().id_of("Stand")) {
                std::fprintf(stderr, "m2races: %s not written: the archive folder's AnimationData has no names (a "
                                     "3.3.5 folder's has)\n",
                             path_utf8(mappings).c_str());
            } else {
                std::ofstream m(mappings, std::ios::binary | std::ios::trunc);
                m << write_eq_animation_mappings(tables.animations());
                if (!m) {
                    std::fprintf(stderr, "m2races: %s cannot be written\n", path_utf8(mappings).c_str());
                    return 1;
                }
                std::printf("%s: %s\n", path_utf8(mappings).c_str(),
                            rewrite_mappings ? "written anew" : "a starting one");
            }
        }
        if (images && !write_race_images(by_model, out_folder, names)) return 1;
        return problems.empty() ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "m2races: %s\n", e.what());
        return 1;
    }
}
