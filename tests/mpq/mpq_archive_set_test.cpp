// A folder of MPQ archives (assets/mpq/mpq_archive_set.h, docs/formats/mpq.md "Archive order"): the search order,
// reading through it with delete markers, archives that do not open, and the process's folder (the texture
// pack's m2/assets.txt), opened on first use.

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "assets/file_ids.h"
#include "assets/m2/m2.h"
#include "assets/mpq/mpq_archive_set.h"
#include "core/path_utf8.h"
#include "mpq/mpq_writer.h"
#include "platform/casc_storage.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;
using namespace hailstone::test;

namespace {

void write_file(const std::filesystem::path& p, const std::vector<std::byte>& bytes) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// The paths, relative to `data`, '/' between folders.
std::vector<std::string> relative(const std::vector<std::filesystem::path>& paths, const std::filesystem::path& data) {
    std::vector<std::string> out;
    for (const auto& p : paths) out.push_back(generic_path_utf8(std::filesystem::relative(p, data)));
    return out;
}

} // namespace

TEST_CASE("MPQ archive set: the patches first, then the base archives in the client's order, then the others") {
    test::ScratchDir dir("mpq_order");
    const auto data = dir.path() / "Data";
    for (const char* name : {"common.MPQ", "common-2.MPQ", "expansion.MPQ", "lichking.MPQ", "patch.MPQ", "Patch-2.mpq",
                             "patch-3.MPQ", "patch-A.MPQ", "mymodels.MPQ", "aaa.MPQ", "readme.txt", "enUS/locale-enUS.MPQ",
                             "enUS/patch-enUS.MPQ", "enUS/patch-enUS-2.MPQ", "enUS/patch-enUS-3.MPQ", "enUS/extra.MPQ",
                             "deDE/locale-deDE.MPQ", "deDE/patch-deDE-9.MPQ"})
        write_file(data / name, {});

    CHECK(mpq_locales(data) == std::vector<std::string>{"deDE", "enUS"});
    REQUIRE(mpq_data_folder(dir.path()));
    CHECK(*mpq_data_folder(dir.path()) == data);
    CHECK(*mpq_data_folder(data) == data); // a folder without a Data child is itself the data folder

    CHECK(relative(mpq_search_order(data, "enUS"), data) ==
          std::vector<std::string>{"patch-A.MPQ", "patch-3.MPQ", "Patch-2.mpq", "enUS/patch-enUS-3.MPQ",
                                   "enUS/patch-enUS-2.MPQ", "patch.MPQ", "enUS/patch-enUS.MPQ", "expansion.MPQ",
                                   "lichking.MPQ", "common.MPQ", "common-2.MPQ", "enUS/locale-enUS.MPQ", "aaa.MPQ",
                                   "enUS/extra.MPQ", "mymodels.MPQ"});
    // Without a locale, the locale folders' archives are not searched.
    CHECK(relative(mpq_search_order(data, ""), data) ==
          std::vector<std::string>{"patch-A.MPQ", "patch-3.MPQ", "Patch-2.mpq", "patch.MPQ", "expansion.MPQ",
                                   "lichking.MPQ", "common.MPQ", "common-2.MPQ", "aaa.MPQ", "mymodels.MPQ"});
}

TEST_CASE("MPQ archive set: a name reads from the first archive that has it; a delete marker hides the rest") {
    test::ScratchDir dir("mpq_set");
    const auto data = dir.path() / "Data";
    MpqTestFile base_a{"Models\\a.m2", mpq_bytes("base a")};
    MpqTestFile base_b{"Models\\b.m2", mpq_bytes("base b")};
    MpqTestFile patched_a{"models/A.M2", mpq_bytes("patched a")};
    MpqTestFile gone_b{"Models\\b.m2"};
    gone_b.delete_marker = true;
    MpqTestFile local_c{"Models\\c.m2", mpq_bytes("local c"), MpqPack::Zlib};
    write_file(data / "common.MPQ", make_mpq({base_a, base_b}));
    write_file(data / "patch.MPQ", make_mpq({patched_a, gone_b}));
    write_file(data / "enUS" / "locale-enUS.MPQ", make_mpq({local_c}));
    write_file(data / "broken.MPQ", mpq_bytes("not an archive"));

    const auto set = MpqArchiveSet::open(dir.path());
    REQUIRE(set);
    CHECK(set->locale() == "enUS");
    REQUIRE(set->archives().size() == 3); // broken.MPQ is left out
    CHECK(set->archives()[0].name == "patch.MPQ");
    CHECK(set->read("Models\\a.m2") == mpq_bytes("patched a"));
    CHECK_FALSE(set->read("Models\\b.m2"));
    CHECK_FALSE(set->source("Models\\b.m2"));
    CHECK(set->read("models/c.m2") == mpq_bytes("local c"));
    REQUIRE(set->source("Models\\c.m2"));
    CHECK(set->source("Models\\c.m2")->name == "enUS/locale-enUS.MPQ");
    CHECK_FALSE(set->read("Models\\d.m2"));
    const auto names = set->listed_names();
    CHECK(std::find(names.begin(), names.end(), "Models\\c.m2") != names.end());
    // Listed by common.MPQ and patch.MPQ, once; a.m2 in either spelling, once, as the first archive spells it.
    CHECK(std::count(names.begin(), names.end(), "Models\\b.m2") == 1);
    CHECK(std::count(names.begin(), names.end(), "models/A.M2") == 1);
    CHECK(std::count(names.begin(), names.end(), "Models\\a.m2") == 0);

    // A folder whose archives all fail, and one that is not a folder.
    test::ScratchDir empty("mpq_empty");
    write_file(empty.path() / "junk.MPQ", mpq_bytes("junk"));
    CHECK_THROWS(MpqArchiveSet::open(empty.path()));
    CHECK_THROWS(MpqArchiveSet::open(empty.path() / "missing"));
}

