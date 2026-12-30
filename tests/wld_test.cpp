#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "assets/wld.h"
#include "assets/zone.h"
#include "core/byte_io.h"
#include "core/worker_pool.h"
#include "game_files.h"
#include "render/cloth_room.h"
#include "render/zone_geometry.h"
#include "scratch_dir.h"
#include "wld_fixtures.h"

using namespace hailstone;
using namespace hailstone::assets;

using namespace hailstone::test::wld_fixtures;

TEST_CASE("WldFile rejects data that is not WLD") {
    std::vector<std::byte> junk(64, std::byte{0x11});
    CHECK_THROWS(wld::WldFile::parse(junk));
    WldBuilder b;
    auto data = b.build();
    data.resize(10);
    CHECK_THROWS(wld::WldFile::parse(data));
}

TEST_CASE("WldFile decodes the string table and resolves signed references") {
    WldBuilder b;
    auto name = b.str("TREE_ACTORDEF");
    ByteWriter body;
    body.le(std::uint32_t{0});
    auto first = b.add(0x99, name, body);
    auto second = b.add(0x2d, b.str("TREE_DMSPRITE"), refs({}, 0));
    auto w = wld::WldFile::parse(b.build());
    REQUIRE(w.fragments().size() == 2);
    CHECK(w.fragments()[0].name == "TREE_ACTORDEF");
    CHECK(w.string_at(name) == "TREE_ACTORDEF");
    CHECK(w.string_at(name - 5) == "ACTORDEF"); // a substring reference
    CHECK(w.resolve(first) == &w.fragments()[0]);
    CHECK(w.resolve(name) == &w.fragments()[0]);
    CHECK(w.resolve(second)->type == 0x2d);
    CHECK(w.find("TREE_DMSPRITE") == &w.fragments()[1]);
    CHECK(w.resolve(0) == nullptr);
    CHECK(w.resolve(3) == nullptr);
    CHECK(w.resolve(-12345) == nullptr);
    CHECK(w.resolve(std::numeric_limits<std::int32_t>::min()) == nullptr);
    CHECK(w.unknown_types().at(0x99) == 1);
}

TEST_CASE("WldFile cuts a name at kMaxStringLength: references into one long run copy a bounded name each") {
    WldBuilder b;
    auto run = b.str(std::string(200000, 'A'));
    ByteWriter body;
    body.le(std::uint32_t{0});
    // 20,000 fragments naming the run (and points inside it): once each copied the rest of the run, 4 GB in all.
    for (int i = 0; i < 20000; ++i) b.add(0x99, run - i, body);
    auto w = wld::WldFile::parse(b.build());
    REQUIRE(w.fragments().size() == 20000);
    for (const auto& f : w.fragments()) CHECK(f.name == std::string(wld::WldFile::kMaxStringLength, 'A'));
    CHECK(w.string_at(run - 199990) == std::string(10, 'A')); // a short tail is all there is
}

TEST_CASE("WldFile bounds each fragment to its declared size") {
    WldBuilder b;
    ByteWriter only_name;
    only_name.le(std::int32_t{0});
    b.add_raw(0x2d, only_name.take()); // a mesh reference with no fields
    ByteWriter next;
    next.le(std::int32_t{7});
    next.le(std::uint32_t{0});
    b.add(0x2d, 0, next);
    auto w = wld::WldFile::parse(b.build());
    REQUIRE(w.errors().size() == 1);
    CHECK(w.errors()[0].index == 0);
    CHECK(w.fragments()[0].holds<std::monostate>());
    CHECK(w.fragments()[1].as<wld::MeshRef>().mesh == 7);

    // A fragment whose size runs past the end of the file is a framing error.
    auto data = b.build();
    data.resize(data.size() - 2);
    CHECK_THROWS(wld::WldFile::parse(data));
}

