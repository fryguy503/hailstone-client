// assets::SharedCharacterCache and CharacterLookups: what zones' character libraries share, and what a zone's own
// archives keep out of it.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <memory>
#include <thread>

#include "assets/character.h"
#include "assets/character_hands.h"
#include "assets/item_model_hooks.h"
#include "assets/texture_overrides.h"
#include "game/appearance.h"
#include "game/appearance_data.h"
#include "game/spawn_heights.h"
#include "render/actor_renderer.h"
#include "game_files.h"
#include "pfs_fixtures.h"
#include "scratch_dir.h"
#include "wld_fixtures.h"

using namespace hailstone;
using namespace hailstone::assets;
using test::pfs_fixtures::make_pfs;

TEST_CASE("First person keeps only the visible local player's held attachments") {
    auto world = std::make_unique<game::WorldState>();
    auto& s = world->spawns[7];
    world->player_id = s.id = 7;
    auto keep = [&] { return render::ActorRenderer::keep_hand_pose(*world, s, 7, true, false); };
    CHECK_FALSE(keep());
    s.appearance.material[game::kSlotPrimary] = 1;
    CHECK(keep());
    s.appearance.material[game::kSlotPrimary] = 0;
    s.appearance.material[game::kSlotSecondary] = 2;
    CHECK(keep());
    CHECK_FALSE(render::ActorRenderer::keep_hand_pose(*world, s, 0, true, false));
    CHECK_FALSE(render::ActorRenderer::keep_hand_pose(*world, s, 7, false, false));
    CHECK_FALSE(render::ActorRenderer::keep_hand_pose(*world, s, 7, true, true));
    s.invis_rank = 1;
    CHECK_FALSE(keep());
    s.invis_rank = 0;
    s.is_corpse = true;
    CHECK_FALSE(keep());
    s.is_corpse = false;
    world->view_id = 9;
    CHECK_FALSE(keep());
    s.id = 9;
    CHECK_FALSE(render::ActorRenderer::keep_hand_pose(*world, s, 9, true, false));
}

TEST_CASE("Both hands mark their own model effects for first person" * doctest::skip(!test::game_dir())) {
    const auto& game = *test::game_dir();
    if (!game.exists("omensequip.eqg")) return;
    CharacterArchiveCache cache(true);
    auto lib = cache.library_for_zone(game, "qeynos2");
    auto model = lib->model("HUM");
    REQUIRE(model);
    if (!lib->has_item(10735) || !lib->has_item(10738)) return;
    game::Appearance look;
    look.material[game::kSlotPrimary] = 10735;
    look.material[game::kSlotSecondary] = 10738;
    auto mesh = lib->dress(*model, look);
    REQUIRE(mesh);
    for (bool secondary : {false, true}) {
        const auto item = secondary ? 10738u : 10735u;
        CHECK(std::any_of(mesh->emitters.begin(), mesh->emitters.end(), [&](const MeshEmitter& e) {
            return e.held_item == item && e.secondary == secondary && e.model_code == "IT" + std::to_string(item);
        }));
    }
}

TEST_CASE("First person finishes new hand effects through changes to the body and other hand") {
    using render::HandDress;
    using Queue = render::ActorDressQueue<int>;
    const auto model = std::make_shared<CharacterModel>();
    for (auto held : {game::kSlotPrimary, game::kSlotSecondary}) {
        const auto other = held == game::kSlotPrimary ? game::kSlotSecondary : game::kSlotPrimary;
        Queue::Ready ready;
        Queue queue(ready);
        game::Appearance requested;
        requested.material[held] = 42;
        queue.submit(7, model, requested, [] { return 42; }, core::JobPriority::Highest);
        auto current = requested;
        for (int frame = 0; frame < 12; ++frame) {
            current.tint[game::kSlotChest] = 0xff000001u + static_cast<unsigned>(frame);
            current.material[other] = frame % 2 ? 41u : 0u;
            CHECK(render::hand_dress(requested, current, false) == (frame % 2 ? HandDress::Finish : HandDress::Keep));
            CHECK(queue.prioritize_pending(7, core::JobPriority::Highest));
        }
        queue.wait_idle();
        queue.poll();
        REQUIRE(ready.contains(7));
        CHECK(*ready.at(7) == 42);
        CHECK(render::hand_dress(requested, current, true) == HandDress::Replace);
        current.material[other] = 0;
        CHECK(render::hand_dress(requested, current, true) == HandDress::Keep);
        current.material[held] = 0;
        CHECK(render::hand_dress(requested, current, false) == HandDress::Replace);
        current.material[other] = 42;
        CHECK(render::hand_dress(requested, current, false) == HandDress::Replace);
    }
}

TEST_CASE("A pending first-person swap keeps only effects on unchanged hands") {
    CharacterMesh mesh;
    for (bool secondary : {false, true}) {
        auto& e = mesh.emitters.emplace_back();
        auto& g = mesh.glows.emplace_back();
        e.secondary = g.secondary = secondary;
        e.held_item = g.held_item = 41;
    }
    mesh.glows.emplace_back(); // body
    mesh.emitters.emplace_back();
    game::Appearance look;
    look.material[game::kSlotPrimary] = 42;
    look.material[game::kSlotSecondary] = 41;
    const auto kept = render::ActorRenderer::pending_hand_effects(mesh, look);
    REQUIRE(kept.emitters.size() == 1);
    REQUIRE(kept.glows.size() == 1);
    CHECK(kept.emitters[0].secondary);
    CHECK(kept.glows[0].secondary);
}

