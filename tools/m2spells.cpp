// m2spells [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] [--dbdef FOLDER] [--listfile LISTFILE] [--images]
//          [--all-spells | --skill-categories CATEGORIES] ARCHIVES OUT_FOLDER
// m2spells [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] [--dbdef FOLDER] ARCHIVES find TEXT
// Writes OUT_FOLDER/spell_visuals.txt (docs/m2-models.md "Spell effects"): a [spell_visual <n>] block for each look a
// Spell.dbc row of the archive folder uses, with the models its kits put at the spawn's points, their sounds, and the
// spells that use it as a comment. ARCHIVES is an archive folder, searched as a pack's m2/assets.txt mpq is
// (assets/mpq/mpq_archive_set.h). A spell_visuals.txt already in OUT_FOLDER keeps its blocks numbered from
// 1,000,000,000 up (a pack's own); the rest is written anew. When OUT_FOLDER has no eqspell_overrides.txt, a starting
// one is written (its full example, commented out); when it has no assets.txt, one naming ARCHIVES. Files already
// there are kept. Nothing is written into ARCHIVES. --casc: a local CASC install searched after the archives, as a
// pack's casc is; nothing is written into it either, and a new assets.txt names it.
// --images: also writes OUT_FOLDER/spell-images/ (docs/m2-models.md "Spell images"): jobs.txt, a picture to draw for
// each look that draws something (looks playing the same models share one), and index.html, the pictures by their
// spells' names with a search. The client draws them into spell-images/images/: hailstone --textures <pack>
// --model-batch OUT_FOLDER/spell-images/jobs.txt (the command is printed). --listfile (wow-listfile's
// community-listfile.csv): the models a CASC install names by number carry their listed names in the pictures'
// comments and index.html. The pictures are of the looks of spells a player learns, those SkillLineAbility puts in a
// skill line of one of CATEGORIES (SkillLine's category, comma-separated: 7 class skills and pet abilities, the
// default; 9 secondary skills such as racials and riding; 11 professions) and the spells they trigger
// (SpellDbcTables::player_spells); --all-spells pictures every look. spell_visuals.txt lists every look either way.
// find: lists the spells whose name holds TEXT (any case), with the Spell.dbc row and the look each uses.

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "assets/file_ids.h"
#include "assets/look_jobs.h"
#include "assets/m2/m2_spells.h"
#include "assets/m2/spell_images.h"
#include "assets/m2/override_text.h"
#include "assets/dbc/db2_defs.h"
#include "assets/mpq/mpq_archive_set.h"
#include "core/path_utf8.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

int usage() {
    std::fprintf(stderr, "usage: m2spells [--locale LOCALE] [--casc INSTALL [--casc-product NAME]]\n"
                         "                [--dbdef FOLDER] [--listfile LISTFILE] [--images]\n"
                         "                [--all-spells | --skill-categories CATEGORIES]\n"
                         "                ARCHIVES OUT_FOLDER\n"
                         "       m2spells [--locale LOCALE] [--casc INSTALL [--casc-product NAME]]\n"
                         "                [--dbdef FOLDER]\n"
                         "                ARCHIVES find TEXT\n");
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

// Writes `text` to `path` unless it is there already; false when it cannot be written.
bool write_new(const std::filesystem::path& path, const std::string& text, const char* what) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) return true;
    std::ofstream f(path, std::ios::binary);
    f << text;
    if (!f) {
        std::fprintf(stderr, "m2spells: %s cannot be written\n", path_utf8(path).c_str());
        return false;
    }
    std::printf("%s: %s\n", path_utf8(path).c_str(), what);
    return true;
}

// The names `listfile` gives the models `entries` name by number; throws when it does not open.
ListedNames listed_names_of(const std::filesystem::path& listfile, const std::vector<SpellLookEntry>& entries) {
    std::set<std::uint32_t> ids;
    for (const SpellLookEntry& e : entries)
        for (const SpellKitLook& kit : e.look.kits)
            for (const SpellModel& m : kit.models)
                if (const auto id = file_id_of(m.m2model)) ids.insert(*id);
    std::ifstream in(listfile, std::ios::binary);
    if (!in) throw std::runtime_error("the listfile " + path_utf8(listfile) + " does not open");
    ListedNames names;
    std::string line;
    while (std::getline(in, line))
        if (const auto entry = listfile_entry(line); entry && ids.count(entry->first))
            names.emplace(entry->first, std::string(entry->second));
    return names;
}