TEST_CASE("WldFile reads a polyhedron reference and triangulates its scaled faces") {
    WldBuilder b;
    auto face = [](std::uint32_t last) {
        ByteWriter w;
        w.le(std::uint32_t{1}); // use the stored scale
        w.le(std::uint32_t{4}); // vertices
        w.le(std::uint32_t{1}); // faces
        w.f32(3.0f); // bounding radius
        w.f32(2.0f);
        for (const auto& v : {glm::vec3{0, 0, 1}, glm::vec3{0, 1, 1}, glm::vec3{1, 1, 1}, glm::vec3{1, 0, 1}}) {
            w.f32(v.x);
            w.f32(v.y);
            w.f32(v.z);
        }
        w.le(std::uint32_t{4}); // a quad
        for (std::uint32_t index : {0u, 1u, 2u, last}) w.le(index);
        return w;
    };
    const auto invalid = b.add(0x17, b.str("BAD_POLYHDEF"), face(4));
    const auto valid = b.add(0x17, b.str("GATE_POLYHDEF"), face(3));
    ByteWriter reference;
    reference.le(valid);
    reference.le(std::uint32_t{0});
    const auto ref = b.add(0x18, 0, reference);
    ByteWriter skeleton;
    skeleton.le(std::uint32_t{0}); // flags
    skeleton.le(std::uint32_t{0}); // no nodes needed to test the reference
    skeleton.le(ref);
    const auto skeleton_ref = b.add(kSkeletonDef, b.str("GATE_HS_DEF"), skeleton);

    const auto w = wld::WldFile::parse(b.build());
    REQUIRE(w.errors().size() == 1);
    CHECK_FALSE(w.get<wld::PolyhedronDef>(invalid));
    const auto* sk = w.get<wld::Skeleton>(skeleton_ref);
    REQUIRE(sk);
    CHECK(sk->collision_volume == ref);
    const auto* poly_ref = w.get<wld::PolyhedronRef>(sk->collision_volume);
    REQUIRE(poly_ref);
    const auto* hull = w.get<wld::PolyhedronDef>(poly_ref->definition);
    REQUIRE(hull);
    REQUIRE(hull->positions.size() == 4);
    CHECK(hull->positions[2] == glm::vec3(2, 2, 2));
    using Triangle = std::array<std::uint32_t, 3>;
    CHECK(hull->triangles == std::vector<Triangle>{{0, 1, 2}, {0, 2, 3}});
}

TEST_CASE("WldFile caps its fragment count and a bitmap's name count, whatever bytes back them") {
    // A header asking for more than kMaxFragments, with eight bytes behind each, is refused before anything is
    // reserved.
    {
        ByteWriter w;
        w.le(wld::kMagic);
        w.le(wld::kVersionOld);
        w.le(wld::kMaxFragments + 1);
        w.zeros(16); // region count, max object bytes, string size 0, string count
        w.zeros(std::size_t{wld::kMaxFragments + 1} * 8);
        CHECK_THROWS_AS(wld::WldFile::parse(w.data()), std::runtime_error);
    }
    // A bitmap name fragment with room for 5000 empty names fails alone; the rest of the file still reads.
    WldBuilder b;
    ByteWriter many;
    many.le(std::uint32_t{4999});
    for (int i = 0; i < 5000; ++i) many.le(std::uint16_t{0});
    b.add(kBitmapName, 0, many);
    b.add(kBitmapName, 0, bitmap_name("ok.bmp"));
    auto w = wld::WldFile::parse(b.build());
    REQUIRE(w.fragments().size() == 2);
    REQUIRE(w.errors().size() == 1);
    CHECK(w.errors()[0].index == 0);
    CHECK(w.fragments()[1].as<wld::BitmapName>().files == std::vector<std::string>{"ok.bmp"});
}

TEST_CASE("WldFile reads which vertices a mesh's own animation moves") {
    WldBuilder b;
    const auto animation = [](int declared_frames) {
        ByteWriter w;
        w.le(std::uint32_t{0});
        for (int n : {3, declared_frames, 33, 0, 9}) w.le(static_cast<std::uint16_t>(n));
        // Two frames of three vertices: the second alone moves, along y.
        for (int v : {1, 2, 3, 4, 5, 6, 7, 8, 9, 1, 2, 3, 4, -5, 6, 7, 8, 9}) w.le(static_cast<std::int16_t>(v));
        return w;
    };
    const auto whole = b.add(0x37, b.str("FLAG_DMTRACKDEF"), animation(2));
    const auto cut_short = b.add(0x37, b.str("BAD_DMTRACKDEF"), animation(3));
    ByteWriter to_whole;
    to_whole.le(whole);
    to_whole.le(std::uint32_t{0});
    const auto reference = b.add(0x2f, 0, to_whole);
    const auto w = wld::WldFile::parse(b.build());
    REQUIRE(w.errors().size() == 1); // more frames than the fragment holds
    CHECK_FALSE(w.get<wld::MeshAnimation>(cut_short));
    const auto* ref = w.get<wld::MeshAnimationRef>(reference);
    REQUIRE(ref);
    const auto* a = w.get<wld::MeshAnimation>(ref->animation);
    REQUIRE(a);
    CHECK(a->frames == 2);
    CHECK(a->frame_ms == 33);
    CHECK(a->moves == std::vector<std::uint8_t>{0, 1, 0});
    CHECK(w.unknown_types().empty());
}