TEST_CASE("MPQ archive set: a file named by number (fileid\\<n>.<ext>) is the one listed as that number") {
    // The names a chunked model gives its files (assets/file_ids.h).
    CHECK(file_id_name(775194, "blp") == "fileid\\775194.blp");
    CHECK(file_id_of("fileid\\775194.blp") == 775194u);
    CHECK(file_id_of("FileID/12.skin") == 12u);
    CHECK_FALSE(file_id_of("fileid\\x\\12.skin"));
    CHECK_FALSE(file_id_of("fileid\\12a.skin"));
    CHECK_FALSE(file_id_of("World\\12.blp"));
    CHECK_FALSE(file_id_of("fileid\\4294967296.blp")); // past 32 bits
    CHECK(file_name_number("Cache\\build-1\\2\\916542.bin") == 916542u);
    CHECK_FALSE(file_name_number("Cache\\Tree01.blp"));

    // A listfile kept apart from the archives (tools/m2races --listfile): a number, ';', a name.
    const auto e = listfile_entry("4036659;creature/centaur2_male/centaur2_male_body_1.blp\r");
    REQUIRE(e);
    CHECK(e->first == 4036659u);
    CHECK(e->second == "creature/centaur2_male/centaur2_male_body_1.blp");
    CHECK_FALSE(listfile_entry(""));
    CHECK_FALSE(listfile_entry("id;name"));
    CHECK_FALSE(listfile_entry("12;"));
    CHECK_FALSE(listfile_entry("a/12;x.blp"));
    CHECK(name_folder("creature/Centaur2_Male/x.blp") == "creature\\centaur2_male");
    CHECK(name_folder("Creature\\centaur2_male\\x.m2") == "creature\\centaur2_male");
    CHECK(name_folder("x.blp").empty());

    test::ScratchDir dir("mpq_numbered");
    const auto data = dir.path() / "Data";
    write_file(data / "patch-A.MPQ", make_mpq({{"Cache\\build-1\\2\\916542.bin", mpq_bytes("a skin")},
                                               {"Cache\\build-1\\2\\775194.bin", mpq_bytes("a texture")},
                                               {"World\\Tree.blp", mpq_bytes("a named texture")}}));
    MpqTestFile hidden{"Gone\\775194.blp"};
    hidden.delete_marker = true;
    write_file(data / "patch-B.MPQ", make_mpq({{"Other\\916542.skin", mpq_bytes("the patch's skin")}, hidden}));
    const auto set = MpqArchiveSet::open(dir.path());
    REQUIRE(set);
    CHECK(set->read("fileid\\775194.blp") == mpq_bytes("a texture"));
    // Listed by both: the first in listed_names' order (sorted by name).
    CHECK(set->numbered_name(916542) == "Cache\\build-1\\2\\916542.bin");
    CHECK(set->read("FILEID/916542.skin") == mpq_bytes("a skin"));
    REQUIRE(set->source("fileid\\916542.skin"));
    CHECK(set->source("fileid\\916542.skin")->name == "patch-A.MPQ");
    CHECK_FALSE(set->read("fileid\\1.blp"));
    CHECK_FALSE(set->numbered_name(1));
    CHECK(set->read("World\\Tree.blp") == mpq_bytes("a named texture"));
    // Another name whose file name is a number, as a modified client's tables give them: the same file. A delete
    // marker of that name still hides it; a name that is not a number is not looked for by one.
    CHECK(set->read("retail\\ethereal\\775194.m2") == mpq_bytes("a texture"));
    REQUIRE(set->source("retail\\ethereal\\775194.m2"));
    CHECK_FALSE(set->read("Gone\\775194.blp"));
    CHECK_FALSE(set->source("Gone\\775194.blp"));
    CHECK_FALSE(set->read("retail\\ethereal\\a775194.m2"));
}

