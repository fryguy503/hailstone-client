// m2spells [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] [--dbdef FOLDER] ARCHIVES OUT_FOLDER
// m2spells [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] [--dbdef FOLDER] ARCHIVES find TEXT
// Writes OUT_FOLDER/spell_visuals.txt (docs/m2-models.md "Spell effects"): a [spell_visual <n>] block for each look a
// Spell.dbc row of the archive folder uses, with the models its kits put at the spawn's points, their sounds, and the
// spells that use it as a comment. ARCHIVES is an archive folder, searched as a pack's m2/assets.txt mpq is
// (assets/mpq/mpq_archive_set.h). A spell_visuals.txt already in OUT_FOLDER keeps its blocks numbered from
// 1,000,000,000 up (a pack's own); the rest is written anew. When OUT_FOLDER has no eqspell_overrides.txt, a starting
// one is written (its full example, commented out); when it has no assets.txt, one naming ARCHIVES. Files already
// there are kept. Nothing is written into ARCHIVES. --casc: a local CASC install searched after the archives, as a
// pack's casc is; nothing is written into it either, and a new assets.txt names it.
// find: lists the spells whose name holds TEXT (any case), with the Spell.dbc row and the look each uses.

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "assets/m2/m2_spells.h"
#include "assets/m2/override_text.h"
#include "assets/dbc/db2_defs.h"
#include "assets/mpq/mpq_archive_set.h"
#include "core/path_utf8.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

int usage() {
    std::fprintf(stderr, "usage: m2spells [--locale LOCALE] [--casc INSTALL [--casc-product NAME]]\n"
                         "                [--dbdef FOLDER]\n"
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
    while (args.size() >= 2 && (args[0] == "--locale" || args[0] == "--casc" || args[0] == "--casc-product" ||
                                args[0] == "--dbdef")) {
        if (args[0] == "--locale") locale = args[1];
        else if (args[0] == "--dbdef")
            dbdef = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        else if (args[0] == "--casc")
            casc.folder = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        else casc.product = args[1];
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
        std::string text = write_spell_visuals(tables);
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