TEST_CASE("load_classic_zone marks the cloth of the Plane of Knowledge's flags and banners" *
          doctest::skip(!hailstone::test::game_dir())) {
    const auto zone = load_classic_zone(*hailstone::test::game_dir(), "poknowledge");
    for (const char* actor : {"POKFLAG500_ACTORDEF", "POKFLAG501_ACTORDEF", "POKFLAG502_ACTORDEF"}) {
        CAPTURE(actor);
        const auto it = zone.objects.find(actor);
        REQUIRE(it != zone.objects.end());
        const auto& cloth = it->second.cloth;
        REQUIRE(cloth.size() == it->second.vertices.size());
        CHECK(std::count(cloth.begin(), cloth.end(), std::uint8_t{1}) == 49);
        const auto flag = render::flag_cloth(it->second);
        REQUIRE(flag);
        CHECK_FALSE(flag->hangs);
    }
    // The banners hang, each a little before a wall; about half are indoors.
    const render::ClothSurroundings surroundings(zone);
    std::size_t banners = 0, free = 0, indoors = 0, outdoors = 0;
    for (const char* actor : {"POKBANNER500_ACTORDEF", "POKBANNER501_ACTORDEF", "POKBANNER502_ACTORDEF"}) {
        CAPTURE(actor);
        const auto it = zone.objects.find(actor);
        REQUIRE(it != zone.objects.end());
        CHECK(std::count(it->second.cloth.begin(), it->second.cloth.end(), std::uint8_t{1}) == 60);
        const auto banner = render::flag_cloth(it->second);
        REQUIRE(banner);
        CHECK(banner->hangs);
        CHECK(banner->length == doctest::Approx(27.2f).epsilon(0.01));
        for (const auto& p : zone.placements) {
            if (p.actor != actor) continue;
            const auto room = surroundings.room(*banner, p.transform);
            CAPTURE(p.transform[3].x);
            CAPTURE(p.transform[3].y);
            CAPTURE(p.transform[3].z);
            CHECK(std::max(room.front, room.back) > 0.05f);
            free += std::max(room.front, room.back) > render::kClothSwing - 0.001f;
            CHECK(std::min(room.front, room.back) > 0.0f);
            ++banners;
            indoors += room.open < 0.3f;
            outdoors += room.open > 0.9f;
        }
    }
    CHECK(banners == 128);
    CHECK(free >= 120); // all but those by a lamp post
    CHECK(indoors > 40);
    CHECK(outdoors > 20);
}

TEST_CASE("load_classic_zone finds the cloth of flags and banners the files hold still" *
          doctest::skip(!hailstone::test::game_dir())) {
    struct Case {
        const char* zone;
        const char* actor;
        enum { Hangs, Flies, Still } as;
    };
    for (const auto& zone_name : {"karnor", "hohonora", "potorment", "qeynos"}) {
        CAPTURE(zone_name);
        const auto zone = load_classic_zone(*hailstone::test::game_dir(), zone_name);
        for (const Case& c : {Case{"karnor", "KNFLAG101_ACTORDEF", Case::Hangs}, Case{"karnor", "KNFLAG102_ACTORDEF", Case::Hangs},
                              Case{"hohonora", "HOHBANNER500_ACTORDEF", Case::Hangs},
                              Case{"hohonora", "HOHBANNER501_ACTORDEF", Case::Hangs},
                              Case{"potorment", "POTORBANR501_ACTORDEF", Case::Hangs},
                              Case{"potorment", "POTORBANR500_ACTORDEF", Case::Still}, // held at top and bottom
                              Case{"qeynos", "PENNANT1_ACTORDEF", Case::Flies},
                              Case{"qeynos", "AKABANNER_ACTORDEF", Case::Still}}) { // an awning
            if (std::string_view(c.zone) != zone_name) continue;
            CAPTURE(c.actor);
            const auto it = zone.objects.find(c.actor);
            REQUIRE(it != zone.objects.end());
            const auto flag = render::flag_cloth(it->second);
            REQUIRE(flag.has_value() == (c.as != Case::Still));
            if (flag) CHECK(flag->hangs == (c.as == Case::Hangs));
        }
    }
}