namespace {

std::shared_ptr<const CharacterArchive> archive(const std::string& label, const std::vector<std::string>& files) {
    std::vector<std::pair<std::string, std::vector<std::byte>>> entries;
    for (const auto& f : files) entries.emplace_back(f, std::vector<std::byte>(8, std::byte{0x2a}));
    auto a = std::make_shared<CharacterArchive>();
    a->archive = std::make_shared<PfsArchive>(PfsArchive::from_memory(make_pfs(entries), label));
    return a;
}

// A WLD of static actors "<code>_ACTORDEF", each drawn by the fixture mesh.
std::vector<std::byte> actors_wld(std::initializer_list<std::string> codes) {
    using namespace test::wld_fixtures;
    WldBuilder b;
    auto bmp = b.add(0x03, b.str("A_SPRITE"), bitmap_name("a.bmp"));
    ByteWriter info;
    info.le(std::uint32_t{0});
    info.le(std::uint32_t{1});
    info.le(bmp);
    auto info_ref = b.add(0x04, b.str("A_SPRITEINFO"), info);
    ByteWriter sprite;
    sprite.le(info_ref);
    sprite.le(std::uint32_t{0});
    auto mat = b.add(0x30, b.str("A_MDF"), material(0x80000001, b.add(0x05, 0, sprite)));
    auto list = b.add(0x31, b.str("A_MP"), refs({mat, mat, mat})); // the fixture mesh uses slots 0 and 2
    for (const auto& code : codes) {
        auto m = b.add(0x36, b.str(code + "_DMSPRITEDEF"), mesh(list, false));
        ByteWriter ref;
        ref.le(m);
        ref.le(std::uint32_t{0});
        auto sprite_ref = b.add(0x2d, 0, ref);
        ByteWriter actor;
        actor.le(std::uint32_t{0}); // flags
        actor.le(std::int32_t{0});  // callback
        actor.le(std::uint32_t{0}); // actions
        actor.le(std::uint32_t{1}); // sprites
        actor.le(std::int32_t{0});  // bounds
        actor.le(sprite_ref);
        b.add(0x14, b.str(code + "_ACTORDEF"), actor);
    }
    return b.build();
}

// An archive file: a WLD of `codes`' actors and `files` (each holding `fill`).
std::vector<std::byte> archive_bytes(const std::string& label, std::initializer_list<std::string> codes,
                                     const std::vector<std::string>& files, std::byte fill) {
    std::vector<std::pair<std::string, std::vector<std::byte>>> entries;
    entries.emplace_back(label.substr(0, label.find('.')) + ".wld", actors_wld(codes));
    for (const auto& f : files) entries.emplace_back(f, std::vector<std::byte>(8, fill));
    return make_pfs(entries);
}

std::shared_ptr<const CharacterArchive> actor_archive(const std::string& label, std::initializer_list<std::string> codes,
                                                      const std::vector<std::string>& files, std::byte fill) {
    auto a = std::make_shared<CharacterArchive>();
    a->archive = std::make_shared<PfsArchive>(PfsArchive::from_memory(archive_bytes(label, codes, files, fill), label));
    for (const auto& member : a->archive->names())
        if (member.ends_with(".wld")) a->wlds.push_back(wld::WldFile::parse(*a->archive->read(member), label + ":" + member));
    return a;
}

bool has(const CharacterLookups::Names& names, const std::string& name) {
    return names && std::find(names->begin(), names->end(), name) != names->end();
}

} // namespace

TEST_CASE("character lookups: a library's lookups are noted, and a nested record's join the outer one") {
    CharacterLibrary lib({archive("global_chr.s3d", {"humch0001.bmp"})});
    CHECK_FALSE(CharacterLookups::active());
    CharacterLookups outer;
    CHECK(CharacterLookups::active());
    CHECK(lib.read_file("HUMCH0001.BMP"));
    CharacterLookups::Names inner_names;
    {
        CharacterLookups inner;
        CHECK_FALSE(lib.has_file("nothere.bmp")); // a name looked up and not found counts too
        CHECK_FALSE(lib.has_model("XYZ"));
        inner_names = inner.names();
    }
    CHECK(has(inner_names, "fnothere.bmp"));
    CHECK(has(inner_names, "aXYZ"));
    CHECK_FALSE(has(inner_names, "fhumch0001.bmp"));
    auto all = outer.names();
    CHECK(has(all, "fhumch0001.bmp"));
    CHECK(has(all, "fnothere.bmp"));
    CHECK(std::is_sorted(all->begin(), all->end()));
}

TEST_CASE("character lookups: a fresh thread has its own collector and restores the empty state") {
    CHECK_FALSE(CharacterLookups::active());
    {
        CharacterLookups outer;
        CharacterLookups::note('f', "main");
        bool before = true, during = false, after = true;
        CharacterLookups::Names worker_names;
        std::thread worker([&] {
            before = CharacterLookups::active();
            {
                CharacterLookups inner;
                CharacterLookups::note('f', "worker");
                during = CharacterLookups::active();
                worker_names = inner.names();
            }
            after = CharacterLookups::active();
        });
        worker.join();
        CHECK_FALSE(before);
        CHECK(during);
        CHECK_FALSE(after);
        REQUIRE(worker_names);
        CHECK(has(worker_names, "fworker"));
        CHECK_FALSE(has(worker_names, "fmain"));
        CHECK(CharacterLookups::active());
        CHECK(has(outer.names(), "fmain"));
        CHECK_FALSE(has(outer.names(), "fworker"));
    }
    CHECK_FALSE(CharacterLookups::active());
}

TEST_CASE("character lookups: only names a zone archive defines keep a result out of the shared cache") {
    auto global = archive("global_chr.s3d", {"humch0001.bmp", "elfch0001.bmp"});
    // The zone's archive has its own copy of one global texture and one texture of its own.
    auto zone = archive("qeynos2_chr.s3d", {"elfch0001.bmp", "qcmch0001.bmp"});
    CharacterLibrary plain({global, zone}, {}, 1);
    CharacterLibrary other({global}, {}, 1);

    auto names_of = [](const CharacterLibrary& lib, const std::string& file) {
        CharacterLookups rec;
        lib.read_file(file);
        return rec.names();
    };
    CHECK(plain.unaffected(names_of(plain, "humch0001.bmp")));
    CHECK_FALSE(plain.unaffected(names_of(plain, "elfch0001.bmp"))); // the zone has one by that name
    CHECK_FALSE(plain.unaffected(names_of(plain, "qcmch0001.bmp"))); // only the zone has it
    CHECK(plain.unaffected(names_of(plain, "missing.bmp")));         // nobody has it: the same everywhere
    // Without zone archives everything is unaffected; what the other zone looked up is affected here.
    CHECK(other.unaffected(names_of(other, "elfch0001.bmp")));
    CHECK_FALSE(plain.unaffected(names_of(other, "qcmch0001.bmp")));
    // Without a first zone archive (CharacterLibrary::load, the tools) nothing is a zone's.
    CharacterLibrary all({global, zone});
    CHECK(all.unaffected(names_of(all, "qcmch0001.bmp")));
}

TEST_CASE("shared character cache: what a library builds from the global archives alone goes into it") {
    auto shared = std::make_shared<SharedCharacterCache>();
    auto global = archive("gequip.s3d", {"it5.bmp"});
    CharacterLibrary a({global}, {}, 1);
    a.set_shared_cache(shared);
    CHECK_FALSE(a.item_mesh(5)); // no IT5 actor anywhere: nothing, and that is shared too
    REQUIRE(shared->items.contains(5));
    CHECK(has(shared->items.at(5).lookups, "aIT5"));

}