// --images: spell-images/jobs.txt and index.html, and the empty images/ the client draws into.
bool write_spell_images(const std::vector<SpellLookEntry>& entries, const std::filesystem::path& out_folder,
                        const ListedNames* names) {
    const auto images = spell_images(entries);
    const std::filesystem::path folder = out_folder / "spell-images";
    std::error_code ec;
    std::filesystem::create_directories(folder / "images", ec);
    if (ec) {
        std::fprintf(stderr, "m2spells: %s cannot be made: %s\n", path_utf8(folder / "images").c_str(),
                     ec.message().c_str());
        return false;
    }
    auto write = [](const std::filesystem::path& path, const std::string& text) {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << text;
        f.close();
        if (f) return true;
        std::fprintf(stderr, "m2spells: %s cannot be written\n", path_utf8(path).c_str());
        return false;
    };
    const std::filesystem::path jobs = folder / "jobs.txt";
    if (!write(jobs, write_look_jobs(spell_image_jobs(images, names),
                                     {"spell-images/jobs.txt: a picture of each spell look, written by m2spells "
                                      "--images.",
                                      "Drawn into images/ by: hailstone --textures <pack> --model-batch <this file>",
                                      "(pictures already there are kept; delete one to draw it again).",
                                      "Each line: spell:<spell_visual>, picture, the comment written into it."})) ||
        !write(folder / "index.html", spell_images_index(images, names)))
        return false;
    std::size_t drawn = 0;
    for (const SpellImage& image : images)
        if (std::filesystem::exists(folder / std::filesystem::path(image.file), ec)) ++drawn;
    std::printf("%s: %zu looks to picture (%zu drawn already)\n", path_utf8(jobs).c_str(), images.size(), drawn);
    std::filesystem::path m2 = std::filesystem::absolute(out_folder, ec).lexically_normal();
    if (m2.filename().empty()) m2 = m2.parent_path(); // "pack/m2/"
    std::printf("draw them with (or all in one: python tools/m2_create_spell_images.py <pack>/m2):\n"
                "  hailstone --textures \"%s\" --model-batch \"%s\"\n",
                path_utf8(m2.parent_path()).c_str(), path_utf8(m2 / "spell-images" / "jobs.txt").c_str());
    return true;
}