TEST_CASE("build_mesh resolves runs positionally across empty slots and groups them per material") {
    for (bool new_format : {false, true}) {
        CAPTURE(new_format);
        auto data = mesh_wld(new_format);
        auto w = wld::WldFile::parse(data);
        REQUIRE(w.errors().empty());
        CHECK(w.new_format() == new_format);
        const auto& frag = w.fragments().back();
        auto m = wld::build_mesh(w, frag.as<wld::MeshDef>(), frag.name);

        REQUIRE(m.materials.size() == 2); // the empty middle slot is unused
        CHECK(m.materials[0].name == "WATER_MDF");
        CHECK(m.materials[0].blend == BlendMode::Opaque);
        CHECK(m.materials[0].frames == std::vector<std::string>{"water1.bmp", "water2.bmp"});
        CHECK(m.materials[0].frame_delay_ms == 150);
        CHECK(m.materials[0].raw_render_method == 0x80000001);
        CHECK(m.materials[1].name == "BOUND_MDF");
        CHECK(m.materials[1].blend == BlendMode::Invisible);

        REQUIRE(m.vertices.size() == 4);
        CHECK(m.vertices[1].position == glm::vec3(101.0f, 200.0f, 300.0f));
        CHECK(m.vertices[3].position == glm::vec3(99.0f, 200.0f, 303.0f));
        CHECK(m.vertices[2].uv.x == doctest::Approx(1.0f));
        CHECK(m.vertices[2].uv.y == doctest::Approx(-1.0f));
        CHECK(m.vertices[0].normal.z == doctest::Approx(1.0f));
        CHECK(m.vertices[0].color == 0x80332211u);

        REQUIRE(m.parts.size() == 2);
        CHECK(m.parts[0].material == 0);
        CHECK(m.parts[0].first_index == 0);
        CHECK(m.parts[0].index_count == 3);
        CHECK(m.parts[1].material == 1);
        CHECK(m.parts[1].index_count == 6);
        CHECK(m.indices == std::vector<std::uint32_t>{1, 2, 3, 0, 1, 2, 0, 2, 3});
    }
}

TEST_CASE("WldFile::parse with a pool reads the meshes and the errors one thread reads, in the same order") {
    WldBuilder b;
    const auto palette = b.add(kMaterialPalette, b.str("ZONE_MP"), refs({}));
    ByteWriter only_name;
    only_name.le(std::int32_t{0});
    const auto truncated = only_name.take();
    constexpr int kMeshes = 200;
    for (int i = 0; i < kMeshes; ++i) {
        b.add(kMeshDef, b.str("R" + std::to_string(i) + "_DMSPRITEDEF"), mesh(palette, true));
        // Damaged fragments between them: a mesh, and one the walk itself reads.
        if (i % 50 == 20) b.add_raw(kMeshDef, truncated);
        if (i % 50 == 30) b.add_raw(0x2d, truncated);
    }
    const auto data = b.build(wld::kVersionNew);
    core::WorkerPool pool(3);
    const auto one = wld::WldFile::parse(data);
    const auto many = wld::WldFile::parse(data, "<memory>", &pool);
    REQUIRE(one.errors().size() == 8);
    REQUIRE(many.errors().size() == one.errors().size());
    for (std::size_t i = 0; i < one.errors().size(); ++i) {
        CHECK(many.errors()[i].index == one.errors()[i].index);
        CHECK(many.errors()[i].type == one.errors()[i].type);
        CHECK(many.errors()[i].what == one.errors()[i].what);
    }
    REQUIRE(many.fragments().size() == one.fragments().size());
    std::size_t meshes = 0;
    for (std::size_t i = 0; i < one.fragments().size(); ++i) {
        const auto &a = one.fragments()[i], &c = many.fragments()[i];
        CHECK(a.name == c.name);
        CHECK(a.type == c.type);
        const auto *ma = a.get<wld::MeshDef>(), *mc = c.get<wld::MeshDef>();
        REQUIRE((ma == nullptr) == (mc == nullptr));
        if (!ma) continue;
        ++meshes;
        CHECK(ma->material_list == mc->material_list);
        CHECK(ma->positions == mc->positions);
        CHECK(ma->uvs == mc->uvs);
        CHECK(ma->colors == mc->colors);
        CHECK(ma->normals == mc->normals);
        CHECK(ma->center == mc->center);
        const auto same = [](const wld::Polygon& p, const wld::Polygon& q) { return p.flags == q.flags && p.v == q.v; };
        CHECK(std::ranges::equal(ma->polygons, mc->polygons, same));
        CHECK(ma->render_groups == mc->render_groups);
    }
    CHECK(meshes == kMeshes);
    CHECK(many.find("R7_DMSPRITEDEF") == &many.fragments()[8]);
}

