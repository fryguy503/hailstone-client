// m2items [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] [--dbdef FOLDER] [--listfile LISTFILE] [--images]
//         ARCHIVES OUT_FOLDER
// Writes OUT_FOLDER/item_visuals.txt (docs/m2-models.md "Item models"): a [itemdbc <n>] block for each held item (a
// weapon, a shield, an off-hand holdable) of the archive folder's Item.dbc, with the model, texture, kind and glows
// the client would draw it with, and the attachment points its model has for them. ARCHIVES is an archive folder,
// searched as a pack's m2/assets.txt mpq is (assets/mpq/mpq_archive_set.h). An item_visuals.txt already in OUT_FOLDER
// keeps its blocks numbered from 1,000,000,000 up (a pack's own); the rest is written anew. When OUT_FOLDER has no
// assets.txt, one is written naming ARCHIVES (mpq = its full path), so the pack reads that folder; one already there
// is kept. Nothing is written into ARCHIVES. --casc: a local CASC install searched after the archives, as a pack's casc
// is; nothing is written into it either, and a new assets.txt names it.
// --images: also writes OUT_FOLDER/item-images/ (docs/m2-models.md "Item images"): jobs.txt, a picture to draw for
// each model and texture, and index.html, the pictures by kind of item with a search. The client draws them into
// item-images/images/: hailstone --textures <pack> --model-batch OUT_FOLDER/item-images/jobs.txt (the command is
// printed). --listfile (wow-listfile's community-listfile.csv): the models, textures and glows a CASC install names by
// number carry their listed names in the pictures' comments and index.html.

#include <cstdio>
#include <exception>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "assets/file_ids.h"
#include "assets/item_model_hooks.h"
#include "assets/m2/item_images.h"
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
                         "               [--dbdef FOLDER] [--listfile LISTFILE] [--images]\n"
                         "               ARCHIVES OUT_FOLDER\n");
    return 2;
}

bool same_folder(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::error_code ec;
    return std::filesystem::equivalent(a, b, ec);
}

// The names `listfile` gives the files `entries` name by number (models, textures, glows); throws when it does not
// open.
ListedNames listed_names_of(const std::filesystem::path& listfile, const std::vector<ItemDbcEntry>& entries) {
    std::set<std::uint32_t> ids;
    auto want = [&](const std::string& file) {
        if (const auto id = file_id_of(file)) ids.insert(*id);
    };
    for (const ItemDbcEntry& e : entries) {
        want(e.look.m2model);
        want(e.look.m2texture);
        for (const ItemGlowSlot& slot : e.look.effects) want(slot.m2model);
    }
    std::ifstream in(listfile, std::ios::binary);
    if (!in) throw std::runtime_error("the listfile " + path_utf8(listfile) + " does not open");
    ListedNames names;
    std::string line;
    while (std::getline(in, line))
        if (const auto entry = listfile_entry(line); entry && ids.count(entry->first))
            names.emplace(entry->first, std::string(entry->second));
    return names;
}

// --images: item-images/jobs.txt and index.html, and the empty images/ the client draws into.
bool write_item_images(const std::vector<ItemDbcEntry>& entries, const std::filesystem::path& out_folder,
                       const ListedNames* names) {
    const auto images = item_images(entries);
    const std::filesystem::path folder = out_folder / "item-images";
    std::error_code ec;
    std::filesystem::create_directories(folder / "images", ec);
    if (ec) {
        std::fprintf(stderr, "m2items: %s cannot be made: %s\n", path_utf8(folder / "images").c_str(),
                     ec.message().c_str());
        return false;
    }
    auto write = [](const std::filesystem::path& path, const std::string& text) {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << text;
        f.close();
        if (f) return true;
        std::fprintf(stderr, "m2items: %s cannot be written\n", path_utf8(path).c_str());
        return false;
    };
    const std::filesystem::path jobs = folder / "jobs.txt";
    if (!write(jobs, write_look_jobs(item_image_jobs(images, names),
                                     {"item-images/jobs.txt: a picture of each item model and texture, written by "
                                      "m2items --images.",
                                      "Drawn into images/ by: hailstone --textures <pack> --model-batch <this file>",
                                      "(pictures already there are kept; delete one to draw it again).",
                                      "Each line: item:<itemdbc>, picture, the comment written into it."})) ||
        !write(folder / "index.html", item_images_index(images, names)))
        return false;
    std::size_t drawn = 0;
    for (const ItemImage& image : images)
        if (std::filesystem::exists(folder / std::filesystem::path(image.file), ec)) ++drawn;
    std::printf("%s: %zu looks to picture (%zu drawn already)\n", path_utf8(jobs).c_str(), images.size(), drawn);
    std::filesystem::path m2 = std::filesystem::absolute(out_folder, ec).lexically_normal();
    if (m2.filename().empty()) m2 = m2.parent_path(); // "pack/m2/"
    std::printf("draw them with (or all in one: python tools/m2_create_item_images.py <pack>/m2):\n"
                "  hailstone --textures \"%s\" --model-batch \"%s\"\n",
                path_utf8(m2.parent_path()).c_str(), path_utf8(m2 / "item-images" / "jobs.txt").c_str());
    return true;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string_view> args(argv + 1, argv + argc);
    std::string locale;
    CascFolder casc;
    std::filesystem::path dbdef = shipped_db2_definitions();
    std::optional<std::filesystem::path> listfile;
    bool images = false;
    while (args.size() >= 2 && (args[0] == "--locale" || args[0] == "--casc" || args[0] == "--casc-product" ||
                                args[0] == "--dbdef" || args[0] == "--listfile" || args[0] == "--images")) {
        if (args[0] == "--images") {
            images = true;
            args.erase(args.begin());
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
        if (images) {
            std::optional<ListedNames> names;
            if (listfile) names = listed_names_of(*listfile, entries);
            if (!write_item_images(entries, out_folder, names ? &*names : nullptr)) return 1;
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
