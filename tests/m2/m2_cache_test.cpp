// A texture pack's cache (assets/m2/m2_cache.h, tools/m2cache): the MPQ and DBC writers it uses, read back by the
// readers; and a cache made from a pack's race, item and spell blocks over a small archive folder, whose own tables
// then give the same looks and whose files are each model's with what it reads.

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include <glm/gtc/constants.hpp>

#include "assets/dbc/dbc.h"
#include "assets/m2/m2.h"
#include "assets/m2/m2_cache.h"
#include "assets/m2/m2_creatures.h"
#include "assets/m2/m2_models.h"
#include "assets/m2/m2_spells.h"
#include "assets/mpq/mpq.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/mpq/mpq_writer.h"
#include "m2/m2_fuzz_seeds.h"
#include "mpq/mpq_writer.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

std::vector<std::byte> bytes_of(std::string_view s) {
    std::vector<std::byte> out(s.size());
    std::memcpy(out.data(), s.data(), s.size());
    return out;
}

void write_bytes(const std::filesystem::path& path, const std::vector<std::byte>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

} // namespace

TEST_CASE("m2cache: the MPQ writer's archives read back, compressed or not, each name once") {
    std::vector<std::byte> text;
    for (int i = 0; i < 3000; ++i) {
        const auto line = bytes_of("a line that compresses well " + std::to_string(i % 7) + "\n");
        text.insert(text.end(), line.begin(), line.end());
    }
    std::vector<std::byte> noise(10000);
    std::mt19937 rng(7);
    for (auto& b : noise) b = static_cast<std::byte>(rng() & 0xff);
    const auto archive = write_mpq({{"World\\Text.txt", text},
                                    {"fileid\\775194.blp", noise},
                                    {"Empty.txt", {}},
                                    {"world/text.TXT", bytes_of("a second copy: not stored")}});
    CHECK(archive.size() < text.size()); // the text is compressed
    const MpqArchive a = MpqArchive::from_memory(archive);
    CHECK(a.read("World\\Text.txt") == text);
    CHECK(a.read("FILEID/775194.blp") == noise); // stored as it is: zlib makes it no smaller
    CHECK(a.read("Empty.txt") == std::vector<std::byte>{});
    const auto list = a.listfile();
    CHECK(std::count(list.begin(), list.end(), std::string("World\\Text.txt")) == 1);
    CHECK(std::find(list.begin(), list.end(), "world/text.TXT") == list.end());
    CHECK(list.size() == 3);
}

TEST_CASE("m2cache: the DBC writer's tables read back") {
    DbcWriter w(4);
    const auto r0 = w.add_row();
    w.set_i32(r0, 0, 7);
    w.set_f32(r0, 1, 2.5f);
    w.set_string(r0, 2, "Creature\\Wolf\\Wolf.mdx");
    w.set_string(r0, 3, "");
    const auto r1 = w.add_row();
    w.set_i32(r1, 0, -1);
    w.set_string(r1, 2, "Creature\\Wolf\\Wolf.mdx"); // the same string, stored once
    w.set_u32(r1, 9, 5);                             // past the fields: nothing
    std::string error;
    const auto t = read_dbc(w.bytes(), &error);
    REQUIRE_MESSAGE(t, error);
    CHECK(t->rows() == 2);
    CHECK(t->fields() == 4);
    CHECK(t->f32(0, 1) == 2.5f);
    CHECK(t->string(0, 2) == "Creature\\Wolf\\Wolf.mdx");
    CHECK(t->u32(0, 3) == 0);
    CHECK(t->u32(1, 2) == t->u32(0, 2));
    CHECK(t->row_of(-1) == 1u);
}

