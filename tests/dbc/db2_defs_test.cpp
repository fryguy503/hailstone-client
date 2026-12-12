// DB2 tables with their columns named (assets/dbc/db2_defs.h): .dbd definitions and their layouts, manifest.json's
// file numbers, and the creature, item and spell tables read from DB2 tables when the archive folder has no DBC ones.
// The definitions here are the tests' own, small ones in the .dbd form, not WoWDBDefs' files.

#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "assets/dbc/db2_defs.h"
#include "assets/m2/m2.h"
#include "assets/m2/m2_cache.h"
#include "assets/m2/m2_creatures.h"
#include "assets/m2/m2_models.h"
#include "assets/m2/m2_spells.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/mpq/mpq_writer.h"
#include "dbc/db2_writer.h"
#include "m2/m2_fuzz_seeds.h"
#include "mpq/mpq_writer.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;
using namespace hailstone::test;

namespace {

std::uint32_t bits_of(float f) {
    std::uint32_t v = 0;
    std::memcpy(&v, &f, sizeof v);
    return v;
}

struct InlineRow {
    std::vector<std::uint32_t> values; // every field's elements, in order (32 bits each)
    std::string text;                  // the string of the field `string_field` names, if any
};

// A table of inline 32-bit fields (`widths`: each field's elements), its ids in a list when `ids` is given, its
// parents (parent id, row index), and one string field (`string_field`, -1 none) whose text each row gives.
std::vector<std::byte> inline_db2(const std::vector<std::uint32_t>& widths, const std::vector<InlineRow>& rows,
                                  std::uint32_t layout, const std::vector<std::uint32_t>& ids = {},
                                  const std::vector<std::pair<std::uint32_t, std::uint32_t>>& parents = {},
                                  int string_field = -1) {
    std::vector<Db2TestField> fields;
    std::uint32_t bit = 0;
    std::vector<std::uint32_t> field_bit;
    for (const std::uint32_t w : widths) {
        Db2TestField f;
        f.offset_bits = static_cast<std::uint16_t>(bit);
        f.size_bits = static_cast<std::uint16_t>(32 * w);
        field_bit.push_back(bit);
        fields.push_back(f);
        bit += 32 * w;
    }
    const std::uint32_t record_size = bit / 8;
    Db2TestSection s;
    s.ids = ids;
    s.parents = parents;
    const auto count = static_cast<std::uint32_t>(rows.size());
    for (std::uint32_t r = 0; r < count; ++r) {
        std::vector<std::byte> rec(record_size);
        for (std::size_t v = 0; v < rows[r].values.size(); ++v)
            put_bits(rec, static_cast<std::uint32_t>(v) * 32, 32, rows[r].values[v]);
        if (string_field >= 0) {
            // The offset counts from where the field is stored; the strings follow all the records.
            const std::uint32_t at = field_bit[static_cast<std::size_t>(string_field)] / 8;
            const auto start = static_cast<std::uint32_t>(s.strings.size());
            const std::uint32_t value = count * record_size + start - (r * record_size + at);
            for (int b = 0; b < 32; ++b) rec[at + static_cast<std::uint32_t>(b) / 8] &= std::byte{0};
            put_bits(rec, at * 8, 32, value);
            s.strings.insert(s.strings.end(), rows[r].text.begin(), rows[r].text.end());
            s.strings.push_back('\0');
        }
        s.records.insert(s.records.end(), rec.begin(), rec.end());
    }
    return make_db2(record_size, 0, fields, {s}, ids.empty() ? 0 : 0x4, layout);
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

void write_bytes(const std::filesystem::path& path, const std::vector<std::byte>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// An archive folder of the tables (DBFilesClient\<name>.db2) and a definitions folder of their .dbd texts.
struct Folder {
    test::ScratchDir dir;
    std::vector<MpqTestFile> files;
    explicit Folder(const char* name) : dir(name) {}
    void table(const std::string& name, std::vector<std::byte> bytes, const std::string& dbd) {
        files.push_back(MpqTestFile{"DBFilesClient\\" + name + ".db2", std::move(bytes)});
        write_text(dir.path() / "dbdef" / (name + ".dbd"), dbd);
    }
    std::shared_ptr<const MpqArchiveSet> open() {
        write_bytes(dir.path() / "Data" / "tables.MPQ", make_mpq(files));
        return MpqArchiveSet::open(dir.path());
    }
    std::filesystem::path definitions() const { return dir.path() / "dbdef"; }
};

} // namespace

TEST_CASE("DB2 definitions: a .dbd layout by its hash, its columns and the file's fields") {
    const std::string dbd = "COLUMNS\n"
                            "int ID\n"
                            "int<FileData::ID> FileDataID\n"
                            "float Scale // a comment\n"
                            "\n"
                            "LAYOUT 0000ABCD\n"
                            "BUILD 1.2.3.4\n"
                            "$id$ID<32>\n"
                            "Scale\n"
                            "\n"
                            "LAYOUT 12345678, 0F5449F8\r\n"
                            "BUILD 12.1.7.70424\r\n"
                            "COMMENT a newer one\r\n"
                            "$noninline,id$ID<32>\r\n"
                            "GeoBox[6]\r\n"
                            "Flags<u8> // its flags\r\n"
                            "FileDataID<u32>\r\n"
                            "$noninline,relation$ParentID<32>\r\n"
                            "Size<16>\r\n";
    std::string error;
    const auto layout = parse_dbd(dbd, 0x0f5449f8u, &error);
    REQUIRE_MESSAGE(layout, error);
    REQUIRE(layout->columns.size() == 6);
    const Db2Column* id = layout->column("ID");
    REQUIRE(id);
    CHECK(id->id);
    CHECK(id->noninline);
    CHECK(id->field == -1);
    const Db2Column* box = layout->column("GeoBox");
    REQUIRE(box);
    CHECK(box->array == 6);
    CHECK(box->field == 0);
    const Db2Column* flags = layout->column("Flags");
    REQUIRE(flags);
    CHECK(flags->bits == 8);
    CHECK_FALSE(flags->is_signed);
    CHECK(flags->field == 1);
    CHECK(layout->column("FileDataID")->field == 2);
    CHECK(layout->column("ParentID")->relation);
    CHECK(layout->column("Size")->bits == 16);
    CHECK(layout->column("Size")->is_signed);
    CHECK_FALSE(layout->column("Nothing"));
    // The other layout, by its hash.
    const auto old = parse_dbd(dbd, 0xabcdu);
    REQUIRE(old);
    CHECK(old->columns.size() == 2);
    CHECK(old->column("ID")->field == 0);

    CHECK_FALSE(parse_dbd(dbd, 0x99999999u, &error));
    CHECK(error.find("99999999") != std::string::npos);
    CHECK_FALSE(parse_dbd("LAYOUT 00000001\nBad<7>\n", 1, &error));
    CHECK_FALSE(parse_dbd("LAYOUT 00000001\nBad[x]\n", 1));
}

TEST_CASE("DB2 definitions: manifest.json's file numbers") {
    const std::string manifest = R"([
  { "tableName": "ItemAppearance", "tableHash": "1", "db2FileDataID": 982462 },
  {
    "tableName": "Item",
    "tableHash": "2",
    "dbcFileDataID": 841626,
    "db2FileDataID": 841627
  },
  { "tableName": "OnlyDbc", "dbcFileDataID": 5 }
])";
    CHECK(db2_manifest_file_id(manifest, "Item") == 841627u);
    CHECK(db2_manifest_file_id(manifest, "ItemAppearance") == 982462u);
    CHECK_FALSE(db2_manifest_file_id(manifest, "OnlyDbc"));
    CHECK_FALSE(db2_manifest_file_id(manifest, "Missing"));
    CHECK_FALSE(db2_manifest_file_id(manifest, "Ite"));
}