TEST_CASE("build_mesh over a palette of millions of slots builds only the slots its runs name") {
    // The runs name slots by a u16; the palette's own size is bounded only by the fragment. A huge palette must
    // give the same mesh as the three-slot one, without per-slot work across the whole palette.
    WldBuilder b;
    auto opaque = b.add(kMaterialDef, b.str("WATER_MDF"), material(kOpaqueRenderMethod, 0));
    auto invisible = b.add(kMaterialDef, b.str("BOUND_MDF"), material(0, 0));
    constexpr std::uint32_t kSlots = 4'000'000;
    ByteWriter palette;
    palette.le(std::uint32_t{0});
    palette.le(kSlots);
    palette.le(opaque);
    palette.le(std::int32_t{0});
    palette.le(invisible);
    for (std::uint32_t i = 3; i < kSlots; ++i) palette.le(std::int32_t{0});
    auto list = b.add(kMaterialPalette, b.str("ZONE_MP"), palette);
    b.add(kMeshDef, b.str("R1_DMSPRITEDEF"), mesh(list, true));
    auto w = wld::WldFile::parse(b.build(wld::kVersionNew));
    REQUIRE(w.errors().empty());
    const auto& frag = w.fragments().back();
    REQUIRE(w.get<wld::MaterialList>(frag.as<wld::MeshDef>().material_list)->materials.size() == kSlots);
    auto m = wld::build_mesh(w, frag.as<wld::MeshDef>(), frag.name);
    REQUIRE(m.materials.size() == 2);
    CHECK(m.materials[0].name == "WATER_MDF");
    CHECK(m.materials[1].name == "BOUND_MDF");
    REQUIRE(m.parts.size() == 2);
    CHECK(m.parts[0].material == 0);
    CHECK(m.parts[1].material == 1);
    CHECK(m.parts[1].index_count == 6);
    CHECK(m.indices == std::vector<std::uint32_t>{1, 2, 3, 0, 1, 2, 0, 2, 3});
}

TEST_CASE("WldFile reads a 0x2C mesh as a MeshDef, its centre added, its polygons after the four unused words") {
    auto w = wld::WldFile::parse(mesh_2c_wld());
    REQUIRE(w.errors().empty());
    const auto& frag = w.fragments().back();
    CHECK(frag.type == kOldMeshDef);
    const auto& def = frag.as<wld::MeshDef>();
    CHECK(def.center == glm::vec3(0.0f, 0.0f, 1.0f));
    CHECK(def.max_distance == 2.0f);
    REQUIRE(def.positions.size() == 4);
    CHECK(def.positions[1] == glm::vec3(1.0f, 0.0f, 1.0f));
    CHECK(def.positions[3] == glm::vec3(-1.0f, 0.0f, 4.0f));
    REQUIRE(def.polygons.size() == 3);
    CHECK(def.polygons[1].v == std::array<std::uint16_t, 3>{1, 2, 3});
    CHECK(def.polygons[1].flags == 0x4b);
    CHECK((def.polygons[1].flags & wld::kPolygonPassable) == 0);
    using Pair = std::array<std::uint16_t, 2>;
    CHECK(def.vertex_pieces == std::vector<Pair>{{3, 1}, {1, 2}});
    CHECK(def.render_groups == std::vector<Pair>{{2, 2}, {1, 0}});

    // Drawn as a 0x36 is: the runs per slot, the empty middle slot unused, the float UVs as stored.
    auto m = wld::build_mesh(w, def, frag.name);
    REQUIRE(m.materials.size() == 2);
    CHECK(m.materials[0].name == "BLADE_MDF");
    CHECK(m.materials[1].name == "HILT_MDF");
    CHECK(m.indices == std::vector<std::uint32_t>{0, 2, 3, 0, 1, 2, 1, 2, 3});
    CHECK(m.vertices[2].uv == glm::vec2(1.0f, 7.5f));
    CHECK(m.vertices[0].normal == glm::vec3(0.0f, 0.0f, 1.0f));
    CHECK(m.vertices[0].color == 0x80332211u);

    // Cut short anywhere up to the vertex groups (the last 8 bytes, not read), it is an error on that fragment, not
    // a read past it.
    auto body = mesh_2c(0).take();
    for (std::size_t size = 0; size < body.size() - 8; size += 7) {
        WldBuilder b;
        ByteWriter cut;
        cut.bytes(std::span<const std::byte>(body.data(), size));
        b.add(kOldMeshDef, 0, cut);
        auto short_w = wld::WldFile::parse(b.build());
        CAPTURE(size);
        CHECK(short_w.errors().size() == 1);
    }
}

