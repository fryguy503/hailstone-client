// m2items [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] [--dbdef FOLDER] ARCHIVES OUT_FOLDER
// Writes OUT_FOLDER/item_visuals.txt (docs/m2-models.md "Item models"): a [itemdbc <n>] block for each held item (a
// weapon, a shield, an off-hand holdable) of the archive folder's Item.dbc, with the model, texture, kind and glows
// the client would draw it with, and the attachment points its model has for them. ARCHIVES is an archive folder,
// searched as a pack's m2/assets.txt mpq is (assets/mpq/mpq_archive_set.h). An item_visuals.txt already in OUT_FOLDER
// keeps its blocks numbered from 1,000,000,000 up (a pack's own); the rest is written anew. When OUT_FOLDER has no
// assets.txt, one is written naming ARCHIVES (mpq = its full path), so the pack reads that folder; one already there
// is kept. Nothing is written into ARCHIVES. --casc: a local CASC install searched after the archives, as a pack's casc
// is; nothing is written into it either, and a new assets.txt names it.

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "assets/item_model_hooks.h"
#include "assets/m2/m2_models.h"
#include "assets/m2/override_text.h"
#include "assets/dbc/db2_defs.h"
#include "assets/mpq/mpq_archive_set.h"
#include "core/path_utf8.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

int usage() {
    std::fprintf(stderr, "usage: m2items [--locale LOCALE] [--casc INSTALL [--casc-product NAME]]\n"
                         "               [--dbdef FOLDER]\n"
                         "               ARCHIVES OUT_FOLDER\n");
    return 2;
}

bool same_folder(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::error_code ec;
    return std::filesystem::equivalent(a, b, ec);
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
    if (args.size() != 2) return usage();
    // "-": no archive folder (with --casc, the install alone).
    const std::filesystem::path archives_path{args[0] == "-" ? std::u8string()
                                                             : std::u8string(args[0].begin(), args[0].end())};
    const std::filesystem::path out_folder{std::u8string(args[1].begin(), args[1].end())};
    try {
        const auto archives = MpqArchiveSet::open(archives_path, locale, casc);
        // The player's archive folder and install are read-only to Hailstone: never write the list there.
        if (same_folder(out_folder, archives_path) || same_folder(out_folder, archives->data_folder()) ||
            (!casc.folder.empty() && same_folder(out_folder, casc.folder))) {
            std::fprintf(stderr, "m2items: OUT_FOLDER is the archive folder; name another\n");
            return 1;
        }
        std::vector<std::string> problems;
        const ItemDbcTables tables = ItemDbcTables::read(*archives, &problems, dbdef);
        for (const std::string& p : problems) std::fprintf(stderr, "m2items: %s\n", p.c_str());
        std::vector<ItemDbcEntry> entries = tables.held_entries();
        read_attachment_points(*archives, entries);

        std::filesystem::create_directories(out_folder);
        const std::filesystem::path out = out_folder / "item_visuals.txt";
        std::string kept;
        {
            std::ifstream old(out, std::ios::binary);
            if (old) {
                const std::string text((std::istreambuf_iterator<char>(old)), std::istreambuf_iterator<char>());
                kept = override_blocks_from(text, kFirstExtraItemModel);
            }
        }
        std::string text = write_item_visuals(entries);
        if (!kept.empty()) text += "\n" + kept;
        std::ofstream file(out, std::ios::binary | std::ios::trunc);
        file << text;
        if (!file) {
            std::fprintf(stderr, "m2items: %s cannot be written\n", path_utf8(out).c_str());
            return 1;
        }
        std::error_code ec;
        const std::filesystem::path assets_file = out_folder / "assets.txt";
        if (!std::filesystem::exists(assets_file, ec)) {
            std::ofstream a(assets_file, std::ios::binary);
            a << "# assets.txt: the archive folder this texture pack's models are read from (docs/m2-models.md \"The "
                 "archive folder\"),\n"
                 "# written by m2items. mpq is a folder holding a Data folder of archives, or the archives themselves:\n"
                 "# absolute, or relative to the pack's folder.\n"
              << (archives_path.empty() ? std::string("# mpq = <folder>\n")
                                        : "mpq = " + path_utf8(std::filesystem::absolute(archives_path, ec)) + "\n")
              << "# mpq_locale = enUS     # the locale folder to search; not given: enUS when there is one, else "
                 "the first\n"
              << (casc.folder.empty() ? std::string("# casc = <folder>       # a local CASC install searched after the "
                                                  "archives\n")
                                      : "casc = " + path_utf8(std::filesystem::absolute(casc.folder, ec)) + "\n" +
                                            (casc.product.empty() ? "" : "casc_product = " + casc.product + "\n"))
              << ""
                 "# item_scale = 2         # every M2 item model this many times its size, times its own block's "
                 "scale; not given: 2\n"
                 "# spell_scale = 10       # every M2 spell look's models this many times their size, times the "
                 "stage's scale; not given: 10\n";
            if (!a) {
                std::fprintf(stderr, "m2items: %s cannot be written\n", path_utf8(assets_file).c_str());
                return 1;
            }
            std::printf("%s: names %s\n", path_utf8(assets_file).c_str(), path_utf8(archives_path).c_str());
        }
        std::size_t glowing = 0;
        for (const ItemDbcEntry& e : entries) glowing += e.item_visual != 0 ? 1 : 0;
        std::printf("%s: %zu held items (%zu with a glow)%s\n", path_utf8(out).c_str(), entries.size(), glowing,
                    kept.empty() ? "" : "; the pack's own blocks kept");
        return problems.empty() ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "m2items: %s\n", e.what());
        return 1;
    }
}