TEST_CASE("DB2 definitions: a named table, its inline arrays, small fields, ids and parents") {
    Folder f("db2_named");
    // ID in a list; Values[2]; Small<8> (signed, in a 32-bit field's low byte here); a parent per row.
    f.table("Thing",
            inline_db2({2, 1}, {{{10, 20, 0xfe}}, {{30, 40, 5}}}, 0x1234u, {7, 9}, {{70, 0}, {90, 1}}),
            "LAYOUT 00001234\n$noninline,id$ID<32>\nValues<32>[2]\nSmall<8>\n$noninline,relation$Owner<32>\n");
    const auto set = f.open();
    std::string error;
    auto t = Db2NamedTable::read(*set, "Thing", f.definitions(), &error);
    REQUIRE_MESSAGE(t, error);
    const auto row = t->row_of(9);
    REQUIRE(row);
    CHECK(t->u32(*row, t->column("Values"), 1) == 40);
    CHECK(t->u32(*row, t->column("ID")) == 9);
    CHECK(t->u32(*row, t->column("Owner")) == 90);
    CHECK(t->i32(*t->row_of(7), t->column("Small")) == -2); // 0xfe as a signed byte
    t->index_by(t->column("Owner"));
    REQUIRE(t->rows_with(t->column("Owner"), 70).size() == 1);
    CHECK(t->rows_with(t->column("Owner"), 71).empty());
    CHECK(t->u32(*row, nullptr) == 0);

    CHECK_FALSE(Db2NamedTable::read(*set, "Missing", f.definitions(), &error));
    CHECK(error.find("manifest.json") != std::string::npos);
    write_text(f.definitions() / "Thing.dbd", "LAYOUT 00009999\nA\n");
    CHECK_FALSE(Db2NamedTable::read(*set, "Thing", f.definitions(), &error));
    CHECK(error.find("no layout") != std::string::npos);
    write_text(f.definitions() / "Thing.dbd", "LAYOUT 00001234\n$noninline,id$ID<32>\nValues<32>[2]\n");
    CHECK_FALSE(Db2NamedTable::read(*set, "Thing", f.definitions(), &error)); // 1 field, the file's 2
    CHECK(error.find("fields") != std::string::npos);
}