namespace pack_item {

bool on = false; // the pack in use gives IT5 a model

std::optional<ExtraItemModel> find(std::uint32_t number) {
    if (!on || number != 5) return std::nullopt;
    ExtraItemModel m;
    m.mesh.vertices.resize(3);
    m.mesh.indices = {0, 1, 2};
    return m;
}

} // namespace pack_item

TEST_CASE("shared character cache: another texture pack builds the item models and the dresses holding them again") {
    const std::size_t before = item_model_source_count();
    REQUIRE(register_item_model_source(ItemModelSource{pack_item::find, nullptr, nullptr}));
    pack_item::on = false;
    auto shared = std::make_shared<SharedCharacterCache>();
    auto global = archive("gequip.s3d", {"it5.bmp"});
    CharacterLibrary a({global}, {}, 1);
    a.set_shared_cache(shared);
    CHECK_FALSE(a.item_mesh(5)); // character select: no pack, the game's model (none here)
    REQUIRE(shared->items.contains(5));
    // A dressed mesh in the shared cache, as one holding IT5 would be.
    auto model = std::make_shared<const CharacterModel>();
    auto mesh = std::make_shared<const CharacterMesh>();
    auto names = std::make_shared<const std::vector<std::string>>();
    shared->dresses.emplace(std::pair{model.get(), std::string("key")},
                            SharedCharacterCache::Entry<std::shared_ptr<const CharacterMesh>>{mesh, names, 1});
    shared->owners[mesh.get()] = {names, nullptr};
    CHECK(a.shares(mesh.get()));

    pack_item::on = true;
    CHECK_FALSE(a.item_mesh(5)); // the same pack: the answer built under it stands

    // The character's settings set the pack as the zone loads: a new generation, the same folder or another.
    const std::filesystem::path folder = texture_overrides().folder();
    texture_overrides().set_folder(folder);
    CharacterLibrary b({global}, {}, 1); // the next zone's library
    b.set_shared_cache(shared);
    CHECK_FALSE(b.shares(mesh.get())); // dropped, so its GPU copy is not kept for the next zone
    CHECK(shared->dresses.empty());
    CHECK_FALSE(shared->owners.contains(mesh.get()));
    const auto fresh = b.item_mesh(5);
    REQUIRE(fresh);
    CHECK(fresh->mesh.indices.size() == 3);
    CHECK(b.item_mesh(5) == fresh);
    CHECK(a.item_mesh(5) == fresh); // the library of before drops its stale entry too
    CHECK(b.cache_memory().items == 1);
    texture_overrides().set_folder(folder);
    CHECK(b.item_mesh(5) != fresh);
    CHECK(fresh->mesh.indices.size() == 3); // an outstanding user keeps its mesh

    pack_item::on = false;
    truncate_item_model_sources_for_tests(before);
}

TEST_CASE("shared character cache: next_zone keeps what was handed out since the last zone change") {
    SharedCharacterCache cache;
    auto model = std::make_shared<const CharacterModel>();
    auto mesh = std::make_shared<const CharacterMesh>();
    auto names = std::make_shared<const std::vector<std::string>>();
    cache.models.emplace("HUM", SharedCharacterCache::Entry<std::shared_ptr<const CharacterModel>>{model, names, 1});
    cache.owners[model.get()] = {names, nullptr};
    cache.dresses.emplace(std::pair{model.get(), std::string("key")},
                          SharedCharacterCache::Entry<std::shared_ptr<const CharacterMesh>>{mesh, names, 1});
    cache.owners[mesh.get()] = {names, model.get()};
    cache.items.emplace(7, SharedCharacterCache::Entry<CharacterLibrary::ItemPtr>{nullptr, names, 1});

    cache.next_zone(); // all used in generation 1: kept
    CHECK(cache.generation() == 2);
    CHECK(cache.models.size() == 1);
    CHECK(cache.dresses.size() == 1);
    CHECK(cache.items.size() == 1);

    cache.models.at("HUM").used = 2; // the model handed out in zone 2, its dress and the item not
    cache.next_zone();
    CHECK(cache.models.size() == 1);
    CHECK(cache.dresses.empty());
    CHECK(cache.items.empty());
    CHECK(cache.owners.size() == 1);

    cache.next_zone(); // nothing handed out in zone 3
    CHECK(cache.models.empty());
    CHECK(cache.owners.empty());
}

TEST_CASE("shared character cache: libraries of two zones hand out the same global models and appearances" *
          doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    CharacterArchiveCache cache(false);
    auto first = cache.library_for_zone(game, "qeynos2");
    auto hum = first->model("HUM");
    REQUIRE(hum);
    game::Appearance look;
    auto dressed = first->dress(*hum, look);
    REQUIRE(dressed);
    CHECK(first->shares(hum.get()));
    CHECK(first->shares(dressed.get()));

    // The same zone again (the bazaar to the bazaar): everything the first one built is handed out.
    auto again = cache.library_for_zone(game, "qeynos2");
    CHECK(again->model("HUM") == hum);
    CHECK(again->dress(*hum, look) == dressed);

    auto other = cache.library_for_zone(game, "qeynos");
    if (other->shares(hum.get())) { // qeynos's own archives define nothing HUM looked up
        CHECK(other->model("HUM") == hum);
        CHECK(other->dress(*hum, look) == dressed);
    } else {
        CHECK(other->model("HUM") != hum);
    }
}