TEST_CASE("build_skeleton_pose composes parent and child rest frames") {
    WldBuilder b;
    auto list = b.add(0x31, b.str("TREE_MP"), refs({0, 0, 0}));
    auto mesh_def = b.add(0x36, b.str("TREE_DMSPRITEDEF"), mesh(list, false));
    ByteWriter mesh_ref;
    mesh_ref.le(mesh_def);
    mesh_ref.le(std::uint32_t{0});
    auto sprite = b.add(0x2d, 0, mesh_ref);
    // Packed keys: w, x, y, z (/16384), translation (/256), scale (/256).
    auto track = [&](std::int16_t w, std::int16_t z, std::int16_t tx, std::int16_t tz) {
        ByteWriter def;
        def.le(std::uint32_t{0x8});
        def.le(std::uint32_t{1});
        for (std::int16_t v : {w, std::int16_t{0}, std::int16_t{0}, z, tx, std::int16_t{0}, tz}) def.le(v);
        def.le(std::uint16_t{256});
        auto d = b.add(0x12, 0, def);
        ByteWriter ref;
        ref.le(d);
        ref.le(std::uint32_t{0});
        return b.add(0x13, 0, ref);
    };
    auto root = track(16384, 0, 0, 10 * 256);
    auto child = track(11585, 11585, 256, 0); // a quarter turn around Z, then x + 1
    ByteWriter sk;
    sk.le(std::uint32_t{0});
    sk.le(std::uint32_t{2});
    sk.le(std::int32_t{0});
    for (auto [name, tr, spr, kid] : {std::tuple{b.str("ROOT"), root, 0, 1}, std::tuple{b.str("BR1"), child, sprite, -1}}) {
        sk.le(name);
        sk.le(std::uint32_t{0});
        sk.le(tr);
        sk.le(static_cast<std::int32_t>(spr));
        sk.le(static_cast<std::uint32_t>(kid >= 0 ? 1 : 0));
        if (kid >= 0) sk.le(static_cast<std::int32_t>(kid));
    }
    auto skeleton = b.add(0x10, b.str("TREE_HS_DEF"), sk);
    auto w = wld::WldFile::parse(b.build());
    REQUIRE(w.errors().empty());
    const auto& def = w.at(skeleton)->as<wld::Skeleton>();
    CHECK(def.nodes[1].name == "BR1");
    auto m = wld::build_skeleton_pose(w, def, "TREE_ACTORDEF");
    REQUIRE(m);
    CHECK(m->name == "TREE_ACTORDEF");
    REQUIRE(m->vertices.size() == 4);
    // (101, 200, 300) -> Rz90 -> (-200, 101, 300) -> + (1, 0, 0) + (0, 0, 10)
    CHECK(m->vertices[1].position.x == doctest::Approx(-199.0f).epsilon(1e-3));
    CHECK(m->vertices[1].position.y == doctest::Approx(101.0f).epsilon(1e-3));
    CHECK(m->vertices[1].position.z == doctest::Approx(310.0f).epsilon(1e-3));

    // A child listed twice has two parents: malformed.
    auto bad = def;
    bad.nodes[1].children = {1};
    CHECK_FALSE(wld::build_skeleton_pose(w, bad, "X"));
}

TEST_CASE("blend_mode maps render methods") {
    CHECK(wld::blend_mode(0) == BlendMode::Invisible);
    CHECK(wld::blend_mode(0x80000001) == BlendMode::Opaque);
    CHECK(wld::blend_mode(0x80000013) == BlendMode::Masked);
    CHECK(wld::blend_mode(0x80000009) == BlendMode::Transparent25);
    CHECK(wld::blend_mode(0x80000005) == BlendMode::Transparent50);
    CHECK(wld::blend_mode(0x8000000a) == BlendMode::Transparent75);
    CHECK(wld::blend_mode(0x80000017) == BlendMode::Additive);
    CHECK(wld::blend_mode(0x80000000) == BlendMode::Invisible);
    CHECK(wld::blend_mode(0x80000014) == BlendMode::Opaque);
    CHECK(wld::blend_mode(0x53) == BlendMode::Invisible);
    CHECK(wld::blend_mode(0x4b) == BlendMode::Invisible);
    CHECK(wld::blend_mode(0x553) == BlendMode::Opaque);
    // As the DLL's legacy table decodes them, not as LanternExtractor names
    // them: qrg's TREE20 leaves (0x80000007) cut out, POJWATER01 (0x18) is
    // blended, 0x1a is not drawn.
    CHECK(wld::blend_mode(0x80000007) == BlendMode::Masked);
    CHECK(wld::blend_mode(0x80000008) == BlendMode::Masked);
    CHECK(wld::blend_mode(0x80000006) == BlendMode::Transparent25);
    CHECK(wld::blend_mode(0x80000018) == BlendMode::Transparent50);
    CHECK(wld::blend_mode(0x80000028) == BlendMode::Transparent75);
    CHECK(wld::blend_mode(0x80000029) == BlendMode::Additive);
    CHECK(wld::blend_mode(0x8000001a) == BlendMode::Invisible);
    CHECK(wld::blend_mode(0x80000003) == BlendMode::Opaque);
    CHECK(wld::blend_mode(0x5d3) == BlendMode::Masked);
    CHECK(wld::blend_mode(0x573) == BlendMode::Opaque);
    CHECK(wld::blend_mode(0x803) == BlendMode::Opaque);
    CHECK(wld::blend_mode(0x1280557) == BlendMode::Transparent50);
    CHECK(wld::blend_mode(0x13b0557) == BlendMode::Additive);
}