TEST_CASE("DB2 definitions: creatures from DB2 tables when the archive folder has no DBC ones") {
    Folder f("db2_creatures");
    // CreatureDisplayInfo 5: model 3, scale 2, skins 101 and 102; 6: a model that is not there.
    f.table("CreatureDisplayInfo",
            inline_db2({1, 1, 1, 4, 1}, {{{5, 3, bits_of(2.0f), 101, 102, 0, 0, 77}}, {{6, 99, 0, 0, 0, 0, 0, 0}}},
                       0x11u),
            "LAYOUT 00000011\n$id$ID<32>\nModelID<u16>\nCreatureModelScale\nTextureVariationFileDataID<32>[4]\n"
            "SoundID<u32>\n");
    // Its sounds: CreatureSoundData 77's injury and death kits, and their files (SoundKitEntry).
    f.table("CreatureSoundData", inline_db2({1, 1}, {{{900, 901}}}, 0x12u, {77}),
            "LAYOUT 00000012\n$noninline,id$ID<32>\nSoundInjuryID<u32>\nSoundDeathID<u32>\n");
    f.table("SoundKitEntry", inline_db2({1, 1, 1}, {{{900, 5001, 2}}, {{900, 5002, 0}}, {{901, 5003, 1}}}, 0x13u,
                                        {1, 2, 3}),
            "LAYOUT 00000013\n$noninline,id$ID<32>\n$relation$SoundKitID<u32>\nFileDataID<32>\nFrequency<u8>\n");
    f.table("CreatureModelData", inline_db2({1, 1}, {{{4036647, bits_of(1.5f)}}}, 0x22u, {3}),
            "LAYOUT 00000022\n$noninline,id$ID<32>\nFileDataID<u32>\nModelScale\n");
    // Its geosets, rows of their own (index 0 value 3, index 2 value 1: 103 and 301); another display's beside them.
    f.table("CreatureDisplayInfoGeosetData",
            inline_db2({1, 1, 1}, {{{0, 3, 5}}, {{2, 1, 5}}, {{0, 2, 6}}}, 0x14u, {1, 2, 3}),
            "LAYOUT 00000014\n$noninline,id$ID<32>\nGeosetIndex<u8>\nGeosetValue<u8>\n"
            "$relation$CreatureDisplayInfoID<u32>\n");
    const auto set = f.open();
    std::vector<std::string> problems;
    const auto tables = CreatureDbcTables::read(*set, &problems, f.definitions());
    const auto look = tables.look(5);
    REQUIRE(look);
    CHECK(look->model == "fileid\\4036647.m2");
    CHECK(look->skins[0] == "fileid\\101.blp");
    CHECK(look->skins[1] == "fileid\\102.blp");
    CHECK(look->skins[2].empty());
    CHECK(look->scale == doctest::Approx(3.0f));
    CHECK(look->geosets == 0);
    CHECK(look->geoset_ids == std::vector<std::uint16_t>{103, 301});
    CHECK(look->sound_data == 77);
    const auto sounds = tables.sounds(77);
    REQUIRE(sounds);
    REQUIRE(sounds->injury.size() == 2);
    CHECK(sounds->injury[0].file == "fileid\\5001.ogg");
    CHECK(sounds->injury[0].weight == 2);
    CHECK(sounds->injury[1].weight == 1);
    REQUIRE(sounds->death.size() == 1);
    CHECK(sounds->death[0].file == "fileid\\5003.ogg");
    CHECK(sounds->loop.empty()); // a column the layout does not have
    CHECK_FALSE(tables.sounds(78));
    CHECK_FALSE(tables.look(6));
    CHECK(tables.looks().size() == 1);
    // AnimationData is the archive folder's alone: named as missing; the DBC pair's problems are not kept.
    REQUIRE(problems.size() == 1);
    CHECK(problems[0].find("AnimationData") != std::string::npos);
}