TEST_CASE("m2cache: a pack's cache keeps its blocks' rows and files, and its tables give the same looks") {
    const auto seeds = test::m2_fuzz_seeds();
    // The source archive folder: a model (the fuzz seed's, with its skin and .anim file) under three names, a skin
    // texture, a sound, and the tables naming them.
    const auto model = read_m2(seeds.model);
    REQUIRE(model);
    std::vector<test::MpqTestFile> source;
    auto add_model = [&](const std::string& name) {
        source.push_back({name, seeds.model});
        source.push_back({m2_skin_names(name, seeds.model).front(), seeds.skin});
        for (const M2Sequence& s : model->sequences)
            if (!s.alias() && !s.in_model()) source.push_back({m2_anim_name(name, model->anim_files, s), seeds.anim});
    };
    add_model("Creature\\Wolf\\Wolf.m2");
    add_model("Item\\ObjectComponents\\Weapon\\Sword.m2");
    add_model("Spells\\Fire.m2");
    source.push_back({"Creature\\Wolf\\WolfSkin.blp", bytes_of("a skin")});
    source.push_back({"Item\\ObjectComponents\\Weapon\\SwordSkin.blp", bytes_of("a sword's skin")});
    source.push_back({"Sound\\Spells\\Fire.wav", bytes_of("a sound")});
    source.push_back({"Sound\\Creature\\Wolf\\Hit.wav", bytes_of("a wolf's hit")});

    auto table = [&](const char* name, const DbcWriter& w) {
        source.push_back({std::string("DBFilesClient\\") + name + ".dbc", w.bytes()});
    };
    DbcWriter displays(16), models(28), anims(8);
    auto r = displays.add_row();
    displays.set_i32(r, 0, 11416);
    displays.set_i32(r, 1, 300);
    displays.set_i32(r, 2, 7); // its creature sounds
    displays.set_f32(r, 4, 1.5f);
    displays.set_string(r, 6, "WolfSkin");
    displays.set_u32(r, 14, 0x21);
    r = displays.add_row(); // a row the pack does not use
    displays.set_i32(r, 0, 99);
    displays.set_i32(r, 1, 300);
    r = models.add_row();
    models.set_i32(r, 0, 300);
    models.set_string(r, 2, "Creature\\Wolf\\Wolf.mdx");
    models.set_f32(r, 4, 2.0f);
    r = anims.add_row();
    anims.set_i32(r, 0, 4);
    anims.set_string(r, 1, "Walk");
    table("CreatureDisplayInfo", displays);
    table("CreatureModelData", models);
    table("AnimationData", anims);

    DbcWriter items(8), item_displays(25), item_visuals(6), item_effects(2);
    r = items.add_row();
    items.set_i32(r, 0, 19019);
    items.set_u32(r, 1, 2);
    items.set_u32(r, 2, 7);
    items.set_i32(r, 5, 500);
    items.set_u32(r, 6, 13);
    r = item_displays.add_row();
    item_displays.set_i32(r, 0, 500);
    item_displays.set_string(r, 1, "Sword.mdx");
    item_displays.set_string(r, 3, "SwordSkin");
    item_displays.set_i32(r, 23, 7);
    r = item_visuals.add_row();
    item_visuals.set_i32(r, 0, 7);
    item_visuals.set_i32(r, 1, 3);
    r = item_effects.add_row();
    item_effects.set_i32(r, 0, 3);
    item_effects.set_string(r, 1, "Spells\\Fire.mdx");
    table("Item", items);
    table("ItemDisplayInfo", item_displays);
    table("ItemVisuals", item_visuals);
    table("ItemVisualEffects", item_effects);

    DbcWriter spells(234), visuals(32), kits(38), names(7), attaches(10), sounds(30);
    r = spells.add_row();
    spells.set_i32(r, 0, 133);
    spells.set_i32(r, 131, 67);
    spells.set_string(r, 136, "Fireball");
    r = visuals.add_row();
    visuals.set_i32(r, 0, 67);
    visuals.set_i32(r, 1, 30); // its precast kit
    visuals.set_i32(r, 8, 5);  // its missile
    r = kits.add_row();
    kits.set_i32(r, 0, 30);
    kits.set_i32(r, 3 + static_cast<std::uint32_t>(SpellPoint::Chest), 5);
    kits.set_i32(r, 15, 9);
    r = names.add_row();
    names.set_i32(r, 0, 5);
    names.set_string(r, 2, "Spells\\Fire.mdx");
    names.set_f32(r, 4, 0.5f);
    r = attaches.add_row();
    attaches.set_i32(r, 0, 1);
    attaches.set_i32(r, 1, 30);
    attaches.set_i32(r, 2, 5);
    attaches.set_i32(r, 3, 21); // the left hand
    attaches.set_f32(r, 4, 1.0f);
    attaches.set_f32(r, 7, glm::half_pi<float>());
    r = sounds.add_row();
    sounds.set_i32(r, 0, 9);
    sounds.set_string(r, 3, "Fire.wav");
    sounds.set_i32(r, 13, 1);
    sounds.set_string(r, 23, "Sound\\Spells");
    r = sounds.add_row();
    sounds.set_i32(r, 0, 10);
    sounds.set_string(r, 3, "Hit.wav");
    sounds.set_i32(r, 13, 2);
    sounds.set_string(r, 23, "Sound\\Creature\\Wolf");
    DbcWriter sound_data(38);
    r = sound_data.add_row();
    sound_data.set_i32(r, 0, 7);
    sound_data.set_i32(r, 3, 10); // injury
    table("CreatureSoundData", sound_data);
    table("Spell", spells);
    table("SpellVisual", visuals);
    table("SpellVisualKit", kits);
    table("SpellVisualEffectName", names);
    table("SpellVisualKitModelAttach", attaches);
    table("SoundEntries", sounds);

    test::ScratchDir dir("m2cache");
    test::MpqTestOptions options;
    options.hash_size = 128; // the test writer's table is not grown: room for every file
    write_bytes(dir.path() / "source" / "Data" / "source.MPQ", test::make_mpq(source, options));
    const auto set = MpqArchiveSet::open(dir.path() / "source");
    std::vector<std::string> problems;
    const auto creatures = CreatureDbcTables::read(*set, &problems, {});
    const auto item_tables = ItemDbcTables::read(*set, &problems, {});
    const auto spell_tables = SpellDbcTables::read(*set, true, &problems, {});
    CHECK(problems.empty());

    // The pack: a race of the wolf's row, and of a row that is not there; an item of the sword; a spell of Fireball.
    M2Cache cache(*set, creatures, item_tables, spell_tables);
    cache.add_races(parse_eq_race_model_overrides("[race 42]\ncreaturedisplay = 11416\nsounds = creature\n"
                                                  "[race 43]\ncreaturedisplay = 12345\n"));
    cache.add_items(parse_eq_item_model_overrides("[model 1000]\nitemdbc = 19019\n"), {});
    cache.add_spells(parse_eqspell_overrides("[spell 1]\nspelldbc = 133\n"), {});
    CHECK(cache.creature_rows() == 1);
    CHECK(cache.item_rows() == 1);
    CHECK(cache.spell_looks() == 1);
    CHECK(cache.models() == 3);
    CHECK(std::count_if(cache.problems().begin(), cache.problems().end(), [](const std::string& p) {
              return p.find("CreatureDisplayInfo 12345") != std::string::npos &&
                     p.find("[race 43]") != std::string::npos;
          }) == 1);

    write_bytes(dir.path() / "cache" / "cache.MPQ", write_mpq(cache.files()));
    const auto cached = MpqArchiveSet::open(dir.path() / "cache");
    // Each model with its skin and .anim file, the textures and the sound; not what the pack does not use.
    CHECK(cached->read("Creature\\Wolf\\Wolf.m2") == seeds.model);
    CHECK(cached->read(m2_skin_names("Creature\\Wolf\\Wolf.m2", seeds.model).front()) == seeds.skin);
    CHECK(cached->read("Creature\\Wolf\\WolfSkin.blp") == bytes_of("a skin"));
    CHECK(cached->read("Item\\ObjectComponents\\Weapon\\SwordSkin.blp") == bytes_of("a sword's skin"));
    CHECK(cached->read("Sound\\Spells\\Fire.wav") == bytes_of("a sound"));
    CHECK(cached->read("Sound\\Creature\\Wolf\\Hit.wav") == bytes_of("a wolf's hit"));
    for (const M2Sequence& s : model->sequences)
        if (!s.alias() && !s.in_model())
            CHECK(cached->read(m2_anim_name("Spells\\Fire.m2", model->anim_files, s)) == seeds.anim);
    CHECK(cached->read("DBFilesClient\\AnimationData.dbc"));

    // Its tables give the same looks, with only the rows used.
    std::vector<std::string> cached_problems;
    const auto c2 = CreatureDbcTables::read(*cached, &cached_problems, {});
    const auto i2 = ItemDbcTables::read(*cached, &cached_problems, {});
    const auto s2 = SpellDbcTables::read(*cached, true, &cached_problems, {});
    CHECK(cached_problems.empty());
    const auto wolf = c2.look(11416);
    REQUIRE(wolf);
    const auto was = creatures.look(11416);
    CHECK(wolf->model == was->model);
    CHECK(wolf->skins == was->skins);
    CHECK(wolf->scale == doctest::Approx(was->scale));
    CHECK(wolf->geosets == was->geosets);
    CHECK_FALSE(c2.look(99));
    // Its creature sounds, for the block's `sounds = creature`.
    REQUIRE(wolf->sound_data == 7);
    const auto wolf_sounds = c2.sounds(7);
    REQUIRE(wolf_sounds);
    REQUIRE(wolf_sounds->injury.size() == 1);
    CHECK(wolf_sounds->injury[0].file == "Sound\\Creature\\Wolf\\Hit.wav");
    CHECK(wolf_sounds->injury[0].weight == 2);
    CHECK(c2.animations().id_of("Walk") == 4u);

    const auto sword = i2.entry(19019);
    REQUIRE(sword);
    const auto sword_was = item_tables.entry(19019);
    CHECK(sword->look.m2model == sword_was->look.m2model);
    CHECK(sword->look.m2texture == sword_was->look.m2texture);
    CHECK(sword->look.kind == sword_was->look.kind);
    CHECK(sword->look.effects[0].m2model == "Spells\\Fire.m2");
    CHECK(sword->inventory_type == 13);

    CHECK(s2.visual_of_spell(133) == 67);
    const auto spells2 = s2.spells();
    REQUIRE(spells2.size() == 1);
    CHECK(spells2[0].name == "Fireball");
    const auto look = s2.visual(67);
    const auto look_was = spell_tables.visual(67);
    REQUIRE(look);
    REQUIRE(look_was);
    for (std::size_t k = 0; k < kSpellKitCount; ++k) {
        CAPTURE(k);
        const SpellKitLook& a = look->kits[k];
        const SpellKitLook& b = look_was->kits[k];
        REQUIRE(a.models.size() == b.models.size());
        for (std::size_t m = 0; m < a.models.size(); ++m) {
            CHECK(a.models[m].m2model == b.models[m].m2model);
            CHECK(a.models[m].scale == doctest::Approx(b.models[m].scale));
            CHECK(a.models[m].point == b.models[m].point);
            CHECK(a.models[m].attach == b.models[m].attach);
            CHECK(a.models[m].offset.x == doctest::Approx(b.models[m].offset.x));
            CHECK(a.models[m].turn == doctest::Approx(b.models[m].turn));
        }
        REQUIRE(a.sound.size() == b.sound.size());
        for (std::size_t i = 0; i < a.sound.size(); ++i) CHECK(a.sound[i].file == b.sound[i].file);
    }
    CHECK(look->kit(SpellKit::Precast).models.size() == 2); // its chest's model, and the one on its left hand
}
