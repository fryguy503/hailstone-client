// m2cache [--dbdef FOLDER] PACK OUT.MPQ
// Writes OUT.MPQ, a texture pack's cache (assets/m2/m2_cache.h, docs/m2-models.md "A pack's cache"): only what the
// pack's override files use, read from the archive folder and CASC install its m2/assets.txt names, with the tables
// their rows come from made anew in the reference client's DBC layout. PACK is the texture pack's folder (holding
// m2/). The pack's files read: m2/eq_race_model_overrides.txt, m2/eq_item_model_overrides.txt, m2/item_visuals.txt,
// m2/eqspell_overrides.txt, m2/spell_visuals.txt, and every .m2ref under m2/ and models/. A pack's own files (in m2/)
// are not copied. Prints what was kept and each file not found. To play from the cache alone, keep OUT.MPQ in a folder
// of its own and point m2/assets.txt's mpq at that folder (and drop casc). For the pack author's own use: the files
// are the game's. Nothing is written into the archive folder, the install or the pack.

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "assets/dbc/db2_defs.h"
#include "assets/m2/m2_cache.h"
#include "assets/m2/m2_creatures.h"
#include "assets/m2/m2_models.h"
#include "assets/m2/m2_spells.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/mpq/mpq_writer.h"
#include "core/path_utf8.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

int usage() {
    std::fprintf(stderr, "usage: m2cache [--dbdef FOLDER] PACK OUT.MPQ\n");
    return 2;
}

std::optional<std::string> read_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

bool inside(const std::filesystem::path& path, const std::filesystem::path& folder) {
    if (folder.empty()) return false;
    std::error_code ec;
    const auto p = std::filesystem::weakly_canonical(path, ec);
    const auto f = std::filesystem::weakly_canonical(folder, ec);
    if (ec) return false;
    const auto rel = p.lexically_relative(f);
    return !rel.empty() && rel.native()[0] != '.';
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string_view> args(argv + 1, argv + argc);
    std::filesystem::path dbdef = shipped_db2_definitions();
    while (args.size() >= 2 && args[0] == "--dbdef") {
        dbdef = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        args.erase(args.begin(), args.begin() + 2);
    }
    if (args.size() != 2) return usage();
    const std::filesystem::path pack{std::u8string(args[0].begin(), args[0].end())};
    const std::filesystem::path out{std::u8string(args[1].begin(), args[1].end())};
    const std::filesystem::path m2 = pack / "m2";
    try {
        const auto assets_text = read_text(m2 / "assets.txt");
        if (!assets_text) {
            std::fprintf(stderr, "m2cache: %s has no m2/assets.txt\n", path_utf8(pack).c_str());
            return 1;
        }
        std::vector<std::string> problems;
        const PackAssets assets = parse_pack_assets(*assets_text, pack, &problems);
        for (const std::string& p : problems) std::fprintf(stderr, "m2cache: m2/assets.txt: %s\n", p.c_str());
        problems.clear();
        if (assets.mpq.empty() && assets.casc.folder.empty()) {
            std::fprintf(stderr, "m2cache: m2/assets.txt names neither mpq nor casc\n");
            return 1;
        }
        // The player's archive folder and install are read-only to Hailstone, and the cache is not the pack's.
        if (inside(out, assets.mpq) || inside(out, assets.casc.folder)) {
            std::fprintf(stderr, "m2cache: OUT.MPQ is inside the archive folder or the install; name another\n");
            return 1;
        }
        const auto archives = MpqArchiveSet::open(assets.mpq, assets.mpq_locale, assets.casc);
        const CreatureDbcTables creatures = CreatureDbcTables::read(*archives, &problems, dbdef);
        const ItemDbcTables items = ItemDbcTables::read(*archives, &problems, dbdef);
        const SpellDbcTables spells = SpellDbcTables::read(*archives, true, &problems, dbdef);
        for (const std::string& p : problems) std::fprintf(stderr, "m2cache: %s\n", p.c_str());

        M2Cache cache(*archives, creatures, items, spells);
        cache.set_loose_folder(m2);
        auto parse_problems = [](const char* file, const std::vector<std::string>& found) {
            for (const std::string& p : found) std::fprintf(stderr, "m2cache: m2/%s: %s\n", file, p.c_str());
        };
        if (const auto text = read_text(m2 / "eq_race_model_overrides.txt")) {
            std::vector<std::string> found;
            cache.add_races(parse_eq_race_model_overrides(*text, &found));
            parse_problems("eq_race_model_overrides.txt", found);
        }
        std::vector<ItemDbcBlock> item_visuals;
        if (const auto text = read_text(m2 / "item_visuals.txt")) {
            std::vector<std::string> found;
            item_visuals = parse_item_visuals(*text, &found);
            parse_problems("item_visuals.txt", found);
        }
        if (const auto text = read_text(m2 / "eq_item_model_overrides.txt")) {
            std::vector<std::string> found;
            cache.add_items(parse_eq_item_model_overrides(*text, &found), item_visuals);
            parse_problems("eq_item_model_overrides.txt", found);
        }
        std::map<std::int32_t, SpellVisualLook> spell_visuals;
        if (const auto text = read_text(m2 / "spell_visuals.txt")) {
            std::vector<std::string> found;
            spell_visuals = parse_spell_visuals(*text, &found);
            parse_problems("spell_visuals.txt", found);
        }
        if (const auto text = read_text(m2 / "eqspell_overrides.txt")) {
            std::vector<std::string> found;
            cache.add_spells(parse_eqspell_overrides(*text, &found), spell_visuals);
            parse_problems("eqspell_overrides.txt", found);
        }
        // Every .m2ref of the pack: its model and texture, when they are the archive folder's.
        for (const auto& folder : {m2, pack / "models"}) {
            std::error_code ec;
            if (!std::filesystem::is_directory(folder, ec)) continue;
            for (auto it = std::filesystem::recursive_directory_iterator(folder, ec);
                 !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
                if (!it->is_regular_file(ec) || it->path().extension() != ".m2ref") continue;
                const auto text = read_text(it->path());
                std::string why;
                const auto ref = text ? parse_m2ref(*text, &why) : std::nullopt;
                const std::string where = path_utf8(it->path().lexically_relative(pack));
                if (!ref) {
                    std::fprintf(stderr, "m2cache: %s: %s\n", where.c_str(), why.c_str());
                    continue;
                }
                if (!ref->model.empty()) cache.add_model(ref->model, where);
                if (!ref->texture.empty()) cache.add_file(ref->texture, where);
            }
        }

        const auto files = cache.files();
        const auto bytes = write_mpq(files);
        std::filesystem::create_directories(out.parent_path().empty() ? std::filesystem::path(".") : out.parent_path());
        std::ofstream file(out, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!file) {
            std::fprintf(stderr, "m2cache: %s cannot be written\n", path_utf8(out).c_str());
            return 1;
        }
        for (const std::string& p : cache.problems()) std::fprintf(stderr, "m2cache: not kept: %s\n", p.c_str());
        std::printf("%s: %zu bytes, %zu files: %zu models; %zu creature rows, %zu items, %zu spell looks; %zu not "
                    "found\n",
                    path_utf8(out).c_str(), bytes.size(), files.size(), cache.models(),
                    cache.creature_rows(), cache.item_rows(), cache.spell_looks(), cache.problems().size());
        std::printf("to play from it alone, with it the only archive of its folder: m2/assets.txt's mpq = %s, and no "
                    "casc\n",
                    path_utf8(std::filesystem::absolute(out).parent_path()).c_str());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "m2cache: %s\n", e.what());
        return 1;
    }
}