TEST_CASE("DB2 definitions: a DB2 row's skins by number go into a pack's cache as its DBC row's, and read back") {
    // From an install's tables alone, a row names its skins by number; a race block gives none. The cache's
    // CreatureDisplayInfo.dbc names them as a 3.3.5 row does (in the model's folder, fileid\), and keeps the files
    // under the names that gives, so the cache alone draws the creature skinned.
    Folder f("db2_cache_skins");
    f.table("CreatureDisplayInfo", inline_db2({1, 1, 1, 4}, {{{5, 3, bits_of(1.0f), 101, 102, 0, 0}}}, 0x11u),
            "LAYOUT 00000011\n$id$ID<32>\nModelID<u16>\nCreatureModelScale\nTextureVariationFileDataID<32>[4]\n");
    f.table("CreatureModelData", inline_db2({1, 1}, {{{4036647, bits_of(1.0f)}}}, 0x22u, {3}),
            "LAYOUT 00000022\n$noninline,id$ID<32>\nFileDataID<u32>\nModelScale\n");
    // Its geosets, rows of their own (103, and 2004: past the 800s a 3.3.5 row's bits reach).
    f.table("CreatureDisplayInfoGeosetData", inline_db2({1, 1, 1}, {{{0, 3, 5}}, {{19, 4, 5}}}, 0x14u, {1, 2}),
            "LAYOUT 00000014\n$noninline,id$ID<32>\nGeosetIndex<u8>\nGeosetValue<u8>\n"
            "$relation$CreatureDisplayInfoID<u32>\n");
    // The model (the fuzz seed's, with its skin and .anim files) and the two skin textures, by number.
    const auto seeds = test::m2_fuzz_seeds();
    const auto model = read_m2(seeds.model);
    REQUIRE(model);
    const std::string name = "fileid\\4036647.m2";
    f.files.push_back({name, seeds.model});
    f.files.push_back({m2_skin_names(name, seeds.model).front(), seeds.skin});
    for (const M2Sequence& q : model->sequences)
        if (!q.alias() && !q.in_model()) f.files.push_back({m2_anim_name(name, model->anim_files, q), seeds.anim});
    const std::vector<std::byte> body{std::byte{'b'}, std::byte{'o'}, std::byte{'d'}, std::byte{'y'}};
    const std::vector<std::byte> armour{std::byte{'a'}, std::byte{'r'}, std::byte{'m'}};
    f.files.push_back({"fileid\\101.blp", body});
    f.files.push_back({"fileid\\102.blp", armour});
    const auto set = f.open();
    std::vector<std::string> problems;
    const auto creatures = CreatureDbcTables::read(*set, &problems, f.definitions());
    const auto items = ItemDbcTables::read(*set, &problems, f.definitions());
    const auto spells = SpellDbcTables::read(*set, true, &problems, f.definitions());
    const auto was = creatures.look(5);
    REQUIRE(was);
    REQUIRE(was->skins[0] == "fileid\\101.blp");
    REQUIRE(was->geoset_ids == std::vector<std::uint16_t>{103, 2004});

    M2Cache cache(*set, creatures, items, spells);
    cache.add_races(parse_eq_race_model_overrides("[race 402]\ncreaturedisplay = 5\n"));
    CHECK(cache.creature_rows() == 1);
    test::ScratchDir out("db2_cache_skins_out");
    write_bytes(out.path() / "Data" / "cache.MPQ", write_mpq(cache.files()));
    const auto cached = MpqArchiveSet::open(out.path());
    // Its row names the skins as the DB2 row did, and the files are there under those names.
    std::vector<std::string> cached_problems;
    const auto c2 = CreatureDbcTables::read(*cached, &cached_problems, {});
    const auto look = c2.look(5);
    REQUIRE(look);
    CHECK(look->model == "fileid\\4036647.m2");
    CHECK(look->skins == was->skins);
    CHECK(cached->read(look->skins[0]) == body);
    CHECK(cached->read(look->skins[1]) == armour);
    CHECK(look->skins[2].empty());
    CHECK(cached->read(name) == seeds.model);
    // Its geosets too, from the cache's CreatureDisplayInfoGeosetData.dbc beside the pair, as the DB2 row's.
    CHECK(cached->read("DBFilesClient\\CreatureDisplayInfoGeosetData.dbc").has_value());
    CHECK(look->geoset_ids == was->geoset_ids);
    // (Its only problem is the test install's: no AnimationData, so none in its cache either.)
    for (const std::string& p : cached_problems) CHECK(p.find("GeosetData") == std::string::npos);
}