TEST_CASE("placement_transform composes translation, Rz*Ry*Rx and scale") {
    wld::ActorInstance inst;
    inst.position = {10.0f, 20.0f, 30.0f};
    inst.rotation_zyx = {128.0f, 0.0f, 0.0f}; // a quarter turn around Z
    inst.scale = 2.0f;
    auto p = wld::placement_transform(inst) * glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
    CHECK(p.x == doctest::Approx(10.0f));
    CHECK(p.y == doctest::Approx(22.0f));
    CHECK(p.z == doctest::Approx(30.0f));
    // Up stays up under a pure heading.
    auto up = wld::placement_transform(inst) * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
    CHECK(up.z == doctest::Approx(2.0f));

    // A positive Y angle tilts +Z towards -X (the Y angle is negated), and
    // the tilt is applied before the heading.
    inst.position = {};
    inst.scale = 1.0f;
    inst.rotation_zyx = {0.0f, 128.0f, 0.0f};
    auto t = wld::placement_transform(inst) * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
    CHECK(t.x == doctest::Approx(-1.0f));
    CHECK(t.z == doctest::Approx(0.0f).epsilon(1e-6));
    inst.rotation_zyx = {128.0f, 128.0f, 0.0f};
    t = wld::placement_transform(inst) * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
    CHECK(t.y == doctest::Approx(-1.0f));
}

namespace {

void check_zone(const Zone& z) {
    CHECK_FALSE(z.terrain.empty());
    auto check_mesh = [](const Mesh& m) {
        for (const auto& part : m.parts) {
            CHECK(part.material < m.materials.size());
            CHECK(part.first_index + part.index_count <= m.indices.size());
        }
        for (auto i : m.indices) REQUIRE(i < m.vertices.size());
    };
    for (const auto& m : z.terrain) check_mesh(m);
    for (const auto& [name, m] : z.objects) check_mesh(m);
    for (const auto& p : z.placements) {
        auto it = z.objects.find(p.actor);
        REQUIRE(it != z.objects.end());
        if (!p.vertex_colors.empty()) CHECK(p.vertex_colors.size() == it->second.vertices.size());
    }
    for (int i = 0; i < 3; ++i) {
        CHECK(std::isfinite(z.bounds_min[i]));
        CHECK(std::isfinite(z.bounds_max[i]));
        CHECK(z.bounds_min[i] < z.bounds_max[i]);
    }
}

} // namespace

TEST_CASE("load_classic_zone loads qeynos2" * doctest::skip(!hailstone::test::game_dir())) {
    auto z = load_classic_zone(*hailstone::test::game_dir(), "qeynos2");
    check_zone(z);
    CHECK(z.objects.size() > 10);
    CHECK(z.placements.size() > 100);
    CHECK_FALSE(z.lights.empty());
    CHECK(z.read_file("qeynos2.wld"));
}

TEST_CASE("load_classic_zone loads gfaydark with upright trees" * doctest::skip(!hailstone::test::game_dir())) {
    auto z = load_classic_zone(*hailstone::test::game_dir(), "gfaydark");
    check_zone(z);
    REQUIRE(z.placements.size() > 1000);
    // Every placement keeps object +Z pointing up: Greater Faydark's trees
    // only turn around Z, so a wrong axis order would lay them flat.
    std::size_t upright = 0;
    for (const auto& p : z.placements) {
        glm::vec3 up = glm::normalize(glm::vec3(p.transform * glm::vec4(0, 0, 1, 0)));
        upright += up.z > 0.99f;
    }
    CHECK(upright == z.placements.size());
}

TEST_CASE("load_classic_zone poses skeletal trees in citymist" * doctest::skip(!hailstone::test::game_dir())) {
    // Witness from OpenEQ docs/WLD_PLACED_OBJECTS.md: 50 placements of a
    // seven-mesh, eight-node tree with 106 vertices and 72 polygons.
    auto z = load_classic_zone(*hailstone::test::game_dir(), "citymist");
    check_zone(z);
    const auto& tree = z.objects.at("JNTREE103_ACTORDEF");
    CHECK(tree.vertices.size() == 106);
    CHECK(tree.indices.size() == 72 * 3);
    std::size_t placed = 0;
    for (const auto& p : z.placements) placed += p.actor == "JNTREE103_ACTORDEF";
    CHECK(placed == 50);
}