TEST_CASE("MPQ archive set: the process's folder opens on first use and again when it changes") {
    test::ScratchDir dir("mpq_global");
    write_file(dir.path() / "models.MPQ", make_mpq({MpqTestFile{"tree.m2", mpq_bytes("tree")}}));
    set_mpq_folder({});
    CHECK_FALSE(mpq_archives());
    set_mpq_folder(dir.path());
    const auto first = mpq_archives();
    REQUIRE(first);
    CHECK(first->read("tree.m2") == mpq_bytes("tree"));
    CHECK(mpq_archives() == first); // kept
    set_mpq_folder(dir.path());
    CHECK(mpq_archives() == first); // the same setting changes nothing
    set_mpq_folder(dir.path() / "missing");
    CHECK_FALSE(mpq_archives()); // does not open: null, logged
    set_mpq_folder({});
}

TEST_CASE("MPQ archive set: a CASC install that does not open is left out, or refused when it is all there is") {
    CHECK(platform::casc_locale_flag("enUS") == 0x2u);
    CHECK(platform::casc_locale_flag("DEDE") == 0x20u);
    CHECK_FALSE(platform::casc_locale_flag("xxXX"));

    test::ScratchDir dir("mpq_casc");
    write_file(dir.path() / "models.MPQ", make_mpq({MpqTestFile{"tree.m2", mpq_bytes("tree")}}));
    const auto not_install = dir.path() / "not-an-install"; // a folder without .build.info
    std::filesystem::create_directories(not_install);
    CHECK_THROWS_AS(platform::CascStorage::open(not_install), std::runtime_error);
    CHECK_THROWS_AS(platform::CascStorage::open(not_install, {}, "xxXX"), std::runtime_error);

    // Beside archives that open: left out (logged), and the archives read as before.
    const auto set = MpqArchiveSet::open(dir.path(), {}, CascFolder{not_install, {}});
    REQUIRE(set);
    CHECK_FALSE(set->casc());
    CHECK(set->read("tree.m2") == mpq_bytes("tree"));
    CHECK_FALSE(set->read("fileid\\1.m2"));
    CHECK_FALSE(set->in_casc("fileid\\1.m2"));
    CHECK_FALSE(set->has_numbered(1));
    // Alone: nothing to search, so refused.
    CHECK_THROWS_AS(MpqArchiveSet::open({}, {}, CascFolder{not_install, {}}), std::runtime_error);
    // The process's setting takes the install too, and a changed install opens the set again.
    set_mpq_folder(dir.path());
    const auto first = mpq_archives();
    REQUIRE(first);
    set_mpq_folder(dir.path(), {}, CascFolder{not_install, {}});
    const auto second = mpq_archives();
    REQUIRE(second);
    CHECK(second != first);
    CHECK_FALSE(second->casc());
    set_mpq_folder({}, {}, CascFolder{not_install, {}});
    CHECK_FALSE(mpq_archives()); // the install alone does not open: null, logged
    set_mpq_folder({});
}

// HAILSTONE_CASC_DIR: a real local CASC install (the folder holding .build.info; HAILSTONE_CASC_PRODUCT: which of its
// products, else the first). Without it this passes and checks nothing. A newer client's model by number
// (HAILSTONE_CASC_FILEID, else the retail centaur's, 4036647) reads through the set from the install, with its
// skeleton and first skin by number.
TEST_CASE("MPQ archive set: a real CASC install's numbered model reads through the set") {
    const char* env = std::getenv("HAILSTONE_CASC_DIR");
    if (!env || !*env) {
        MESSAGE("HAILSTONE_CASC_DIR is not set: skipped");
        return;
    }
    const char* product = std::getenv("HAILSTONE_CASC_PRODUCT");
    const char* id_env = std::getenv("HAILSTONE_CASC_FILEID");
    const std::uint32_t id =
        id_env && *id_env ? static_cast<std::uint32_t>(std::strtoul(id_env, nullptr, 10)) : 4036647u;
    const auto set = MpqArchiveSet::open({}, {}, CascFolder{std::filesystem::path(env), product ? product : ""});
    REQUIRE(set);
    REQUIRE(set->casc());
    const std::string name = file_id_name(id, "m2");
    CAPTURE(name);
    REQUIRE(set->has_numbered(id));
    CHECK(set->in_casc(name));
    std::optional<std::vector<std::byte>> bytes;
    REQUIRE_NOTHROW(bytes = set->read(name));
    REQUIRE(bytes);
    REQUIRE(bytes->size() >= 4);
    const std::string magic(reinterpret_cast<const char*>(bytes->data()), 4);
    CHECK((magic == "MD21" || magic == "MD20"));
    std::string error;
    const auto m = read_m2(*bytes, &error, [&](std::uint32_t skel) { return set->read(file_id_name(skel, "skel")); });
    REQUIRE_MESSAGE(m, error);
    CHECK_MESSAGE(m->animation_error.empty(), m->animation_error);
    CHECK_FALSE(m->sequences.empty());
    std::optional<std::vector<std::byte>> skin;
    for (const std::string& s : m2_skin_names(name, *bytes))
        if ((skin = set->read(s))) break;
    CHECK(skin);
    MESSAGE(name << ": " << bytes->size() << " bytes, " << m->sequences.size() << " sequences, "
                 << m->bones.size() << " bones");
}