TEST_CASE("DB2 definitions: items from DB2 tables, through the default appearance") {
    Folder f("db2_items");
    // Item 19019: a one-hand sword (class 2, subclass 7, inventory type 13); 20: a shirt (type 4), not held.
    f.table("Item", inline_db2({1, 1, 1}, {{{2, 7, 13}}, {{4, 0, 4}}}, 0x31u, {19019, 20}),
            "LAYOUT 00000031\n$noninline,id$ID<32>\nClassID<32>\nSubclassID<u8>\nInventoryType<8>\n");
    // Two appearances of 19019: modifier 1 (order 0) and modifier 0 (order 5); the modifier 0 one is its own.
    f.table("ItemModifiedAppearance",
            inline_db2({1, 1, 1, 1, 1}, {{{1, 19019, 1, 800, 0}}, {{2, 19019, 0, 801, 5}}}, 0x32u),
            "LAYOUT 00000032\n$id$ID<32>\n$relation$ItemID<32>\nItemAppearanceModifierID<32>\nItemAppearanceID<32>\n"
            "OrderIndex<32>\n");
    f.table("ItemAppearance", inline_db2({1}, {{{30}}, {{31}}}, 0x33u, {800, 801}),
            "LAYOUT 00000033\n$noninline,id$ID<32>\nItemDisplayInfoID<32>\n");
    f.table("ItemDisplayInfo", inline_db2({1, 2, 2}, {{{60, 500, 0, 600, 0}}}, 0x34u, {31}),
            "LAYOUT 00000034\n$noninline,id$ID<32>\nItemVisual<32>\nModelResourcesID<u32>[2]\n"
            "ModelMaterialResourcesID<32>[2]\n");
    f.table("ModelFileData", inline_db2({1, 1}, {{{148234, 500}}}, 0x35u),
            "LAYOUT 00000035\n$id$FileDataID<32>\n$relation$ModelResourcesID<u32>\n");
    f.table("TextureFileData", inline_db2({1, 1}, {{{148236, 600}}}, 0x36u),
            "LAYOUT 00000036\n$id$FileDataID<32>\n$relation$MaterialResourcesID<32>\n");
    f.table("ItemVisuals", inline_db2({5}, {{{0, 7000, 0, 0, 0}}}, 0x37u, {60}),
            "LAYOUT 00000037\n$noninline,id$ID<32>\nModelFileID<32>[5]\n");
    const auto set = f.open();
    std::vector<std::string> problems;
    const auto tables = ItemDbcTables::read(*set, &problems, f.definitions());
    const auto e = tables.entry(19019);
    REQUIRE(e);
    CHECK(e->display == 31);
    CHECK(e->look.m2model == "fileid\\148234.m2");
    CHECK(e->look.m2texture == "fileid\\148236.blp");
    CHECK(e->look.kind == HeldKind::Blade);
    CHECK(e->look.effects[0].m2model.empty());
    CHECK(e->look.effects[1].m2model == "fileid\\7000.m2");
    CHECK_FALSE(tables.entry(20)); // not held
    CHECK(tables.held_entries().size() == 1);
}