int find(const SpellDbcTables& tables, std::string_view text) {
    const std::string want = lower(text);
    std::size_t found = 0;
    for (const SpellDbcRow& s : tables.spells()) {
        if (lower(s.name).find(want) == std::string::npos) continue;
        ++found;
        std::printf("%-40s spelldbc %-6d spell_visual %d", std::string(s.name).c_str(), s.id, s.visuals[0]);
        if (s.visuals[1] > 0) std::printf(" (and %d)", s.visuals[1]);
        std::printf("\n");
    }
    if (found == 0) std::printf("no spell's name holds \"%s\"\n", std::string(text).c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string_view> args(argv + 1, argv + argc);
    std::string locale;
    CascFolder casc;
    std::filesystem::path dbdef = shipped_db2_definitions();
    std::optional<std::filesystem::path> listfile;
    bool images = false;
    // The pictures' spells: those a player learns from skill lines of these categories (--skill-categories), or
    // every look's (--all-spells).
    std::vector<std::uint32_t> player_categories;
    bool all_spells = false;
    while (args.size() >= 2 && (args[0] == "--locale" || args[0] == "--casc" || args[0] == "--casc-product" ||
                                args[0] == "--dbdef" || args[0] == "--listfile" || args[0] == "--images" ||
                                args[0] == "--all-spells" || args[0] == "--skill-categories")) {
        if (args[0] == "--images" || args[0] == "--all-spells") {
            (args[0] == "--images" ? images : all_spells) = true;
            args.erase(args.begin());
            continue;
        }
        if (args[0] == "--skill-categories") {
            std::string_view list = args[1];
            while (!list.empty()) {
                const std::size_t comma = list.find(',');
                const std::string_view part = list.substr(0, comma);
                std::uint32_t category = 0;
                const auto [p, ec] = std::from_chars(part.data(), part.data() + part.size(), category);
                if (ec != std::errc{} || p != part.data() + part.size() || category == 0) return usage();
                player_categories.push_back(category);
                list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
            }
            if (player_categories.empty()) return usage();
            args.erase(args.begin(), args.begin() + 2);
            continue;
        }
        if (args[0] == "--locale") locale = args[1];
        else if (args[0] == "--listfile")
            listfile = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        else if (args[0] == "--dbdef")
            dbdef = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        else if (args[0] == "--casc")
            casc.folder = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        else casc.product = args[1];
        args.erase(args.begin(), args.begin() + 2);
    }
    const bool finding = args.size() == 3 && args[1] == "find";
    if (args.size() != 2 && !finding) return usage();
    if (all_spells && !player_categories.empty()) return usage();
    if (player_categories.empty()) player_categories = {7}; // class skills and pet abilities
    // "-": no archive folder (with --casc, the install alone).
    const std::filesystem::path archives_path{args[0] == "-" ? std::u8string()
                                                             : std::u8string(args[0].begin(), args[0].end())};
    try {
        const auto archives = MpqArchiveSet::open(archives_path, locale, casc);
        std::vector<std::string> problems;
        const SpellDbcTables tables = SpellDbcTables::read(*archives, true, &problems, dbdef);
        for (const std::string& p : problems) std::fprintf(stderr, "m2spells: %s\n", p.c_str());
        if (finding) return find(tables, args[2]);

        const std::filesystem::path out_folder{std::u8string(args[1].begin(), args[1].end())};
        // The player's archive folder is read-only to Hailstone: never write the files there.
        if (same_folder(out_folder, archives_path) || same_folder(out_folder, archives->data_folder()) ||
            (!casc.folder.empty() && same_folder(out_folder, casc.folder))) {
            std::fprintf(stderr, "m2spells: OUT_FOLDER is the archive folder; name another\n");
            return 1;
        }
        std::filesystem::create_directories(out_folder);
        const std::filesystem::path out = out_folder / "spell_visuals.txt";
        std::string kept;
        {
            std::ifstream old(out, std::ios::binary);
            if (old) {
                const std::string text((std::istreambuf_iterator<char>(old)), std::istreambuf_iterator<char>());
                kept = override_blocks_from(text, kFirstPackSpellNumber);
            }
        }
        const std::vector<SpellLookEntry> entries = spell_look_entries(tables);
        std::string text = write_spell_visuals(entries);
        if (!kept.empty()) text += "\n" + kept;
        std::ofstream file(out, std::ios::binary | std::ios::trunc);
        file << text;
        if (!file) {
            std::fprintf(stderr, "m2spells: %s cannot be written\n", path_utf8(out).c_str());
            return 1;
        }
        std::printf("%s: %zu looks%s\n", path_utf8(out).c_str(), parse_spell_visuals(text).size(),
                    kept.empty() ? "" : "; the pack's own blocks kept");
        if (!write_new(out_folder / "eqspell_overrides.txt", eqspell_overrides_template(), "a starting one"))
            return 1;
        if (images) {
            std::vector<SpellLookEntry> pictured = entries;
            if (!all_spells) {
                const std::set<std::int32_t> learned = tables.player_spells(*archives, player_categories, &problems, dbdef);
                pictured = looks_of_spells(entries, learned);
                std::printf("player spells: %zu a player learns (or they trigger) use %zu of the %zu looks "
                            "(--all-spells for every look)\n",
                            learned.size(), pictured.size(), entries.size());
                if (learned.empty()) {
                    for (const std::string& p : problems) std::fprintf(stderr, "m2spells: %s\n", p.c_str());
                    std::fprintf(stderr, "m2spells: no player spell found (the skill tables are needed); no pictures "
                                         "listed: --all-spells pictures every look\n");
                    return 1;
                }
            }
            std::optional<ListedNames> names;
            if (listfile) names = listed_names_of(*listfile, pictured);
            if (!write_spell_images(pictured, out_folder, names ? &*names : nullptr)) return 1;
        }
        std::error_code ec;
        const std::string assets =
            "# assets.txt: the archive folder this texture pack's models are read from (docs/m2-models.md \"The "
            "archive folder\"),\n"
            "# written by m2spells. mpq is a folder holding a Data folder of archives, or the archives themselves:\n"
            "# absolute, or relative to the pack's folder.\n" +
            (archives_path.empty() ? std::string("# mpq = <folder>")
                                   : "mpq = " + path_utf8(std::filesystem::absolute(archives_path, ec))) +
            "\n# mpq_locale = enUS     # the locale folder to search; not given: enUS when there is one, else the "
            "first\n" +
            (casc.folder.empty() ? std::string("# casc = <folder>       # a local CASC install searched after the "
                                             "archives\n")
                                 : "casc = " + path_utf8(std::filesystem::absolute(casc.folder, ec)) + "\n" +
                                       (casc.product.empty() ? "" : "casc_product = " + casc.product + "\n")) +
            "# item_scale = 2         # every M2 item model this many times its size, times its own block's scale; "
            "not given: 2\n"
            "# spell_scale = 10       # every M2 spell look's models this many times their size, times the stage's "
            "scale; not given: 10\n";
        if (!write_new(out_folder / "assets.txt", assets, ("names " + path_utf8(archives_path)).c_str())) return 1;
        return problems.empty() ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "m2spells: %s\n", e.what());
        return 1;
    }
}