// HAILSTONE_MPQ_DIR: a real archive folder (one holding Data, or the archives). Without it this passes and checks
// nothing. Every model, skin and texture name the listfiles give reads, through the search order, and starts with its
// format's magic: up to 400 of each kind, spread over the list.
TEST_CASE("MPQ archive set: a real folder's models, skins and textures read with their formats' magic") {
    const char* env = std::getenv("HAILSTONE_MPQ_DIR");
    if (!env || !*env) {
        MESSAGE("HAILSTONE_MPQ_DIR is not set: skipped");
        return;
    }
    const auto set = MpqArchiveSet::open(env);
    REQUIRE(set);
    const auto names = set->listed_names();
    struct Kind {
        const char* extension;
        std::vector<std::string_view> magics;
        std::vector<std::string> names;
    };
    // The WMO's first chunk is MVER, its id stored backwards.
    Kind kinds[] = {{".m2", {"MD20", "MD21"}, {}}, {".skin", {"SKIN"}, {}}, {".wmo", {"REVM"}, {}},
                    {".blp", {"BLP2", "BLP1"}, {}}};
    auto lower_ends = [](const std::string& s, std::string_view end) {
        if (s.size() < end.size()) return false;
        for (std::size_t i = 0; i < end.size(); ++i) {
            char c = s[s.size() - end.size() + i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (c != end[i]) return false;
        }
        return true;
    };
    for (const std::string& n : names)
        for (Kind& k : kinds)
            if (lower_ends(n, k.extension)) k.names.push_back(n);
    for (Kind& k : kinds) {
        CAPTURE(k.extension);
        const std::size_t step = std::max<std::size_t>(1, k.names.size() / 400);
        std::size_t checked = 0;
        for (std::size_t i = 0; i < k.names.size(); i += step) {
            CAPTURE(k.names[i]);
            std::optional<std::vector<std::byte>> data;
            CHECK_NOTHROW(data = set->read(k.names[i]));
            if (!data) continue; // hidden by a delete marker
            REQUIRE(data->size() >= 4);
            const std::string magic(reinterpret_cast<const char*>(data->data()), 4);
            CHECK(std::find(k.magics.begin(), k.magics.end(), magic) != k.magics.end());
            ++checked;
        }
        MESSAGE(std::string(k.extension) << ": " << checked << " of " << k.names.size() << " checked");
    }
}

TEST_CASE("MPQ archive set: the setting before stays open, and going back to it opens nothing") {
    test::ScratchDir dir("mpq_setting_before");
    const auto a = dir.path() / "a";
    const auto b = dir.path() / "b";
    const auto c = dir.path() / "c";
    for (const auto& folder : {a, b, c})
        write_file(folder / "common.MPQ", make_mpq({{"Readme.txt", mpq_bytes(path_utf8(folder.filename()))}}));
    set_mpq_folder(a);
    const auto set_a = mpq_archives();
    REQUIRE(set_a);
    set_mpq_folder(b);
    const auto set_b = mpq_archives();
    REQUIRE(set_b);
    CHECK(set_b != set_a);
    set_mpq_folder(a); // (a texture pack's character shown again: the same archives, still open)
    CHECK(mpq_archives() == set_a);
    set_mpq_folder(b);
    CHECK(mpq_archives() == set_b);
    // A third: the oldest is let go, and opened again when it comes back.
    set_mpq_folder(c);
    REQUIRE(mpq_archives());
    set_mpq_folder(a);
    const auto set_a2 = mpq_archives();
    REQUIRE(set_a2);
    CHECK(set_a2 != set_a);
    set_mpq_folder({});
    CHECK_FALSE(mpq_archives());
    close_mpq_archives();
}
