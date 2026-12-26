// assets::SharedCharacterCache and CharacterLookups: what zones' character libraries share, and what a zone's own
// archives keep out of it.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_set>

#include "assets/character.h"
#include "assets/character_hands.h"
#include "assets/item_model_hooks.h"
#include "assets/models_ahead.h"
#include "assets/texture_overrides.h"
#include "core/worker_pool.h"
#include "game/appearance.h"
#include "game/appearance_data.h"
#include "game/spawn_heights.h"
#include "render/actor_dress_queue.h"
#include "render/actor_renderer.h"
#include "render/gpu.h"
#include "render/texture_claims.h"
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

TEST_CASE("character archives: parallel open_archives and the global-plus-zone batch match the sequential path") {
    test::ScratchDir dir("chr-parallel");
    auto write = [&](const std::string& name, const std::vector<std::byte>& bytes) {
        std::ofstream(dir.path() / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write("global_chr.s3d", archive_bytes("global_chr.s3d", {"AAA", "BBB"}, {"shared.bmp", "a.bmp"}, std::byte{1}));
    write("global2_chr.s3d", archive_bytes("global2_chr.s3d", {"CCC"}, {}, std::byte{2}));
    write("tst_chr.s3d", archive_bytes("tst_chr.s3d", {"AAA", "DDD"}, {"shared.bmp", "b.bmp"}, std::byte{3}));
    write("tst_chr2.s3d", std::vector<std::byte>{std::byte{0}, std::byte{1}, std::byte{2}, std::byte{3}});
    write("broken_chr.s3d", std::vector<std::byte>{std::byte{9}, std::byte{8}, std::byte{7}, std::byte{6}});
    GameDir game(dir.path());

    struct Snapshot {
        std::vector<std::string> labels;
        std::vector<std::string> codes;
        std::vector<std::string> sources;
        std::vector<std::size_t> vertices;
        std::vector<std::uint32_t> indices;
        std::vector<std::string> dressed_materials;
        std::vector<std::byte> shared_bytes;
        std::vector<std::byte> own_bytes;
    };
    auto open_run = [&](bool with_pool) {
        std::unique_ptr<core::WorkerPool> pool;
        if (with_pool) pool = std::make_unique<core::WorkerPool>(3);
        core::WorkerPool* previous = core::workers();
        core::set_workers(pool.get());
        auto archives = CharacterLibrary::open_archives(
            game, {"global_chr.s3d", "missing.s3d", "broken_chr.s3d", "global2_chr.s3d", "tst_chr.s3d"});
        core::set_workers(previous);
        Snapshot s;
        for (const auto& a : archives) s.labels.push_back(a->archive->label());
        // global_chr and global2 at level 0, tst at level 2: the zone's AAA overrides the global one.
        CharacterLibrary lib(archives, {0, 0, 2});
        s.codes = lib.model_codes();
        for (const char* code : {"AAA", "BBB", "CCC", "DDD"}) {
            CHECK(lib.has_model(code));
            auto model = lib.model(code);
            REQUIRE(model);
            s.sources.push_back(model->source);
            s.vertices.push_back(model->vertices.size());
        }
        auto model = lib.model("BBB");
        REQUIRE(model);
        if (auto dressed = lib.dress(*model, game::Appearance{})) {
            s.indices = dressed->indices;
            for (const auto& material : dressed->materials) s.dressed_materials.push_back(material.frames.empty() ? "" : material.frames.front());
        }
        if (auto bytes = lib.read_file("shared.bmp")) s.shared_bytes = *bytes;
        if (auto bytes = lib.read_file("b.bmp")) s.own_bytes = *bytes;
        return s;
    };
    const Snapshot sequential = open_run(false);
    const Snapshot parallel = open_run(true);
    CHECK(sequential.labels == std::vector<std::string>{"global_chr.s3d", "global2_chr.s3d", "tst_chr.s3d"});
    CHECK(parallel.labels == sequential.labels);
    CHECK(parallel.codes == sequential.codes);
    CHECK(parallel.sources == sequential.sources);
    CHECK(parallel.vertices == sequential.vertices);
    CHECK(parallel.indices == sequential.indices);
    CHECK(parallel.dressed_materials == sequential.dressed_materials);
    CHECK(parallel.shared_bytes == sequential.shared_bytes);
    CHECK(parallel.own_bytes == sequential.own_bytes);
    CHECK(sequential.shared_bytes.front() == std::byte{1}); // textures come from the first archive in load order

    auto cache_run = [&](bool with_pool) {
        std::unique_ptr<core::WorkerPool> pool;
        if (with_pool) pool = std::make_unique<core::WorkerPool>(3);
        core::WorkerPool* previous = core::workers();
        core::set_workers(pool.get());
        CharacterArchiveCache cache(false);
        auto lib = cache.library_for_zone(game, "tst");
        core::set_workers(previous);
        Snapshot s;
        for (const auto& a : lib->archives()) s.labels.push_back(a->archive->label());
        s.codes = lib->model_codes();
        for (const char* code : {"AAA", "BBB", "DDD"}) {
            auto model = lib->model(code);
            REQUIRE(model);
            s.sources.push_back(model->source);
            s.vertices.push_back(model->vertices.size());
        }
        auto model = lib->model("BBB");
        REQUIRE(model);
        if (auto dressed = lib->dress(*model, game::Appearance{})) s.indices = dressed->indices;
        return s;
    };
    const Snapshot cache_sequential = cache_run(false);
    const Snapshot cache_parallel = cache_run(true);
    CHECK(cache_sequential.labels == std::vector<std::string>{"global_chr.s3d", "tst_chr.s3d"});
    CHECK(cache_parallel.labels == cache_sequential.labels);
    CHECK(cache_parallel.codes == cache_sequential.codes);
    CHECK(cache_parallel.sources == cache_sequential.sources);
    CHECK(cache_parallel.vertices == cache_sequential.vertices);
    CHECK(cache_parallel.indices == cache_sequential.indices);
    CHECK(cache_sequential.sources.front().starts_with("tst_chr.s3d"));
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

TEST_CASE("character libraries: a file is read while another thread holds the library's mutex") {
    test::ScratchDir dir("chr-read-unlocked");
    auto write = [&](const std::string& name, const std::vector<std::byte>& bytes) {
        std::ofstream(dir.path() / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write("global_chr.s3d", archive_bytes("global_chr.s3d", {"AAA"}, {"a.bmp", "both.bmp"}, std::byte{1}));
    write("tst_chr.s3d", archive_bytes("tst_chr.s3d", {"BBB"}, {"b.bmp", "both.bmp"}, std::byte{3}));
    const std::vector<std::byte> eqg_file(8, std::byte{5});
    write("pma.eqg", make_pfs({{"c_pma_bd_s02_c.dds", eqg_file}, {"other.dds", eqg_file}}));
    GameDir game(dir.path());
    CharacterArchiveCache cache(false);
    auto shared = cache.library_for_zone(game, "tst");
    CharacterLibrary lib = *shared;
    auto mutex = std::make_shared<std::recursive_mutex>();
    lib.set_mutex(mutex);

    // A global archive's, the zone's, and the first of the two for a name both have.
    std::vector<std::optional<std::vector<std::byte>>> read;
    std::unique_lock held(*mutex);
    auto reader = std::async(std::launch::async, [&] {
        for (const char* name : {"A.BMP", "b.bmp", "both.bmp"}) read.push_back(lib.read_file(name));
    });
    const bool done = reader.wait_for(std::chrono::seconds(20)) == std::future_status::ready;
    held.unlock(); // before the check, so a reader that does wait can end
    reader.get();
    CHECK(done);
    REQUIRE(read.size() == 3);
    CHECK(read[0] == std::vector<std::byte>(8, std::byte{1}));
    CHECK(read[1] == std::vector<std::byte>(8, std::byte{3}));
    CHECK(read[2] == std::vector<std::byte>(8, std::byte{1}));

    // An EQG archive's: its own model's texture opens it, then its other members are found, by the item's archive too.
    CHECK_FALSE(lib.read_file("other.dds"));
    CHECK(lib.read_file("C_PMA_bd_s02_c.dds") == eqg_file);
    CHECK(lib.read_file("other.dds") == eqg_file);
    CHECK(lib.read_file("Other.dds", "pma.eqg") == eqg_file);
    CHECK_FALSE(lib.read_file("missing.dds", "pma.eqg"));
    CHECK_FALSE(lib.read_file("missing.dds"));
}

TEST_CASE("character libraries: without a texture pack no map is looked for, and its name is still noted") {
    REQUIRE(texture_overrides().size() == 0);
    CHECK_FALSE(texture_maps_possible());
    CharacterLibrary lib({archive("global_chr.s3d", {"a.bmp"})});
    CharacterLookups rec;
    CHECK_FALSE(lib.texture_map("A.bmp", TextureMap::Normal));
    CHECK(has(rec.names(), "fa.bmp"));

    test::ScratchDir pack("chr-no-maps");
    std::ofstream(pack.path() / "a.n.png") << "x";
    texture_overrides().set_folder(pack.path());
    CHECK(texture_maps_possible());
    texture_overrides().set_material_maps(false);
    CHECK_FALSE(texture_maps_possible());
    texture_overrides().set_material_maps(true);
    texture_overrides().set_folder({});
    CHECK_FALSE(texture_maps_possible());
}

namespace {

// FNV-1a over everything a look is made of, so two makings of it can be compared byte for byte.
class Digest {
public:
    void bytes(const void* data, std::size_t size) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) hash_ = (hash_ ^ p[i]) * 0x100000001b3ull;
    }
    template <class T> void value(const T& v) requires(std::is_arithmetic_v<T> || std::is_enum_v<T>) {
        bytes(&v, sizeof v);
    }
    void text(const std::string& s) {
        value(s.size());
        bytes(s.data(), s.size());
    }
    template <class T> void list(const std::vector<T>& v) {
        value(v.size());
        bytes(v.data(), v.size() * sizeof(T));
    }
    std::uint64_t get() const { return hash_; }

private:
    std::uint64_t hash_ = 0xcbf29ce484222325ull;
};

std::uint64_t mesh_digest(const CharacterMesh& mesh) {
    static_assert(sizeof(SkinnedVertex) == 80); // no padding
    Digest d;
    d.list(mesh.vertices);
    d.list(mesh.indices);
    d.list(mesh.tints);
    d.value(mesh.held_reach);
    d.value(mesh.first_held_vertex);
    d.value(mesh.parts.size());
    for (const auto& p : mesh.parts) {
        d.value(p.first_index);
        d.value(p.index_count);
        d.value(p.material);
    }
    d.value(mesh.materials.size());
    for (const auto& m : mesh.materials) {
        d.text(m.name);
        d.text(m.tint_layer);
        d.value(m.blend);
        d.value(m.frames.size());
        for (const auto& f : m.frames) d.text(f);
    }
    d.value(mesh.skin_bindings.size());
    for (const auto& b : mesh.skin_bindings) {
        d.value(b.host_bone);
        d.bytes(&b.local, sizeof b.local);
    }
    d.value(mesh.emitters.size());
    for (const auto& e : mesh.emitters) {
        d.value(e.bone);
        d.bytes(&e.local, sizeof e.local);
        d.value(e.held_item);
        d.text(e.model_code);
        d.text(e.emitter.point);
        d.value(e.secondary);
        d.value(e.cloud != nullptr);
    }
    return d.get();
}

struct MadeLook {
    std::uint64_t mesh = 0;
    std::map<std::string, std::uint64_t> textures; // those this look claimed, ready for the GPU
};

// What render::dress_actor_look (render/actor_looks.h) does to the library, digested.
MadeLook make_look(const CharacterLibrary& lib, const CharacterModel& model, const game::Appearance& look,
                   render::TextureClaims& claims) {
    MadeLook made;
    const auto mesh = lib.dress(model, look);
    if (!mesh) return made;
    made.mesh = mesh_digest(*mesh);
    std::vector<std::string> keys;
    std::vector<std::pair<std::string, bool>> textures; // the file, and whether its palette index 0 is cut out
    for (const auto& m : mesh->materials)
        for (const auto& frame : m.frames) {
            textures.emplace_back(frame, m.blend == BlendMode::Masked);
            keys.push_back(frame + (textures.back().second ? "#m" : ""));
        }
    for (const auto& [i, generation] : claims.acquire_all(keys)) {
        auto image = lib.texture(textures[i].first, textures[i].second);
        if (image)
            if (auto ready = render::prepare_texture_image(*image, render::TextureUse::Color)) image = std::move(ready);
        Digest d;
        d.value(image.has_value());
        if (image) {
            d.value(image->width);
            d.value(image->height);
            d.value(image->format);
            for (const auto& mip : image->mips) d.list(mip);
        }
        made.textures.emplace(keys[i], d.get());
    }
    return made;
}

struct MadeCrowd {
    std::vector<std::uint64_t> meshes; // by look, in the order asked for
    std::map<std::string, std::uint64_t> textures;
    std::size_t repeated = 0; // textures made more than once
    bool operator==(const MadeCrowd&) const = default;
};

// `codes` in `looks` each from a fresh cache, through the renderer's queue with a pool of `workers` helping it.
MadeCrowd make_crowd(const GameDir& game, const char* zone, bool luclin, std::span<const char* const> codes,
                     std::span<const game::Appearance> looks, unsigned workers) {
    using Queue = render::ActorDressQueue<MadeLook>;
    CharacterArchiveCache cache(luclin);
    const auto lib = cache.library_for_zone(game, zone);
    core::WorkerPool pool(workers);
    core::set_workers(&pool); // until the pool goes
    const auto claims = std::make_shared<render::TextureClaims>();
    Queue::Ready ready;
    Queue queue(ready);
    queue.set_helpers(render::dress_helper_count(workers));
    std::uint32_t id = 0;
    for (const char* code : codes) {
        const auto model = lib->model(code); // while the looks before it are made
        if (!model) continue;
        for (const auto& look : looks)
            queue.submit(id++, model, look,
                         [lib, model, look, claims] { return make_look(*lib, *model, look, *claims); },
                         core::JobPriority::Normal);
    }
    queue.wait_idle();
    queue.poll();
    MadeCrowd out;
    std::unordered_set<const MadeLook*> seen; // two looks alike share one
    for (std::uint32_t i = 0; i < id; ++i) {
        const auto it = ready.find(i);
        out.meshes.push_back(it == ready.end() ? 0 : it->second->mesh);
        if (it == ready.end() || !seen.insert(it->second.get()).second) continue;
        for (const auto& t : it->second->textures)
            if (!out.textures.insert(t).second) ++out.repeated;
    }
    return out;
}

} // namespace

TEST_CASE("character looks: the same from one thread and from several, on made-up archives") {
    test::ScratchDir dir("chr-looks");
    auto bytes = archive_bytes("global_chr.s3d", {"AAA", "BBB", "CCC", "IT5"}, {"a.bmp"}, std::byte{1});
    std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    GameDir game(dir.path());
    std::vector<game::Appearance> looks(20);
    for (std::size_t i = 0; i < looks.size(); ++i) looks[i].texture = static_cast<std::uint8_t>(i);
    const char* const codes[] = {"AAA", "BBB", "CCC"};
    const auto one = make_crowd(game, "tst", false, codes, looks, 0);
    REQUIRE(one.meshes.size() == 60);
    CHECK(std::none_of(one.meshes.begin(), one.meshes.end(), [](std::uint64_t m) { return m == 0; }));
    CHECK(one.repeated == 0);
    for (unsigned workers : {1u, 3u, 6u}) CHECK(make_crowd(game, "tst", false, codes, looks, workers) == one);
}

TEST_CASE("character looks: the game's own, the same from one thread and from several" *
          doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    constexpr std::array<std::uint32_t, 5> kHeld{0, 1, 10, 27, 63};
    constexpr std::array<std::uint32_t, 3> kOffhand{0, 200, 202};
    std::vector<game::Appearance> looks(8);
    for (std::size_t i = 0; i < looks.size(); ++i) {
        auto& look = looks[i];
        look.texture = static_cast<std::uint8_t>(i % 4);
        look.helm = look.face = look.texture;
        for (std::size_t slot = game::kSlotChest; slot < game::kSlotPrimary; ++slot) {
            look.material[slot] = static_cast<std::uint32_t>(i % 4);
            look.tint[slot] = i < 4 ? 0u : 0xff000000u | static_cast<std::uint32_t>(i * 0x1b2d17u);
        }
        look.material[game::kSlotPrimary] = kHeld[i % kHeld.size()];
        look.material[game::kSlotSecondary] = kOffhand[i % kOffhand.size()];
    }
    const char* const codes[] = {"HUM", "HUF", "ELM", "DAF", "BAM", "BAF", "OGF", "TRM", "GNM", "IKM", "KEM", "SKE"};
    const auto one = make_crowd(game, "qeynos2", true, codes, looks, 0);
    CHECK(one.meshes.size() >= 80);
    CHECK(one.textures.size() > 50);
    for (unsigned workers : {1u, 3u, 6u}) CHECK(make_crowd(game, "qeynos2", true, codes, looks, workers) == one);
}

namespace {

struct MadeAhead {
    std::map<std::string, std::uint64_t> models;
    std::vector<std::uint64_t> meshes;
    std::map<std::string, std::uint64_t> textures;
    bool operator==(const MadeAhead&) const = default;
};

std::uint64_t model_digest(const CharacterModel& model) {
    Digest d;
    d.text(model.code);
    d.text(model.source);
    for (const auto& name : model.bone_names) d.text(name);
    d.list(model.parents);
    d.list(model.vertices);
    d.list(model.indices);
    for (const auto& m : model.materials) {
        d.text(m.name);
        for (const auto& f : m.frames) d.text(f);
    }
    d.value(model.clips.size());
    for (const auto& [code, clip] : model.clips) {
        d.text(code);
        d.value(clip.frame_ms);
        d.value(clip.frame_count);
        d.value(clip.borrowed);
        for (const auto& track : clip.tracks) {
            d.value(track.size());
            if (track.empty()) continue;
            for (const std::size_t i : {std::size_t{0}, track.size() / 2, track.size() - 1}) {
                const BonePose key = track[i];
                d.bytes(&key, sizeof key);
            }
        }
    }
    return d.get();
}

// `codes` as the client dresses them, with `ahead` built first on a thread of its own.
MadeAhead make_after(const GameDir& game, const char* zone, std::span<const std::string> codes,
                     std::span<const game::Appearance> looks, std::vector<std::string> ahead) {
    CharacterArchiveCache cache(true);
    if (!ahead.empty()) {
        ModelsAhead builder;
        const auto prepared = cache.prepare(game, zone);
        builder.start(prepared, std::move(ahead));
        builder.finish();
        CHECK(prepared->cache_memory().models > 40); // built before anything asks
    }
    const auto lib = cache.library_for_zone(game, zone);
    render::TextureClaims claims;
    MadeAhead out;
    for (const auto& code : codes) {
        const auto model = lib->model(code);
        if (!model) continue;
        out.models[code] = model_digest(*model);
        for (const auto& look : looks) {
            auto made = make_look(*lib, *model, look, claims);
            out.meshes.push_back(made.mesh);
            out.textures.merge(made.textures);
        }
    }
    return out;
}

} // namespace

TEST_CASE("models ahead: the game's own models and looks are the same, whatever the order they are built in" *
          doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    // The models a full Bazaar wears.
    std::vector<std::string> codes{
        "HIM", "BAM", "DWM", "KEM", "BAF", "OGM", "IKM", "IVM", "TRF", "HOM", "ELF", "SPT", "HUF", "ERM", "IKF",
        "TEL", "HIF", "ELM", "BNM", "BRI", "DAF", "GNM", "ERF", "DKE", "HUM", "DWF", "XHM", "DAM", "AEL", "CDM",
        "HOF", "FRF", "GNF", "KEF", "HAM", "FRM", "HAF", "TRM", "OGF", "PHX", "SKT", "WOL", "FKN", "DRG", "WEL",
        "CHT", "TIG", "CDF", "SCC", "WOE", "BSG", "SCU", "ARO", "BAL", "ELE", "T05", "MMV"};
    std::vector<game::Appearance> looks(2);
    looks[1].texture = 1;
    for (std::size_t slot = game::kSlotChest; slot < game::kSlotPrimary; ++slot) looks[1].material[slot] = 1;
    looks[1].material[game::kSlotPrimary] = 10;
    const auto today = make_after(game, "bazaar", codes, looks, {});
    CHECK(today.models.size() > 40);
    CHECK(today.textures.size() > 50);
    const std::vector<std::string> reversed(codes.rbegin(), codes.rend());
    CHECK(make_after(game, "bazaar", codes, looks, codes) == today);
    CHECK(make_after(game, "bazaar", codes, looks, reversed) == today);
}

TEST_CASE("models ahead: a prepared library is handed out once, for its own zone") {
    test::ScratchDir dir("chr-prepared");
    const auto bytes = archive_bytes("global_chr.s3d", {"AAA", "BBB"}, {"a.bmp"}, std::byte{1});
    std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    GameDir game(dir.path());
    CharacterArchiveCache cache(false);
    const auto last = cache.library_for_zone(game, "first");
    const auto kept = last->model("AAA");
    REQUIRE(kept);

    SUBCASE("the zone announced: the same library, and what the last zone wore is still shared") {
        const auto ahead = cache.prepare(game, "Second");
        const auto zone = cache.library_for_zone(game, "second");
        CHECK(zone == ahead);
        CHECK(zone->shares(kept.get())); // one change of zone, not two
        CHECK(zone->model("AAA") == kept);
        CHECK(cache.library_for_zone(game, "second") != ahead); // once
    }
    SUBCASE("another zone: its own library") {
        const auto ahead = cache.prepare(game, "second");
        const auto zone = cache.library_for_zone(game, "third");
        CHECK(zone != ahead);
        CHECK(zone->model("AAA"));
        CHECK(cache.library_for_zone(game, "second") != ahead); // dropped
    }
    SUBCASE("called off, or the game files changed") {
        auto ahead = cache.prepare(game, "second");
        SUBCASE("dropped") { cache.drop_prepared(); }
        SUBCASE("cleared") { cache.clear(); }
        CHECK(cache.library_for_zone(game, "second") != ahead);
    }
}

TEST_CASE("models ahead: one a spawn wears counts as worn, one nobody wears goes") {
    test::ScratchDir dir("chr-ahead");
    const auto bytes = archive_bytes("global_chr.s3d", {"AAA", "BBB", "CCC", "DDD"}, {"a.bmp"}, std::byte{1});
    std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    GameDir game(dir.path());
    CharacterArchiveCache cache(false);
    const auto first = cache.library_for_zone(game, "first");
    const auto last_zones = first->model("AAA");
    REQUIRE(last_zones);

    const auto zone = cache.prepare(game, "second");
    ModelsAhead builder;
    builder.start(zone, {"AAA", "bbb", "CCC", "GONE"});
    builder.finish();
    CHECK(zone->worn_models().empty());
    CHECK(zone->cache_memory().models == 3);
    REQUIRE(cache.library_for_zone(game, "second") == zone);

    const auto worn = zone->model("BBB");
    REQUIRE(worn);
    CHECK(zone->model("DDD")); // not on the list: built as a spawn asks
    zone->build_ahead("DDD");  // (worn already: stays so)
    CHECK(zone->worn_models() == std::vector<std::string>{"BBB", "DDD"});
    const auto use = zone->finish_ahead();
    CHECK(use.worn == 1);
    CHECK(use.unworn == 3); // AAA, CCC and the one that is gone
    CHECK(zone->model("BBB") == worn);
    CHECK_FALSE(zone->has_model("GONE"));
    CHECK(zone->cache_memory().models == 3); // CCC is gone; AAA is the last zone's, still shared
    CHECK(zone->shares(last_zones.get()));

    // The next zone change: what was worn stays, what only the zone before it wore goes.
    const auto next = cache.library_for_zone(game, "third");
    CHECK(next->shares(worn.get()));
    CHECK_FALSE(next->shares(last_zones.get()));
}

TEST_CASE("models ahead: held, the builder begins nothing until it is released, and a held one can be stopped") {
    test::ScratchDir dir("chr-ahead-hold");
    const auto bytes = archive_bytes("global_chr.s3d", {"AAA", "BBB"}, {"a.bmp"}, std::byte{1});
    std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    GameDir game(dir.path());
    CharacterArchiveCache cache(false);
    const auto lib = cache.library_for_zone(game, "tst");
    ModelsAhead builder;
    builder.hold();
    builder.start(lib, {"AAA", "BBB"});
    CHECK(lib->finish_ahead().unworn == 0); // (a builder that ignores the hold may be late, and pass here)
    SUBCASE("released") {
        builder.release();
        builder.finish();
        CHECK(lib->finish_ahead().unworn == 2);
        CHECK(lib->model("BBB"));
    }
    SUBCASE("stopped") {
        builder.stop();
        CHECK(lib->model("AAA"));
    }
}

TEST_CASE("models ahead: stopped halfway, the rest is built when asked for") {
    test::ScratchDir dir("chr-ahead-stop");
    const auto bytes = archive_bytes("global_chr.s3d", {"AAA", "BBB"}, {"a.bmp"}, std::byte{1});
    std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    GameDir game(dir.path());
    CharacterArchiveCache cache(false);
    CharacterLibrary lib = *cache.library_for_zone(game, "tst");
    auto mutex = std::make_shared<std::recursive_mutex>();
    lib.set_mutex(mutex);
    const auto held_up = std::make_shared<const CharacterLibrary>(std::move(lib));
    ModelsAhead builder;
    {
        std::unique_lock held(*mutex); // the first model cannot end before the stop is asked
        builder.start(held_up, {"AAA", "BBB"});
        builder.request_stop();
    }
    builder.stop();
    CHECK(held_up->finish_ahead().unworn <= 1); // the one in hand at most
    CHECK(held_up->model("AAA"));
    CHECK(held_up->model("BBB"));
}

TEST_CASE("character libraries: two threads asking at once for a model and its look get the same ones") {
    test::ScratchDir dir("chr-at-once");
    auto bytes = archive_bytes("global_chr.s3d", {"AAA"}, {"a.bmp"}, std::byte{1});
    std::ofstream(dir.path() / "global_chr.s3d", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    GameDir game(dir.path());
    for (int round = 0; round < 20; ++round) {
        CharacterArchiveCache cache(false);
        const auto lib = cache.library_for_zone(game, "tst");
        std::atomic<int> waiting{2};
        auto ask = [&] {
            --waiting;
            while (waiting > 0) std::this_thread::yield();
            auto model = lib->model("AAA");
            return std::pair{model, model ? lib->dress(*model, {}) : nullptr};
        };
        auto other = std::async(std::launch::async, ask);
        const auto mine = ask();
        const auto theirs = other.get();
        REQUIRE(mine.first);
        REQUIRE(mine.second);
        CHECK(mine == theirs);
    }
}

TEST_CASE("texture claims: of two jobs claiming the same textures at once, only the later waits") {
    // Each job lists the shared textures in the opposite order. Claimed one by one, each could hold what the other
    // needs, and both would wait for as long as an appearance may.
    std::vector<std::string> forward, backward;
    for (int i = 0; i < 64; ++i) forward.push_back("t" + std::to_string(i));
    backward.assign(forward.rbegin(), forward.rend());
    for (int round = 0; round < 200; ++round) {
        const auto claims = std::make_shared<render::TextureClaims>();
        std::atomic<int> waiting{2};
        auto job = [&](const std::vector<std::string>& keys) {
            render::ClaimHold hold(claims);
            --waiting;
            while (waiting > 0) std::this_thread::yield();
            auto mine = hold.claim_all(keys);
            return std::pair{std::move(mine), std::move(hold)};
        };
        auto other = std::async(std::launch::async, [&] { return job(backward); });
        auto a = job(forward);
        auto b = other.get();
        const bool one_has_all = (a.first.size() == 64 && b.first.empty()) || (b.first.size() == 64 && a.first.empty());
        CHECK(one_has_all);
    }
    // A key listed twice is claimed once; given back, the next job gets it.
    const auto claims = std::make_shared<render::TextureClaims>();
    {
        render::ClaimHold hold(claims);
        CHECK(hold.claim_all({"a", "b", "a"}) == std::vector<std::size_t>{0, 1});
        CHECK(claims->pending("a"));
        CHECK(render::ClaimHold(claims).claim_all({"b", "c"}) == std::vector<std::size_t>{1});
    }
    CHECK_FALSE(claims->pending("a"));
    CHECK(claims->claim("b"));
}

TEST_CASE("actor appearance jobs: workers help only while they may, half of the pool at most") {
    CHECK(render::dress_helper_count(0) == 0);
    CHECK(render::dress_helper_count(1) == 0); // two hardware threads: as before
    CHECK(render::dress_helper_count(3) == 1);
    CHECK(render::dress_helper_count(6) == 3);
    CHECK(render::dress_helper_count(16) == 3);

    using Queue = render::ActorDressQueue<int>;
    core::WorkerPool pool(6);
    core::set_workers(&pool);
    const auto model = std::make_shared<CharacterModel>();
    std::atomic<int> running{0}, most{0};
    Queue::Ready ready;
    Queue queue(ready);
    std::uint32_t id = 0;
    auto submit = [&](int jobs) {
        for (int i = 0; i < jobs; ++i) {
            game::Appearance look;
            look.tint[game::kSlotChest] = ++id;
            queue.submit(id, model, look, [&] {
                const int now = ++running;
                for (int seen = most; now > seen && !most.compare_exchange_weak(seen, now);) {}
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                --running;
                return 1;
            }, core::JobPriority::Normal);
        }
    };
    submit(20); // no helpers unless asked for: one at a time
    queue.wait_idle();
    CHECK(most == 1);
    queue.set_helpers(3);
    submit(60);
    queue.wait_idle();
    CHECK(most > 1);
    CHECK(most <= 4);
    submit(60);
    queue.set_helpers(0); // the loading screen went with looks still queued
    // Each helper ends with the job it has; from then on the queue's own thread is alone.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    submit(20);
    most = 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    most = 0;
    queue.wait_idle();
    CHECK(most <= 1);
    queue.poll();
    CHECK(ready.size() == 160);
}

TEST_CASE("actor appearance jobs: a queue dropped with jobs waiting runs none of them on the owner's thread") {
    using Queue = render::ActorDressQueue<int>;
    core::WorkerPool pool(3);
    core::set_workers(&pool);
    // The pool's workers are held, so the queue's helpers are still waiting for one when the queue goes.
    std::promise<void> open;
    const auto opened = open.get_future().share();
    std::vector<core::WorkerPool::Task> busy;
    for (int i = 0; i < 3; ++i) busy.push_back(pool.run([opened] { opened.wait(); }));
    const auto model = std::make_shared<CharacterModel>();
    const auto owner = std::this_thread::get_id();
    std::atomic<int> here{0}, elsewhere{0};
    {
        Queue::Ready ready;
        Queue queue(ready);
        queue.set_helpers(3);
        for (std::uint32_t id = 1; id <= 200; ++id) {
            game::Appearance look;
            look.tint[game::kSlotChest] = id;
            queue.submit(id, model, look, [&] {
                ++(std::this_thread::get_id() == owner ? here : elsewhere);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return 1;
            }, core::JobPriority::Normal);
        }
    }
    CHECK(here == 0);
    CHECK(elsewhere < 200);
    open.set_value();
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

TEST_CASE("actor appearance jobs: a look that misses textures waits, then goes back to the worker, and ends") {
    using render::DressStep;
    CHECK(render::dress_step(false, false, 0, 0) == DressStep::Install);
    CHECK(render::dress_step(false, true, 0, 0) == DressStep::Wait);
    CHECK(render::dress_step(true, false, 0, 0) == DressStep::Fetch); // nobody reads it: no use waiting
    CHECK(render::dress_step(true, true, 0, 0) == DressStep::Fetch);
    // The other job never has it installed: this look reads its own.
    CHECK(render::dress_step(false, true, render::kMaxDressDefer, 0) == DressStep::Fetch);
    // Whatever keeps going missing, it is installed in the end.
    for (const bool unclaimed : {false, true}) {
        CAPTURE(unclaimed);
        int deferred = 0, fetches = 0;
        for (;;) {
            const auto step = render::dress_step(unclaimed, !unclaimed, deferred, fetches);
            if (step == DressStep::Install) break;
            ++(step == DressStep::Wait ? deferred : fetches);
            REQUIRE(deferred + fetches <= render::kMaxDressDefer + render::kMaxDressFetches);
        }
        CHECK(fetches == render::kMaxDressFetches);
    }
}

TEST_CASE("actor appearance jobs: a finished look sent back serves every subscriber once more") {
    using Queue = render::ActorDressQueue<int>;
    using core::JobPriority;
    const auto model = std::make_shared<CharacterModel>();
    const game::Appearance look;
    Queue::Ready ready;
    Queue queue(ready);
    const auto finish = [&] {
        queue.wait_idle();
        queue.poll();
    };
    queue.redo(1, [] { return 9; }, JobPriority::Normal); // nothing asked for: nothing happens
    queue.submit(1, model, look, [] { return 1; }, JobPriority::Normal);
    queue.submit(2, model, look, [] { return 1; }, JobPriority::Normal);
    finish();
    REQUIRE(ready.size() == 2);
    queue.redo(1, [value = *ready.at(1)] { return value + 1; }, JobPriority::Normal);
    CHECK(ready.empty());
    CHECK(queue.prioritize_pending(2, JobPriority::High)); // still on its way for the other
    queue.submit(3, model, look, [] { return 9; }, JobPriority::Normal); // a late one joins it
    queue.cancel(1);
    finish();
    CHECK(ready.size() == 2);
    CHECK(*ready.at(2) == 2);
    CHECK(ready.at(2) == ready.at(3));
    // The job fails: the spawn is no longer pending, and its look can be asked for anew.
    queue.redo(2, []() -> int { throw std::runtime_error("no memory"); }, JobPriority::Normal);
    finish();
    CHECK(ready.empty());
    CHECK_FALSE(queue.prioritize_pending(2, JobPriority::Normal));
    CHECK_FALSE(queue.prioritize_pending(3, JobPriority::Normal));
    queue.submit(2, model, look, [] { return 5; }, JobPriority::Normal);
    finish();
    CHECK(*ready.at(2) == 5);
}

TEST_CASE("actor appearance jobs: a look finds the textures free that one replaced while it was made had claimed") {
    using Queue = render::ActorDressQueue<render::ClaimHold>;
    using core::JobPriority;
    const auto model = std::make_shared<CharacterModel>();
    game::Appearance first, second;
    second.tint[1] = 1; // an equipment packet: the same textures, another tint
    const auto claims = std::make_shared<render::TextureClaims>();
    Queue::Ready ready;
    Queue queue(ready);
    std::promise<void> started, replaced;
    const auto is_started = started.get_future();
    const auto is_replaced = replaced.get_future();
    std::size_t got = 0;
    queue.submit(1, model, first, [&] {
        render::ClaimHold hold(claims);
        hold.claim_all({"body", "arms"});
        started.set_value();
        is_replaced.wait();
        return hold;
    }, JobPriority::Normal);
    is_started.wait();
    queue.submit(1, model, second, [&] {
        render::ClaimHold hold(claims);
        got = hold.claim_all({"body", "arms"}).size();
        return hold;
    }, JobPriority::Normal);
    replaced.set_value();
    queue.wait_idle();
    CHECK(got == 2); // read on the worker, not left to the render thread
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