TEST_CASE("DB2 definitions: spells from DB2 tables: names, looks, kits by their events, and missiles") {
    Folder f("db2_spells");
    f.table("SpellName", inline_db2({1}, {{{0}, "Fireball"}}, 0x41u, {133}, {}, 0),
            "LAYOUT 00000041\n$noninline,id$ID<32>\nName_lang\n");
    // Spell 133's looks: difficulty 2 (visual 9) and difficulty 0 (visual 8): the difficulty 0 one is its own.
    f.table("SpellXSpellVisual", inline_db2({1, 1, 1}, {{{1, 2, 9}}, {{2, 0, 8}}}, 0x42u, {}, {{133, 0}, {133, 1}}),
            "LAYOUT 00000042\n$id$ID<32>\nDifficultyID<16>\nSpellVisualID<u32>\n$noninline,relation$SpellID<32>\n");
    f.table("SpellVisual", inline_db2({1, 1}, {{{50, 70}}}, 0x43u, {8}),
            "LAYOUT 00000043\n$noninline,id$ID<32>\nStateKit<32>\nSpellVisualMissileSetID<u16>\n");
    f.table("SpellVisualEffectName", inline_db2({1, 1}, {{{165723, bits_of(0.4f)}}, {{165000, 0}}}, 0x44u, {3, 4}),
            "LAYOUT 00000044\n$noninline,id$ID<32>\nModelFileDataID<32>\nScale\n");
    // Kit 50's model on attachment 34 (the chest), offset (1, 2, 3).
    f.table("SpellVisualKitModelAttach",
            inline_db2({3, 1, 1, 1, 1, 1, 1},
                       {{{bits_of(1.0f), bits_of(2.0f), bits_of(3.0f), 3, 34, 0, 0, 0, 0}}}, 0x45u, {1}, {{50, 0}}),
            "LAYOUT 00000045\n$noninline,id$ID<32>\nOffset[3]\nSpellVisualEffectNameID<32>\nAttachmentID<8>\nYaw\n"
            "Pitch\nRoll\nScale\n$noninline,relation$ParentSpellVisualKitID<32>\n");
    f.table("SpellVisualMissile", inline_db2({1, 1}, {{{1, 4}}}, 0x46u, {}, {{70, 0}}),
            "LAYOUT 00000046\n$id$ID<32>\nSpellVisualEffectNameID<u16>\n"
            "$noninline,relation$SpellVisualMissileSetID<32>\n");
    // Look 8's events: kit 50 at the impact (6, to 13), and an event not placed (4).
    f.table("SpellVisualEvent", inline_db2({1, 1, 1}, {{{6, 13, 50}}, {{4, 5, 50}}}, 0x47u, {1, 2}, {{8, 0}, {8, 1}}),
            "LAYOUT 00000047\n$noninline,id$ID<32>\nStartEvent<32>\nEndEvent<32>\nSpellVisualKitID<32>\n"
            "$noninline,relation$SpellVisualID<32>\n");
    const auto set = f.open();
    std::vector<std::string> problems;
    const auto tables = SpellDbcTables::read(*set, true, &problems, f.definitions());
    CHECK(tables.visual_of_spell(133) == 8);
    const auto spells = tables.spells();
    REQUIRE(spells.size() == 1);
    CHECK(spells[0].name == "Fireball");
    CHECK(spells[0].visuals[0] == 8);
    const auto look = tables.visual(8);
    REQUIRE(look);
    const SpellKitLook& state = look->kit(SpellKit::State);
    REQUIRE(state.models.size() == 1);
    CHECK(state.models[0].m2model == "fileid\\165723.m2");
    CHECK(state.models[0].scale == doctest::Approx(0.4f));
    CHECK(state.models[0].point == SpellPoint::Chest);
    CHECK(state.models[0].offset[2] == doctest::Approx(3.0f));
    const SpellKitLook& missile = look->kit(SpellKit::Missile);
    REQUIRE(missile.models.size() == 1);
    CHECK(missile.models[0].m2model == "fileid\\165000.m2");
    CHECK(missile.models[0].scale == doctest::Approx(1.0f));
    const SpellKitLook& impact = look->kit(SpellKit::Impact);
    REQUIRE(impact.models.size() == 1);
    CHECK(impact.models[0].m2model == "fileid\\165723.m2");
    CHECK(impact.models[0].attach == 0);
    CHECK(look->kit(SpellKit::Cast).empty());
    CHECK(look->kit(SpellKit::Precast).empty());
    CHECK(tables.visual_ids() == std::vector<std::int32_t>{8});
}