TEST_CASE("load_classic_zone draws objects with their own archive's textures" * doctest::skip(!hailstone::test::game_dir())) {
    // qeytoqrg.s3d and qeytoqrg_obj.s3d both hold treea.bmp: the zone's an opaque DXT1 on the willows' green, the
    // object archive's the DXT5 cut-out the willows draw. The willows read the object archive's.
    auto z = load_classic_zone(*hailstone::test::game_dir(), "qeytoqrg");
    std::size_t own = 0;
    for (const auto& [name, mesh] : z.objects)
        for (const auto& m : mesh.materials)
            for (const auto& f : m.frames) {
                CHECK(f != "TREEA.BMP");
                CHECK(f != "treea.bmp");
                if (f != "qeytoqrg_obj/treea.bmp") continue;
                ++own;
                auto data = z.read_file(f);
                REQUIRE(data);
                REQUIRE(data->size() > 0x58);
                CHECK(std::string(reinterpret_cast<const char*>(data->data()) + 0x54, 4) == "DXT5");
            }
    CHECK(own > 0);
    // A file only the object archive holds keeps its name.
    bool pine = false;
    for (const auto& [name, mesh] : z.objects)
        for (const auto& m : mesh.materials)
            for (const auto& f : m.frames) pine |= f == "GPINE.BMP" || f == "gpine.bmp";
    CHECK(pine);
}

TEST_CASE("load_classic_zone reads StartWorldDisplay's object archives" * doctest::skip(!hailstone::test::game_dir())) {
    // <zone>_2_obj.s3d: grobb's signs and cannonball (doors in the server's table) are only there.
    auto grobb = load_classic_zone(*hailstone::test::game_dir(), "grobb");
    CHECK(grobb.objects.contains("GRBSIGN404_ACTORDEF"));
    CHECK(grobb.objects.contains("HFCANBALL400_ACTORDEF"));
    // OBEQUIP_LEXIT in the Lost Dungeons of Norrath zones (expansion 6): the adventure exit portals.
    auto guka = load_classic_zone(*hailstone::test::game_dir(), "guka");
    CHECK(guka.objects.contains("GKPORTAL701E_ACTORDEF"));
    // Not in other zones.
    CHECK_FALSE(grobb.objects.contains("GKPORTAL701E_ACTORDEF"));
}

TEST_CASE("load_classic_zone keeps the region meshes in the file's order" * doctest::skip(!hailstone::test::game_dir())) {
    const auto& game = *hailstone::test::game_dir();
    const auto zone = load_classic_zone(game, "qeynos2");
    const auto path = game.find("qeynos2.s3d");
    REQUIRE(path);
    const auto data = PfsArchive::open(*path).read("qeynos2.wld");
    REQUIRE(data);
    const auto w = wld::WldFile::parse(*data);
    std::size_t at = 0;
    for (const auto& f : w.fragments()) {
        const auto* def = f.get<wld::MeshDef>();
        if (!def || at >= zone.terrain.size() || zone.terrain[at].name != f.name) continue; // an actor's
        const auto alone = wld::build_mesh(w, *def, f.name);
        CHECK(zone.terrain[at].indices == alone.indices);
        const auto same = [](const Vertex& a, const Vertex& b) {
            return a.position == b.position && a.normal == b.normal && a.uv == b.uv;
        };
        CHECK(std::ranges::equal(zone.terrain[at].vertices, alone.vertices, same));
        CHECK(zone.terrain[at].parts.size() == alone.parts.size());
        ++at;
    }
    CHECK(at > 100);
    CHECK(at == zone.terrain.size());
}

TEST_CASE("load_classic_zone reports a missing zone" * doctest::skip(!hailstone::test::game_dir())) {
    CHECK_THROWS(load_classic_zone(*hailstone::test::game_dir(), "no_such_zone"));
}

TEST_CASE("load_zone stops between its files when its cancel check says so") {
    // Cancelled before it starts: nothing is opened (an empty folder would otherwise say "not found").
    hailstone::test::ScratchDir dir("zone_cancel");
    hailstone::GameDir empty(dir.path());
    CHECK_THROWS_AS(load_zone(empty, "qeynos2", [] { return true; }), ZoneLoadCancelled);
    CHECK_THROWS_WITH(load_zone(empty, "qeynos2", [] { return false; }), doctest::Contains("not found"));
}

TEST_CASE("load_zone's cancel check is asked between the files of a real zone" * doctest::skip(!hailstone::test::game_dir())) {
    int asked = 0;
    auto z = load_zone(*hailstone::test::game_dir(), "qeynos2", [&] { return ++asked < 0; });
    CHECK(asked > 3);
    CHECK_FALSE(z.terrain.empty());
    // Cancelled after a few checks: the load ends there.
    for (int stop_at : {1, 2, 3}) {
        int n = 0;
        CHECK_THROWS_AS(load_zone(*hailstone::test::game_dir(), "qeynos2", [&] { return ++n >= stop_at; }), ZoneLoadCancelled);
        CHECK(n == stop_at);
    }
}