TEST_CASE("global archive index: zones' libraries share it, and a zone's actors override global ones as before") {
    // Global archives at level 0 (AAA, BBB) and level 2 (CCC); the zone's (level 2) redefine AAA and CCC.
    auto g0 = actor_archive("global_chr.s3d", {"AAA", "BBB"}, {"shared.bmp"}, std::byte{1});
    auto g2 = actor_archive("global2_chr.s3d", {"CCC"}, {}, std::byte{2});
    auto zone = actor_archive("tst_chr.s3d", {"AAA", "CCC", "ZZZ"}, {"shared.bmp", "zone.bmp"}, std::byte{3});
    auto index = std::make_shared<const CharacterArchiveIndex>(std::vector{g0, g2}, std::vector<int>{0, 2});
    CharacterLibrary in_zone(index, {zone});
    CharacterLibrary elsewhere(index, {});
    CHECK(in_zone.global_index() == index.get());
    CHECK(elsewhere.global_index() == index.get());
    CHECK(in_zone.archives().size() == 3);

    auto source = [](const CharacterLibrary& lib, const std::string& code) { return lib.build(code).source; };
    CHECK(source(in_zone, "AAA").starts_with("tst_chr.s3d"));     // a later level wins: the zone's
    CHECK(source(in_zone, "BBB").starts_with("global_chr.s3d"));  // only the global one
    CHECK(source(in_zone, "CCC").starts_with("global2_chr.s3d")); // the same level: the first loaded
    CHECK(source(in_zone, "ZZZ").starts_with("tst_chr.s3d"));
    CHECK(source(elsewhere, "AAA").starts_with("global_chr.s3d")); // the zone's tables are its own
    CHECK_FALSE(elsewhere.has_model("ZZZ"));
    // Files: the first archive's copy.
    REQUIRE(in_zone.read_file("shared.bmp"));
    CHECK(in_zone.read_file("shared.bmp")->front() == std::byte{1});
    CHECK(in_zone.read_file("zone.bmp")->front() == std::byte{3});

    // The same answers as one library over all the archives (how a zone's library was made before the index).
    CharacterLibrary flat({g0, g2, zone}, {0, 2, 2}, 2);
    for (const char* code : {"AAA", "BBB", "CCC", "ZZZ"}) CHECK(source(flat, code) == source(in_zone, code));
    // What the zone defines keeps a result out of the shared cache, as with the flat library.
    auto names_of = [](const CharacterLibrary& lib, const std::string& code) {
        CharacterLookups rec;
        lib.has_model(code);
        return rec.names();
    };
    CHECK_FALSE(in_zone.unaffected(names_of(in_zone, "AAA")));
    CHECK(in_zone.unaffected(names_of(in_zone, "BBB")));
    CHECK(elsewhere.unaffected(names_of(in_zone, "AAA")));
}

TEST_CASE("global archive index: CharacterArchiveCache builds it once, and again after clear()") {
    test::ScratchDir dir("chr-index");
    auto write = [&](const std::string& name, const std::vector<std::byte>& bytes) {
        std::ofstream(dir.path() / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write("global_chr.s3d", archive_bytes("global_chr.s3d", {"AAA", "BBB"}, {}, std::byte{1}));
    write("tst_chr.s3d", archive_bytes("tst_chr.s3d", {"AAA"}, {}, std::byte{3}));
    write("global5_chr.s3d", archive_bytes("global5_chr.s3d", {"CCC"}, {}, std::byte{4}));
    GameDir game(dir.path());
    // The lease rules alone: decoded WLDs go as the last lease ends (wld::WldFile's retained set off).
    const auto saved_budget = wld::WldFile::retain_budget();
    wld::WldFile::release_retained();
    wld::WldFile::set_retain_budget(0);
    struct Restore {
        std::size_t budget;
        ~Restore() { wld::WldFile::set_retain_budget(budget); }
    } restore{saved_budget};
    CharacterArchiveCache cache(false);
    auto a = cache.library_for_zone(game, "tst");
    auto b = cache.library_for_zone(game, "other");
    REQUIRE(a->global_index());
    CHECK(a->global_index() == b->global_index());
    for (const auto& ar : a->archives())
        for (const auto& w : ar->wlds) CHECK_FALSE(w.materialized());
    CHECK(a->has_model("CCC"));
    for (const auto& ar : a->archives())
        for (const auto& w : ar->wlds) CHECK_FALSE(w.materialized());
    CHECK(a->build("AAA").source.starts_with("tst_chr.s3d"));
    CHECK(b->build("AAA").source.starts_with("global_chr.s3d"));
    CHECK(a->build("BBB").source.starts_with("global_chr.s3d"));
    auto model = a->model("BBB");
    REQUIRE(model);
    const auto saved_vertices = model->vertices;
    auto look = a->dress(*model, game::Appearance{});
    REQUIRE(look);
    auto actor = a->actor_mesh("BBB");
    REQUIRE(actor);
    CHECK(actor->mesh.indices == model->indices);
    // A cached model and look own their geometry after all source leases have ended.
    for (const auto& ar : a->archives())
        for (const auto& w : ar->wlds) CHECK_FALSE(w.materialized());
    auto again = a->model("BBB");
    CHECK(again == model);
    CHECK(a->dress(*model, game::Appearance{}) == look);
    CHECK(model->vertices.size() == saved_vertices.size());
    REQUIRE_FALSE(model->vertices.empty());
    CHECK(model->vertices.front().position == saved_vertices.front().position);
    CHECK(a->cache_memory().models == 1); // local and shared entries refer to the same object
    CHECK(a->cache_memory().appearances == 1);
    for (const auto& ar : a->archives())
        if (ar->archive->label() == "global5_chr.s3d")
            for (const auto& w : ar->wlds) CHECK_FALSE(w.materialized());
    cache.clear(); // another asset folder or overlay: read and indexed again
    auto c = cache.library_for_zone(game, "tst");
    CHECK(c->global_index() != a->global_index());
    CHECK(c->build("AAA").source.starts_with("tst_chr.s3d"));
}

TEST_CASE("models built one after another from one character WLD decode it once while it is retained") {
    test::ScratchDir dir("chr-retain");
    auto bytes = archive_bytes("global_chr.s3d", {"AAA", "BBB", "CCC"}, {}, std::byte{1});
    std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    GameDir game(dir.path());
    const auto saved_budget = wld::WldFile::retain_budget();
    struct Restore {
        std::size_t budget;
        ~Restore() { wld::WldFile::set_retain_budget(budget); }
    } restore{saved_budget};
    auto decodes = [](const CharacterLibrary& lib) {
        std::size_t n = 0;
        for (const auto& ar : lib.archives())
            for (const auto& w : ar->wlds) n += w.decode_stats().decodes;
        return n;
    };
    SUBCASE("retained (the default budget)") {
        wld::WldFile::set_retain_budget(wld::WldFile::kDefaultRetainBudget);
        CharacterArchiveCache cache(false);
        auto lib = cache.library_for_zone(game, "tst");
        for (const char* code : {"AAA", "BBB", "CCC"}) REQUIRE(lib->model(code)); // each its own cache miss
        CHECK(decodes(*lib) == 1);
    }
    SUBCASE("not retained: each model decodes it again") {
        wld::WldFile::release_retained();
        wld::WldFile::set_retain_budget(0);
        CharacterArchiveCache cache(false);
        auto lib = cache.library_for_zone(game, "tst");
        for (const char* code : {"AAA", "BBB", "CCC"}) REQUIRE(lib->model(code));
        CHECK(decodes(*lib) == 3);
    }
}

TEST_CASE("global archive index: a zone's library resolves as one over all its archives" *
          doctest::skip(!hailstone::test::game_dir())) {
    // Every model a zone's own archives define, built through the shared index and through one library over the
    // global and zone archives: the same definition and the same clips. Also the time a zone's library takes.
    const auto& game = *hailstone::test::game_dir();
    CharacterArchiveCache cache(true);
    cache.library_for_zone(game, "");
    for (const char* zone : {"qeynos2", "gfaydark", "poknowledge"}) {
        auto t0 = std::chrono::steady_clock::now();
        auto lib = cache.library_for_zone(game, zone);
        auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        MESSAGE(std::string(zone) << "'s character library: " << ms << " ms");
        const auto& all = lib->archives();
        const std::size_t first = lib->global_index()->archives().size();
        std::vector<int> levels;
        auto by_name = global_archive_levels(game);
        for (std::size_t i = 0; i < first; ++i) {
            std::string label = all[i]->archive->label();
            label = label.substr(label.find_last_of("/\\") + 1);
            auto it = by_name.find(label);
            levels.push_back(it == by_name.end() ? kGlobalResourceLevel : it->second);
        }
        CharacterLibrary flat(all, levels, first);
        CHECK(flat.model_codes() == lib->model_codes());
        CharacterLibrary zone_only({all.begin() + static_cast<std::ptrdiff_t>(first), all.end()});
        for (const auto& code : zone_only.model_codes()) {
            auto a = flat.model(code);
            auto b = lib->model(code);
            REQUIRE(bool(a) == bool(b));
            if (!a) continue;
            CHECK(a->source == b->source);
            CHECK(a->clips.size() == b->clips.size());
            CHECK(a->vertices.size() == b->vertices.size());
        }
    }
}

TEST_CASE("character libraries: one zone's dressed on a worker thread while the main thread uses the next zone's") {
    // render::ActorRenderer dresses on a worker while the main thread chooses models and, at a zone change, makes
    // the next zone's library (SharedCharacterCache::next_zone): the libraries of one CharacterArchiveCache share
    // a mutex, as they share their caches. Run under ThreadSanitizer to see a race (docs/hardening.md).
    test::ScratchDir dir("chr-threads");
    auto write = [&](const std::string& name, const std::vector<std::byte>& bytes) {
        std::ofstream(dir.path() / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write("global_chr.s3d", archive_bytes("global_chr.s3d", {"AAA", "BBB", "IT5"}, {"a.bmp"}, std::byte{1}));
    write("tst_chr.s3d", archive_bytes("tst_chr.s3d", {"AAA"}, {"a.bmp"}, std::byte{3}));
    GameDir game(dir.path());
    CharacterArchiveCache cache(false);
    auto zone = cache.library_for_zone(game, "tst");
    std::shared_ptr<const CharacterMesh> first;
    int missing = 0; // (no assertions on the worker thread)
    std::thread worker([&] {
        for (int i = 0; i < 200; ++i) {
            for (const char* code : {"AAA", "BBB"}) {
                auto m = zone->model(code);
                if (!m) {
                    ++missing;
                    continue;
                }
                game::Appearance look;
                look.texture = static_cast<std::uint8_t>(i % 7);
                auto mesh = zone->dress(*m, look);
                if (i == 0 && std::string(code) == "AAA") first = mesh;
            }
            zone->texture("a.bmp", false);
            zone->item_mesh(5);
        }
    });
    std::vector<std::shared_ptr<const CharacterLibrary>> others;
    for (int i = 0; i < 20; ++i) {
        auto next = cache.library_for_zone(game, i % 2 ? "tst" : "other");
        auto m = next->model("BBB");
        CHECK(m);
        if (m) next->shares(m.get());
        next->has_model("ZZZ");
        next->read_file("a.bmp");
        others.push_back(std::move(next));
    }
    worker.join();
    CHECK(missing == 0);
    REQUIRE(first);
    game::Appearance look;
    look.texture = 0;
    CHECK(zone->dress(*zone->model("AAA"), look) == first); // the library's own cache, not another zone's
}

TEST_CASE("Only items the rig can attach distinguish a shared appearance") {
    CharacterLibrary lib({actor_archive("global_chr.s3d", {"AAA", "IT5"}, {}, std::byte{1})});
    const auto model = lib.model("AAA");
    REQUIRE(model);
    const auto bare = lib.dress(*model, {});
    REQUIRE(bare);
    using Queue = render::ActorDressQueue<int>;
    Queue::Ready ready;
    Queue queue(ready);
    const auto points = HandPoints::for_model(*model);
    for (unsigned id = 1; id <= 48; ++id) {
        game::Appearance equipment;
        for (auto slot : {game::kSlotPrimary, game::kSlotSecondary}) {
            equipment.material[slot] = id;
            equipment.material_variation[slot] = equipment.elite_material[slot] = id;
            equipment.tint[slot] = equipment.hero_forge[slot] = equipment.new_armor_type[slot] = id;
        }
        auto look = equipment;
        points.resolve(look, nullptr);
        CHECK(look == game::Appearance{});
        CHECK(lib.dress(*model, equipment) == bare);
        CHECK(equipment.material[game::kSlotPrimary] == id);
        queue.submit(id, model, look, [] { return 1; }, core::JobPriority::Normal);
    }
    queue.wait_idle();
    queue.poll();
    REQUIRE(ready.size() == 48);
    for (unsigned id = 2; id <= 48; ++id) CHECK(ready.at(id) == ready.at(1));
    game::Appearance outfit;
    outfit.tint[game::kSlotChest] = 0xff774411;
    CHECK(lib.dress(*model, outfit) != bare);
}

TEST_CASE("Hand points preserve shield classification, borrowed names and left-hand fallback") {
    for (bool eqg : {false, true}) {
        CharacterModel model;
        model.code = "AAA";
        model.eqg = eqg;
        model.bone_names = {eqg ? "armr_weap" : "BBBR_POINT_DAG", eqg ? "ARML_SHLD" : "AAASHIELD_POINT_DAG"};
        const auto points = HandPoints::for_model(model);
        game::Appearance look;
        look.material[game::kSlotPrimary] = 5;
        look.material[game::kSlotSecondary] = 9;
        auto shown = look;
        points.resolve(shown, nullptr);
        CHECK(shown.material[game::kSlotPrimary] == 5);
        CHECK(shown.material[game::kSlotSecondary] == 0);
        game::AppearanceData data;
        data.actor_tags.parse("9^1^0^0^0^0^0^0^0^0\n");
        shown = look;
        points.resolve(shown, &data);
        CHECK(shown == look);
        model.bone_names = {eqg ? "ARML_WEAP" : "AAAL_POINT_DAG"};
        const auto left = HandPoints::for_model(model);
        for (bool shield : {false, true}) {
            shown = look;
            left.resolve(shown, shield ? &data : nullptr);
            CHECK(shown.material[game::kSlotPrimary] == 0);
            CHECK(shown.material[game::kSlotSecondary] == 9);
        }
    }
}

TEST_CASE("standalone actors keep global equipment without retaining a zone's model override") {
    test::ScratchDir dir("chr-standalone");
    auto write = [&](const std::string& name, const std::vector<std::byte>& bytes) {
        std::ofstream(dir.path() / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write("global_chr.s3d", archive_bytes("global_chr.s3d", {"IT5"}, {"a.bmp"}, std::byte{1}));
    write("aaa_chr.s3d", archive_bytes("aaa_chr.s3d", {"AAA"}, {"own.bmp"}, std::byte{2}));
    write("tst_chr.s3d", archive_bytes("tst_chr.s3d", {"AAA"}, {"zone.bmp"}, std::byte{3}));
    GameDir game(dir.path());
    auto check = [](const CharacterLibrary& lib) {
        auto model = lib.model("AAA");
        REQUIRE(model);
        CHECK(model->source.starts_with("aaa_chr.s3d"));
        CHECK(lib.has_file("own.bmp"));
        CHECK_FALSE(lib.has_file("zone.bmp"));
        // Give the static fixture's single bone a grip to test the same dressing path as a skeletal NPC.
        auto body = *model;
        body.bone_names.at(0) = "AAAR_POINT_DAG";
        game::Appearance look;
        auto bare = lib.dress(body, look);
        REQUIRE(bare);
        look.material[game::kSlotPrimary] = 5;
        auto equipped = lib.dress(body, look);
        REQUIRE(equipped);
        CHECK(equipped->indices.size() == bare->indices.size() + body.indices.size());
    };
    check(CharacterLibrary::load(game, "other"));
    CharacterArchiveCache cache;
    auto first = cache.library_for_zone(game, "other");
    check(*first);
    auto zone = cache.library_for_zone(game, "tst");
    auto local = zone->model("AAA");
    REQUIRE(local);
    CHECK(local->source.starts_with("tst_chr.s3d"));
    auto again = cache.library_for_zone(game, "other");
    check(*again);
    CHECK(first->model("AAA") == again->model("AAA"));
    cache.clear();
    check(*first);
}

TEST_CASE("standalone actors share eligible items, skip missing grips and release zone-local dresses") {
    test::ScratchDir dir("chr-standalone-items");
    auto write = [&](const std::string& name, std::initializer_list<std::string> codes) {
        auto bytes = archive_bytes(name, codes, {}, std::byte{1});
        std::ofstream(dir.path() / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write("global_chr.s3d", {"IT5"});
    write("aaa_chr.s3d", {"AAA"});
    write("bbb_chr.s3d", {"BBB"});
    write("ccc_chr.s3d", {"CCC", "IT5"}); // a private definition with the same number
    write("ddd_chr.s3d", {"DDD"});
    GameDir game(dir.path());
    auto dress = [](const CharacterLibrary& lib, const std::string& code, bool grip = true) {
        auto model = lib.model(code);
        REQUIRE(model);
        auto body = *model;
        if (grip) body.bone_names.at(0) = code + "R_POINT_DAG";
        game::Appearance look;
        look.material[game::kSlotPrimary] = 5;
        auto mesh = lib.dress(body, look);
        REQUIRE(mesh);
        CHECK(mesh->indices.size() == body.indices.size() * (grip ? 2 : 1));
        return mesh;
    };
    SUBCASE("one-shot library uses the same source rules") {
        auto lib = CharacterLibrary::load(game, "other");
        dress(lib, "AAA");
        dress(lib, "BBB");
        REQUIRE(lib.item_mesh(5));
        CHECK(lib.cache_memory().items == 1);
        dress(lib, "CCC");
        CHECK(lib.cache_memory().items == 2);
    }
    SUBCASE("the global item bridges one idle generation, even when first requested by a standalone actor") {
        CharacterArchiveCache cache;
        auto lib = cache.library_for_zone(game, "other");
        dress(*lib, "DDD", false);
        CHECK(lib->cache_memory().items == 0);
        auto retained = dress(*lib, "AAA");
        std::weak_ptr<const CharacterMesh> released = dress(*lib, "BBB");
        REQUIRE_FALSE(released.expired());
        const auto item = lib->item_mesh(5);
        REQUIRE(item);
        CHECK(lib->cache_memory().items == 1);
        dress(*lib, "CCC");
        CHECK(lib->cache_memory().items == 2);
        lib = cache.library_for_zone(game, "next");
        CHECK(released.expired());
        CHECK_FALSE(retained->indices.empty()); // an in-flight appearance remains valid
        CHECK(lib->cache_memory().appearances == 0);
        CHECK(lib->cache_memory().items == 1);
        CHECK(lib->item_mesh(5) == item);
        for (int n = 0; n < 3; ++n) {
            dress(*lib, "BBB");
            CHECK(lib->cache_memory().items == 1);
            lib = cache.library_for_zone(game, "again");
        }
        lib = cache.library_for_zone(game, "idle");
        CHECK(lib->cache_memory().items == 0);
        CHECK(lib->cache_memory().appearances == 0);
    }
}

TEST_CASE("standalone actor: a siren outside the zone manifest keeps shared animation tracks and held effects" *
          doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    if (!game.exists("sir_chr.s3d") || !game.exists("chardokb_chr.txt")) return;
    CharacterArchiveCache cache(true);
    auto declared = cache.library_for_zone(game, "chardokb");
    auto reference = declared->model("SIR");
    if (!reference || !reference->source.starts_with("sir_chr.s3d") || !reference->clips.contains("L01")) return;
    auto outside = cache.library_for_zone(game, "qeynos2");
    auto model = outside->model("SIR");
    REQUIRE(model);
    if (model->source != reference->source) return; // a zone-specific replacement
    CHECK(model->clips.contains("L01"));
    CHECK(model->clips.contains("C01") == reference->clips.contains("C01"));
    game::Appearance look;
    look.material[game::kSlotPrimary] = 62;
    auto equipped = outside->dress(*model, look);
    auto expected = declared->dress(*reference, look);
    REQUIRE(equipped);
    REQUIRE(expected);
    CHECK(equipped->indices.size() == expected->indices.size());
    CHECK(equipped->emitters.size() == expected->emitters.size());
}

TEST_CASE("actor model queue: unmapped races try live codes before the human fallback") {
    auto library = std::make_shared<CharacterLibrary>(
        std::vector{actor_archive("global_chr.s3d", {"HUM", "HUF", "AAA", "BBB"}, {}, std::byte{1})});
    auto tables = std::make_shared<game::HeightTables>();
    tables->racedata_codes[900 * 4] = "AAA";
    tables->racedata_codes[900 * 4 + 2] = "BBB";
    tables->racedata_codes[1 * 4] = "BBB";
    render::ActorModelQueue queue;
    auto check = [&](std::uint16_t race, std::uint8_t gender, const char* code, bool fallback) {
        auto picked = queue.lookup(library, tables, race, gender, false);
        REQUIRE(picked);
        REQUIRE(picked->model);
        CHECK(picked->model->code == code);
        CHECK(picked->human_fallback == fallback);
    };
    check(900, 0, "AAA", false);
    check(900, 1, "BBB", false);
    check(1, 0, "HUM", false);
    check(901, 1, "HUF", true);
    auto world = std::make_unique<game::WorldState>();
    world->spawns[1].race = 901;
    world->make_actors([](const game::Spawn&) { return std::optional(game::WorldState::ActorModel{false, true}); });
    CHECK(world->spawns[1].human_actor);
    CHECK(world->spawns[1].race == 901);
}

TEST_CASE("actor model queue: first sightings coalesce, then supply world updates and hidden poses without a GPU") {
    test::ScratchDir dir("chr-model-queue");
    auto bytes = archive_bytes("global_chr.s3d", {"HUM", "HUF", "AAA"}, {"a.bmp"}, std::byte{1});
    std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    GameDir game(dir.path());
    CharacterArchiveCache cache(false);
    auto library = cache.library_for_zone(game, "tst");
    auto tables = std::make_shared<game::HeightTables>();
    tables->racedata_codes[2 * 4] = "AAA"; // race 2's male live name, no BAM in these archives
    render::ActorModelQueue queue;
    auto world = std::make_unique<game::WorldState>();
    auto& spawn = world->spawns[13];
    spawn.id = 13;
    spawn.race = 2;
    spawn.position = {10, 20, 30};
    auto actor = [&](const game::Spawn& s) -> std::optional<game::WorldState::ActorModel> {
        auto choice = queue.lookup(library, tables, s.race, s.gender, true);
        if (!choice) return std::nullopt;
        return game::WorldState::ActorModel{false, choice->human_fallback};
    };
    CHECK(world->make_actors(actor).empty());
    CHECK_FALSE(spawn.actor_made);
    CHECK(spawn.race == 2);
    queue.wait_idle(); // even a completed job is pending until the owner polls
    CHECK(world->make_actors(actor).empty());
    CHECK(queue.stats().pending == 1);
    queue.poll();
    CHECK(world->make_actors(actor).size() == 1);
    CHECK(spawn.actor_made);
    CHECK(spawn.race == 2);
    auto choice = queue.lookup(library, tables, 2, 0, true);
    REQUIRE(choice);
    REQUIRE(choice->model);
    CHECK(choice->model == library->model("AAA"));
    glm::mat4 transform(0.0f);
    REQUIRE(render::ActorRenderer::undrawn_transform(spawn, choice->model.get(), {}, tables.get(), transform));
    CHECK(glm::vec3(transform[3]) == spawn.position);
    CHECK(queue.stats().resolved == 1);
    CHECK(queue.stats().synchronous == 0);
    CHECK(queue.stats().pending == 0);

    // An immediate consumer can take over a queued lookup. Its late result cannot replace the answer.
    CHECK_FALSE(queue.lookup(library, tables, 3, 1, true));
    auto fallback = queue.lookup(library, tables, 3, 1, false);
    REQUIRE(fallback);
    CHECK(fallback->human_fallback);
    CHECK(fallback->model == library->model("HUF"));
    queue.wait_idle();
    queue.poll();
    CHECK(queue.stats().resolved == 1);
    CHECK(queue.stats().synchronous == 1);
    CHECK(queue.stats().pending == 0);
    CHECK_FALSE(queue.lookup(library, tables, 1, 0, true));
    queue.stop();
    CHECK(queue.stats().pending == 0);
    CHECK_FALSE(queue.lookup(library, tables, 2, 0, true)); // no retained choices in the next zone
}

TEST_CASE("actor appearance jobs: repeated first-look changes finish a shared unarmed body") {
    using Queue = render::ActorDressQueue<int>;
    using core::JobPriority;
    Queue::Ready ready;
    Queue queue(ready);
    const auto model = std::make_shared<CharacterModel>();
    game::Appearance a, b, body;
    a.material[game::kSlotPrimary] = 1;
    b.material[game::kSlotPrimary] = 2;
    render::FirstAppearance first;
    auto requested = a;
    CHECK_FALSE(first.needs_body(a, a));
    for (int frame = 1; frame <= 12; ++frame) {
        const auto& desired = frame % 2 ? b : a;
        const auto& next = first.needs_body(requested, desired) ? body : desired;
        if (!(next == requested)) {
            requested = next;
            queue.submit(1, model, requested, [frame] { return frame; }, JobPriority::Highest);
        }
        if (frame == 1) CHECK(requested == b);
        else CHECK(requested == body);
        queue.wait_idle();
        queue.poll();
    }
    CHECK(*ready.at(1) == 2); // the first body job survived every subsequent change
    queue.submit(2, model, body, [] { return 99; }, JobPriority::Normal);
    CHECK(ready.at(2) == ready.at(1));
    queue.cancel(1);
    first = {}; // spawn replacement
    CHECK_FALSE(first.needs_body(a, b));
    queue.submit(1, model, b, [] { return 42; }, JobPriority::Highest);
    queue.wait_idle();
    queue.poll();
    CHECK(*ready.at(1) == 42);
    CHECK(*ready.at(2) == 2);
}

TEST_CASE("actor appearance jobs: one preparation serves a crowd across cancellation and the upload wait") {
    using Queue = render::ActorDressQueue<int>;
    using core::JobPriority;
    const auto model = std::make_shared<CharacterModel>();
    const auto other = std::make_shared<CharacterModel>();
    game::Appearance look, changed;
    changed.material[game::kSlotPrimary] = 100;
    int builds = 0;
    Queue::Ready ready;
    Queue queue(ready);
    const auto submit = [&](std::uint32_t id, const auto& rig, const auto& appearance, int value) {
        queue.submit(id, rig, appearance, [&, value] { ++builds; return value; }, JobPriority::Normal);
    };
    submit(1, model, look, 1);
    for (std::uint32_t i = 2; i <= 240; ++i) submit(i, model, look, 2);
    CHECK(queue.prioritize_pending(240, JobPriority::Highest));
    queue.cancel(1); // first requester despawned, the others still want it
    submit(2, model, changed, 3);
    submit(3, other, look, 4);
    queue.wait_idle();
    queue.poll();
    CHECK(builds == 3);
    REQUIRE(ready.size() == 239);
    CHECK(*ready.at(2) == 3);
    CHECK(*ready.at(3) == 4);
    CHECK(*ready.at(4) == 1);
    CHECK(ready.at(4) == ready.at(240));
    submit(1, model, look, 5); // replacement while the completed plan still waits for budget
    CHECK(ready.at(1) == ready.at(4));
    queue.cancel(4);
    CHECK_FALSE(ready.contains(4));
    submit(3, model, look, 6); // replace a completed, different model
    CHECK(ready.at(3) == ready.at(1));
    queue.wait_idle();
    CHECK(builds == 3);
    for (std::uint32_t i = 1; i <= 240; ++i) queue.cancel(i);
    CHECK(ready.empty());
    submit(1, model, look, 7);
    queue.cancel(1);
    queue.wait_idle();
    queue.poll();
    CHECK(ready.empty());
    CHECK_FALSE(queue.prioritize_pending(1, JobPriority::Normal));
}

TEST_CASE("actor models: player and target first, then in-range actors, keeping hidden geometry requests") {
    using core::JobPriority;
    auto world = std::make_unique<game::WorldState>();
    world->player_id = 11;
    world->target_id = 12;
    auto priority = [&](std::uint32_t id, bool hidden, float distance) {
        return render::ActorModelQueue::priority(*world, id, hidden, distance, 100.0f);
    };
    CHECK(priority(11, true, 1.0f) == JobPriority::Highest);
    CHECK(priority(12, false, 300.0f) == JobPriority::Highest);
    CHECK(priority(13, false, 100.0f) == JobPriority::High);
    CHECK(priority(14, false, 101.0f) == JobPriority::Normal);
    CHECK(priority(15, true, 1.0f) == JobPriority::Normal);
    CHECK(render::ActorModelQueue::priority(*world, 16, false, 300.0f, 0.0f) == JobPriority::High);

    auto library = std::make_shared<CharacterLibrary>(
        std::vector{actor_archive("global_chr.s3d", {"HUM"}, {}, std::byte{1})});
    render::ActorModelQueue queue;
    CHECK_FALSE(queue.lookup(library, {}, 1, 0, true, priority(15, true, 1.0f)));
    world->target_id = 15;
    CHECK_FALSE(queue.lookup(library, {}, 1, 0, true, priority(15, false, 1.0f)));
    CHECK(queue.stats().pending == 1);
    queue.wait_idle();
    queue.poll();
    REQUIRE(queue.stats().resolved == 1);
    auto choice = queue.lookup(library, {}, 1, 0, true);
    REQUIRE(choice);
    CHECK(choice->model == library->model("HUM"));
    CHECK(queue.stats().synchronous == 0);
}

TEST_CASE("character libraries: dressed looks nobody wears are dropped as the cache grows, worn ones kept") {
    // Each distinct look (an NPC tint here) is a whole dressed mesh: a zone that shows many must not keep them all.
    test::ScratchDir dir("chr-dress-cap");
    auto write = [&](const std::string& name, const std::vector<std::byte>& bytes) {
        std::ofstream(dir.path() / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write("global_chr.s3d", archive_bytes("global_chr.s3d", {"BBB"}, {"a.bmp"}, std::byte{1}));
    write("tst_chr.s3d", archive_bytes("tst_chr.s3d", {"AAA"}, {"a.bmp"}, std::byte{3}));
    GameDir game(dir.path());
    CharacterArchiveCache cache(false);
    bool global = false;
    SUBCASE("zone archive") {}
    SUBCASE("shared across zones") { global = true; }
    auto zone = cache.library_for_zone(game, global ? "other" : "tst");
    auto model = zone->model(global ? "BBB" : "AAA");
    REQUIRE(model);
    game::Appearance worn_look;
    worn_look.npc_tint = 1;
    auto worn = zone->dress(*model, worn_look);
    REQUIRE(worn);
    REQUIRE(zone->shares(worn.get()) == global);
    game::Appearance again;
    again.npc_tint = 2;
    std::weak_ptr<const CharacterMesh> released = zone->dress(*model, again);
    REQUIRE_FALSE(released.expired());
    std::size_t most = 0;
    for (std::uint32_t tint = 3; tint < 3000; ++tint) {
        game::Appearance look;
        look.npc_tint = tint;
        CHECK(zone->dress(*model, look)); // used and let go
        if (tint % 50 == 0) most = std::max(most, zone->cache_memory().appearances);
    }
    CHECK(most <= 512);
    CHECK(zone->cache_memory().appearances <= 512);
    // The worn look is still the same mesh; a dropped one is dressed again.
    CHECK(zone->dress(*model, worn_look) == worn);
    CHECK(released.expired());
    CHECK(zone->dress(*model, again));
    if (global) {
        auto next = cache.library_for_zone(game, "another");
        REQUIRE(next->model("BBB") == model);
        CHECK(next->dress(*model, worn_look) == worn);
    }
}

TEST_CASE("character libraries: dressing real models on a worker while the main thread builds others" *
          doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    CharacterArchiveCache cache(true);
    auto lib = cache.library_for_zone(game, "qeynos2");
    std::size_t textures = 0;
    std::thread worker([&] {
        for (const char* code : {"HUM", "HUF", "ELM", "DAF", "BAM", "QCM"}) {
            auto m = lib->model(code);
            if (!m) continue;
            for (int t = 0; t < 3; ++t) {
                game::Appearance look;
                look.texture = static_cast<std::uint8_t>(t);
                auto mesh = lib->dress(*m, look);
                if (!mesh) continue;
                for (const auto& mat : mesh->materials)
                    if (!mat.frames.empty() && lib->texture(mat.frames.front(), false)) ++textures;
            }
        }
    });
    for (const char* code : {"GNM", "TRM", "OGF", "SKE", "GOB", "ORC", "WOL", "BEA"}) {
        lib->model(code);
        lib->has_model(code);
    }
    auto next = cache.library_for_zone(game, "qeynos");
    next->model("HUM");
    worker.join();
    CHECK(textures > 0);
}
